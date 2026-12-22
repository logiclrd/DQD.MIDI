#include "dqd_midi.h"
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <chrono>
#include <atomic>
#include <cstring>
extern "C" {
int DM_CALL dm_test_upsert(dm_context*,uint64_t,uint32_t,uint32_t,uint32_t,uint32_t,const uint8_t*,uint32_t);
void DM_CALL dm_test_remove(dm_context*,uint64_t,uint32_t);
void DM_CALL dm_test_flags(dm_context*,uint32_t);
unsigned DM_CALL dm_test_slots(dm_context*);
unsigned DM_CALL dm_test_waiters(dm_context*);
int DM_CALL dm_test_capture(dm_context*,uint64_t,uint32_t,int64_t,const uint8_t*,uint32_t);
uint64_t DM_CALL dm_test_sent(dm_context*,uint64_t*,uint32_t*,uint32_t*,uint8_t*);
}
static unsigned assertions=0;
#define CHECK(x) do {++assertions;if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
int main(){
    dm_api a{};CHECK(dqd_midi_get_api(99,sizeof a,&a)==DM_INCOMPATIBLE);
    CHECK(dqd_midi_get_api(1,168,&a)==DM_INCOMPATIBLE&&a.version==0);
    CHECK(dqd_midi_get_api(2,sizeof a,&a)==DM_INCOMPATIBLE&&a.version==0);
    CHECK(dqd_midi_get_api(DM_VERSION,168,&a)==DM_INCOMPATIBLE&&a.version==0);
    CHECK(dqd_midi_get_api(DM_VERSION,sizeof a,&a)==DM_OK&&a.flags==1);
    CHECK(a.initialize_process!=nullptr);
    dm_error preparation{};uint64_t prep_token=99;
    CHECK(a.initialize_process(DM_PREP_BEGIN,&prep_token,&preparation)==DM_OK&&preparation.domain==0&&prep_token==0);
    CHECK(a.initialize_process(DM_PREP_BEGIN,&prep_token,&preparation)==DM_OK&&preparation.domain==0&&prep_token==0);
    CHECK(a.frequency()>0&&a.timestamp()>0);
    dm_context* c=nullptr;dm_error error{};CHECK(a.create(&c,&error)==DM_OK);
    dm_snapshot snap{};dm_endpoint endpoints[DM_MAX_ENDPOINTS]{};
    CHECK(a.snapshot(c,&snap,endpoints,DM_MAX_ENDPOINTS,&error)==DM_OK&&snap.valid&&snap.count==0);
    const uint8_t name[]={0xe9,0x8d,0xb5};const uint8_t note[]={0x90,60,0};const uint8_t pc[]={0xc0,42};
    CHECK(dm_test_upsert(c,1,DM_INPUT,65535,1,2,name,sizeof name));
    CHECK(dm_test_upsert(c,2,DM_OUTPUT,1,1,65534,name,sizeof name));
    CHECK(a.snapshot(c,&snap,endpoints,DM_MAX_ENDPOINTS,&error)==DM_OK&&snap.count==2);
    auto input=endpoints[0],output=endpoints[1];
    CHECK(input.name_length==sizeof name&&std::memcmp(input.name,name,sizeof name)==0);
    uint64_t i=0,o=0,g=0;CHECK(a.begin_open(c,input.presence,input.selection[3],DM_INPUT,3,&i,&error)==DM_OK);
    CHECK(!dm_test_capture(c,i,3,42,note,3));CHECK(a.publish(c,i,&error)==DM_OK);
    CHECK(a.begin_open(c,output.presence,output.selection[0],DM_OUTPUT,0,&o,&error)==DM_OK);
    CHECK(a.publish(c,o,&error)==DM_OK&&a.send(c,o,pc,2,&error)==DM_OK);
    uint64_t sentgen=0;uint32_t group=99,length=0;uint8_t bytes[3]{};
    CHECK(dm_test_sent(c,&sentgen,&group,&length,bytes)==1&&sentgen==o&&group==0&&length==2&&bytes[1]==42);
    CHECK(!dm_test_capture(c,i,0,42,note,3));CHECK(dm_test_capture(c,i,3,42,note,3));
    dm_message value{};CHECK(a.read(c,i,&value)==DM_OK&&value.generation==i&&value.sequence==1&&value.ticks==42);
    CHECK(dm_test_capture(c,i,3,43,note,3));
    dm_test_remove(c,1,DM_INPUT);CHECK(dm_test_upsert(c,1,DM_INPUT,65535,1,2,name,sizeof name));
    // No topology dequeue has occurred: native guards must already reject.
    CHECK(a.read(c,i,&value)==DM_TERMINAL);CHECK(a.begin_open(c,input.presence,input.selection[3],DM_INPUT,3,&g,&error)==DM_STALE);
    dm_terminal term{};CHECK(a.terminal(c,i,&term)==DM_OK&&term.reason==DM_ROUTE_LOST);a.release(c,i);
    dm_test_remove(c,2,DM_OUTPUT);CHECK(dm_test_upsert(c,2,DM_OUTPUT,1,1,65534,name,sizeof name));
    CHECK(a.send(c,o,pc,2,&error)==DM_TERMINAL);CHECK(a.terminal(c,o,&term)==DM_OK&&term.reason==DM_ROUTE_LOST);a.release(c,o);
    CHECK(a.snapshot(c,&snap,endpoints,DM_MAX_ENDPOINTS,&error)==DM_OK&&snap.count==2);
    input=endpoints[0];dm_test_flags(c,1);
    CHECK(a.begin_open(c,input.presence,input.selection[3],DM_INPUT,3,&g,&error)==DM_OK);
    CHECK(a.publish(c,g,&error)==DM_PENDING);a.cancel(c,g);a.release(c,g);CHECK(dm_test_slots(c)==1);
    dm_test_flags(c,0);CHECK(dm_test_slots(c)==0);
    for(int cycle=0;cycle<200;++cycle){
        CHECK(a.begin_open(c,input.presence,input.selection[3],DM_INPUT,3,&i,&error)==DM_OK);
        CHECK(a.publish(c,i,&error)==DM_OK);
        for(unsigned j=0;j<64;++j)CHECK(dm_test_capture(c,i,3,42,note,3));
        CHECK(!dm_test_capture(c,i,3,42,note,3));CHECK(a.read(c,i,&value)==DM_TERMINAL);
        CHECK(a.terminal(c,i,&term)==DM_OK&&term.reason==DM_OVERLOAD);
        a.close(c,i,&term);CHECK(term.reason==DM_OVERLOAD);a.release(c,i);
        CHECK(!dm_test_capture(c,i,3,42,note,3));
    }
    for(unsigned j=0;j<33;++j)CHECK(dm_test_upsert(c,1,DM_INPUT,65535,1,2,name,sizeof name));
    CHECK(a.snapshot(c,&snap,endpoints,DM_MAX_ENDPOINTS,&error)==DM_OK&&!snap.valid&&snap.count==0);
    dm_change change{};CHECK(a.change(c,&change)==DM_OK&&change.kind==DM_INVALIDATED);
    CHECK(a.refresh(c,&error)==DM_OK);CHECK(a.change(c,&change)==DM_OK&&change.kind==DM_RECOVERED);
    uint64_t observed=a.activity(c);std::atomic<bool> done{false};
    std::thread waiter([&]{a.wait(c,observed);done=true;});
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(!dm_test_waiters(c)&&std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
    CHECK(dm_test_waiters(c)==1);a.shutdown(c);waiter.join();CHECK(done.load());
    a.destroy(c);std::printf("Native ABI test PASS: %u assertions, 200 overflow/reopen cycles, frequency=%lld\n",assertions,static_cast<long long>(a.frequency()));
}
