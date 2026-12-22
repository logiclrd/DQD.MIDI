// Controlled policy/ownership qualification only. No fabricated CoreMIDI
// refs are passed to the system and no native context/client is created.
// Include the production implementation to exercise the actual guards.
#include "../../native/macos/backend.mm"
#include <cstdlib>
#include <functional>

namespace {
unsigned assertions=0;
#define CHECK(x) do{++assertions;if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
Candidate candidate(uint64_t key,unsigned dir,MIDIObjectRef parent=0) {
    Candidate p{};p.physical.key=key;p.physical.info.direction=dir;p.physical.info.addressable=65535;p.entity=parent;return p;
}
uint64_t published(Core& c,Observed* o,unsigned group) {
    uint64_t gen=0;CHECK(o&&reserve(c,o->info.presence,o->info.selection[group],o->info.direction,group,&gen)==DM_OK);
    CHECK(can_publish(c,*route(c,gen)));route(c,gen)->published=true;return gen;
}
// Controlled native operations execute the production open/reclaim state
// machines around real API call boundaries, but never pass dummy refs to OS.
struct ControlledPorts {
    std::function<void()> on_input,on_connect,on_output;
    unsigned creates=0,connects=0,disconnects=0,disposes=0,live=0;
    bool fail_dispose=false;
    std::shared_ptr<Ticket> provider;
    OSStatus input(MIDIClientRef,MIDIPortRef* out,std::shared_ptr<Ticket> ticket) noexcept {
        ++creates;++live;*out=MIDIPortRef(100+creates);provider=std::move(ticket);
        if(on_input)on_input();
        return 0;
    }
    OSStatus output(MIDIClientRef,MIDIPortRef* out) noexcept {
        ++creates;++live;*out=MIDIPortRef(100+creates);
        if(on_output)on_output();
        return 0;
    }
    OSStatus connect(MIDIPortRef,MIDIEndpointRef,void* tag) noexcept {
        ++connects;CHECK(provider&&tag==provider.get());
        if(on_connect)on_connect();
        return 0;
    }
    OSStatus disconnect(MIDIPortRef,MIDIEndpointRef) noexcept {++disconnects;return 0;}
    OSStatus dispose(MIDIPortRef) noexcept {
        ++disposes;
        if(fail_dispose)return -50;
        CHECK(live);--live;return 0;
    }
};
}
int main() {
    Anchor not_started({nullptr,nullptr,nullptr});
    dm_context ctx{};
    ctx.core=std::make_shared<Core>();ctx.core->anchor=&not_started;ctx.anchor=&not_started;
    auto& c=*ctx.core;c.initial=false;
    auto a=candidate(11,DM_INPUT,51),b=candidate(12,DM_INPUT,52);
    c.inventory[0]=a;c.inventory[1]=b;
    add_observation(c,a.physical,false);add_observation(c,b.physical,false);
    auto old=observed(c,11,DM_INPUT)->info;
    auto gen=published(c,observed(c,11,DM_INPUT),3);
    auto sibling=published(c,observed(c,12,DM_INPUT),3);
    CHECK(register_context(ctx));
    auto ticket=make_ticket(ctx.core,gen,3);CHECK(ticket&&tickets==1);
    MIDIEventList list{};
    auto* tail=MIDIEventListInit(&list,kMIDIProtocol_1_0);
    uint32_t words[]={0x23903c00u,0x20903c7fu,0x23c02a00u};
    CHECK(MIDIEventListAdd(&list,sizeof list,tail,0,3,words));
    ticket->receive(&list,ticket.get(),123);
    dm_message message{};
    CHECK(route(c,gen)->data.pop(message)&&message.sequence==1&&message.ticks==123&&message.bytes[2]==0);
    CHECK(route(c,gen)->data.pop(message)&&message.sequence==2&&message.length==2&&message.bytes[1]==42);
    CHECK(!route(c,gen)->data.pop(message));
    // Parent eligibility loss fences existing generation at notification
    // ingress before any worker scan or consumer topology drain.
    ingress({NoticeKind::Eligibility,51,0,kMIDIObjectType_Entity});
    CHECK(!observed(c,11,DM_INPUT)&&route(c,gen)->terminal.reason==DM_ROUTE_LOST);
    CHECK(!route(c,sibling)->terminal.reason&&c.dirty);
    uint64_t rejected=0;CHECK(reserve(c,old.presence,old.selection[3],DM_INPUT,3,&rejected)==DM_STALE);
    route(c,gen)->abandoned=true;*route(c,gen)={};
    add_observation(c,a.physical,false);
    auto fresh=published(c,observed(c,11,DM_INPUT),3);CHECK(fresh!=gen);
    auto next=make_ticket(ctx.core,fresh,3);CHECK(next&&tickets==2);
    // Deliberately invoke old independent owner with valid borrowed memory;
    // no actual native callbacks or provider quiescence are asserted.
    ticket->receive(&list,ticket.get(),124);CHECK(route(c,fresh)->data.count==0);
    next->receive(&list,next.get(),125);CHECK(route(c,fresh)->data.count==2);
    ingress({NoticeKind::Group,11,0,kMIDIObjectType_Source});
    CHECK(route(c,fresh)->terminal.reason==DM_GROUP_LOST&&route(c,fresh)->data.count==0&&!route(c,sibling)->terminal.reason);
    // Sticky out-of-band history invalidation independent of control capacity.
    for(unsigned i=0;i<NoticeCapacity+1;++i)ingress({NoticeKind::Setup});
    CHECK(!c.valid&&c.invalidation&&route(c,sibling)->terminal.reason==DM_HISTORY_LOST);
    CHECK(route(c,fresh)->terminal.reason==DM_GROUP_LOST);
    unregister_context(ctx);
    std::weak_ptr<Core> weak=ctx.core;ctx.core.reset();CHECK(weak.expired());
    ticket->receive(&list,ticket.get(),126);next->receive(&list,next.get(),127);
    ticket.reset();next.reset();CHECK(tickets==0);
    // Exercise the actual reconciliation algorithm with an exact synthetic
    // enumeration source. No impossible refs passed to CoreMIDI.
    dm_context model{};model.core=std::make_shared<Core>();model.core->anchor=&not_started;model.anchor=&not_started;
    auto& m=*model.core;CHECK(register_context(model));
    Candidates snapshot{};snapshot[0]=a;snapshot[1]=b;
    const auto read_inventory=[&](Candidates& result,dm_error&) noexcept {result=snapshot;return true;};
    dm_error e{};
    CHECK(reconcile_using(m,true,&e,read_inventory)==DM_OK&&m.valid&&!m.initial);
    auto original=observed(m,11,DM_INPUT)->info;
    auto unaffected=observed(m,12,DM_INPUT)->info;
    auto old_route=published(m,observed(m,11,DM_INPUT),3);
    auto still_same=published(m,observed(m,12,DM_INPUT),3);
    ingress({NoticeKind::Label,11,0,kMIDIObjectType_Source});
    ingress({NoticeKind::Setup});
    snapshot[0].physical.info.name[0]='Y';snapshot[0].physical.info.name_length=1;
    CHECK(reconcile_using(m,false,&e,read_inventory)==DM_OK&&m.valid&&!m.dirty);
    CHECK(observed(m,11,DM_INPUT)->info.presence==original.presence&&observed(m,12,DM_INPUT)->info.presence==unaffected.presence);
    CHECK(!route(m,old_route)->terminal.reason&&!route(m,still_same)->terminal.reason);
    ingress({NoticeKind::Setup}); // equal final scan is not evidence of continuity
    CHECK(reconcile_using(m,false,&e,read_inventory)==DM_HISTORY&&!m.valid&&m.invalidation&&e.domain);
    CHECK(!observed(m,11,DM_INPUT)&&route(m,old_route)->terminal.reason==DM_HISTORY_LOST&&route(m,still_same)->terminal.reason==DM_HISTORY_LOST);
    CHECK(reconcile_using(m,false,&e,read_inventory)==DM_HISTORY&&!m.valid);
    CHECK(reconcile_using(m,true,&e,read_inventory)==DM_OK&&m.valid);
    CHECK(observed(m,11,DM_INPUT)->info.presence!=original.presence&&observed(m,12,DM_INPUT)->info.presence!=unaffected.presence);
    CHECK(reserve(m,original.presence,original.selection[3],DM_INPUT,3,&rejected)==DM_STALE);
    CHECK(m.invalidation&&m.lost.kind==DM_INVALIDATED);dm_change record{};
    CHECK(m.changes.pop(record)&&record.kind==DM_RECOVERED);
    auto ref_before=observed(m,11,DM_INPUT)->info;
    auto route_before=published(m,observed(m,11,DM_INPUT),3);
    // Same numeric ref with an observed Remove/Add must not continue.
    ingress({NoticeKind::Removed,11,51,kMIDIObjectType_Source});
    ingress({NoticeKind::Added,11,51,kMIDIObjectType_Source});
    ingress({NoticeKind::Setup});
    CHECK(reconcile_using(m,false,&e,read_inventory)==DM_OK&&m.valid);
    CHECK(observed(m,11,DM_INPUT)->info.presence!=ref_before.presence&&route(m,route_before)->terminal.reason==DM_ROUTE_LOST);
    // Plain main-thread mirror publication and fencing, with an independent
    // context/worker model. No Objective-C manager or real refs are involved.
    auto* registry_state=registry();CHECK(registry_state);
    Metadata supported{};
    CHECK(meta_insert(supported,{11,DM_INPUT,1u<<3,0}));
    CHECK(!meta_insert(supported,{11,DM_INPUT,1u<<3,0}));
    {
        std::lock_guard guard(registry_state->mutex);
        apply_metadata(*registry_state,supported,11,0,false,true);
    }
    snapshot[0].physical.info.supported=1u<<3;
    CHECK(reconcile_using(m,false,&e,read_inventory)==DM_OK);
    auto known=observed(m,11,DM_INPUT)->info;
    auto known_route=published(m,observed(m,11,DM_INPUT),3);
    auto unaffected_route=published(m,observed(m,12,DM_INPUT),3);
    Metadata disabled{};
    CHECK(meta_insert(disabled,{11,DM_INPUT,0,1u<<3}));
    {
        std::lock_guard guard(registry_state->mutex);
        apply_metadata(*registry_state,disabled,11,0,false,false);
    }
    CHECK(route(m,known_route)->terminal.reason==DM_GROUP_LOST);
    CHECK(!route(m,unaffected_route)->terminal.reason);
    CHECK(!observed(m,11,DM_INPUT)->info.selection[3]);
    CHECK(observed(m,11,DM_INPUT)->info.unsupported==1u<<3);
    CHECK(reserve(m,known.presence,known.selection[3],DM_INPUT,3,&rejected)==DM_STALE);
    {
        std::lock_guard guard(registry_state->mutex);
        apply_metadata(*registry_state,supported,11,0,false,false);
    }
    CHECK(reconcile_using(m,false,&e,read_inventory)==DM_OK);
    CHECK(observed(m,11,DM_INPUT)->info.selection[3]!=known.selection[3]);
    CHECK(route(m,known_route)->terminal.reason==DM_GROUP_LOST&&!route(m,unaffected_route)->terminal.reason);
    auto restored=published(m,observed(m,11,DM_INPUT),3);
    {
        std::lock_guard guard(registry_state->mutex);
        apply_metadata(*registry_state,Metadata{},0,0,false,false);
    }
    CHECK(registry_state->metadata_valid&&m.valid);
    CHECK(route(m,restored)->terminal.reason==DM_GROUP_LOST&&!route(m,unaffected_route)->terminal.reason);
    snapshot[0].physical.info.supported=0;
    CHECK(reconcile_using(m,true,&e,read_inventory)==DM_OK&&m.valid);
    CHECK(observed(m,11,DM_INPUT)->info.presence==known.presence&&observed(m,11,DM_INPUT)->info.supported==0);
    CHECK(reserve(m,known.presence,known.selection[3],DM_INPUT,3,&rejected)==DM_STALE);
    {
        std::lock_guard guard(registry_state->mutex);
        apply_metadata(*registry_state,supported,11,0,false,true);
    }
    snapshot[0].physical.info.supported=1u<<3;
    CHECK(registry_state->metadata_valid&&m.valid);
    CHECK(reconcile_using(m,true,&e,read_inventory)==DM_OK&&m.valid);
    CHECK(observed(m,11,DM_INPUT)->info.presence==known.presence);
    CHECK(observed(m,11,DM_INPUT)->info.selection[3]!=known.selection[3]&&!route(m,unaffected_route)->terminal.reason);
    // Simulate posting-thread ingress while actual main work has not run.
    // No synthetic ref is sent to CoreMIDI, and no handler waits for main.
    auto pending_known=observed(m,11,DM_INPUT)->info;
    auto pending_route=published(m,observed(m,11,DM_INPUT),3);
    auto pending_sibling=published(m,observed(m,12,DM_INPUT),3);
    // On a capable runtime actually post a Foundation notification on a
    // worker with only an opaque NSObject identity (no CoreMIDI getters would
    // succeed on this object). Failure to return would deadlock this join.
    bool foundation_posted=false;
#ifdef DM_HAS_UMP_METADATA
    if(@available(macOS 15.0,*)){
        @autoreleasepool {
            NSObject* opaque=[NSObject new];
            NSNotificationCenter* center=[NSNotificationCenter new];
            id token=[center addObserverForName:MIDIUMPEndpointWasUpdatedNotification object:nil queue:nil
                usingBlock:^(NSNotification* n){metadata_notice(n);}];
            CHECK(token);
            {
                std::lock_guard guard(registry_state->mutex);
                CHECK(registry_state->identities.add({reinterpret_cast<uintptr_t>((__bridge void*)opaque),11,0}));
            }
            std::thread poster([&]{
                @autoreleasepool {
                    CHECK(!pthread_main_np());
                    [center postNotificationName:MIDIUMPEndpointWasUpdatedNotification object:nil
                        userInfo:@{MIDIUMPEndpointObjectKey:opaque}];
                }
            });
            poster.join();
            [center removeObserver:token];
            MetaEvent envelope{};
            {
                std::lock_guard guard(registry_state->mutex);
                CHECK(registry_state->meta_events.pop(envelope)&&envelope.envelope&&envelope.source==11);
                registry_state->identities={};
            }
            // Release on actual main; do not attempt manager getters on our
            // deliberately non-CoreMIDI fixture object.
            (void)(__bridge_transfer id)envelope.envelope;
            foundation_posted=true;
        }
    }
#endif
    if(!foundation_posted){
        std::thread poster([&]{
            std::lock_guard guard(registry_state->mutex);
            CHECK(queue_meta_locked(*registry_state,{nullptr,MetaKind::Updated,11,0,0}));
        });
        poster.join();
    }
    CHECK(m.metadata_pending&&m.dirty&&m.valid);
    CHECK(route(m,pending_route)->terminal.reason==DM_GROUP_LOST&&!route(m,pending_sibling)->terminal.reason);
    dm_snapshot unavailable{};dm_endpoint results[DM_MAX_ENDPOINTS]{};
    CHECK(::snapshot(&model,&unavailable,results,DM_MAX_ENDPOINTS,&e)==DM_OK&&!unavailable.valid&&!unavailable.count&&e.domain);
    CHECK(begin(&model,pending_known.presence,pending_known.selection[3],DM_INPUT,3,&rejected,&e)==DM_HISTORY&&!rejected);
    CHECK(read(&model,pending_route,&message)==DM_TERMINAL);
    CHECK(read(&model,pending_sibling,&message)==DM_EMPTY);
    CHECK(reconcile_using(m,true,&e,read_inventory)==DM_HISTORY&&m.valid&&m.metadata_pending);
    // Resolve on the simulated main path; an unrelated existing route is
    // never retired, old affected selections cannot be revived.
    {
        std::lock_guard guard(registry_state->mutex);
        registry_state->meta_events.clear();
        apply_metadata(*registry_state,supported,11,0,false,false);
        set_meta_pending_locked(*registry_state,false);
    }
    CHECK(reconcile_using(m,false,&e,read_inventory)==DM_OK&&!m.metadata_pending&&m.valid);
    CHECK(reserve(m,pending_known.presence,pending_known.selection[3],DM_INPUT,3,&rejected)==DM_STALE);
    CHECK(!route(m,pending_sibling)->terminal.reason);
    // Prepublication worker reservation meets unresolved identity: publish
    // must return (not wait) even if invoked by actual main while it is paused.
    auto target=observed(m,11,DM_INPUT)->info;
    uint64_t unpublished=0;
    CHECK(reserve(m,target.presence,target.selection[3],DM_INPUT,3,&unpublished)==DM_OK);
    route(m,unpublished)->pending=true;
    {
        std::lock_guard guard(registry_state->mutex);
        CHECK(queue_meta_locked(*registry_state,{nullptr,MetaKind::Updated,0,0,0}));
    }
    CHECK(publish(&model,unpublished,&e)==DM_HISTORY);
    CHECK(!route(m,unpublished)->published);
    cancel(&model,unpublished);reclaim(model);CHECK(!route(m,unpublished));
    {
        std::lock_guard guard(registry_state->mutex);
        registry_state->meta_events.clear();
        apply_metadata(*registry_state,supported,11,0,false,false);
        set_meta_pending_locked(*registry_state,false);
    }
    CHECK(reconcile_using(m,false,&e,read_inventory)==DM_OK);
    // Overflow is sticky loss (not dropping an event and continuing with
    // previously confirmed capability), even without consumer drain.
    {
        std::lock_guard guard(registry_state->mutex);
        for(unsigned i=0;i<NoticeCapacity;++i)CHECK(queue_meta_locked(*registry_state,{nullptr,MetaKind::Updated,0,0,0}));
        CHECK(!queue_meta_locked(*registry_state,{nullptr,MetaKind::Updated,0,0,0}));
        CHECK(registry_state->metadata_overflow&&!registry_state->metadata_valid&&!m.valid);
        registry_state->meta_events.clear();registry_state->metadata_overflow=false;
        apply_metadata(*registry_state,supported,11,0,false,false);
        set_meta_pending_locked(*registry_state,false);
    }
    CHECK(m.invalidation&&route(m,pending_sibling)->terminal.reason==DM_HISTORY_LOST);
    CHECK(reconcile_using(m,true,&e,read_inventory)==DM_OK&&m.valid);
    // Publication before loss is terminal after loss, no unpublished route
    // or stale receive generation survives a cancel/reclaim.
    auto ready=observed(m,11,DM_INPUT)->info;
    uint64_t ready_gen=0;CHECK(reserve(m,ready.presence,ready.selection[3],DM_INPUT,3,&ready_gen)==DM_OK);
    CHECK(publish(&model,ready_gen,&e)==DM_OK);
    ingress({NoticeKind::Removed,11,51,kMIDIObjectType_Source});
    CHECK(read(&model,ready_gen,&message)==DM_TERMINAL);
    dm_terminal terminal_value{};CHECK(terminal(&model,ready_gen,&terminal_value)==DM_OK&&terminal_value.reason==DM_ROUTE_LOST);
    cancel(&model,ready_gen);reclaim(model);CHECK(!route(m,ready_gen));
    unregister_context(model);
    // Native open/cancel/cleanup boundary qualification. The production
    // C++ code is called with a compile-time controlled port provider.
    dm_context physical{};physical.core=std::make_shared<Core>();physical.core->anchor=&not_started;physical.anchor=&not_started;
    auto& q=*physical.core;CHECK(register_context(physical));
    Candidates endpoints{};endpoints[0]=candidate(21,DM_INPUT);endpoints[1]=candidate(22,DM_OUTPUT);
    auto enumerate=[&](Candidates& out,dm_error&) noexcept {out=endpoints;return true;};
    CHECK(reconcile_using(q,true,&e,enumerate)==DM_OK);
    ControlledPorts ports;
    auto reserve_open=[&](uint64_t ref,uint32_t dir){
        auto* o=observed(q,ref,dir);CHECK(o);uint64_t g=0;
        CHECK(begin(&physical,o->info.presence,o->info.selection[3],dir,3,&g,&e)==DM_OK);return g;
    };
    auto release_failed=[&](uint64_t g){
        CHECK(publish(&physical,g,&e)!=DM_OK&&!route(q,g)->published);
        cancel(&physical,g);reclaim_using(physical,ports);CHECK(!route(q,g)&&!ports.live);
    };
    auto restore=[&](){
        if(q.valid){
            // Precise re-add of the synthetic exact ref when it was removed.
            if(!observed(q,21,DM_INPUT))ingress({NoticeKind::Added,21,0,kMIDIObjectType_Source});
            if(!observed(q,22,DM_OUTPUT))ingress({NoticeKind::Added,22,0,kMIDIObjectType_Destination});
        }
        CHECK(reconcile_using(q,true,&e,enumerate)==DM_OK);
    };
    uint64_t before_native=reserve_open(21,DM_INPUT);
    cancel(&physical,before_native);open_pending_using(physical,ports);reclaim_using(physical,ports);
    CHECK(!route(q,before_native)&&!ports.creates&&!ports.live);
    uint64_t during_create=reserve_open(21,DM_INPUT);
    ports.on_input=[&]{ingress({NoticeKind::Removed,21,0,kMIDIObjectType_Source});};
    open_pending_using(physical,ports);ports.on_input={};
    CHECK(ports.creates==1&&!ports.connects&&route(q,during_create)->terminal.reason==DM_ROUTE_LOST);
    auto retained_old=ports.provider;
    release_failed(during_create);
    CHECK(ports.disposes==1&&!ports.disconnects);
    restore();
    uint64_t during_connect=reserve_open(21,DM_INPUT);
    ports.on_connect=[&]{cancel(&physical,during_connect);};
    open_pending_using(physical,ports);ports.on_connect={};
    CHECK(ports.connects==1&&route(q,during_connect)->terminal.reason==DM_CLOSE);
    // A canceled (unpublished) reservation must not be published.
    CHECK(publish(&physical,during_connect,&e)!=DM_OK);
    reclaim_using(physical,ports);CHECK(!route(q,during_connect)&&ports.disconnects==1&&!ports.live);
    uint64_t after_connect=reserve_open(21,DM_INPUT);
    open_pending_using(physical,ports);
    CHECK(ports.live==1&&!route(q,after_connect)->pending&&!route(q,after_connect)->published);
    retained_old->receive(&list,retained_old.get(),128);
    CHECK(route(q,after_connect)->data.count==0);
    ingress({NoticeKind::Group,21,0,kMIDIObjectType_Source});
    CHECK(route(q,after_connect)->terminal.reason==DM_GROUP_LOST);
    release_failed(after_connect);restore();
    uint64_t during_output=reserve_open(22,DM_OUTPUT);
    ports.on_output=[&]{ingress({NoticeKind::Removed,22,0,kMIDIObjectType_Destination});};
    open_pending_using(physical,ports);ports.on_output={};
    CHECK(route(q,during_output)->terminal.reason==DM_ROUTE_LOST);
    release_failed(during_output);restore();
    // A notification unrelated to this selection may arrive during native
    // work. It gates publication, not the lifetime of the exact reservation.
    auto release_success=[&](uint64_t g){
        CHECK(publish(&physical,g,&e)==DM_OK);
        cancel(&physical,g);reclaim_using(physical,ports);
        CHECK(!route(q,g)&&!ports.live);
    };
    auto quiet_input=reserve_open(21,DM_INPUT);
    unsigned prior_creates=ports.creates,prior_connects=ports.connects;
    ports.on_input=[&]{ingress({NoticeKind::Label,22,0,kMIDIObjectType_Destination});};
    open_pending_using(physical,ports);ports.on_input={};
    CHECK(ports.creates==prior_creates+1&&ports.connects==prior_connects&&ports.live==1);
    CHECK(route(q,quiet_input)->pending&&!route(q,quiet_input)->terminal.reason);
    CHECK(publish(&physical,quiet_input,&e)==DM_PENDING);
    CHECK(reconcile_using(q,false,&e,enumerate)==DM_OK);
    open_pending_using(physical,ports);
    CHECK(ports.creates==prior_creates+1&&ports.connects==prior_connects+1);
    release_success(quiet_input);
    auto quiet_connect=reserve_open(21,DM_INPUT);
    ports.on_connect=[&]{ingress({NoticeKind::Label,22,0,kMIDIObjectType_Destination});};
    open_pending_using(physical,ports);ports.on_connect={};
    CHECK(!route(q,quiet_connect)->pending&&!route(q,quiet_connect)->terminal.reason&&ports.live==1);
    CHECK(publish(&physical,quiet_connect,&e)==DM_PENDING);
    CHECK(reconcile_using(q,false,&e,enumerate)==DM_OK);release_success(quiet_connect);
    auto quiet_output=reserve_open(22,DM_OUTPUT);
    ports.on_output=[&]{ingress({NoticeKind::Label,21,0,kMIDIObjectType_Source});};
    open_pending_using(physical,ports);ports.on_output={};
    CHECK(!route(q,quiet_output)->pending&&!route(q,quiet_output)->terminal.reason&&ports.live==1);
    CHECK(publish(&physical,quiet_output,&e)==DM_PENDING);
    CHECK(reconcile_using(q,false,&e,enumerate)==DM_OK);release_success(quiet_output);
    // Loss while waiting for reconciliation still retires the unpublished
    // port and prevents any native connect for its stale exact ref.
    auto deferred_loss=reserve_open(21,DM_INPUT);
    prior_connects=ports.connects;
    ports.on_input=[&]{ingress({NoticeKind::Label,22,0,kMIDIObjectType_Destination});};
    open_pending_using(physical,ports);ports.on_input={};
    CHECK(route(q,deferred_loss)->pending);
    ingress({NoticeKind::Removed,21,0,kMIDIObjectType_Source});
    CHECK(route(q,deferred_loss)->terminal.reason==DM_ROUTE_LOST);
    release_failed(deferred_loss);CHECK(ports.connects==prior_connects);restore();
    uint64_t receiving=reserve_open(21,DM_INPUT);
    open_pending_using(physical,ports);
    CHECK(publish(&physical,receiving,&e)==DM_OK);
    ports.provider->receive(&list,ports.provider.get(),129);
    CHECK(read(&physical,receiving,&message)==DM_OK&&message.generation==receiving&&message.ticks==129);
    // Controlled malformed/provider protocol violation: never send invalid
    // native pointer or malformed list into CoreMIDI itself.
    MIDIEventList bad{};bad.protocol=kMIDIProtocol_2_0;
    ports.provider->receive(&bad,ports.provider.get(),130);
    CHECK(route(q,receiving)->terminal.reason==DM_ROUTE_FAILURE&&read(&physical,receiving,&message)==DM_TERMINAL);
    cancel(&physical,receiving);reclaim_using(physical,ports);CHECK(!ports.live);
    uint64_t closing=reserve_open(21,DM_INPUT);
    open_pending_using(physical,ports);CHECK(publish(&physical,closing,&e)==DM_OK);
    auto retained_after_dispose=ports.provider;
    cancel(&physical,closing);
    ports.fail_dispose=true;const auto before_dispose=ports.disposes;
    reclaim_using(physical,ports);
    CHECK(ports.disposes==before_dispose+1&&ports.live==1&&q.observer_failed&&!q.valid);
    CHECK(route(q,closing)->terminal.reason==DM_CLOSE&&route(q,closing)->terminal.operation==DM_OP_CLOSE&&route(q,closing)->terminal.error.domain);
    reclaim_using(physical,ports);CHECK(ports.disposes==before_dispose+1&&route(q,closing));
    // Controlled provider retention can outlive context and native-return
    // boundary; independent ticket weak state must not retain logical core.
    unregister_context(physical);std::weak_ptr<Core> weak_physical=physical.core;
    physical.ports={};physical.core.reset();CHECK(weak_physical.expired());
    retained_after_dispose->receive(&list,retained_after_dispose.get(),131);
    retained_old.reset();retained_after_dispose.reset();ports.provider.reset();
    CHECK(tickets==0);
    // No-route observer failure must be diagnosable and recoverable.
    dm_context empty{};empty.core=std::make_shared<Core>();empty.core->anchor=&not_started;empty.anchor=&not_started;CHECK(register_context(empty));
    auto& z=*empty.core;auto empty_scan=[](Candidates&,dm_error&) noexcept {return true;};
    CHECK(reconcile_using(z,true,&e,empty_scan)==DM_OK);
    ingress({NoticeKind::IOError,0,0,0,-50});
    dm_snapshot no_route{};CHECK(::snapshot(&empty,&no_route,results,DM_MAX_ENDPOINTS,&e)==DM_OK&&!no_route.valid&&e.code==-50);
    CHECK(z.invalidation&&z.lost.reason==DM_BACKEND_FAILURE);
    CHECK(reconcile_using(z,true,&e,empty_scan)==DM_OK&&z.valid);
    unregister_context(empty);
    // A changing whole-list count/zero-index is still not a stable scan.
    // Wait for direction-matched native history; no recurring polling.
    // Individually failed refs are tested separately below.
    dm_context race{};race.core=std::make_shared<Core>();race.core->anchor=&not_started;race.anchor=&not_started;CHECK(register_context(race));
    auto& h=*race.core;Candidates view{};view[0]=candidate(31,DM_INPUT);view[1]=candidate(32,DM_OUTPUT);
    bool fail=false;unsigned scans=0;ScanEvidence evidence{};
    auto unstable_scan=[&](Candidates& out,dm_error& error) noexcept {
        ++scans;
        if(fail){evidence.unstable=true;evidence.direction=DM_INPUT;error=local_error(DM_HISTORY,"controlled changing source list");return false;}
        out=view;return true;
    };
    CHECK(reconcile_using(h,true,&e,unstable_scan,&evidence)==DM_OK);
    auto vanishing=published(h,observed(h,31,DM_INPUT),3);
    auto continuing=published(h,observed(h,32,DM_OUTPUT),3);
    fail=true;ingress({NoticeKind::Setup});
    CHECK(reconcile_using(h,false,&e,unstable_scan,&evidence)==DM_HISTORY&&h.valid&&h.unstable&&h.dirty);
    auto scan_count=scans;
    CHECK(reconcile_using(h,false,&e,unstable_scan,&evidence)==DM_HISTORY&&scans==scan_count);
    ingress({NoticeKind::Label,32,0,kMIDIObjectType_Destination});
    CHECK(reconcile_using(h,false,&e,unstable_scan,&evidence)==DM_HISTORY&&scans==scan_count);
    ingress({NoticeKind::Removed,31,0,kMIDIObjectType_Source});view[0]={};fail=false;
    CHECK(reconcile_using(h,false,&e,unstable_scan,&evidence)==DM_OK&&h.valid&&!h.unstable);
    CHECK(route(h,vanishing)->terminal.reason==DM_ROUTE_LOST&&!route(h,continuing)->terminal.reason);
    // No matching event, even if a hypothetical final scan would match:
    // expiry causes sticky history loss without calling the scan.
    ingress({NoticeKind::Setup});fail=true;
    CHECK(reconcile_using(h,false,&e,unstable_scan,&evidence)==DM_HISTORY&&h.unstable);
    h.unstable_deadline=timestamp()-1;fail=false;scan_count=scans;
    CHECK(reconcile_using(h,false,&e,unstable_scan,&evidence)==DM_HISTORY&&scans==scan_count&&!h.valid&&h.invalidation);
    CHECK(route(h,continuing)->terminal.reason==DM_HISTORY_LOST);
    CHECK(reconcile_using(h,true,&e,unstable_scan,&evidence)==DM_OK&&h.valid);
    // User refresh does not have to wait for an unobservable event. It
    // deliberately invalidates uncertain old epochs, then starts fresh.
    auto before_retry=observed(h,32,DM_OUTPUT)->info;
    auto retry_route=published(h,observed(h,32,DM_OUTPUT),3);
    fail=true;ingress({NoticeKind::Setup});
    CHECK(reconcile_using(h,false,&e,unstable_scan,&evidence)==DM_HISTORY&&h.unstable);
    fail=false;
    CHECK(reconcile_using(h,true,&e,unstable_scan,&evidence)==DM_OK&&h.valid&&!h.unstable);
    CHECK(route(h,retry_route)->terminal.reason==DM_HISTORY_LOST&&observed(h,32,DM_OUTPUT)->info.presence!=before_retry.presence);
    CHECK(reserve(h,before_retry.presence,before_retry.selection[3],DM_OUTPUT,3,&rejected)==DM_STALE);
    unregister_context(race);
    // Application-authorized directory-style enumeration: an endpoint
    // query that fails is omitted, even on initial creation. Other refs,
    // including independent established routes, remain valid.
    auto partial_owner=std::make_shared<Core>();auto& partial=*partial_owner;partial.anchor=&not_started;
    Candidates partial_view{};partial_view[0]=candidate(41,DM_INPUT);partial_view[1]=candidate(42,DM_OUTPUT);
    ScanEvidence omitted{};
    bool missing_source=true;
    auto partial_scan=[&](Candidates& out,dm_error&) noexcept {
        out=partial_view;
        if(missing_source){out[0]={};omitted.omit(41,DM_INPUT,-50,"controlled endpoint property failure");}
        return true;
    };
    CHECK(reconcile_using(partial,true,&e,partial_scan,&omitted)==DM_OK&&partial.valid);
    CHECK(!observed(partial,41,DM_INPUT)&&observed(partial,42,DM_OUTPUT)&&partial.scan_warning.code==-50);
    auto unaffected_info=observed(partial,42,DM_OUTPUT)->info;
    auto preserved=published(partial,observed(partial,42,DM_OUTPUT),3);
    missing_source=false;
    CHECK(reconcile_using(partial,true,&e,partial_scan,&omitted)==DM_OK&&partial.valid&&!partial.scan_warning.domain);
    auto previous=observed(partial,41,DM_INPUT)->info;
    auto disappearing=published(partial,observed(partial,41,DM_INPUT),3);
    missing_source=true;
    CHECK(reconcile_using(partial,false,&e,partial_scan,&omitted)==DM_OK&&partial.valid);
    CHECK(!observed(partial,41,DM_INPUT)&&route(partial,disappearing)->terminal.reason==DM_ROUTE_LOST);
    CHECK(route(partial,disappearing)->terminal.error.code==-50&&route(partial,disappearing)->terminal.operation==DM_OP_OBSERVER);
    CHECK(reserve(partial,previous.presence,previous.selection[3],DM_INPUT,3,&rejected)==DM_STALE);
    CHECK(!route(partial,preserved)->terminal.reason&&observed(partial,42,DM_OUTPUT)->info.presence==unaffected_info.presence);
    missing_source=false;
    CHECK(reconcile_using(partial,true,&e,partial_scan,&omitted)==DM_OK);
    CHECK(observed(partial,41,DM_INPUT)->info.presence!=previous.presence&&!route(partial,preserved)->terminal.reason);
    // A different hard error is also an individual omission. A changed
    // parent or silent disappearance is a local observation discontinuity.
    auto hard_error_scan=[&](Candidates& out,dm_error&) noexcept {
        out=partial_view;out[0]={};omitted.omit(41,DM_INPUT,-108,"controlled non-vanish property failure");return true;
    };
    auto again=published(partial,observed(partial,41,DM_INPUT),3);
    CHECK(reconcile_using(partial,false,&e,hard_error_scan,&omitted)==DM_OK&&partial.valid);
    CHECK(route(partial,again)->terminal.error.code==-108&&!route(partial,preserved)->terminal.reason);
    CHECK(reconcile_using(partial,true,&e,partial_scan,&omitted)==DM_OK);
    auto before_parent=observed(partial,41,DM_INPUT)->info;
    auto parent_route=published(partial,observed(partial,41,DM_INPUT),3);
    partial_view[0].entity=61;
    CHECK(reconcile_using(partial,false,&e,partial_scan,&omitted)==DM_OK&&partial.valid);
    CHECK(route(partial,parent_route)->terminal.reason==DM_ROUTE_LOST&&observed(partial,41,DM_INPUT)->info.presence!=before_parent.presence);
    CHECK(!route(partial,preserved)->terminal.reason);
    // A newly observed cache value with no native notice: publish the exact
    // fact and fence the affected group's selection instead of failing all
    // MIDI. A cache-only removal does not establish native absence.
    Registry isolated{};
    apply_metadata(isolated,supported,11,0,false,true);
    CHECK(isolated.metadata_valid);
    apply_metadata_batch(isolated,disabled,nullptr,0);
    CHECK(isolated.metadata_valid&&meta_find(isolated.metadata,11,DM_INPUT)->unsupported==(1u<<3));
    apply_metadata(isolated,disabled,11,0,true,false);
    CHECK(isolated.metadata_valid&&meta_find(isolated.metadata,11,DM_INPUT)->blocked==MetaBlock::ManagerRemoved);
    apply_metadata(isolated,supported,11,0,false,true);
    CHECK(meta_find(isolated.metadata,11,DM_INPUT)->blocked==MetaBlock::None);
    std::printf("B3 controlled native policy/capture owner PASS: %u assertions; no native MIDI traffic or late-provider occurrence claimed\n",assertions);
}
