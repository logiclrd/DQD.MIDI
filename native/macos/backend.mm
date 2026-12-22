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
#ifdef DM_RESOURCE_TRACE
    char property[96]{};
#endif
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
    bool dirty=false, initial=true, observer_failed=false, metadata_pending=false;
    // A specifically failed enumeration is gated until matching native
    // history arrives or the one-shot deadline expires. Never poll.
    bool unstable=false;
    MIDIEndpointRef unstable_ref=0;uint32_t unstable_direction=0;
    uint64_t unstable_epoch=0;
    int64_t unstable_deadline=0;
    dm_error unstable_error{},scan_warning{};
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
enum class MetaBlock : unsigned { None, NativeRemoved, NativeReappeared, ManagerRemoved };
struct MetaEntry {
    MIDIEndpointRef ref=0; uint32_t direction=0,supported=0,unsupported=0;
    MetaBlock blocked=MetaBlock::None;
    uint64_t native_removal=0;
    bool cache_present=true;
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
// Foundation notification envelopes are retained only until the native main
// source drains them. The owner never dereferences them. Copied identities
// are pointer values, backed by main-thread-owned strong pins (no reuse).
enum class MetaKind : uint8_t { Added, Removed, Updated };
struct MetaIdentity { uintptr_t object=0; MIDIEndpointRef source=0,destination=0; };
struct Identities {
    std::array<MetaIdentity,DM_MAX_ENDPOINTS*33> items{};
    unsigned count=0;
    const MetaIdentity* find(uintptr_t object) const noexcept {
        if(object)for(unsigned i=0;i<count;++i)if(items[i].object==object)return &items[i];
        return nullptr;
    }
    bool add(MetaIdentity item) noexcept {
        if(!item.object||count==items.size()||find(item.object))return false;
        items[count++]=item;return true;
    }
};
struct MetaEvent {
    void* envelope=nullptr; // ARC retained NSNotification, released only by main
    MetaKind kind=MetaKind::Updated;
    MIDIEndpointRef source=0,destination=0; // immediately known via copied identity
    uint64_t serial=0;
};
struct ResolvedMeta {
    MetaKind kind=MetaKind::Updated;
    MIDIEndpointRef source=0,destination=0;
    uint64_t serial=0;
};
struct Registry {
    std::mutex mutex;
    std::array<dm_context*,ContextCapacity> contexts{};
    Metadata metadata{};
    bool metadata_valid=true,metadata_pending=false,metadata_overflow=false;
    uint64_t meta_serial=0;
    dm_error metadata_error{};
    Identities identities{};
    Ring<MetaEvent,NoticeCapacity> meta_events;
#ifdef DM_RESOURCE_TRACE
    Ring<Notice,64> resource_trace; // test-only bounded failure diagnostic
#endif
    CFRunLoopSourceRef meta_source=nullptr;
    CFRunLoopRef meta_loop=nullptr;
    // Private owner thread only: at most one pending event deadline timer.
    CFRunLoopTimerRef history_timer=nullptr;
    int64_t history_deadline=0;
};
// Never destruct this guard concurrently with an infrastructure callback.
Registry* registry() noexcept {static Registry* const result=new(std::nothrow) Registry;return result;}
bool register_context(dm_context& ctx) noexcept {
    auto* r=registry();if(!r)return false;
    std::lock_guard lock(r->mutex);
    for(auto& entry:r->contexts)if(!entry){
        {std::lock_guard core(ctx.core->mutex);ctx.core->metadata_pending=r->metadata_pending;ctx.core->dirty=r->metadata_pending;}
        entry=&ctx;ctx.registered=true;return true;
    }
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
    if(endpoint_type(note.type))
        return p.physical.key==note.object&&p.physical.info.direction==
            ((note.type&~uint32_t(kMIDIObjectType_ExternalMask))==kMIDIObjectType_Source?DM_INPUT:DM_OUTPUT);
    return associated(p,note.object) ||
        (note.kind==NoticeKind::Added && associated(p,note.parent) && !endpoint_type(note.type));
}
// Caller owns registry mutex; mirror publication and local ingress effects
// have one ordering boundary. No native API/getter runs under this guard.
void ingress_locked(Registry& registry,Notice note) noexcept {
#ifdef DM_RESOURCE_TRACE
    if(registry.resource_trace.count==registry.resource_trace.data.size()){
        Notice old{};(void)registry.resource_trace.pop(old);
    }
    (void)registry.resource_trace.push(note);
#endif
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
                        } else {
                            if(note.kind==NoticeKind::Removed&&note.error){
                                if(auto* o=observed(c,p.physical.key,p.physical.info.direction)){
                                    auto error=os_error(note.error,"CoreMIDI endpoint query failed during enumeration");
                                    for(auto& r:c.routes)if(r.gen&&r.presence==o->info.presence)
                                        retire(r,DM_ROUTE_LOST,error,DM_OP_OBSERVER);
                                }
                            }
                            remove_observation(c,p.physical.key,p.physical.info.direction);
                        }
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
[[maybe_unused]] void metadata_loss(dm_error error) noexcept {
    auto* r=registry();if(!r)return;
    std::lock_guard lock(r->mutex);metadata_loss_locked(*r,error);
}
// Pending is an admission barrier, NOT loss of observation history. The
// snapshot is temporarily nonauthoritative; ordinary API calls can return
// the existing reconciliation-pending diagnostic, never wait on main.
void set_meta_pending_locked(Registry& r,bool pending) noexcept {
    r.metadata_pending=pending;
    for(auto* ctx:r.contexts)if(ctx){
        auto& c=*ctx->core;
        {
            std::lock_guard lock(c.mutex);
            if(c.stopped)continue;
            if(c.ingress==UINT64_MAX){c.observer_failed=true;invalidate(c,DM_HISTORY_LOST);}
            else ++c.ingress;
            c.metadata_pending=pending;c.dirty=true;signal(c);
        }
        // While pending, only already-retired resource reclamation can run.
        c.anchor->kick();
    }
}
void meta_fence_locked(Registry& r,MetaKind kind,MIDIEndpointRef source,MIDIEndpointRef destination) noexcept {
    // Even a manager removal describes the UMP cache, not necessarily
    // removal of its underlying native source/destination. Native topology
    // owns presence; conservatively retire the exact group selections.
    (void)kind;
    if(source)ingress_locked(r,{NoticeKind::Group,source,0,kMIDIObjectType_Source});
    if(destination)ingress_locked(r,{NoticeKind::Group,destination,0,kMIDIObjectType_Destination});
}
[[maybe_unused]] bool queue_meta_locked(Registry& r,MetaEvent event) noexcept {
    // Always establish the barrier before returning to the posting thread,
    // including an unknown identity. Known refs are retired immediately;
    // unknown refs cannot be used until the main thread resolves their notice.
    set_meta_pending_locked(r,true);
    if(r.meta_serial==UINT64_MAX||r.meta_events.count==NoticeCapacity){
        r.metadata_overflow=true;
        metadata_loss_locked(r,local_error(DM_HISTORY,"UMP notification inbox capacity or serial exhausted"));
        return false;
    }
    event.serial=++r.meta_serial;
    if(event.source||event.destination)meta_fence_locked(r,event.kind,event.source,event.destination);
    return r.meta_events.push(event);
}
void ingress(Notice note) noexcept {
    auto* r=registry();if(!r)return;
    std::lock_guard registration(r->mutex);
    if(r->meta_serial!=UINT64_MAX)++r->meta_serial;
    else if(r->meta_source)metadata_loss_locked(*r,local_error(DM_HISTORY,"UMP/native notification serial exhausted"));
    if((note.kind==NoticeKind::Removed||note.kind==NoticeKind::Added)&&endpoint_type(note.type)){
        const auto dir=(note.type&~uint32_t(kMIDIObjectType_ExternalMask))==kMIDIObjectType_Source?DM_INPUT:DM_OUTPUT;
        if(auto* entry=meta_find(r->metadata,note.object,dir)){
            if(note.kind==NoticeKind::Removed){
                entry->blocked=MetaBlock::NativeRemoved;entry->native_removal=r->meta_serial;
            }else if(entry->blocked==MetaBlock::NativeRemoved){
                // The raw ref is selectable again, but don't borrow the
                // previous incarnation's UMP metadata.
                entry->blocked=MetaBlock::NativeReappeared;
            }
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
            Notice note{kind,a->object,0,uint32_t(a->objectType)};
#ifdef DM_RESOURCE_TRACE
            (void)CFStringGetCString(p,note.property,sizeof note.property,kCFStringEncodingUTF8);
#endif
            ingress(note);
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
struct MainObjects { NSArray* pins=nil; bool draining=false; }; // actual main only; never destruct at exit
MainObjects* main_objects() noexcept {static auto* p=new(std::nothrow) MainObjects;return p;}
// Copy only bounded plain values. The pins prevent pointer reuse until the
// copied identity map is replaced. No endpoint/block getter on a worker.
bool copy_endpoint(id object,Metadata& result,dm_error& error,Identities* identities=nullptr,NSMutableArray* pins=nil) {
    if(!pthread_main_np()){error=local_error(DM_DISPATCH_FAILED,"UMP endpoint read not on OS main thread");return false;}
    if(@available(macOS 15.0,*)){
        MIDIUMPEndpoint* endpoint=object;
        auto* blocks=endpoint.functionBlocks;
        if(blocks.count>32){error=local_error(DM_CAPACITY,"UMP function-block capacity");return false;}
        auto source=endpoint.MIDISource,dest=endpoint.MIDIDestination;
        auto pin=[&](id value){
            if(!identities)return true;
            if(!identities->add({reinterpret_cast<uintptr_t>((__bridge void*)value),source,dest}))return false;
            [pins addObject:value];return true;
        };
        if(!pin(endpoint)){error=local_error(DM_HISTORY,"Ambiguous UMP endpoint identity");return false;}
        GroupKnowledge input{},output{};
        for(MIDIUMPFunctionBlock* block in blocks){
            if(!pin(block)){error=local_error(DM_HISTORY,"Ambiguous UMP function-block identity");return false;}
            auto direction=unsigned(block.direction),first=unsigned(block.firstGroup),span=unsigned(block.totalGroupsSpanned);
            bool enabled=block.isEnabled;
            const auto input_before=input.covered,output_before=output.covered;
            input.add(direction,first,span,enabled,2);
            output.add(direction,first,span,enabled,1);
            if(!input.valid||!output.valid){
                char detail[256]{};
                std::snprintf(detail,sizeof detail,"Contradictory UMP block: refs=%u/%u block=%u direction=%u first=%u span=%u enabled=%u counts=%zu covered input=%04x output=%04x",
                    unsigned(source),unsigned(dest),unsigned(block.functionBlockID),direction,first,span,unsigned(enabled),size_t(blocks.count),input_before,output_before);
                error=local_error(DM_HISTORY,detail);return false;
            }
        }
        MetaEntry a{source,DM_INPUT,input.supported,input.unsupported};
        MetaEntry b{dest,DM_OUTPUT,output.supported,output.unsupported};
        if((!a.ref&&!b.ref)||(a.ref&&!meta_insert(result,a))||(b.ref&&!meta_insert(result,b))){
            error=local_error(DM_HISTORY,"Missing or ambiguous UMP directional ref association");return false;
        }
        return true;
    }
    error=local_error(DM_FAILED,"UMP endpoint metadata unavailable");return false;
}
bool copy_cache(Metadata& result,Identities& identities,NSMutableArray* pins,dm_error& error) noexcept {
    if(!pthread_main_np()){error=local_error(DM_DISPATCH_FAILED,"UMP cache read not on OS main thread");return false;}
    if(@available(macOS 15.0,*)){
        @autoreleasepool {
            @try {
                auto* manager=MIDIUMPEndpointManager.sharedInstance;
                if(!manager){error=local_error(DM_FAILED,"initialize CoreMIDI UMP endpoint manager");return false;}
                auto* endpoints=manager.UMPEndpoints;
                if(!endpoints||endpoints.count>DM_MAX_ENDPOINTS){error=local_error(DM_CAPACITY,"UMP cache endpoint capacity or unavailable cache");return false;}
                for(MIDIUMPEndpoint* endpoint in endpoints)if(!copy_endpoint(endpoint,result,error,&identities,pins))return false;
                return true;
            } @catch(NSException* exception) {(void)exception;
                error=local_error(DM_HISTORY,"Read CoreMIDI UMP endpoint metadata");return false;
            }
        }
    }
    error=local_error(DM_FAILED,"UMP cache unavailable");return false;
}
#endif

// A batch is one observed notification journal plus a current main-thread
// cache. Each exact event fences even when its final masks are equal.
void apply_metadata_batch(Registry& r,Metadata next,const ResolvedMeta* events,unsigned count) noexcept {
    auto old=r.metadata;
    auto last=[&](const MetaEntry& item)->const ResolvedMeta* {
        for(unsigned i=count;i>0;--i){const auto& e=events[i-1];
            if(item.direction==DM_INPUT?item.ref==e.source:item.ref==e.destination)return &e;
        }
        return nullptr;
    };
    for(const auto& item:old)if(item.ref){
        auto* new_item=meta_find(next,item.ref,item.direction);
        const auto* event=last(item);
        const bool added=event&&event->kind==MetaKind::Added;
        if(new_item&&(item.blocked==MetaBlock::NativeRemoved||
           (item.blocked==MetaBlock::NativeReappeared&&!(added&&event->serial>item.native_removal)))){
            new_item->blocked=item.blocked;new_item->native_removal=item.native_removal;
        }
        if(new_item&&item.blocked==MetaBlock::ManagerRemoved&&!added)new_item->blocked=item.blocked;
        if(!new_item&&item.blocked==MetaBlock::NativeRemoved){
            auto marker=item;marker.cache_present=false;
            if(!meta_insert(next,marker)){metadata_loss_locked(r,local_error(DM_CAPACITY,"UMP native disappearance marker capacity"));return;}
        }
        if(!new_item&&item.blocked==MetaBlock::None){
            // Missing cache entry means Unknown group knowledge, not a proof
            // of native removal. Invalidate only this exact association.
            auto type=uint32_t(item.direction==DM_INPUT?kMIDIObjectType_Source:kMIDIObjectType_Destination);
            ingress_locked(r,{NoticeKind::Group,item.ref,0,type,0,true,0,0});
        }
    }
    for(auto& item:next)if(item.ref){
        const auto* event=last(item);
        if(event&&event->kind==MetaKind::Removed){
            if(item.blocked!=MetaBlock::NativeRemoved&&item.blocked!=MetaBlock::NativeReappeared)
                item.blocked=MetaBlock::ManagerRemoved;
        }
    }
    // Fence resolved events in ingress order. Known identities were already
    // fenced by the posting callback; repeating is conservative and makes
    // unmapped identities safe before the pending admission barrier is lifted.
    for(unsigned i=0;i<count;++i)meta_fence_locked(r,events[i].kind,events[i].source,events[i].destination);
    r.metadata=next;r.metadata_valid=true;r.metadata_error={};
    for(auto& item:next)if(item.ref){
        auto* previous=meta_find(old,item.ref,item.direction);
        const bool changed=!previous||previous->supported!=item.supported||previous->unsupported!=item.unsupported||previous->blocked!=item.blocked;
        if(!changed&&!last(item))continue;
        auto type=uint32_t(item.direction==DM_INPUT?kMIDIObjectType_Source:kMIDIObjectType_Destination);
        // A changed copied mask (even without a matching event) is now
        // observed and fenced locally. A blocked metadata association
        // exposes Unknown, never guessed capabilities for a new incarnation.
        ingress_locked(r,{NoticeKind::Group,item.ref,0,type,0,true,
            item.blocked==MetaBlock::None?item.supported:0u,item.blocked==MetaBlock::None?item.unsupported:0u});
    }
}
// Controlled tests use the same batch transition without any Objective-C objects.
[[maybe_unused]] void apply_metadata(Registry& r,Metadata next,MIDIEndpointRef source,MIDIEndpointRef destination,
                    bool removed,bool added) noexcept {
    ResolvedMeta event{removed?MetaKind::Removed:added?MetaKind::Added:MetaKind::Updated,source,destination,r.meta_serial+1};
    apply_metadata_batch(r,next,&event,1);
}
#ifdef DM_HAS_UMP_METADATA
// Synchronous Foundation delivery does not promise the posting thread is
// main. Only Foundation's immutable envelope and opaque identities are
// examined here. Never call a CoreMIDI object getter, dispatch_sync, or wait.
void metadata_notice(NSNotification* note) noexcept {
    if(@available(macOS 15.0,*)){
        @autoreleasepool {
            @try {
                MetaEvent event{};
                event.kind=[note.name isEqualToString:MIDIUMPEndpointWasRemovedNotification]?MetaKind::Removed:
                    [note.name isEqualToString:MIDIUMPEndpointWasAddedNotification]?MetaKind::Added:MetaKind::Updated;
                id object=note.userInfo[MIDIUMPEndpointObjectKey];
                if(!object)object=note.userInfo[MIDIUMPFunctionBlockObjectKey];
                auto* r=registry();if(!r)return;
                // Retain an owned Foundation notification for subsequent main
                // access only. The worker never accesses its payload.
                event.envelope=(__bridge_retained void*)note;
                bool queued=false;
                {
                    std::lock_guard guard(r->mutex);
                    if(auto* identity=r->identities.find(reinterpret_cast<uintptr_t>((__bridge void*)object))){
                        event.source=identity->source;event.destination=identity->destination;
                    }
                    queued=queue_meta_locked(*r,event);
                    if(r->meta_source){CFRunLoopSourceSignal(r->meta_source);CFRunLoopWakeUp(r->meta_loop);}
                }
                if(!queued){
                    // Only the extra Foundation retain is balanced here; no
                    // manager/object property or cleanup is performed.
                    (void)(__bridge_transfer id)event.envelope;
                }
            } @catch(NSException* exception) {(void)exception;metadata_loss(local_error(DM_HISTORY,"Read UMP notification envelope"));}
        }
    }
}

bool resolve_meta(MetaEvent event,ResolvedMeta& out,dm_error& error) noexcept {
    if(!pthread_main_np()){error=local_error(DM_DISPATCH_FAILED,"Resolve UMP notification not on main");return false;}
    @autoreleasepool {
        @try {
            NSNotification* note=(__bridge_transfer NSNotification*)event.envelope;
            out={event.kind,event.source,event.destination,event.serial};
            if(@available(macOS 15.0,*)){
                MIDIUMPEndpoint* endpoint=note.userInfo[MIDIUMPEndpointObjectKey];
                if(!endpoint){
                    MIDIUMPFunctionBlock* block=note.userInfo[MIDIUMPFunctionBlockObjectKey];
                    endpoint=block.UMPEndpoint;
                }
                const auto source=endpoint?endpoint.MIDISource:0,destination=endpoint?endpoint.MIDIDestination:0;
                if((source&&event.source&&source!=event.source)||(destination&&event.destination&&destination!=event.destination)){
                    error=local_error(DM_HISTORY,"UMP notification identity changed directional ref");return false;
                }
                if(source)out.source=source;
                if(destination)out.destination=destination;
                if(!out.source&&!out.destination){error=local_error(DM_HISTORY,"UMP notification has no exact directional refs");return false;}
                return true;
            }
        } @catch(NSException* exception) {(void)exception;error=local_error(DM_HISTORY,"Resolve UMP metadata notification");return false;}
    }
    error=local_error(DM_FAILED,"UMP notification API unavailable");return false;
}

// Bounded journal draining on a process-resident native main-run-loop source.
// Native ingress never waits for this source. No getters under registry/core
// locks, no nested pump or managed callback. Coalesce only the cache read,
// never the individual event fences. If the journal changes during the read,
// extend the batch and retry within a fixed work budget.
void drain_metadata(Registry& r,bool initial=false) noexcept {
    if(!pthread_main_np()){metadata_loss(local_error(DM_DISPATCH_FAILED,"UMP main source executed off main"));return;}
    auto* objects=main_objects();
    if(!objects){metadata_loss(local_error(DM_FAILED,"Allocate UMP main source state"));return;}
    if(objects->draining)return;
    objects->draining=true;
    struct Reset {bool& flag;~Reset(){flag=false;}} reset{objects->draining};
    @autoreleasepool {
      @try {
        std::array<ResolvedMeta,NoticeCapacity> resolved{};
        unsigned used=0;bool lost=false;dm_error failure{};
        for(unsigned attempt=0;attempt<8;++attempt){
            Ring<MetaEvent,NoticeCapacity> batch;
            uint64_t serial=0;
            {
                std::lock_guard guard(r.mutex);
                if(!r.metadata_pending&&!r.meta_events.count)return;
                batch=r.meta_events;r.meta_events.clear();
                if(r.metadata_overflow){
                    lost=true;r.metadata_overflow=false;
                    failure=local_error(DM_HISTORY,"UMP notification inbox overflow");
                }
                serial=r.meta_serial;
            }
            MetaEvent event{};
            while(batch.pop(event)){
                ResolvedMeta item{};dm_error error{};
                if(!resolve_meta(event,item,error)){lost=true;failure=error;continue;}
                if(used==resolved.size()){lost=true;failure=local_error(DM_CAPACITY,"UMP notification batch capacity");continue;}
                resolved[used++]=item;
            }
            Metadata next{};Identities ids{};
            NSMutableArray* pins=[NSMutableArray array];
            dm_error copy_error{};
            const bool copied=copy_cache(next,ids,pins,copy_error);
            // A resolved event is evidence of a group-history boundary,
            // not evidence of a cache entry in the final observation.
            // The provider may no longer disclose that ref; apply the
            // exact fence and expose Unknown if missing.
            {
                std::lock_guard guard(r.mutex);
                if(r.meta_events.count||r.metadata_overflow||r.meta_serial!=serial){
                    // A notification/native event occurred during copy.
                    // Remain fenced and retry on the next bounded iteration.
                    if(attempt!=7)continue;
                    metadata_loss_locked(r,local_error(DM_HISTORY,"UMP main-thread cache reconciliation did not stabilize"));
                    if(r.meta_events.count||r.metadata_overflow){
                        CFRunLoopSourceSignal(r.meta_source);CFRunLoopWakeUp(r.meta_loop);
                        return; // queued envelopes still owned by main inbox
                    }
                    set_meta_pending_locked(r,false);return;
                }
                if(lost||!copied)metadata_loss_locked(r,lost?failure:copy_error);
                // After loss a fresh snapshot can support explicit Refresh,
                // but must not resurrect existing observations or routes.
                if(copied&&!(initial&&lost)){
                    apply_metadata_batch(r,next,resolved.data(),used);
                    r.identities=ids;
                }
                set_meta_pending_locked(r,false);
            }
            if(copied&&!(initial&&lost))objects->pins=pins;
            return;
        }
      } @catch(NSException* exception) {
        (void)exception;
        std::lock_guard guard(r.mutex);
        metadata_loss_locked(r,local_error(DM_HISTORY,"Drain UMP metadata notification inbox"));
        if(r.meta_events.count){CFRunLoopSourceSignal(r.meta_source);CFRunLoopWakeUp(r.meta_loop);}
        else set_meta_pending_locked(r,false);
      }
    }
}
void metadata_perform(void* info) noexcept {drain_metadata(*static_cast<Registry*>(info));}
#endif
dm_status initialize_metadata(dm_error* error) noexcept {
    if(!pthread_main_np()){*error=local_error(DM_DISPATCH_FAILED,"UMP metadata initialization requires OS main thread");return DM_DISPATCH_FAILED;}
#ifdef DM_HAS_UMP_METADATA
    if(@available(macOS 15.0,*)){
        @autoreleasepool {
            @try {
                auto* r=registry();auto* objects=main_objects();
                if(!r||!objects){*error=local_error(DM_FAILED,"UMP metadata registry unavailable");return DM_FAILED;}
                CFRunLoopSourceContext context{};context.info=r;context.perform=metadata_perform;
                auto* loop=CFRunLoopGetMain();auto* source=CFRunLoopSourceCreate(nullptr,100,&context);
                if(!loop||!source){if(source)CFRelease(source);*error=local_error(DM_FAILED,"Create UMP main-thread run-loop source");return DM_FAILED;}
                CFRetain(loop);CFRunLoopAddSource(loop,source,kCFRunLoopCommonModes);
                {
                    std::lock_guard guard(r->mutex);r->meta_source=source;r->meta_loop=loop;
                    set_meta_pending_locked(*r,true);
                }
                auto* center=[NSNotificationCenter defaultCenter];
                for(NSString* name in @[MIDIUMPEndpointWasAddedNotification,MIDIUMPEndpointWasRemovedNotification,
                    MIDIUMPEndpointWasUpdatedNotification,MIDIUMPFunctionBlockWasUpdatedNotification]){
                    if(![center addObserverForName:name object:nil queue:nil usingBlock:^(NSNotification* n){metadata_notice(n);}]) {
                        *error=local_error(DM_FAILED,"register CoreMIDI UMP metadata observer");return DM_FAILED;
                    }
                }
                // Initial copy uses the same journal protocol; no recursive
                // run loop and no manager access on the private worker.
                drain_metadata(*r,true);
                std::lock_guard guard(r->mutex);
                if(!r->metadata_valid||r->metadata_pending){
                    *error=r->metadata_error.domain?r->metadata_error:local_error(DM_HISTORY,"UMP initial cache reconciliation pending");
                    return DM_HISTORY;
                }
                return DM_OK;
            } @catch(NSException* exception) {(void)exception;
                *error=local_error(DM_FAILED,"initialize CoreMIDI UMP metadata observer");return DM_FAILED;
            }
        }
    }
#endif
    *error=local_error(DM_FAILED,"UMP manager runtime requires SDK support unavailable in this build");return DM_FAILED;
}
// Explicit user refresh on actual OS main takes a new Apple cache
// observation. Other threads never wait on main while holding transport or
// application gates; if recovery is needed, request one bounded main drain.
dm_status refresh_metadata_cache(dm_error* e,bool only_if_invalid) noexcept {
#ifdef DM_HAS_UMP_METADATA
    if(@available(macOS 15.0,*)){
        auto* r=registry();if(!r){*e=local_error(DM_FAILED,"UMP metadata registry unavailable");return DM_FAILED;}
        bool on_main=pthread_main_np()!=0;
        {
            std::lock_guard guard(r->mutex);
            if(r->metadata_pending&&!on_main){*e=local_error(DM_HISTORY,"CoreMIDI main-thread metadata reconciliation pending");return DM_HISTORY;}
            if(!r->metadata_pending&&r->metadata_valid&&(only_if_invalid||!on_main))return DM_OK;
            if(!r->meta_source){*e=local_error(DM_HISTORY,"UMP metadata observer unavailable");return DM_HISTORY;}
            // Actual main may service an already pending inbox inline,
            // without pumping the host loop or waiting for its own source.
            if(!r->metadata_pending)set_meta_pending_locked(*r,true);
            if(!on_main){
                CFRunLoopSourceSignal(r->meta_source);CFRunLoopWakeUp(r->meta_loop);
                *e=local_error(DM_HISTORY,"UMP metadata recovery requested; service OS main and retry refresh");
                return DM_HISTORY;
            }
        }
        drain_metadata(*r);
        std::lock_guard guard(r->mutex);
        if(!r->metadata_pending&&r->metadata_valid)return DM_OK;
        *e=r->metadata_error.domain?r->metadata_error:local_error(DM_HISTORY,"CoreMIDI main-thread metadata reconciliation pending");
        return DM_HISTORY;
    }
#else
    (void)e;(void)only_if_invalid;
#endif
    return DM_OK;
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
struct ScanOmission {
    MIDIEndpointRef ref=0;uint32_t direction=0;OSStatus error=0;
    const char* stage=nullptr;
    dm_error diagnostic() const noexcept {
        char detail[192]{};
        std::snprintf(detail,sizeof detail,"%s: omitted %s ref=%u (unusable during enumeration)",stage,
            direction==DM_INPUT?"source":"destination",unsigned(ref));
        return os_error(error,detail);
    }
};
struct ScanEvidence {
    // Whole-list changes still require reconciliation. Individual failed
    // queries do not: record bounded exact omissions and keep scanning.
    bool unstable=false;MIDIEndpointRef ref=0;uint32_t direction=0;
    std::array<ScanOmission,2048> omissions{};
    struct Seen {MIDIEndpointRef ref;uint32_t direction;};
    std::array<Seen,2048> seen{};
    unsigned omitted=0,seen_count=0;
    bool contains(MIDIEndpointRef key,uint32_t dir) const noexcept {
        for(unsigned i=0;i<seen_count;++i)if(seen[i].ref==key&&seen[i].direction==dir)return true;
        return false;
    }
    void omit(MIDIEndpointRef key,uint32_t dir,OSStatus error,const char* stage) noexcept {
        // Each of two enumerations has a hard 1024-entry bound.
        if(omitted<omissions.size())omissions[omitted++]={key,dir,error,stage};
    }
    const ScanOmission* find_omission(uint64_t key,uint32_t dir) const noexcept {
        for(unsigned i=0;i<omitted;++i)if(omissions[i].ref==key&&omissions[i].direction==dir)return &omissions[i];
        return nullptr;
    }
};
bool scan(Candidates& out,dm_error& e,ScanEvidence& evidence) noexcept {
    size_t used=0;Metadata metadata{};uint64_t serial=0;
    {
        auto* r=registry();if(!r){e=local_error(DM_FAILED,"CoreMIDI registry unavailable");return false;}
        std::lock_guard lock(r->mutex);
        if(r->metadata_pending){e=local_error(DM_HISTORY,"CoreMIDI main-thread metadata reconciliation pending");return false;}
        if(!r->metadata_valid){e=r->metadata_error;return false;}
        metadata=r->metadata;serial=r->meta_serial;
    }
    @autoreleasepool {
        for(uint32_t dir:{DM_INPUT,DM_OUTPUT}){
            auto count=dir==DM_INPUT?MIDIGetNumberOfSources():MIDIGetNumberOfDestinations();
            if(count>1024){e=local_error(DM_CAPACITY,"CoreMIDI enumerated endpoint capacity");return false;}
            for(ItemCount i=0;i<count;++i){
                auto ref=dir==DM_INPUT?MIDIGetSource(i):MIDIGetDestination(i);
                if(!ref){
                    // The indexed list itself changed (not an individually
                    // failed object). Rescan under the whole-list policy.
                    e=local_error(DM_HISTORY,"CoreMIDI enumeration returned zero ref");
                    evidence.unstable=true;evidence.direction=dir;return false;
                }
                evidence.seen[evidence.seen_count++]={ref,dir};
                auto omit=[&](OSStatus status,const char* stage){evidence.omit(ref,dir,status,stage);};
                Candidate item{};item.physical.key=ref;item.physical.info.direction=dir;
                auto rc=MIDIEndpointGetEntity(ref,&item.entity);
                if(rc){
                    // Legitimate parentless virtual endpoints are common.
                    // Validate the exact object; never treat a failed probe
                    // as proof of eligibility or discard unrelated entries.
                    if(rc!=kMIDIObjectNotFound||item.entity){omit(rc,"MIDIEndpointGetEntity");continue;}
                    SInt32 uid=0;
                    auto probe=MIDIObjectGetIntegerProperty(ref,kMIDIPropertyUniqueID,&uid);
                    if(probe){omit(probe,"Validate parentless CoreMIDI endpoint");continue;}
                }
                if(item.entity){
                    rc=MIDIEntityGetDevice(item.entity,&item.device);
                    if(rc){omit(rc,"MIDIEntityGetDevice");continue;}
                }
                bool eligible=true;
                if(!eligibility(ref,eligible,e)||!eligibility(item.entity,eligible,e)||!eligibility(item.device,eligible,e)){
                    if(e.domain!=DM_DOMAIN_OSSTATUS)return false;
                    omit(OSStatus(e.code),"Query CoreMIDI endpoint/parent eligibility");e={};continue;
                }
                if(!eligible)continue;
                // Check labels before enforcing the eligible inventory cap:
                // an unusable ref is not an eligible endpoint.
                if(!label(ref,item.physical.info,e)){
                    if(e.domain!=DM_DOMAIN_OSSTATUS)return false;
                    omit(OSStatus(e.code),"Query CoreMIDI endpoint label/identity");e={};continue;
                }
                if(auto* meta=meta_find(metadata,ref,dir);meta&&meta->blocked==MetaBlock::NativeRemoved)continue;
                if(used==out.size()){e=local_error(DM_CAPACITY,"CoreMIDI eligible endpoint capacity");return false;}
                for(size_t j=0;j<used;++j)if(out[j].physical.key==ref&&out[j].physical.info.direction==dir){
                    e=local_error(DM_HISTORY,"Duplicate ref during CoreMIDI enumeration");
                    evidence.unstable=true;evidence.direction=dir;return false;
                }
                item.physical.info.addressable=65535; // backend UMP encoding capability only
                // The native source/destination list controls presence. A
                // manager tombstone can only suppress stale group knowledge.
                if(auto* meta=meta_find(metadata,ref,dir)){
                    if(meta->blocked==MetaBlock::None){
                        item.physical.info.supported=meta->supported;item.physical.info.unsupported=meta->unsupported;
                    }
                }
                out[used++]=item;
            }
            if(count!=(dir==DM_INPUT?MIDIGetNumberOfSources():MIDIGetNumberOfDestinations())){
                e=local_error(DM_HISTORY,"CoreMIDI enumeration count changed");
                evidence.unstable=true;evidence.direction=dir;return false;
            }
        }
    }
    // A shifting enumeration can report the same ref twice, once failed.
    // Do not publish an association which failed independent verification.
    for(auto& item:out)if(item.physical.key&&evidence.find_omission(item.physical.key,item.physical.info.direction))item={};
    // A failed exact query is local disappearance evidence shared by all
    // current contexts. Fence any still-live observation once; repeated
    // stale enumeration with no observation does not generate more events.
    {
        auto* r=registry();std::lock_guard registration(r->mutex);
        if(r->meta_serial==serial&&!r->metadata_pending){
            // A completed raw observation establishes absence of a removed
            // ref once it leaves the raw list. Do not retain stale metadata
            // forever or attach it to a future raw reappearance.
            for(auto& item:r->metadata)if(item.ref&&item.blocked==MetaBlock::NativeRemoved&&
                !evidence.contains(item.ref,item.direction)){
                if(item.cache_present)item.blocked=MetaBlock::NativeReappeared;
                else item={};
            }
            for(unsigned i=0;i<evidence.omitted;++i){
                const auto& failure=evidence.omissions[i];
                bool live=false;
                for(auto* ctx:r->contexts)if(ctx){
                    std::lock_guard lock(ctx->core->mutex);
                    if(observed(*ctx->core,failure.ref,failure.direction)){live=true;break;}
                }
                if(auto* meta=meta_find(r->metadata,failure.ref,failure.direction);
                    meta&&meta->blocked==MetaBlock::None){
                    // Query failed: subsequent successful native selection
                    // must not inherit this metadata from an old ref era.
                    meta->blocked=MetaBlock::NativeReappeared;
                    meta->native_removal=r->meta_serial;
                }
                if(live){
                    auto type=uint32_t(failure.direction==DM_INPUT?kMIDIObjectType_Source:kMIDIObjectType_Destination);
                    ingress_locked(*r,{NoticeKind::Removed,failure.ref,0,type,failure.error});
                }
            }
        }
    }
    e={};return true;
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
// Matching lifecycle evidence is required even if a later snapshot looks
// identical. A brief enumeration race may occur between the two endpoint
// disposals and delivery of their exact native notices.
constexpr int64_t HistoryGraceNs=1000000000; // a single bounded deadline, not a scan interval
bool matching_history(const Core& c) noexcept {
    auto journal=c.notices;Notice note{};
    while(journal.pop(note)){
        if(note.kind!=NoticeKind::Removed&&note.kind!=NoticeKind::Added&&note.kind!=NoticeKind::Eligibility&&note.kind!=NoticeKind::Ambiguous)continue;
        if(!c.unstable_ref){
            if(endpoint_type(note.type)&&(note.kind==NoticeKind::Removed||note.kind==NoticeKind::Added)){
                const auto dir=(note.type&~uint32_t(kMIDIObjectType_ExternalMask))==kMIDIObjectType_Source?DM_INPUT:DM_OUTPUT;
                if(dir==c.unstable_direction)return true;
            }
            continue;
        }
        if(note.object==c.unstable_ref&&endpoint_type(note.type)){
            const auto dir=(note.type&~uint32_t(kMIDIObjectType_ExternalMask))==kMIDIObjectType_Source?DM_INPUT:DM_OUTPUT;
            if(dir==c.unstable_direction)return true;
        }
        if(!endpoint_type(note.type))for(const auto& item:c.inventory)if(item.physical.key==c.unstable_ref&&
            item.physical.info.direction==c.unstable_direction&&affects(note,item))return true;
    }
    return false;
}
void retire_observed_endpoint(Core& c,uint64_t key,uint32_t dir,dm_error error={}) noexcept {
    if(auto* o=observed(c,key,dir)){
        if(error.domain)for(auto& r:c.routes)if(r.gen&&r.presence==o->info.presence)
            retire(r,DM_ROUTE_LOST,error,DM_OP_OBSERVER);
        remove_observation(c,key,dir);
    }
}
// Worker-only. Ingress epochs fence the snapshot; never turn a final scan
// after unexplained history into proof of continuity.
template<class Scan>
dm_status reconcile_using(Core& c,bool explicit_refresh,dm_error* e,Scan&& read_inventory,ScanEvidence* evidence=nullptr) noexcept {
    for(unsigned attempt=0;attempt<8;++attempt){
        uint64_t epoch;
        {
            std::lock_guard lock(c.mutex);
            if(c.stopped)return DM_CLOSED;
            if(c.metadata_pending){*e=local_error(DM_HISTORY,"CoreMIDI main-thread metadata reconciliation pending");return DM_HISTORY;}
            if(c.observer_failed){*e=c.history_error;return DM_HISTORY;}
            if(!c.valid)c.unstable=false;
            if(!c.valid&&!c.initial&&!explicit_refresh){c.dirty=false;c.notices.clear();*e=c.history_error;return DM_HISTORY;}
            if(c.unstable&&explicit_refresh){
                // User explicitly requests a fresh observation rather than
                // waiting for missing old history. Retire old selections,
                // then take a new baseline; never certify the old epochs.
                invalidate(c,DM_HISTORY_LOST,c.unstable_error);c.notices.clear();c.unstable=false;
            }
            if(c.unstable){
                const bool expired=timestamp()>=c.unstable_deadline;
                if(!matching_history(c)){
                    if(expired){
                        invalidate(c,DM_HISTORY_LOST,c.unstable_error);c.notices.clear();c.dirty=false;c.unstable=false;
                        *e=c.history_error;return DM_HISTORY;
                    }
                    *e=c.unstable_error;return DM_HISTORY;
                }
                // No retry without new native ingress, except at the one
                // deadline when detailed evidence already supports a retry.
                if(!expired&&c.ingress==c.unstable_epoch){*e=c.unstable_error;return DM_HISTORY;}
            }
            epoch=c.ingress;
        }
        Candidates next{};
        dm_error failure{};
        if(evidence)*evidence={};
        bool success=read_inventory(next,failure);
        std::lock_guard lock(c.mutex);
        if(c.stopped)return DM_CLOSED;
        if(c.metadata_pending){*e=local_error(DM_HISTORY,"CoreMIDI main-thread metadata reconciliation pending");return DM_HISTORY;}
        if(c.ingress!=epoch)continue;
        if(!success){
            if(evidence&&evidence->unstable&&(c.initial||(explicit_refresh&&!c.valid))&&attempt<7)continue;
            if(evidence&&evidence->unstable&&c.valid&&!c.initial&&
                (!c.unstable||timestamp()<c.unstable_deadline)){
                if(!c.unstable){
                    c.unstable=true;c.unstable_deadline=timestamp()+HistoryGraceNs;
                    c.unstable_ref=evidence->ref;c.unstable_direction=evidence->direction;
                    c.unstable_error=failure;
                }else if(c.unstable_ref!=evidence->ref||c.unstable_direction!=evidence->direction){
                    // This retry was only admitted after matching history for
                    // the preceding uncertainty. Extend to the newly failed
                    // ref without extending the original bounded deadline or
                    // discarding the detailed journal.
                    c.unstable_ref=evidence->ref;c.unstable_direction=evidence->direction;c.unstable_error=failure;
                }
                c.unstable_epoch=c.ingress;c.dirty=true;signal(c);*e=failure;return DM_HISTORY;
            }
            invalidate(c,DM_HISTORY_LOST,failure);c.unstable=false;c.dirty=false;c.notices.clear();*e=failure;return DM_HISTORY;
        }
        c.unstable=false;
        if(c.observer_failed){*e=c.history_error;return DM_HISTORY;}
        bool recovering=!c.valid||c.initial;
        if(!recovering){
            bool setup=false,detail=false,localized=evidence&&evidence->omitted;
            auto journal=c.notices;Notice note{};
            while(journal.pop(note)){setup|=note.kind==NoticeKind::Setup;detail|=detailed(note.kind);}
            // A completed scan is a fresh observation of each usable ref.
            // Missing objects and changed parent association are exact
            // local discontinuities, even if CoreMIDI omitted a notification.
            for(auto& o:c.observed)if(o.key){
                const auto key=o.key;auto dir=o.info.direction;
                const auto* old=find(c.inventory,key,dir);
                const auto* newer=find(next,key,dir);
                if(!newer||!old||old->entity!=newer->entity||old->device!=newer->device){
                    auto* omitted=evidence?evidence->find_omission(key,dir):nullptr;
                    retire_observed_endpoint(c,key,dir,omitted?omitted->diagnostic():dm_error{});
                    localized=true;
                    if(!c.valid)break;
                }else if(old->physical.info.supported!=newer->physical.info.supported||
                        old->physical.info.unsupported!=newer->physical.info.unsupported){
                    bool explained=false;journal=c.notices;
                    while(journal.pop(note))if(note.kind==NoticeKind::Group&&affects(note,*newer))explained=true;
                    if(!explained){
                        // The provider supplied different knowledge without
                        // history. Retire the exact selections, not siblings.
                        for(auto& r:c.routes)if(r.gen&&r.presence==o.info.presence)retire(r,DM_GROUP_LOST);
                        if(c.next>UINT64_MAX-16){invalidate(c,DM_HISTORY_LOST);break;}
                        for(unsigned group=0;group<16;++group)o.info.selection[group]=selectable(newer->physical.info,group)?c.next++:0;
                        o.info.supported=newer->physical.info.supported;o.info.unsupported=newer->physical.info.unsupported;
                        change(c,DM_UPSERT,o.info);
                        localized=true;if(!c.valid)break;
                    }
                }
            }
            if(c.valid)for(const auto& p:next)if(p.physical.key&&!observed(c,p.physical.key,p.physical.info.direction))
                localized=true; // new observation always receives a fresh identity
            if(!c.valid){
                c.dirty=false;c.notices.clear();*e=c.history_error;return DM_HISTORY;
            }
            // Setup-only, equal final scans without any exact observation
            // are still ambiguous. Do not claim unseen continuity.
            if(setup&&!detail&&!localized){
                invalidate(c,DM_HISTORY_LOST,local_error(DM_HISTORY,"CoreMIDI setup-only notification batch"));
                if(!explicit_refresh){c.dirty=false;c.notices.clear();*e=c.history_error;return DM_HISTORY;}
                // A user-requested refresh can use this stable scan as a new
                // baseline, after explicitly losing all unproven old epochs.
                recovering=true;
            }
        }
        c.valid=true;c.history_error={};
        c.scan_warning=evidence&&evidence->omitted?evidence->omissions[0].diagnostic():dm_error{};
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
    ScanEvidence evidence{};
    auto reader=[&](Candidates& out,dm_error& error) noexcept {return scan(out,error,evidence);};
    return reconcile_using(c,explicit_refresh,e,reader,&evidence);
}

// Injectable only at C++ compile-time for the controlled ownership fixture.
// Production still calls the exact CoreMIDI APIs with no runtime test flag.
struct CoreMidiPorts {
    OSStatus input(MIDIClientRef client,MIDIPortRef* port,std::shared_ptr<Ticket> ticket) const noexcept {
        return MIDIInputPortCreateWithProtocol(client,CFSTR("DQD.MIDI input"),kMIDIProtocol_1_0,port,
            ^(const MIDIEventList* list,void* con){auto ticks=timestamp();ticket->receive(list,con,ticks);});
    }
    OSStatus connect(MIDIPortRef port,MIDIEndpointRef endpoint,void* tag) const noexcept {
        return MIDIPortConnectSource(port,endpoint,tag);
    }
    OSStatus output(MIDIClientRef client,MIDIPortRef* port) const noexcept {
        return MIDIOutputPortCreate(client,CFSTR("DQD.MIDI output"),port);
    }
    OSStatus disconnect(MIDIPortRef port,MIDIEndpointRef endpoint) const noexcept {
        return MIDIPortDisconnectSource(port,endpoint);
    }
    OSStatus dispose(MIDIPortRef port) const noexcept {return MIDIPortDispose(port);}
};
template<class Ports> bool close_port_using(dm_context& ctx,size_t index,Ports& native) noexcept {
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
        auto rc=native.disconnect(port.ref,port.endpoint);
        // The exact source may have disappeared; port disposal still required.
        if(rc&&!known_lost)error=os_error(rc,"MIDIPortDisconnectSource");
        port.connected=false;
    }
    auto rc=native.dispose(port.ref);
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
bool close_port(dm_context& ctx,size_t index) noexcept {CoreMidiPorts native;return close_port_using(ctx,index,native);}
template<class Ports> void reclaim_using(dm_context& ctx,Ports& native) noexcept {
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
        bool reclaimed=close_port_using(ctx,i,native);
        std::lock_guard lock(c.mutex);
        auto& r=c.routes[i];r.pending=false;
        if(reclaimed&&r.abandoned)r={};
        signal(c);
    }
}
void reclaim(dm_context& ctx) noexcept {CoreMidiPorts native;reclaim_using(ctx,native);}
template<class Ports> void open_pending_using(dm_context& ctx,Ports& native) noexcept {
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
        dm_error error{};bool defer=false;
        if(dir==DM_INPUT){
            // If unrelated ingress occurred during the native create, retain
            // this unpublished port and ticket. Do not begin ConnectSource
            // until reconciliation again verifies the exact reservation.
            if(!port.ref){
                auto ticket=make_ticket(ctx.core,gen,group);
                if(!ticket)error=local_error(DM_CAPACITY,"CoreMIDI retained input block capacity");
                else {
                    port.ticket=ticket;
                    auto rc=native.input(ctx.client,&port.ref,ticket);
                    if(rc)error=os_error(rc,"MIDIInputPortCreateWithProtocol");
                    else if(!port.ref)error=local_error(DM_FAILED,"CoreMIDI input port returned zero ref");
                }
            }
            if(!error.domain){
                bool current=false;
                {
                    std::lock_guard lock(c.mutex);auto& r=c.routes[i];
                    current=r.gen==gen&&can_publish(c,r);
                    defer=current&&c.dirty;
                }
                if(current&&!defer){
                    auto rc=native.connect(port.ref,endpoint,port.ticket.get());
                    if(rc)error=os_error(rc,"MIDIPortConnectSource");
                    else port.connected=true;
                } else if(!current)error=local_error(DM_STALE,"CoreMIDI input selection changed during port creation");
            }
        } else {
            auto rc=native.output(ctx.client,&port.ref);
            if(rc)error=os_error(rc,"MIDIOutputPortCreate");
            else if(!port.ref)error=local_error(DM_FAILED,"CoreMIDI output port returned zero ref");
        }
        {
            std::lock_guard lock(c.mutex);
            auto& r=c.routes[i];
            if(error.domain)retire(r,DM_ROUTE_FAILURE,error,DM_OP_BACKEND);
            else if(!can_publish(c,r))retire(r,DM_ROUTE_LOST);
            // A completed native operation need not be retired solely
            // because unrelated reconciliation is pending: publish already
            // gates on dirty, metadata pending, and the exact selection.
            // If unfinished (deferred ConnectSource), the ingress kick will
            // resume it only after reconciliation, without creating again.
            r.pending=defer&&!r.terminal.reason;
            signal(c);
        }
    }
}
void open_pending(dm_context& ctx) noexcept {CoreMidiPorts native;open_pending_using(ctx,native);}
void schedule_history_deadline(Registry& r,Anchor* anchor,int64_t deadline) noexcept {
    if(r.history_timer&&r.history_deadline==deadline)return;
    if(r.history_timer){CFRunLoopTimerInvalidate(r.history_timer);CFRelease(r.history_timer);r.history_timer=nullptr;}
    r.history_deadline=deadline;
    if(!deadline||!anchor)return;
    auto* state=&r;
    const double seconds=double(std::max<int64_t>(1,deadline-timestamp()))/1000000000.0;
    r.history_timer=CFRunLoopTimerCreateWithHandler(nullptr,CFAbsoluteTimeGetCurrent()+seconds,0,0,0,
        ^(CFRunLoopTimerRef timer){
            if(state->history_timer==timer){state->history_timer=nullptr;state->history_deadline=0;CFRelease(timer);}
            anchor->kick();
        });
    if(r.history_timer)CFRunLoopAddTimer(CFRunLoopGetCurrent(),r.history_timer,kCFRunLoopDefaultMode);
    else {
        // A failed timer allocation cannot leave pending history forever.
        std::lock_guard guard(r.mutex);
        for(auto* ctx:r.contexts)if(ctx){auto& c=*ctx->core;std::lock_guard lock(c.mutex);
            if(c.unstable){invalidate(c,DM_HISTORY_LOST,c.unstable_error);c.unstable=false;c.dirty=false;c.notices.clear();}
        }
        anchor->kick();
    }
}
void service_contexts() noexcept {
    auto* r=registry();if(!r)return;
    std::array<dm_context*,ContextCapacity> list;
    {std::lock_guard lock(r->mutex);list=r->contexts;}
    // Registration and physical reclamation are serialized on this worker.
    int64_t deadline=0;Anchor* anchor=nullptr;
    for(auto* ctx:list)if(ctx){
        auto& c=*ctx->core;bool dirty=false;
        {std::lock_guard lock(c.mutex);dirty=c.dirty&&!c.stopped&&!c.metadata_pending;}
        if(dirty){dm_error error{};(void)reconcile(c,false,&error);}
        reclaim(*ctx);open_pending(*ctx);reclaim(*ctx);
        {std::lock_guard lock(c.mutex);
         if(c.unstable&&c.valid&&!c.stopped&&!c.metadata_pending&&(!deadline||c.unstable_deadline<deadline)){
            deadline=c.unstable_deadline;anchor=ctx->anchor;
         }}
    }
    schedule_history_deadline(*r,anchor,deadline);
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
    status=refresh_metadata_cache(e,true);if(status!=DM_OK)return status;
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
    if(!out->valid){
        *e=c.history_error.domain?c.history_error:c.unstable?c.unstable_error:local_error(DM_HISTORY,c.metadata_pending?
            "CoreMIDI main-thread metadata reconciliation pending":"CoreMIDI reconciliation pending");
        return DM_OK;
    }
    for(auto& o:c.observed)if(o.key){if(out->count==cap)return DM_CAPACITY;endpoints[out->count++]=o.info;}
    *e=c.scan_warning;
    return DM_OK;
}
dm_status DM_CALL refresh(dm_context* ctx,dm_error* e) noexcept {
    auto status=refresh_metadata_cache(e,false);if(status!=DM_OK)return status;
    status=DM_HISTORY;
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
    if(c.metadata_pending){*e=local_error(DM_HISTORY,"CoreMIDI main-thread metadata reconciliation pending");return DM_HISTORY;}
    if(c.unstable){*e=c.unstable_error;return DM_HISTORY;}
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
