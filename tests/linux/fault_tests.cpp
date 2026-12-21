// Explicitly separate test-only executable. Includes actual worker/authority
// implementation with narrowly scoped barriers and dequeue-error injection.
// Production library never compiles these controls.
#define DQD_LINUX_FAULT_QUALIFICATION 1
#include "../../native/linux/backend.cpp"
#include <chrono>
#include <cstdlib>
#include <atomic>
extern "C" {
struct Peer;
int peer_open(Peer**);
int peer_close(Peer*);
int peer_port(Peer*,int,const char*,unsigned,unsigned);
int peer_change(Peer*,int,const char*,unsigned);
int peer_delete(Peer*,int);
int peer_route(Peer*,int,int,int);
int peer_send(Peer*,int,const unsigned char*,int,int);
int peer_read(Peer*,unsigned char*,int*,int*);
}
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
using namespace std::chrono_literals;
template<class F> void until(F predicate) {
    auto end=std::chrono::steady_clock::now()+8s;
    while(!predicate()){CHECK(std::chrono::steady_clock::now()<end);std::this_thread::sleep_for(1ms);}
}
void barrier(dm_context* c,int p) {
    std::lock_guard lock(c->mutex);c->test_hold=p;kick(*c);
}
void await_barrier(dm_context* c,int p) {
    std::unique_lock lock(c->mutex);CHECK(c->cv.wait_for(lock,8s,[&]{return c->test_at==p;}));
}
void resume(dm_context* c) {
    std::lock_guard lock(c->mutex);c->test_hold=0;c->cv.notify_all();kick(*c);
}
dm_endpoint endpoint(dm_api& a,dm_context* c,int client,int port,unsigned dir) {
    dm_endpoint result{};char prefix[64];std::snprintf(prefix,sizeof prefix,"ALSA %d:%d",client,port);
    until([&]{
        dm_snapshot s{};dm_endpoint entries[DM_MAX_ENDPOINTS]{};dm_error e{};
        CHECK(a.snapshot(c,&s,entries,DM_MAX_ENDPOINTS,&e)==DM_OK);
        if(!s.valid)return false;
        for(unsigned i=0;i<s.count;++i)if(entries[i].direction==dir &&
            entries[i].detail_length>strlen(prefix)&&!memcmp(entries[i].detail,prefix,strlen(prefix))&&
            entries[i].detail[strlen(prefix)]==' '){result=entries[i];return true;}
        return false;
    });
    return result;
}
uint64_t begin_open(dm_api& a,dm_context* c,dm_endpoint e) {
    dm_error error{};uint64_t g=0;
    CHECK(a.begin_open(c,e.presence,e.selection[0],e.direction,0,&g,&error)==DM_OK&&g);return g;
}
uint64_t open_route(dm_api& a,dm_context* c,dm_endpoint e) {
    uint64_t g=begin_open(a,c,e);
    until([&]{dm_error error{};auto rc=a.publish(c,g,&error);CHECK(rc==DM_PENDING||rc==DM_OK);return rc==DM_OK;});
    return g;
}
void close_route(dm_api& a,dm_context* c,uint64_t g) {
    dm_terminal t{};a.close(c,g,&t);CHECK(t.reason!=0);a.release(c,g);
}
void changes(dm_api& a,dm_context* c) {dm_change e{};while(a.change(c,&e)==DM_OK){}}
int main() {
    dm_api a{};CHECK(dqd_midi_get_api(DM_VERSION,sizeof a,&a)==DM_OK&&a.flags==1);
    dm_context* c=nullptr;dm_error e{};
    auto status=a.create(&c,&e);
    if(status!=DM_OK){std::printf("FAULT VARIANT native I/O unavailable: domain=%u code=%lld\n",e.domain,(long long)e.code);return 77;}
    Peer* p=nullptr;int client=peer_open(&p);CHECK(client>=0);
    CHECK(peer_port(p,0,"fault fixture",Source|Sink,SND_SEQ_PORT_TYPE_MIDI_GENERIC)==0);
    auto input=endpoint(a,c,client,0,DM_INPUT),output=endpoint(a,c,client,0,DM_OUTPUT);
    // A separately creating context sees old candidate snapshot; replace
    // after scan but before initial announcement reconciliation.
    test_startup_hold=1;dm_context* starting=nullptr;dm_status startup=DM_PENDING;
    std::thread initializing([&]{dm_error err{};startup=a.create(&starting,&err);});
    until([&]{return test_startup_hold.load()==2;});
    CHECK(peer_delete(p,0)>=0);
    CHECK(peer_port(p,0,"startup replacement",Source|Sink,SND_SEQ_PORT_TYPE_MIDI_GENERIC)==0);
    test_startup_hold=0;initializing.join();CHECK(startup==DM_OK&&starting);
    auto startupEndpoint=endpoint(a,starting,client,0,DM_INPUT);
    CHECK(startupEndpoint.name_length==strlen("startup replacement")&&!memcmp(startupEndpoint.name,"startup replacement",startupEndpoint.name_length));
    dm_change initialChange{};CHECK(a.change(starting,&initialChange)==DM_EMPTY);
    a.destroy(starting);
    until([&]{return endpoint(a,c,client,0,DM_INPUT).presence!=input.presence;});
    CHECK(a.refresh(c,&e)==DM_OK);
    input=endpoint(a,c,client,0,DM_INPUT);output=endpoint(a,c,client,0,DM_OUTPUT);
    std::puts("FAULT VARIANT B1-T2: real mutation between initial scan and reconciliation PASS");
    // Real subscription completed but managed-equivalent native publish pending:
    // cancel/release while worker is paused, then ensure no stale native handle.
    barrier(c,2);auto abandoned=begin_open(a,c,input);await_barrier(c,2);
    CHECK(peer_route(p,0,1,0)>=0);
    a.cancel(c,abandoned);a.release(c,abandoned);resume(c);
    until([&]{return peer_route(p,0,1,0)<0;});
    CHECK(a.publish(c,abandoned,&e)==DM_STALE);
    // Real delete/recreate while open completes, before observation is resumed.
    barrier(c,2);auto stale=begin_open(a,c,input);await_barrier(c,2);
    CHECK(peer_delete(p,0)>=0);
    CHECK(peer_port(p,0,"fault replacement",Source|Sink,SND_SEQ_PORT_TYPE_MIDI_GENERIC)==0);
    resume(c);until([&]{auto rc=a.publish(c,stale,&e);CHECK(rc!=DM_OK);return rc!=DM_PENDING;});
    a.cancel(c,stale);a.release(c,stale);
    CHECK(a.refresh(c,&e)==DM_OK);
    auto fresh=endpoint(a,c,client,0,DM_INPUT);CHECK(fresh.presence!=input.presence);
    input=fresh;output=endpoint(a,c,client,0,DM_OUTPUT);
    std::puts("FAULT VARIANT B1-T5: real open completion / cancellation and removal barriers PASS");
    // Real sender deletion between dequeue and exact subscription query,
    // before the worker can observe the queued topology exit/unsubscribe.
    // A missing sender may yield EINVAL (not just ENOENT/ENXIO).
    auto losing=open_route(a,c,input);barrier(c,4);
    uint8_t lossNote[]={0x90,77,1};
    CHECK(peer_send(p,0,lossNote,3,-1)>=0);
    await_barrier(c,4);
    CHECK(peer_delete(p,0)>=0);
    resume(c);
    dm_terminal lost{};
    until([&]{return a.terminal(c,losing,&lost)==DM_OK;});
    std::printf("FAULT VARIANT B1-T5: deletion during input subscription query: reason=%u domain=%u code=%lld operation=%u\n",
        lost.reason,lost.error.domain,(long long)lost.error.code,lost.operation);
    std::fflush(stdout);
    CHECK(lost.reason==DM_ROUTE_LOST&&lost.error.domain==DM_DOMAIN_ALSA&&
        (lost.error.code==-EINVAL||lost.error.code==-ENOENT||lost.error.code==-ENXIO||lost.error.code==-ENOTCONN)&&
        lost.operation==DM_OP_RECEIVE);
    dm_message fenced{};CHECK(a.read(c,losing,&fenced)==DM_TERMINAL);
    close_route(a,c,losing);
    CHECK(peer_port(p,0,"after query loss",Source|Sink,SND_SEQ_PORT_TYPE_MIDI_GENERIC)==0);
    CHECK(a.refresh(c,&e)==DM_OK);
    CHECK(endpoint(a,c,client,0,DM_INPUT).presence!=input.presence);
    input=endpoint(a,c,client,0,DM_INPUT);output=endpoint(a,c,client,0,DM_OUTPUT);
    std::puts("FAULT VARIANT B1-T5: actual sender disappearance during subscription query PASS");
    // Real pinned send overlaps close, not close-then-fresh-send. Worker
    // resumes an already-started operation on exact old fixture route.
    auto out=open_route(a,c,output);barrier(c,3);
    uint8_t pc[]={0xc0,42};dm_status send_status=DM_PENDING;
    std::thread sending([&]{dm_error err{};send_status=a.send(c,out,pc,2,&err);});
    await_barrier(c,3);dm_terminal term{};a.close(c,out,&term);CHECK(term.reason==DM_CLOSE);
    resume(c);sending.join();CHECK(send_status==DM_OK);a.release(c,out);
    int source=0,dest=0;uint8_t bytes[3]{};
    until([&]{return peer_read(p,bytes,&source,&dest)==2;});
    CHECK(bytes[0]==0xc0&&bytes[1]==42&&dest==client*256);
    CHECK(a.send(c,out,pc,2,&e)==DM_TERMINAL);
    std::puts("FAULT VARIANT B1-T8: exact old pinned send/close overlap PASS");
    // Exercise real native FIFO overflow with isolated receiver and held
    // worker. Fallback injection is explicitly labelled if kernel didn't
    // actually expose ENOSPC from the read operation.
    CHECK(peer_port(p,1,"independent FIFO",Source,SND_SEQ_PORT_TYPE_MIDI_GENERIC)==1);
    auto stable=open_route(a,c,endpoint(a,c,client,1,DM_INPUT));
    auto in=open_route(a,c,input);barrier(c,1);await_barrier(c,1);
    int accepted=0,rejected=0;uint8_t note[]={0x90,42,1};
    for(int i=0;i<8192;++i) {
        int rc=peer_send(p,0,note,3,-1);
        if(rc>=0)++accepted;else ++rejected;
    }
    resume(c);
    auto waitEnd=std::chrono::steady_clock::now()+2s;
    while(a.terminal(c,in,&term)==DM_EMPTY&&std::chrono::steady_clock::now()<waitEnd)std::this_thread::sleep_for(1ms);
    bool real=a.terminal(c,in,&term)==DM_OK&&term.error.domain==DM_DOMAIN_ALSA&&term.error.code==-ENOSPC;
    std::printf("FAULT VARIANT input flood accepted=%d rejected=%d actual receive ENOSPC=%d\n",accepted,rejected,real);
    close_route(a,c,in);
    if(!real) {
        in=open_route(a,c,input);barrier(c,1);await_barrier(c,1);
        {std::lock_guard lock(c->mutex);c->test_input_generation=in;c->test_input_error=-ENOSPC;}
        resume(c);until([&]{return a.terminal(c,in,&term)==DM_OK;});
        CHECK(term.reason==DM_OVERLOAD&&term.error.code==-ENOSPC);
        close_route(a,c,in);std::puts("FAULT VARIANT injected input ENOSPC PASS (not native overrun evidence)");
    }
    CHECK(peer_send(p,1,note,3,-1)>=0);dm_message stableMessage{};
    until([&]{return a.read(c,stable,&stableMessage)==DM_OK;});
    CHECK(stableMessage.bytes[1]==42&&stableMessage.generation==stable);
    close_route(a,c,stable);
    changes(a,c);barrier(c,1);await_barrier(c,1);
    int updates=0;
    for(int i=0;i<4096;++i) {char name[64];std::snprintf(name,sizeof name,"flood-%d",i);if(peer_change(p,0,name,Source|Sink)>=0)++updates;}
    resume(c);
    dm_snapshot snap{};dm_endpoint entries[DM_MAX_ENDPOINTS]{};
    auto deadline=std::chrono::steady_clock::now()+2s;
    do{e={};CHECK(a.snapshot(c,&snap,entries,DM_MAX_ENDPOINTS,&e)==DM_OK);if(!snap.valid)break;std::this_thread::sleep_for(1ms);}while(std::chrono::steady_clock::now()<deadline);
    real=!snap.valid&&e.domain==DM_DOMAIN_ALSA&&e.code==-ENOSPC;
    std::printf("FAULT VARIANT topology flood updates=%d actual receive ENOSPC=%d\n",updates,real);
    if(!real) {
        if(!snap.valid)CHECK(a.refresh(c,&e)==DM_OK);
        changes(a,c);barrier(c,1);await_barrier(c,1);
        {std::lock_guard lock(c->mutex);c->test_observer_error=-ENOSPC;}
        resume(c);until([&]{return a.snapshot(c,&snap,entries,DM_MAX_ENDPOINTS,&e)==DM_OK&&!snap.valid;});
        CHECK(e.domain==DM_DOMAIN_ALSA&&e.code==-ENOSPC);
        std::puts("FAULT VARIANT injected observer ENOSPC PASS (not native overrun evidence)");
    }
    CHECK(a.refresh(c,&e)==DM_OK);
    CHECK(endpoint(a,c,client,0,DM_INPUT).presence!=input.presence);
    a.shutdown(c);a.destroy(c);CHECK(peer_close(p)>=0);
    std::puts("FAULT VARIANT B1-T5/T7/T8 controlled qualification completed; consult actual vs injected records");
    return 0;
}
