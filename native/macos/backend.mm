// CoreMIDI worker owns physical ports/clients. Common native state owns
// observable history, reservations, selection epochs, and pull delivery.
// Native callers never hold the authority guard across CoreMIDI operations.
#include "anchor.hpp"
#include "protocol.hpp"
#include "../common/policy.hpp"
#include <Foundation/Foundation.h>
#include <pthread.h>
#if __has_include(<CoreMIDI/MIDIUMPEndpointManager.h>)
#import <CoreMIDI/MIDIUMPEndpointManager.h>
#import <CoreMIDI/MIDIUMPEndpoint.h>
#import <CoreMIDI/MIDIUMPFunctionBlock.h>
#define DM_HAS_UMP_METADATA 1
#endif
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <new>

using namespace dm_policy;
using namespace dm_macos;
namespace {
constexpr unsigned DataCapacity=1024, ControlCapacity=256, ContextCapacity=64, NoticeCapacity=256, TicketCapacity=4096;
enum class NoticeKind { Setup, Added, Removed, Label, Eligibility, Ambiguous, Group, IOError, Invalid };
struct Notice {
    NoticeKind kind; MIDIObjectRef object=0,parent=0; uint32_t type=0; OSStatus error=0;
    bool groups_copied=false; uint32_t supported=0,unsupported=0;
};
struct Candidate {
    Physical physical{};
    MIDIEntityRef entity=0;
    MIDIDeviceRef device=0;
};
using Candidates=std::array<Candidate,DM_MAX_ENDPOINTS>;
struct Core : State<DataCapacity,ControlCapacity> {
    Ring<Notice,NoticeCapacity> notices;
    Candidates inventory{};
    uint64_t ingress=0;
    bool dirty=false, initial=true, observer_failed=false;
    Anchor* anchor=nullptr;
};
std::atomic<unsigned> tickets{0};

struct Ticket {
    std::weak_ptr<Core> core;
    uint64_t generation;
    unsigned group;
    explicit Ticket(const std::shared_ptr<Core>& c,uint64_t g,unsigned n) noexcept:core(c),generation(g),group(n) {}
    ~Ticket(){--tickets;}
    void receive(const MIDIEventList* list,void* con,int64_t ticks) noexcept {
        auto c=core.lock();
        if(!c)return;
        bool reclaim=false;
        {
            // A block retains this independent ticket and native list for its
            // invocation; the weak acquire pins only common state, never a
            // native port/client or reusable route slot.
            std::lock_guard lock(c->mutex);
            auto* r=route(*c,generation);
            if(c->stopped||!r||r->terminal.reason||!r->published)return;
            auto bad=[&](uint32_t reason,const char* message){
                retire(*r,reason,local_error(DM_FAILED,message),DM_OP_RECEIVE);signal(*c);reclaim=true;
            };
            if(con!=this||!list||list->protocol!=kMIDIProtocol_1_0)bad(DM_ROUTE_FAILURE,"Unexpected CoreMIDI input association or protocol");
            else if(list->numPackets>1024)bad(DM_OVERLOAD,"CoreMIDI receive-list work bound exceeded");
            else {
                auto* packet=&list->packet[0];
                unsigned total=0;
                for(UInt32 i=0;i<list->numPackets;++i){
                    if(packet->wordCount>4096-total){bad(DM_OVERLOAD,"CoreMIDI receive-list word bound exceeded");break;}
                    total+=packet->wordCount;
                    auto result=decode(packet->words,packet->wordCount,group,[&](const uint8_t* bytes,unsigned length){
                        return capture(*c,*r,ticks,bytes,length);
                    });
                    if(result==DecodeResult::Retired){reclaim=r->terminal.reason!=0;break;}
                    if(result!=DecodeResult::Complete){bad(DM_ROUTE_FAILURE,"Invalid protocol-1 CoreMIDI UMP framing");break;}
                    if(i+1<list->numPackets)packet=MIDIEventPacketNext(packet);
                }
            }
        }
        if(reclaim)c->anchor->kick();
    }
};
std::shared_ptr<Ticket> make_ticket(const std::shared_ptr<Core>& c,uint64_t gen,unsigned group) noexcept {
    auto count=tickets.load();
    while(count<TicketCapacity){
        if(tickets.compare_exchange_weak(count,count+1)){
            try {return std::make_shared<Ticket>(c,gen,group);}
            catch(...){--tickets;return {};}
        }
    }
    return {};
}
struct Port {
    MIDIPortRef ref=0;
    MIDIEndpointRef endpoint=0;
    bool connected=false, disposal_failed=false;
    std::shared_ptr<Ticket> ticket;
};
}

struct dm_context {
    std::shared_ptr<Core> core;
    Anchor* anchor=nullptr;
    MIDIClientRef client=0;
    std::array<Port,DM_MAX_CONNECTIONS> ports{};
    bool registered=false;
};

namespace {
// Plain immutable-value snapshot; never store Obj-C cache objects here.
// A blocked ref was observed removed by one of the two feeds, and must
// not borrow metadata from the other feed's lagging snapshot.
enum class MetaBlock : unsigned { None, NativeRemoved, ManagerRemoved };
struct MetaEntry {
    MIDIEndpointRef ref=0; uint32_t direction=0,supported=0,unsupported=0;
    MetaBlock blocked=MetaBlock::None;
};
using Metadata=std::array<MetaEntry,DM_MAX_ENDPOINTS*2>;
MetaEntry* meta_find(Metadata& m,MIDIEndpointRef ref,uint32_t dir) noexcept {
    if(ref)for(auto& item:m)if(item.ref==ref&&item.direction==dir)return &item;
    return nullptr;
}
bool meta_insert(Metadata& m,MetaEntry item) noexcept {
    if(!item.ref||meta_find(m,item.ref,item.direction))return false;
    for(auto& slot:m)if(!slot.ref){slot=item;return true;}
    return false;
}
struct Registry {
    std::mutex mutex;
    std::array<dm_context*,ContextCapacity> contexts{};
    Metadata metadata{};
    bool metadata_valid=true;
    dm_error metadata_error{};
};
// Never destruct this guard concurrently with an infrastructure callback.
Registry* registry() noexcept {static Registry* const result=new(std::nothrow) Registry;return result;}
bool register_context(dm_context& ctx) noexcept {
    auto* r=registry();if(!r)return false;
    std::lock_guard lock(r->mutex);
    for(auto& entry:r->contexts)if(!entry){entry=&ctx;ctx.registered=true;return true;}
    return false;
}
void unregister_context(dm_context& ctx) noexcept {
    auto* r=registry();if(!r)return;
    std::lock_guard lock(r->mutex);
    for(auto& entry:r->contexts)if(entry==&ctx){entry=nullptr;ctx.registered=false;break;}
}
bool associated(const Candidate& p,MIDIObjectRef ref) noexcept {
    return ref&&(p.physical.key==ref||p.entity==ref||p.device==ref);
}
bool endpoint_type(uint32_t type) noexcept {
    // External device/entity/source/destination types include a flag.
    auto t=type&~uint32_t(kMIDIObjectType_ExternalMask);
    return t==kMIDIObjectType_Source||t==kMIDIObjectType_Destination;
}
bool relevant_type(uint32_t type) noexcept {
    auto t=type&~uint32_t(kMIDIObjectType_ExternalMask);
    return endpoint_type(type)||t==kMIDIObjectType_Entity||t==kMIDIObjectType_Device;
}
bool detailed(NoticeKind k) noexcept {return k!=NoticeKind::Setup&&k!=NoticeKind::Invalid&&k!=NoticeKind::IOError;}
bool affects(const Notice& note,const Candidate& p) noexcept {
    if(note.kind==NoticeKind::Group&&endpoint_type(note.type))
        return p.physical.key==note.object&&p.physical.info.direction==
            ((note.type&~uint32_t(kMIDIObjectType_ExternalMask))==kMIDIObjectType_Source?DM_INPUT:DM_OUTPUT);
    return associated(p,note.object) ||
        (note.kind==NoticeKind::Added && associated(p,note.parent) && !endpoint_type(note.type));
}
// Caller owns registry mutex; mirror publication and local ingress effects
// have one ordering boundary. No native API/getter runs under this guard.
void ingress_locked(Registry& registry,Notice note) noexcept {
    for(auto* ctx:registry.contexts)if(ctx) {
        auto& c=*ctx->core;
        {
            std::lock_guard lock(c.mutex);
            if(c.stopped)continue;
            if(c.ingress==UINT64_MAX||note.kind==NoticeKind::Invalid){
                invalidate(c,DM_HISTORY_LOST,local_error(DM_HISTORY,"Malformed or exhausted CoreMIDI notification history"));c.notices.clear();
                c.observer_failed=c.ingress==UINT64_MAX;
            } else {
                ++c.ingress;
                if(note.kind==NoticeKind::IOError){
                    invalidate(c,DM_BACKEND_FAILURE,os_error(note.error,"CoreMIDI I/O error notification"));c.notices.clear();
                } else if(!c.notices.push(note)){
                    invalidate(c,DM_HISTORY_LOST,local_error(DM_HISTORY,"CoreMIDI notification ingress capacity"));c.notices.clear();
                } else if(c.valid&&(note.kind==NoticeKind::Removed||note.kind==NoticeKind::Added||
                    note.kind==NoticeKind::Eligibility||note.kind==NoticeKind::Ambiguous||note.kind==NoticeKind::Group)) {
                    // Values of property/group notifications are not a history
                    // of eligibility: retire associated presence now, even
                    // if a subsequent scan observes it as eligible again.
                    for(const auto& p:c.inventory)if(p.physical.key&&affects(note,p)){
                        if(note.kind==NoticeKind::Group){
                            // Metadata updates need not identify which group
                            // became inaccessible in an intermediate state.
                            // Fence all selections of only this endpoint.
                            if(auto* o=observed(c,p.physical.key,p.physical.info.direction)){
                                for(auto& r:c.routes)if(r.gen&&r.presence==o->info.presence)retire(r,DM_GROUP_LOST);
                                if(c.next>UINT64_MAX-16){invalidate(c,DM_HISTORY_LOST);break;}
                                if(note.groups_copied){
                                    o->info.supported=note.supported;o->info.unsupported=note.unsupported;
                                }
                                for(unsigned group=0;group<16;++group)
                                    o->info.selection[group]=selectable(o->info,group)?c.next++:0;
                                change(c,DM_UPSERT,o->info);
                            }
                        } else remove_observation(c,p.physical.key,p.physical.info.direction);
                    }
                }
            }
            c.dirty=true;signal(c);
        }
        c.anchor->kick();
    }
}
void metadata_loss_locked(Registry& r,dm_error error) noexcept {
    r.metadata_valid=false;r.metadata_error=error;
    // History loss is independent of transport notification delivery.
    // Even no-route contexts expose a diagnostic. Explicit Refresh may
    // recover only once a new trustworthy main-thread mirror exists.
    for(auto* ctx:r.contexts)if(ctx){
        auto& c=*ctx->core;
        {std::lock_guard lock(c.mutex);
         if(c.stopped)continue;
         if(c.ingress==UINT64_MAX)c.observer_failed=true;else ++c.ingress;
         invalidate(c,DM_HISTORY_LOST,error);c.notices.clear();c.dirty=true;signal(c);}
        c.anchor->kick();
    }
}
void metadata_loss(dm_error error) noexcept {
    auto* r=registry();if(!r)return;
    std::lock_guard lock(r->mutex);metadata_loss_locked(*r,error);
}
void ingress(Notice note) noexcept {
    auto* r=registry();if(!r)return;
    std::lock_guard registration(r->mutex);
    if(note.kind==NoticeKind::Removed&&endpoint_type(note.type)){
        const auto dir=(note.type&~uint32_t(kMIDIObjectType_ExternalMask))==kMIDIObjectType_Source?DM_INPUT:DM_OUTPUT;
        if(auto* entry=meta_find(r->metadata,note.object,dir)){
            if(entry->blocked==MetaBlock::ManagerRemoved)*entry={};
            else entry->blocked=MetaBlock::NativeRemoved;
        }
    }
    // When native endpoint history itself is invalid, cached association
    // cannot establish continuity. Require a new main-thread cache snapshot.
    if(note.kind==NoticeKind::Invalid&&std::any_of(r->metadata.begin(),r->metadata.end(),[](const auto& e){return e.ref!=0;}))
        metadata_loss_locked(*r,local_error(DM_HISTORY,"Native endpoint history lost while UMP metadata associated"));
    ingress_locked(*r,note);
}
void notification(const MIDINotification* n) noexcept {
    if(!n||n->messageSize<sizeof(MIDINotification)){ingress({NoticeKind::Invalid});return;}
    switch(n->messageID){
        case kMIDIMsgSetupChanged:ingress({NoticeKind::Setup});break;
        case kMIDIMsgObjectAdded:case kMIDIMsgObjectRemoved:{
            if(n->messageSize<sizeof(MIDIObjectAddRemoveNotification)){ingress({NoticeKind::Invalid});return;}
            auto* a=reinterpret_cast<const MIDIObjectAddRemoveNotification*>(n);
            if(!a->child){ingress({NoticeKind::Invalid});return;}
            if(relevant_type(uint32_t(a->childType)))
                ingress({n->messageID==kMIDIMsgObjectAdded?NoticeKind::Added:NoticeKind::Removed,a->child,a->parent,uint32_t(a->childType)});
            break;
        }
        case kMIDIMsgPropertyChanged:{
            if(n->messageSize<sizeof(MIDIObjectPropertyChangeNotification)){ingress({NoticeKind::Invalid});return;}
            auto* a=reinterpret_cast<const MIDIObjectPropertyChangeNotification*>(n);
            if(!a->object||!a->propertyName){ingress({NoticeKind::Invalid});return;}
            if(!relevant_type(uint32_t(a->objectType)))break;
            auto p=a->propertyName;
            auto kind=CFEqual(p,kMIDIPropertyOffline)||CFEqual(p,kMIDIPropertyPrivate)?NoticeKind::Eligibility:
                CFEqual(p,kMIDIPropertyName)||CFEqual(p,kMIDIPropertyDisplayName)||CFEqual(p,kMIDIPropertyUniqueID)?NoticeKind::Label:NoticeKind::Ambiguous;
            ingress({kind,a->object,0,uint32_t(a->objectType)});
            break;
        }
        case kMIDIMsgIOError:{
            if(n->messageSize<sizeof(MIDIIOErrorNotification)){ingress({NoticeKind::Invalid});return;}
            auto* a=reinterpret_cast<const MIDIIOErrorNotification*>(n);
            ingress({NoticeKind::IOError,a->driverDevice,0,0,a->errorCode});break;
        }
        default:break;
    }
}
void infrastructure_lost(dm_error e) noexcept {
    auto* r=registry();if(!r)return;
    std::lock_guard registration(r->mutex);
    for(auto* ctx:r->contexts)if(ctx){
        auto& c=*ctx->core;std::lock_guard lock(c.mutex);
        c.observer_failed=true;invalidate(c,DM_BACKEND_FAILURE,e);
    }
}

// The private CoreMIDI first client creates the registry only. The manager
// is entered later, from the verified native main thread, after the anchor
// has reached readiness. All manager interactions are confined below.
dm_status initialize_observer(dm_error* error) noexcept {
    if(!registry()){*error=local_error(DM_FAILED,"allocate CoreMIDI registration registry");return DM_FAILED;}
    return DM_OK;
}
bool metadata_required() noexcept {
    if(@available(macOS 15.0,*))return true;
    return false;
}
#ifdef DM_HAS_UMP_METADATA
// Copy only bounded plain values. Distinct masks are device relative. No
// support complement is inferred from protocol, static blocks or addressability.
bool copy_endpoint(id object,Metadata& result,dm_error& error) {
    if(!pthread_main_np()){error=local_error(DM_DISPATCH_FAILED,"UMP endpoint read not on OS main thread");return false;}
    if(@available(macOS 15.0,*)){
        MIDIUMPEndpoint* endpoint=object;
        auto* blocks=endpoint.functionBlocks;
        if(blocks.count>32){error=local_error(DM_CAPACITY,"UMP function-block capacity");return false;}
        GroupKnowledge input{},output{};
        for(MIDIUMPFunctionBlock* block in blocks){
            auto direction=unsigned(block.direction),first=unsigned(block.firstGroup),span=unsigned(block.totalGroupsSpanned);
            bool enabled=block.isEnabled;
            input.add(direction,first,span,enabled,2);
            output.add(direction,first,span,enabled,1);
        }
        if(!input.valid||!output.valid){error=local_error(DM_HISTORY,"Contradictory UMP function-block metadata");return false;}
        MetaEntry a{endpoint.MIDISource,DM_INPUT,input.supported,input.unsupported};
        MetaEntry b{endpoint.MIDIDestination,DM_OUTPUT,output.supported,output.unsupported};
        if((!a.ref&&!b.ref)||(a.ref&&!meta_insert(result,a))||(b.ref&&!meta_insert(result,b))){
            error=local_error(DM_HISTORY,"Missing or ambiguous UMP directional ref association");return false;
        }
        return true;
    }
    error=local_error(DM_FAILED,"UMP endpoint metadata unavailable");return false;
}
bool copy_cache(Metadata& result,dm_error& error) noexcept {
    if(!pthread_main_np()){error=local_error(DM_DISPATCH_FAILED,"UMP cache read not on OS main thread");return false;}
    if(@available(macOS 15.0,*)){
        @autoreleasepool {
            @try {
                auto* manager=MIDIUMPEndpointManager.sharedInstance;
                if(!manager){error=local_error(DM_FAILED,"initialize CoreMIDI UMP endpoint manager");return false;}
                auto* endpoints=manager.UMPEndpoints;
                if(!endpoints||endpoints.count>DM_MAX_ENDPOINTS){error=local_error(DM_CAPACITY,"UMP cache endpoint capacity or unavailable cache");return false;}
                for(MIDIUMPEndpoint* endpoint in endpoints)if(!copy_endpoint(endpoint,result,error))return false;
                return true;
            } @catch(NSException* exception) {(void)exception;
                error=local_error(DM_HISTORY,"Read CoreMIDI UMP endpoint metadata");return false;
            }
        }
    }
    error=local_error(DM_FAILED,"UMP cache unavailable");return false;
}
#endif

// Process a copied metadata notification in native authority order. Even
// equal final masks after a named update are an ambiguous transition: fence
// the exact affected endpoint. Retain a bounded removal marker while the
// other native feed has not caught up. An unexplained vanished cache entry
// loses trustworthy history rather than silently downgrading known groups.
void apply_metadata(Registry& r,Metadata next,MIDIEndpointRef source,MIDIEndpointRef destination,
                    bool removed,bool added) noexcept {
    auto old=r.metadata;
    const bool had_baseline=r.metadata_valid;
    auto exact=[&](const MetaEntry& item){return item.direction==DM_INPUT?item.ref==source:item.ref==destination;};
    for(const auto& item:old)if(item.ref){
        auto* new_item=meta_find(next,item.ref,item.direction);
        if(item.blocked==MetaBlock::NativeRemoved&&new_item&&!(added&&exact(item)))new_item->blocked=item.blocked;
        if(item.blocked==MetaBlock::ManagerRemoved&&!(added&&exact(item))){
            if(new_item)new_item->blocked=item.blocked;
            else if(!meta_insert(next,item)){metadata_loss_locked(r,local_error(DM_CAPACITY,"UMP removal journal capacity"));return;}
        }
        if(had_baseline&&!new_item&&item.blocked==MetaBlock::None){
            if(!removed||!exact(item)){
                metadata_loss_locked(r,local_error(DM_HISTORY,"Unexplained disappearance from UMP metadata cache"));
                return;
            }
            auto blocked=item;blocked.blocked=MetaBlock::ManagerRemoved;
            if(!meta_insert(next,blocked)){metadata_loss_locked(r,local_error(DM_CAPACITY,"UMP removal marker capacity"));return;}
        }
    }
    if(removed)for(auto& item:next)if(item.ref&&exact(item)){
        auto* previous=meta_find(old,item.ref,item.direction);
        item.blocked=previous&&previous->blocked==MetaBlock::NativeRemoved?MetaBlock::NativeRemoved:MetaBlock::ManagerRemoved;
    }
    // If invalidated previously, a newly captured whole cache is a fresh
    // baseline only; existing contexts remain invalid until explicit Refresh.
    r.metadata=next;r.metadata_valid=true;r.metadata_error={};
    for(auto& item:next)if(item.ref){
        auto* previous=meta_find(old,item.ref,item.direction);
        const bool changed=!previous||previous->supported!=item.supported||previous->unsupported!=item.unsupported||previous->blocked!=item.blocked;
        if(!changed&&!exact(item))continue;
        auto type=uint32_t(item.direction==DM_INPUT?kMIDIObjectType_Source:kMIDIObjectType_Destination);
        if(item.blocked==MetaBlock::ManagerRemoved)
            ingress_locked(r,{NoticeKind::Removed,item.ref,0,type});
        else if(item.blocked==MetaBlock::None)
            ingress_locked(r,{NoticeKind::Group,item.ref,0,type,0,true,item.supported,item.unsupported});
    }
    // A remove notification could precede our initial copy or follow a
    // native removal. Fence its exact refs even when no entry survives.
    if(removed){
        for(auto item:{MetaEntry{source,DM_INPUT},MetaEntry{destination,DM_OUTPUT}})if(item.ref&&!meta_find(next,item.ref,item.direction))
            ingress_locked(r,{NoticeKind::Removed,item.ref,0,uint32_t(item.direction==DM_INPUT?kMIDIObjectType_Source:kMIDIObjectType_Destination)});
    }
}
#ifdef DM_HAS_UMP_METADATA
void metadata_notice(NSNotification* note) noexcept {
    if(!pthread_main_np()){
        metadata_loss(local_error(DM_DISPATCH_FAILED,"UMP metadata notification not on OS main thread"));return;
    }
    if(@available(macOS 15.0,*)){
      @autoreleasepool {
        @try {
            MIDIUMPEndpoint* endpoint=note.userInfo[MIDIUMPEndpointObjectKey];
            if(!endpoint){
                MIDIUMPFunctionBlock* block=note.userInfo[MIDIUMPFunctionBlockObjectKey];
                endpoint=block.UMPEndpoint;
            }
            if(!endpoint){metadata_loss(local_error(DM_HISTORY,"UMP metadata notification without endpoint"));return;}
            auto source=endpoint.MIDISource,destination=endpoint.MIDIDestination;
            if(!source&&!destination){metadata_loss(local_error(DM_HISTORY,"UMP metadata notification without directional refs"));return;}
            bool removed=[note.name isEqualToString:MIDIUMPEndpointWasRemovedNotification];
            bool added=[note.name isEqualToString:MIDIUMPEndpointWasAddedNotification];
            Metadata next{};dm_error error{};
            if(!copy_cache(next,error)){metadata_loss(error);return;}
            if(!removed){
                // Copy the event's object now, not merely its identity and
                // a later worker-side getter. Disagreement/missing association
                // is loss of trustworthy history, not a silent unknown mask.
                Metadata event{};
                if(!copy_endpoint(endpoint,event,error)){metadata_loss(error);return;}
                for(const auto& item:event)if(item.ref){
                    auto* cached=meta_find(next,item.ref,item.direction);
                    if(!cached||cached->supported!=item.supported||cached->unsupported!=item.unsupported){
                        metadata_loss(local_error(DM_HISTORY,"UMP notification and cache directional facts disagree"));return;
                    }
                }
            }
            auto* r=registry();if(!r)return;
            std::lock_guard lock(r->mutex);
            apply_metadata(*r,next,source,destination,removed,added);
        } @catch(NSException* exception) {(void)exception;metadata_loss(local_error(DM_HISTORY,"Read UMP metadata notification"));}
      }
    }
}
#endif
dm_status initialize_metadata(dm_error* error) noexcept {
    if(!pthread_main_np()){*error=local_error(DM_DISPATCH_FAILED,"UMP metadata initialization requires OS main thread");return DM_DISPATCH_FAILED;}
#ifdef DM_HAS_UMP_METADATA
    if(@available(macOS 15.0,*)){
        @autoreleasepool {
            @try {
                auto* center=[NSNotificationCenter defaultCenter];
                // The center retains process infrastructure observers only.
                // No context/caller/dispatcher capture or off-main getter.
                for(NSString* name in @[MIDIUMPEndpointWasAddedNotification,MIDIUMPEndpointWasRemovedNotification,
                    MIDIUMPEndpointWasUpdatedNotification,MIDIUMPFunctionBlockWasUpdatedNotification]){
                    if(![center addObserverForName:name object:nil queue:nil usingBlock:^(NSNotification* n){metadata_notice(n);}]) {
                        *error=local_error(DM_FAILED,"register CoreMIDI UMP metadata observer");return DM_FAILED;
                    }
                }
                Metadata first{};
                if(!copy_cache(first,*error))return DM_HISTORY;
                auto* r=registry();if(!r){*error=local_error(DM_FAILED,"UMP metadata registry unavailable");return DM_FAILED;}
                std::lock_guard lock(r->mutex);
                if(!r->metadata_valid){*error=r->metadata_error;return DM_HISTORY;}
                r->metadata=first;
                return DM_OK;
            } @catch(NSException* exception) {(void)exception;
                *error=local_error(DM_FAILED,"initialize CoreMIDI UMP metadata observer");return DM_FAILED;
            }
        }
    }
#endif
    *error=local_error(DM_FAILED,"UMP manager runtime requires SDK support unavailable in this build");return DM_FAILED;
}
bool integer(MIDIObjectRef object,CFStringRef property,SInt32& value,dm_error& e) noexcept {
    value=0;
    auto rc=MIDIObjectGetIntegerProperty(object,property,&value);
    if(!rc)return true;
    if(rc==kMIDIUnknownProperty){value=0;return true;}
    e=os_error(rc,"MIDIObjectGetIntegerProperty (inventory)");return false;
}
bool eligibility(MIDIObjectRef object,bool& eligible,dm_error& error) noexcept {
    if(!object)return true;
    SInt32 offline=0,priv=0;
    if(!integer(object,kMIDIPropertyOffline,offline,error)||!integer(object,kMIDIPropertyPrivate,priv,error))return false;
    eligible=eligible&&!offline&&!priv;return true;
}
bool label(MIDIEndpointRef ref,dm_endpoint& p,dm_error& e) noexcept {
    CFStringRef name=nullptr;
    auto rc=MIDIObjectGetStringProperty(ref,kMIDIPropertyDisplayName,&name);
    if(rc==kMIDIUnknownProperty)rc=MIDIObjectGetStringProperty(ref,kMIDIPropertyName,&name);
    if(rc&&rc!=kMIDIUnknownProperty){if(name)CFRelease(name);e=os_error(rc,"MIDIObjectGetStringProperty (inventory name)");return false;}
    if(name){
        CFIndex length=0;
        (void)CFStringGetBytes(name,CFRangeMake(0,CFStringGetLength(name)),kCFStringEncodingUTF8,'?',false,p.name,DM_TEXT,&length);
        p.name_length=uint32_t(length);CFRelease(name);
    }
    SInt32 uid=0;
    if(!integer(ref,kMIDIPropertyUniqueID,uid,e))return false;
    int n=std::snprintf(reinterpret_cast<char*>(p.detail),DM_TEXT,"CoreMIDI %s ref=%u uid=%d",p.direction==DM_INPUT?"source":"destination",unsigned(ref),int(uid));
    if(n<0||n>=int(DM_TEXT)){e=local_error(DM_FAILED,"format CoreMIDI endpoint detail");return false;}
    p.detail_length=uint32_t(n);return true;
}
bool scan(Candidates& out,dm_error& e) noexcept {
    size_t used=0;Metadata metadata{};
    {
        auto* r=registry();if(!r){e=local_error(DM_FAILED,"CoreMIDI registry unavailable");return false;}
        std::lock_guard lock(r->mutex);
        if(!r->metadata_valid){e=r->metadata_error;return false;}
        metadata=r->metadata;
    }
    @autoreleasepool {
        for(uint32_t dir:{DM_INPUT,DM_OUTPUT}){
            auto count=dir==DM_INPUT?MIDIGetNumberOfSources():MIDIGetNumberOfDestinations();
            // Bound work even when most native objects are ineligible.
            if(count>1024){e=local_error(DM_CAPACITY,"CoreMIDI enumerated endpoint capacity");return false;}
            for(ItemCount i=0;i<count;++i){
                auto ref=dir==DM_INPUT?MIDIGetSource(i):MIDIGetDestination(i);
                if(!ref){e=local_error(DM_HISTORY,"CoreMIDI enumeration returned zero ref");return false;}
                Candidate item{};item.physical.key=ref;item.physical.info.direction=dir;
                auto rc=MIDIEndpointGetEntity(ref,&item.entity);
                if(rc){
                    // Virtual endpoints may have no owning entity. Validate
                    // the exact enumerated object independently; a vanished
                    // ref is not evidence of a legitimate parentless endpoint.
                    if(rc!=kMIDIObjectNotFound||item.entity){e=os_error(rc,"MIDIEndpointGetEntity");return false;}
                    SInt32 uid=0;
                    auto probe=MIDIObjectGetIntegerProperty(ref,kMIDIPropertyUniqueID,&uid);
                    if(probe){e=os_error(probe,"Validate parentless CoreMIDI endpoint");return false;}
                }
                if(item.entity){
                    rc=MIDIEntityGetDevice(item.entity,&item.device);
                    if(rc){e=os_error(rc,"MIDIEntityGetDevice");return false;}
                }
                bool eligible=true;
                if(!eligibility(ref,eligible,e)||!eligibility(item.entity,eligible,e)||!eligibility(item.device,eligible,e))return false;
                if(!eligible)continue;
                if(used==out.size()){e=local_error(DM_CAPACITY,"CoreMIDI eligible endpoint capacity");return false;}
                for(size_t j=0;j<used;++j)if(out[j].physical.key==ref&&out[j].physical.info.direction==dir){
                    e=local_error(DM_HISTORY,"Duplicate ref during CoreMIDI enumeration");return false;
                }
                if(!label(ref,item.physical.info,e))return false;
                item.physical.info.addressable=65535; // backend UMP encoding capability only
                if(auto* meta=meta_find(metadata,ref,dir)){
                    if(meta->blocked==MetaBlock::ManagerRemoved)continue;
                    if(meta->blocked==MetaBlock::NativeRemoved){e=local_error(DM_HISTORY,"Native ref reappeared before UMP removal reconciled");return false;}
                    item.physical.info.supported=meta->supported;item.physical.info.unsupported=meta->unsupported;
                }
                out[used++]=item;
            }
            if(count!=(dir==DM_INPUT?MIDIGetNumberOfSources():MIDIGetNumberOfDestinations())){
                e=local_error(DM_HISTORY,"CoreMIDI enumeration count changed");return false;
            }
        }
    }
    return true;
}
const Candidate* find(const Candidates& items,uint64_t key,uint32_t direction) noexcept {
    for(auto& p:items)if(p.physical.key==key&&p.physical.info.direction==direction)return &p;
    return nullptr;
}
bool same_metadata(const dm_endpoint& a,const dm_endpoint& b) noexcept {
    return a.direction==b.direction&&a.addressable==b.addressable&&a.supported==b.supported&&a.unsupported==b.unsupported&&
        a.name_length==b.name_length&&a.detail_length==b.detail_length&&
        !std::memcmp(a.name,b.name,a.name_length)&&!std::memcmp(a.detail,b.detail,a.detail_length);
}
// Worker-only. Ingress epochs fence the snapshot; never turn a final scan
// after unexplained history into proof of continuity.
template<class Scan>
dm_status reconcile_using(Core& c,bool explicit_refresh,dm_error* e,Scan&& read_inventory) noexcept {
    for(unsigned attempt=0;attempt<8;++attempt){
        uint64_t epoch;
        {
            std::lock_guard lock(c.mutex);
            if(c.stopped)return DM_CLOSED;
            if(c.observer_failed){*e=c.history_error;return DM_HISTORY;}
            if(!c.valid&&!c.initial&&!explicit_refresh){c.dirty=false;c.notices.clear();*e=c.history_error;return DM_HISTORY;}
            epoch=c.ingress;
        }
        Candidates next{};
        dm_error failure{};
        bool success=read_inventory(next,failure);
        std::lock_guard lock(c.mutex);
        if(c.stopped)return DM_CLOSED;
        if(c.ingress!=epoch)continue;
        if(!success){
            invalidate(c,DM_HISTORY_LOST,failure);c.dirty=false;c.notices.clear();*e=failure;return DM_HISTORY;
        }
        if(c.observer_failed){*e=c.history_error;return DM_HISTORY;}
        bool recovering=!c.valid||c.initial;
        if(!recovering){
            bool setup=false, detail=false;
            auto journal=c.notices;
            Notice note{};
            while(journal.pop(note)){setup|=note.kind==NoticeKind::Setup;detail|=detailed(note.kind);}
            const char* unexplained=setup&&!detail?"CoreMIDI setup-only notification batch":nullptr;
            auto explain=[&](const char* reason){if(!unexplained)unexplained=reason;};
            // Check observed identities against the detailed ingress effects.
            for(auto& o:c.observed)if(o.key){
                const auto* old=find(c.inventory,o.key,o.info.direction);
                const auto* newer=find(next,o.key,o.info.direction);
                if(!newer||!old||old->entity!=newer->entity||old->device!=newer->device)
                    explain("CoreMIDI disappearance or parent change without matching lifecycle notice");
                else if(old->physical.info.supported!=newer->physical.info.supported||
                        old->physical.info.unsupported!=newer->physical.info.unsupported){
                    bool explained=false;journal=c.notices;
                    while(journal.pop(note))if(note.kind==NoticeKind::Group&&affects(note,*newer))explained=true;
                    if(!explained)explain("CoreMIDI group masks changed without matching metadata notice");
                }
            }
            for(const auto& p:next)if(p.physical.key&&!observed(c,p.physical.key,p.physical.info.direction)){
                bool explained=false;
                journal=c.notices;
                while(journal.pop(note))if(detailed(note.kind)&&affects(note,p))explained=true;
                if(!explained)explain("CoreMIDI appearance without matching lifecycle notice");
            }
            // A short-lived Added ref that disappeared before the scan cannot
            // be given a trustworthy eligible observation from final state.
            journal=c.notices;
            while(journal.pop(note))if(note.kind==NoticeKind::Added&&endpoint_type(note.type)){
                bool present=false;
                for(const auto& p:next)if(p.physical.key==note.object)present=true;
                auto later=journal;Notice remove{};
                while(later.pop(remove))if(remove.kind==NoticeKind::Removed&&remove.object==note.object&&!present)
                    explain("CoreMIDI transient Add/Remove before reconciliation");
            }
            if(unexplained){
                invalidate(c,DM_HISTORY_LOST,local_error(DM_HISTORY,unexplained));
                c.dirty=false;c.notices.clear();*e=c.history_error;return DM_HISTORY;
            }
        }
        c.valid=true;c.history_error={};
        for(const auto& item:next)if(item.physical.key){
            auto* old=observed(c,item.physical.key,item.physical.info.direction);
            if(!old||!same_metadata(old->info,item.physical.info)){
                add_observation(c,item.physical,!recovering);
                if(!c.valid)break;
            }
        }
        if(c.valid){
            if(recovering&&!c.initial)change(c,DM_RECOVERED);
            c.inventory=next;
        }
        c.initial=false;c.dirty=false;c.notices.clear();signal(c);
        if(!c.valid){*e=c.history_error;return DM_HISTORY;}
        return DM_OK;
    }
    std::lock_guard lock(c.mutex);
    invalidate(c,DM_HISTORY_LOST,local_error(DM_HISTORY,"CoreMIDI reconciliation did not stabilize"));
    c.dirty=false;c.notices.clear();*e=c.history_error;return DM_HISTORY;
}

dm_status reconcile(Core& c,bool explicit_refresh,dm_error* e) noexcept {
    return reconcile_using(c,explicit_refresh,e,scan);
}

bool close_port(dm_context& ctx,size_t index) noexcept {
    auto& port=ctx.ports[index];
    if(!port.ref){port={};return true;}
    auto& c=*ctx.core;
    bool known_lost=false;
    {
        std::lock_guard lock(c.mutex);
        const auto& r=c.routes[index];
        known_lost=r.terminal.reason==DM_ROUTE_LOST||r.terminal.reason==DM_HISTORY_LOST||r.terminal.reason==DM_BACKEND_FAILURE;
    }
    dm_error error{};
    if(port.connected){
        auto rc=MIDIPortDisconnectSource(port.ref,port.endpoint);
        // The exact source may have disappeared; port disposal still required.
        if(rc&&!known_lost)error=os_error(rc,"MIDIPortDisconnectSource");
        port.connected=false;
    }
    auto rc=MIDIPortDispose(port.ref);
    if(rc){port.disposal_failed=true;error=os_error(rc,"MIDIPortDispose");}
    else port={};
    if(error.domain){
        std::lock_guard lock(c.mutex);
        auto& r=c.routes[index];
        if(r.terminal.reason==DM_CLOSE&&!r.terminal.error.domain){r.terminal.error=error;r.terminal.operation=DM_OP_CLOSE;}
        if(rc){c.observer_failed=true;invalidate(c,DM_BACKEND_FAILURE,error);}
    }
    return !rc;
}
void reclaim(dm_context& ctx) noexcept {
    auto& c=*ctx.core;
    for(size_t i=0;i<c.routes.size();++i){
        bool closing=false;
        {
            std::lock_guard lock(c.mutex);
            const auto& r=c.routes[i];closing=r.gen&&r.terminal.reason;
        }
        if(!closing)continue;
        // Dispose once; if disposal fails, preserve the port for context
        // client teardown and fail closed. Never reuse its route slot.
        if(ctx.ports[i].disposal_failed)continue;
        bool reclaimed=close_port(ctx,i);
        std::lock_guard lock(c.mutex);
        auto& r=c.routes[i];r.pending=false;
        if(reclaimed&&r.abandoned)r={};
        signal(c);
    }
}
void open_pending(dm_context& ctx) noexcept {
    auto& c=*ctx.core;
    for(size_t i=0;i<c.routes.size();++i){
        uint64_t gen=0;unsigned group=0,dir=0;MIDIEndpointRef endpoint=0;
        {
            std::lock_guard lock(c.mutex);
            if(c.dirty||c.stopped)return;
            auto& r=c.routes[i];
            if(!r.gen||!r.pending||r.terminal.reason)continue;
            if(!can_publish(c,r)){retire(r,DM_ROUTE_LOST);r.pending=false;signal(c);continue;}
            auto* o=presence(c,r.presence);
            gen=r.gen;group=r.group;dir=r.direction;endpoint=MIDIEndpointRef(o->key);
        }
        auto& port=ctx.ports[i];port.endpoint=endpoint;
        dm_error error{};
        if(dir==DM_INPUT){
            auto ticket=make_ticket(ctx.core,gen,group);
            if(!ticket)error=local_error(DM_CAPACITY,"CoreMIDI retained input block capacity");
            else {
                port.ticket=ticket;
                auto rc=MIDIInputPortCreateWithProtocol(ctx.client,CFSTR("DQD.MIDI input"),kMIDIProtocol_1_0,&port.ref,
                    ^(const MIDIEventList* list,void* con){auto ticks=timestamp();ticket->receive(list,con,ticks);});
                if(rc)error=os_error(rc,"MIDIInputPortCreateWithProtocol");
                else if(!port.ref)error=local_error(DM_FAILED,"CoreMIDI input port returned zero ref");
                else {
                    bool current=false;
                    {
                        std::lock_guard lock(c.mutex);auto& r=c.routes[i];current=r.gen==gen&&!c.dirty&&can_publish(c,r);
                    }
                    if(current){
                        rc=MIDIPortConnectSource(port.ref,endpoint,ticket.get());
                        if(rc)error=os_error(rc,"MIDIPortConnectSource");
                        else port.connected=true;
                    } else error=local_error(DM_STALE,"CoreMIDI input selection changed during port creation");
                }
            }
        } else {
            auto rc=MIDIOutputPortCreate(ctx.client,CFSTR("DQD.MIDI output"),&port.ref);
            if(rc)error=os_error(rc,"MIDIOutputPortCreate");
            else if(!port.ref)error=local_error(DM_FAILED,"CoreMIDI output port returned zero ref");
        }
        {
            std::lock_guard lock(c.mutex);
            auto& r=c.routes[i];r.pending=false;
            if(error.domain)retire(r,DM_ROUTE_FAILURE,error,DM_OP_BACKEND);
            else if(!can_publish(c,r)||c.dirty)retire(r,DM_ROUTE_LOST);
            signal(c);
        }
    }
}
void service_contexts() noexcept {
    auto* r=registry();if(!r)return;
    std::array<dm_context*,ContextCapacity> list;
    {std::lock_guard lock(r->mutex);list=r->contexts;}
    // Registration and physical reclamation are serialized on this worker.
    for(auto* ctx:list)if(ctx){
        auto& c=*ctx->core;bool dirty=false;
        {std::lock_guard lock(c.mutex);dirty=c.dirty&&!c.stopped;}
        if(dirty){dm_error error{};(void)reconcile(c,false,&error);}
        reclaim(*ctx);open_pending(*ctx);reclaim(*ctx);
    }
}
enum class PrepPhase { Cold, Starting, AwaitingMain, MainExecuting, MainComplete, Ready, Failed };
struct Preparation {
    std::mutex mutex;
    PrepPhase phase=PrepPhase::Cold;
    dm_status failure=DM_FAILED;
    dm_error error{};
};
Preparation* preparation() noexcept {static auto* p=new(std::nothrow) Preparation;return p;}
dm_status prep_fail(Preparation& p,dm_status status,dm_error error,dm_error* e) noexcept {
    p.phase=PrepPhase::Failed;p.failure=status;p.error=error;*e=error;return status;
}
dm_status prerequisite(dm_error* e) noexcept {
    auto* p=preparation();
    if(!p){*e=local_error(DM_FAILED,"allocate process preparation");return DM_FAILED;}
    std::lock_guard lock(p->mutex);
    if(p->phase==PrepPhase::Ready)return DM_OK;
    if(p->phase==PrepPhase::Failed){*e=p->error;return p->failure;}
    *e=local_error(DM_INITIALIZATION_REQUIRED,"Complete MidiContext.TryInitializeProcess before creating a macOS context");
    return DM_INITIALIZATION_REQUIRED;
}
dm_status DM_CALL initialize_process(uint32_t stage,uint64_t* token,dm_error* e) noexcept {
    auto* p=preparation();
    if(!p||!token){*e=local_error(DM_FAILED,"allocate or access process preparation");return DM_FAILED;}
    std::unique_lock lock(p->mutex);
    if(stage==DM_PREP_BEGIN||stage==DM_PREP_BEGIN_DISPATCH){
        *token=0;
        if(p->phase==PrepPhase::Ready){lock.unlock();Anchor* anchor=nullptr;return require_process(&anchor,e);}
        if(p->phase==PrepPhase::Failed){*e=p->error;return p->failure;}
        if(p->phase!=PrepPhase::Cold){
            *e=local_error(DM_INITIALIZATION_IN_PROGRESS,"CoreMIDI process preparation already in progress");return DM_INITIALIZATION_IN_PROGRESS;
        }
        const bool needs_main=metadata_required();
        if(needs_main&&stage==DM_PREP_BEGIN){
            *e=local_error(DM_DISPATCH_REQUIRED,"Supply an actual OS main-thread dispatcher for the CoreMIDI UMP manager");return DM_DISPATCH_REQUIRED;
        }
        p->phase=PrepPhase::Starting;
        lock.unlock();
        auto status=prepare_process({notification,service_contexts,infrastructure_lost,initialize_observer},
            reinterpret_cast<const void*>(&dqd_midi_get_api),e);
        lock.lock();
        if(status!=DM_OK)return prep_fail(*p,status,*e,e);
        if(!needs_main){p->phase=PrepPhase::Ready;return DM_OK;}
        p->phase=PrepPhase::AwaitingMain;*token=1;return DM_PREPARE_MAIN_PENDING;
    }
    if(*token!=1){*e=local_error(DM_DISPATCH_FAILED,"Invalid main-thread preparation transaction");return DM_DISPATCH_FAILED;}
    if(stage==DM_PREP_ABANDON){
        if(p->phase==PrepPhase::AwaitingMain||p->phase==PrepPhase::MainExecuting||p->phase==PrepPhase::MainComplete)
            (void)prep_fail(*p,DM_DISPATCH_FAILED,local_error(DM_DISPATCH_FAILED,"Main-thread preparation abandoned; restart process"),e);
        return DM_OK;
    }
    if(p->phase==PrepPhase::Failed){*e=p->error;return p->failure;}
    if(stage==DM_PREP_IS_MAIN&&p->phase==PrepPhase::AwaitingMain){
        if(pthread_main_np())return DM_OK;
        *e=local_error(DM_DISPATCH_FAILED,"Not on OS main thread");return DM_DISPATCH_FAILED;
    }
    if(stage==DM_PREP_MAIN&&p->phase==PrepPhase::AwaitingMain){
        if(!pthread_main_np())return prep_fail(*p,DM_DISPATCH_FAILED,local_error(DM_DISPATCH_FAILED,"Dispatcher executed outside OS main thread"),e);
        p->phase=PrepPhase::MainExecuting;
        lock.unlock();
        auto status=initialize_metadata(e);
        lock.lock();
        if(p->phase==PrepPhase::Failed){*e=p->error;return p->failure;}
        if(status!=DM_OK)return prep_fail(*p,status,*e,e);
        p->phase=PrepPhase::MainComplete;return DM_OK;
    }
    if(stage==DM_PREP_COMMIT&&p->phase==PrepPhase::MainComplete){
        Anchor* anchor=nullptr;auto status=require_process(&anchor,e);
        if(status!=DM_OK)return prep_fail(*p,status,*e,e);
        auto* r=registry();
        if(!r)return prep_fail(*p,DM_FAILED,local_error(DM_FAILED,"UMP registry unavailable"),e);
        std::lock_guard guard(r->mutex);
        if(!r->metadata_valid)return prep_fail(*p,DM_HISTORY,r->metadata_error,e);
        p->phase=PrepPhase::Ready;return DM_OK;
    }
    *e=local_error(DM_DISPATCH_FAILED,"Unexpected main-thread preparation phase");return DM_DISPATCH_FAILED;
}
void destroy_resources(dm_context& ctx) noexcept {
    unregister_context(ctx);
    for(size_t i=0;i<ctx.ports.size();++i)if(ctx.ports[i].ref&&!ctx.ports[i].disposal_failed)(void)close_port(ctx,i);
    if(ctx.client){
        auto rc=MIDIClientDispose(ctx.client);
        if(rc)ctx.anchor->fail_closed(os_error(rc,"MIDIClientDispose (logical context)"));
        ctx.client=0;
    }
    // Provider-held blocks own only weak state and their bounded tickets,
    // including if a native disposal failure left a late block alive.
    ctx.ports={};
}
dm_status DM_CALL create(dm_context** result,dm_error* e) noexcept {
    *result=nullptr;
    auto status=prerequisite(e);if(status!=DM_OK)return status;
    Anchor* anchor=nullptr;status=require_process(&anchor,e);
    if(status!=DM_OK)return status;
    std::unique_ptr<dm_context> ctx;
    try {ctx=std::make_unique<dm_context>();ctx->core=std::make_shared<Core>();}
    catch(...) {*e=local_error(DM_FAILED,"allocate CoreMIDI context");return DM_FAILED;}
    ctx->anchor=anchor;ctx->core->anchor=anchor;
    auto job=[&]() noexcept {
        status=anchor->status(e);if(status!=DM_OK)return;
        auto rc=MIDIClientCreateWithBlock(CFSTR("DQD.MIDI context"),&ctx->client,nullptr);
        if(rc||!ctx->client){
            *e=rc?os_error(rc,"MIDIClientCreateWithBlock (logical context)"):local_error(DM_FAILED,"CoreMIDI returned no context client");
            status=DM_FAILED;destroy_resources(*ctx);return;
        }
        if(!register_context(*ctx)){
            *e=local_error(DM_CAPACITY,"CoreMIDI context registry capacity");status=DM_CAPACITY;destroy_resources(*ctx);return;
        }
        status=reconcile(*ctx->core,true,e);
        if(status!=DM_OK)destroy_resources(*ctx);
    };
    if(!anchor->invoke(job)){*e=local_error(DM_HISTORY,"CoreMIDI worker unavailable");return DM_HISTORY;}
    if(status==DM_OK)*result=ctx.release();
    return status;
}
void DM_CALL shutdown(dm_context* ctx) noexcept {
    auto& c=*ctx->core;
    {
        std::lock_guard lock(c.mutex);
        if(c.stopped)return;
        c.stopped=true;
        for(auto& r:c.routes)if(r.gen)retire(r,DM_DISPOSE);
        signal(c);
    }
    auto job=[&]() noexcept {destroy_resources(*ctx);};
    if(!ctx->anchor->invoke(job)){
        // A departed owner cannot execute further commands. The registry
        // still fences callbacks; release context resources outside guards.
        destroy_resources(*ctx);
    }
}
void DM_CALL destroy(dm_context* ctx) noexcept {shutdown(ctx);delete ctx;}
uint64_t DM_CALL activity(dm_context* ctx) noexcept {auto& c=*ctx->core;std::lock_guard lock(c.mutex);return c.activity;}
void DM_CALL wake(dm_context* ctx) noexcept {auto& c=*ctx->core;std::lock_guard lock(c.mutex);signal(c);}
void DM_CALL wait(dm_context* ctx,uint64_t observed) noexcept {
    auto& c=*ctx->core;std::unique_lock lock(c.mutex);c.cv.wait(lock,[&]{return c.stopped||c.activity!=observed;});
}
dm_status DM_CALL snapshot(dm_context* ctx,dm_snapshot* out,dm_endpoint* endpoints,uint32_t cap,dm_error* e) noexcept {
    auto& c=*ctx->core;std::lock_guard lock(c.mutex);
    if(c.stopped)return DM_CLOSED;
    *out={c.revision,0,c.valid&&!c.dirty?1u:0u};
    if(!out->valid){*e=c.history_error.domain?c.history_error:local_error(DM_HISTORY,"CoreMIDI reconciliation pending");return DM_OK;}
    for(auto& o:c.observed)if(o.key){if(out->count==cap)return DM_CAPACITY;endpoints[out->count++]=o.info;}
    return DM_OK;
}
dm_status DM_CALL refresh(dm_context* ctx,dm_error* e) noexcept {
    dm_status status=DM_HISTORY;
    auto job=[&]() noexcept {status=reconcile(*ctx->core,true,e);};
    if(!ctx->anchor->invoke(job))*e=local_error(DM_HISTORY,"CoreMIDI worker unavailable");
    return status;
}
dm_status DM_CALL get_change(dm_context* ctx,dm_change* value) noexcept {
    auto& c=*ctx->core;std::lock_guard lock(c.mutex);
    if(c.stopped)return DM_CLOSED;
    if(c.invalidation){*value=c.lost;c.invalidation=false;return DM_OK;}
    if(c.dirty)return DM_EMPTY;
    return c.changes.pop(*value)?DM_OK:DM_EMPTY;
}
dm_status DM_CALL begin(dm_context* ctx,uint64_t token,uint64_t selection,uint32_t dir,uint32_t group,uint64_t* gen,dm_error* e) noexcept {
    auto& c=*ctx->core;std::lock_guard lock(c.mutex);*gen=0;
    if(c.dirty){*e=local_error(DM_HISTORY,"CoreMIDI reconciliation pending");return DM_HISTORY;}
    auto rc=reserve(c,token,selection,dir,group,gen);
    if(rc==DM_OK){route(c,*gen)->pending=true;ctx->anchor->kick();}
    else if(rc==DM_HISTORY)*e=c.history_error;
    return rc;
}
dm_status DM_CALL publish(dm_context* ctx,uint64_t gen,dm_error* e) noexcept {
    auto& c=*ctx->core;std::lock_guard lock(c.mutex);
    if(c.stopped)return DM_CLOSED;
    auto* r=route(c,gen);if(!r||r->abandoned)return DM_STALE;
    if(r->terminal.reason){
        *e=r->terminal.error;
        if(r->terminal.reason==DM_ROUTE_FAILURE)return e->domain==DM_DOMAIN_ABI&&e->code==DM_CAPACITY?DM_CAPACITY:DM_FAILED;
        return r->terminal.reason==DM_HISTORY_LOST||r->terminal.reason==DM_BACKEND_FAILURE?DM_HISTORY:DM_STALE;
    }
    if(c.dirty||r->pending)return DM_PENDING;
    if(!can_publish(c,*r))return DM_STALE;
    r->published=true;signal(c);return DM_OK;
}
void DM_CALL cancel(dm_context* ctx,uint64_t gen) noexcept {
    auto& c=*ctx->core;std::lock_guard lock(c.mutex);
    if(auto* r=route(c,gen)){retire(*r,DM_CLOSE);r->abandoned=true;signal(c);ctx->anchor->kick();}
}
dm_status DM_CALL send(dm_context* ctx,uint64_t gen,const uint8_t* bytes,uint32_t length,dm_error* e) noexcept {
    if(!valid_message(bytes,length))return DM_FAILED;
    auto& c=*ctx->core;dm_status status=DM_TERMINAL;
    auto job=[&]() noexcept {
        MIDIPortRef port=0;MIDIEndpointRef endpoint=0;unsigned group=0;
        {
            std::lock_guard lock(c.mutex);auto* r=route(c,gen);
            if(c.stopped||!r||!r->published||r->terminal.reason)return;
            if(r->direction!=DM_OUTPUT){status=DM_FAILED;return;}
            if(c.dirty){*e=local_error(DM_HISTORY,"CoreMIDI reconciliation pending");status=DM_HISTORY;return;}
            auto& p=ctx->ports[size_t(r-c.routes.data())];port=p.ref;endpoint=p.endpoint;group=r->group;
        }
        // This admitted in-flight operation can overlap newly observed loss;
        // never retarget it, and never admit further calls after retirement.
        alignas(MIDIEventList) unsigned char storage[sizeof(MIDIEventList)]{};
        auto* list=reinterpret_cast<MIDIEventList*>(storage);
        auto* tail=MIDIEventListInit(list,kMIDIProtocol_1_0);
        uint32_t word=encode(group,bytes,length);
        if(!port||!endpoint||!tail||!MIDIEventListAdd(list,sizeof storage,tail,0,1,&word))
            *e=local_error(DM_FAILED,"construct protocol-1 CoreMIDI send event list");
        else {
            auto rc=MIDISendEventList(port,endpoint,list);
            if(rc)*e=os_error(rc,"MIDISendEventList");
        }
        if(e->domain){
            std::lock_guard lock(c.mutex);
            if(auto* r=route(c,gen)){retire(*r,DM_ROUTE_FAILURE,*e,DM_OP_SEND);signal(c);}
            status=DM_FAILED;
        }else status=DM_OK;
    };
    if(!ctx->anchor->invoke(job)){*e=local_error(DM_HISTORY,"CoreMIDI worker unavailable");return DM_HISTORY;}
    return status;
}
dm_status DM_CALL read(dm_context* ctx,uint64_t gen,dm_message* value) noexcept {
    auto& c=*ctx->core;std::lock_guard lock(c.mutex);auto* r=route(c,gen);
    if(!r||!r->published||r->terminal.reason)return DM_TERMINAL;
    if(r->direction!=DM_INPUT)return DM_FAILED;
    if(c.dirty)return DM_EMPTY;
    return r->data.pop(*value)?DM_OK:DM_EMPTY;
}
dm_status DM_CALL terminal(dm_context* ctx,uint64_t gen,dm_terminal* value) noexcept {
    auto& c=*ctx->core;std::lock_guard lock(c.mutex);auto* r=route(c,gen);
    if(!r||!r->published||!r->terminal.reason)return DM_EMPTY;
    *value=r->terminal;return DM_OK;
}
void DM_CALL close_route(dm_context* ctx,uint64_t gen,dm_terminal* value) noexcept {
    auto& c=*ctx->core;
    {
        std::lock_guard lock(c.mutex);
        if(auto* r=route(c,gen)){retire(*r,DM_CLOSE);*value=r->terminal;signal(c);}
        else {*value={DM_CLOSE,0,{}};return;}
    }
    auto job=[&]() noexcept {reclaim(*ctx);};
    (void)ctx->anchor->invoke(job);
    std::lock_guard lock(c.mutex);
    if(auto* r=route(c,gen))*value=r->terminal;
}
void DM_CALL release(dm_context* ctx,uint64_t gen) noexcept {cancel(ctx,gen);}
}
extern "C" DM_EXPORT dm_status DM_CALL dqd_midi_get_api(uint32_t version,uint32_t size,dm_api* result) {
    if(version!=DM_VERSION||size!=sizeof(dm_api)||!result)return DM_INCOMPATIBLE;
    *result={DM_VERSION,sizeof(dm_api),0,0,frequency,timestamp,initialize_process,create,shutdown,destroy,activity,wake,wait,
        snapshot,refresh,get_change,begin,publish,cancel,send,read,terminal,close_route,release};
    return DM_OK;
}
