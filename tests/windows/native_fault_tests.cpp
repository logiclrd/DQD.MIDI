// Separate test-only build of the real backend. Never installed/copied to consumer.
#define DM_WINDOWS_TEST_ONLY
#include "../../native/windows/backend.cpp"
#include <iostream>
#include <stdexcept>

namespace {
unsigned assertions=0;
void check(bool ok,const char* why){++assertions;if(!ok)throw std::runtime_error(why);}
template<class F> void until(dm_context& ctx,F predicate,const char* why) {
    auto& c=*ctx.state;std::unique_lock lock(c.mutex);
    if(!c.cv.wait_for(lock,std::chrono::seconds(20),predicate))throw std::runtime_error(why);
}
struct Context {
    dm_context* ptr=nullptr;
    Context(){
        dm_error e{};auto status=create(&ptr,&e);
        if(status!=DM_OK) {
            std::cerr<<"Native activation status="<<status<<" error domain="<<e.domain<<" code="<<e.code<<" "
                <<std::string(reinterpret_cast<const char*>(e.text),e.length)<<'\n';
            throw std::runtime_error("native activation");
        }
    }
    ~Context(){if(ptr)destroy(ptr);}
    Core& core(){return *ptr->state;}
    void verify_shutdown(){
        shutdown(ptr);ptr->worker.join();
        auto& c=core();
        check(c.worker_finished,"owner joined");
        check(c.stop_ack[0]&&c.stop_ack[1],"actual Stopped acknowledgments");
        check(!c.cleanup_error.domain,"native cleanup diagnostic");
        check(!ptr->watchers[0].object&&!ptr->watchers[1].object,"watchers released");
        for(auto& n:ptr->native)check(!n.gen&&!n.pending()&&!n.input&&!n.output,"native route reclaimed");
        std::cout<<"actual owner RoInitialize=0x"<<std::hex<<ptr->test_init_result
            <<"; CoGetApartmentType=0x"<<ptr->test_apartment_result<<std::dec
            <<"; apartment="<<ptr->test_apartment<<"; qualifier="<<ptr->test_qualifier
            <<"; Stopped acknowledged both directions; provider-held tickets="<<tickets.load()<<'\n';
        check(SUCCEEDED(ptr->test_init_result)&&SUCCEEDED(ptr->test_apartment_result)&&ptr->test_apartment==APTTYPE_MTA,"actual owner MTA");
    }
};
void arm(dm_context& ctx,TestPhase phase) {
    auto& c=*ctx.state;std::lock_guard lock(c.mutex);
    check(ctx.test.phase==TestPhase::None,"previous test barrier released");
    ctx.test={phase,false,false};
}
void wait_barrier(dm_context& ctx){until(ctx,[&]{return ctx.test.reached;},"test barrier not reached");}
void resume(dm_context& ctx) {
    auto& c=*ctx.state;
    {std::lock_guard lock(c.mutex);ctx.test.released=true;c.cv.notify_all();}
    until(ctx,[&]{return ctx.test.phase==TestPhase::None;},"test barrier not released");
}
dm_endpoint select(Context& context,const std::string& name,unsigned direction) {
    auto& c=context.core();std::lock_guard lock(c.mutex);
    dm_endpoint result{};unsigned count=0;
    for(auto& o:c.observed)if(o.key&&o.info.direction==direction&&
        name==std::string(reinterpret_cast<char*>(o.info.name),o.info.name_length)){result=o.info;++count;}
    check(count==1,"fixture name must select exactly one WinRT endpoint");
    return result;
}
uint64_t begin_selected(Context& ctx,const dm_endpoint& e) {
    uint64_t gen=0;dm_error error{};
    check(begin(ctx.ptr,e.presence,e.selection[0],e.direction,0,&gen,&error)==DM_OK&&gen,"begin selection");
    return gen;
}
void reclaimed(Context& ctx,uint64_t gen) {
    until(*ctx.ptr,[&]{return !route(ctx.core(),gen);},"abandoned reservation not reclaimed");
}
void publish_selected(Context& ctx,uint64_t gen) {
    dm_error error{};
    for(;;){
        auto seen=activity(ctx.ptr);
        auto status=publish(ctx.ptr,gen,&error);
        if(status==DM_OK)return;
        check(status==DM_PENDING,"candidate publication must be pending or success");
        until(*ctx.ptr,[&]{return ctx.core().activity!=seen;},"publication timeout");
    }
}
void callback_model() {
    auto c=std::shared_ptr<Core>(new Core);
    added(*c,DM_INPUT,L"A",L"A",true);c->ready=true;
    auto* obs=observed(*c,find_id(*c,DM_INPUT,L"A")->key,DM_INPUT);
    uint64_t generation=0;
    check(reserve(*c,obs->info.presence,obs->info.selection[0],DM_INPUT,0,&generation)==DM_OK,"reserve model");
    auto t=ticket(c);
    // Null native event object models a receive error. Before publication the
    // actual callback must not touch it; after publication the failure is scoped.
    MidiMessageReceivedEventArgs null_event{nullptr};
    receive_callback(t,generation,null_event);
    auto* r=route(*c,generation);check(!r->terminal.reason,"provisional native callback suppressed");
    // Do not dereference a null projected arg; model the receive boundary
    // instead of calling a COM method on a fake null-object ABI pointer.
    r->published=true;
    route_error(c,generation,hr_error(E_ACCESSDENIED,"injected receive error"),DM_OP_RECEIVE);
    receive_callback(t,generation,null_event);
    check(r->terminal.reason==DM_ROUTE_FAILURE&&r->terminal.error.code==E_ACCESSDENIED,"late callback and first error");
    *r={};receive_callback(t,generation,null_event);
    check(!route(*c,generation),"released generation cannot revive");
    c.reset();receive_callback(t,generation,null_event);
    check(t->core.expired(),"late delegate does not pin context state");
    t.reset();
}
void actual_pending(Context& ctx,const std::string& name) {
    auto& c=ctx.core();auto selected=select(ctx,name,DM_INPUT);
    arm(*ctx.ptr,TestPhase::BeforeIssue);
    auto gen=begin_selected(ctx,selected);wait_barrier(*ctx.ptr);
    cancel(ctx.ptr,gen);resume(*ctx.ptr);reclaimed(ctx,gen);
    std::cout<<"B2-T6: PASS cancellation before actual native issue\n";

    arm(*ctx.ptr,TestPhase::BeforeReady);
    gen=begin_selected(ctx,selected);wait_barrier(*ctx.ptr);
    {
        std::lock_guard lock(c.mutex);
        auto* r=route(c,gen);check(r&&r->pending&&!r->published&&!r->terminal.reason,"actual candidate before publication");
    }
    dm_error e{};check(publish(ctx.ptr,gen,&e)==DM_PENDING,"cannot publish before result boundary");
    cancel(ctx.ptr,gen);resume(*ctx.ptr);reclaimed(ctx,gen);
    std::cout<<"B2-T6: PASS actual FromIdAsync result/registration, cancellation before publication\n";

    arm(*ctx.ptr,TestPhase::BeforeReady);
    gen=begin_selected(ctx,selected);wait_barrier(*ctx.ptr);
    {
        std::lock_guard lock(c.mutex);
        auto* o=presence(c,selected.presence);check(o!=nullptr,"current presence");
        auto* id=find_key(c,o->key);check(id!=nullptr,"exact ID stored");
        auto str=id->id;
        removed(c,DM_INPUT,str);added(c,DM_INPUT,str,L"injected reappearance",true);kick(c);
    }
    check(publish(ctx.ptr,gen,&e)==DM_STALE,"injected observed loss prevents publishing real result");
    cancel(ctx.ptr,gen);resume(*ctx.ptr);reclaimed(ctx,gen);
    check(begin(ctx.ptr,selected.presence,selected.selection[0],DM_INPUT,0,&gen,&e)==DM_STALE,"stale input selection");
    auto replacement=select(ctx,"injected reappearance",DM_INPUT);
    gen=begin_selected(ctx,replacement);publish_selected(ctx,gen);
    dm_terminal t{};close_route(ctx.ptr,gen,&t);check(t.reason==DM_CLOSE,"fresh candidate closes");
    release(ctx.ptr,gen);reclaimed(ctx,gen);
    std::cout<<"B2-T6: PASS injected loss/reappearance across actual native result boundary, explicit reopen\n";

    // Output is explicitly identified fixture. Inject observed retirement before
    // actual SendBuffer guard; no traffic should be emitted.
    auto output=select(ctx,name,DM_OUTPUT);auto outgen=begin_selected(ctx,output);publish_selected(ctx,outgen);
    arm(*ctx.ptr,TestPhase::BeforeSend);
    dm_status result=DM_FAILED;
    std::thread sender([&]{uint8_t b[]={0xc0,0};dm_error send_error{};result=send(ctx.ptr,outgen,b,2,&send_error);});
    try {
        wait_barrier(*ctx.ptr);
        {
            std::lock_guard lock(c.mutex);
            auto* r=route(c,outgen);
            check(r&&r->published,"actual output was published");
            retire(*r,DM_ROUTE_LOST);kick(c);
        }
        resume(*ctx.ptr);
    } catch(...) {
        shutdown(ctx.ptr);sender.join();throw;
    }
    sender.join();check(result==DM_TERMINAL,"send rejected before native SendBuffer");
    release(ctx.ptr,outgen);reclaimed(ctx,outgen);
    std::cout<<"B2-T6: PASS actual opened output, injected retirement before SendBuffer guard\n";
}
}
int main(int argc,char** argv) {
    try {
        dm_api api{};check(dqd_midi_get_api(DM_VERSION,sizeof(api),&api)==DM_OK&&api.flags==1,"test-only table");
        callback_model();
        std::cout<<"B2-T7: PASS late generation and expired weak core (modeled error/callback)\n";
        test_partial_start=true;dm_context* failed=nullptr;dm_error e{};
        check(create(&failed,&e)!=DM_OK&&!failed,"partial start fails");
        check(e.domain==DM_DOMAIN_HRESULT&&e.code==E_ACCESSDENIED,"injected startup HRESULT preserved");
        {
            Context ctx;
            std::cout<<"B2-T1: PASS injected partial start and fresh actual watcher create\n";
            if(argc==2)actual_pending(ctx,argv[1]);
            else std::cout<<"B2-T6: UNEXERCISED (no explicitly selected virtual fixture)\n";
            ctx.verify_shutdown();
        }
        std::cout<<"native fault tests PASS; assertions="<<assertions<<"; provider-held tickets at exit="<<tickets.load()<<"\n";
        return 0;
    } catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<'\n';return 1;}
}
