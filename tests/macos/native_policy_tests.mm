// Controlled policy/ownership qualification only. No fabricated CoreMIDI
// refs are passed to the system and no native context/client is created.
// Include the production implementation to exercise the actual guards.
#include "../../native/macos/backend.mm"
#include <cstdlib>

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
    dm_context model{};model.core=std::make_shared<Core>();model.core->anchor=&not_started;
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
    CHECK(!registry_state->metadata_valid&&!m.valid&&m.invalidation);
    CHECK(route(m,restored)->terminal.reason==DM_HISTORY_LOST&&route(m,unaffected_route)->terminal.reason==DM_HISTORY_LOST);
    {
        std::lock_guard guard(registry_state->mutex);
        apply_metadata(*registry_state,supported,11,0,false,true);
    }
    CHECK(registry_state->metadata_valid&&!m.valid);
    CHECK(reconcile_using(m,true,&e,read_inventory)==DM_OK&&m.valid);
    CHECK(observed(m,11,DM_INPUT)->info.presence!=known.presence);
    unregister_context(model);
    std::printf("B3 controlled native policy/capture owner PASS: %u assertions; no native MIDI traffic or late-provider occurrence claimed\n",assertions);
}
