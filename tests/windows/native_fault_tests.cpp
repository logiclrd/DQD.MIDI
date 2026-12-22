// Separate test-only build of the real backend. Never installed/copied to consumer.
#define DM_WINDOWS_TEST_ONLY
#include "../../native/windows/backend.cpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <mmsystem.h>

namespace {
// Diagnostic only, never catches or suppresses the exception. Avoid iostream
// locks in the failing thread; print its native code, PC and module-relative
// location before returning to the OS exception dispatcher.
void crash_line(const char* buffer,int length) noexcept {
    if(length<=0)return;
    DWORD written=0;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE),buffer,
        static_cast<DWORD>(std::min(length,1023)),&written,nullptr);
}
void crash_address(const char* label,ULONG_PTR address) noexcept {
    MEMORY_BASIC_INFORMATION info{};
    char module[MAX_PATH]{},line[1024]{};
    ULONG_PTR base=0;
    if(address&&VirtualQuery(reinterpret_cast<const void*>(address),&info,sizeof(info))) {
        base=reinterpret_cast<ULONG_PTR>(info.AllocationBase);
        if(info.Type==MEM_IMAGE)GetModuleFileNameA(static_cast<HMODULE>(info.AllocationBase),module,MAX_PATH);
    }
    crash_line(line,std::snprintf(line,sizeof(line),"%s address=0x%llx module=%s base=0x%llx RVA=0x%llx\n",
        label,static_cast<unsigned long long>(address),module[0]?module:"(unknown)",
        static_cast<unsigned long long>(base),static_cast<unsigned long long>(address-base)));
}
LONG WINAPI trace_access_violation(EXCEPTION_POINTERS* fault) noexcept {
    const auto& record=*fault->ExceptionRecord;
    if(record.ExceptionCode!=EXCEPTION_ACCESS_VIOLATION&&record.ExceptionCode!=EXCEPTION_ILLEGAL_INSTRUCTION&&
        record.ExceptionCode!=EXCEPTION_STACK_OVERFLOW&&record.ExceptionCode!=EXCEPTION_IN_PAGE_ERROR)
        return EXCEPTION_CONTINUE_SEARCH;
    // Guard against a diagnostic fault or concurrent exceptions. The original
    // exception still propagates in every case, including failed diagnostics.
    static std::atomic_flag active=ATOMIC_FLAG_INIT;
    if(active.test_and_set())return EXCEPTION_CONTINUE_SEARCH;
    char line[1024]{};
    crash_line(line,std::snprintf(line,sizeof(line),
        "Native first-chance fault code=0x%08lx thread=%lu parameters=%lu access=0x%llx target=0x%llx\n",
        record.ExceptionCode,GetCurrentThreadId(),record.NumberParameters,
        static_cast<unsigned long long>(record.NumberParameters>0?record.ExceptionInformation[0]:0),
        static_cast<unsigned long long>(record.NumberParameters>1?record.ExceptionInformation[1]:0)));
    crash_address("fault PC",reinterpret_cast<ULONG_PTR>(record.ExceptionAddress));
#if defined(_M_ARM64)
    crash_address("ARM64 LR",fault->ContextRecord->Lr);
#endif
    active.clear();
    return EXCEPTION_CONTINUE_SEARCH;
}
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
        std::cout<<"Native fault checkpoint: request shutdown and join owner\n";
        shutdown(ptr);ptr->worker.join();
        std::cout<<"Native fault checkpoint: owner joined\n";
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
// The desktop consumer observed each isolated fixture creation and saved
// the exact current input/output IDs; no display-name or ordinal association.
struct FixtureIds {std::wstring input,output;};
std::wstring wide_id(const std::string& value) {
    check(!value.empty()&&value.size()<DM_TEXT,"nonempty bounded fixture ID");
    const int length=static_cast<int>(value.size());
    const int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),length,nullptr,0);
    check(n>0,"valid UTF-8 fixture ID");
    std::wstring result(static_cast<size_t>(n),L'\0');
    check(MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),length,result.data(),n)==n,"convert fixture ID");
    return result;
}
FixtureIds load_fixture_ids(const char* path) {
    std::ifstream file(path);
    std::string input,output,extra;
    check(bool(std::getline(file,input))&&bool(std::getline(file,output))&&!std::getline(file,extra),"exactly two fixture ID lines from successful consumer suite");
    check(input!=output,"distinct directional fixture IDs");
    return {wide_id(input),wide_id(output)};
}
dm_endpoint select_id(Context& context,std::wstring_view exact,unsigned direction) {
    auto& c=context.core();std::lock_guard lock(c.mutex);
    auto* identity=find_id(c,direction,exact);
    check(identity!=nullptr,"exact chosen directional WinRT ID still present");
    auto* observation=observed(c,identity->key,direction);
    check(observation!=nullptr,"selected fixture enabled and observed");
    return observation->info;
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
    // Passing null projected arguments is deliberate: any native method call
    // in these expired/sealed paths would fault, rather than merely reject data.
    DeviceWatcher null_watcher{nullptr};
    t->access.seal();
    stopped_callback(t,DM_INPUT,c->epoch,null_watcher);
    auto expired=ticket(c);
    auto completion=std::make_shared<Completion>(c);
    c.reset();receive_callback(t,generation,null_event);
    stopped_callback(expired,DM_INPUT,0,null_watcher);
    completion->callback();
    check(expired->core.expired()&&completion->t->core.expired(),"expired Stopped/completion callbacks are native-free");
    check(t->core.expired(),"late delegate does not pin context state");
    t.reset();
}
void actual_observer_recovery(Context& ctx){
    auto& c=ctx.core();uint64_t epoch;uint64_t old_presence=0;
    auto old_ticket=ticket(ctx.ptr->state);
    std::cout<<"Native fault checkpoint: request unexpected input watcher Stop\n";
    {
        std::lock_guard lock(c.mutex);epoch=c.epoch;
        for(auto& o:c.observed)if(o.key){old_presence=o.info.presence;break;}
        ctx.ptr->test_stop_direction=DM_INPUT;kick(c);
    }
    until(*ctx.ptr,[&]{return !c.valid;},"actual unexpected Stopped did not invalidate");
    dm_error e{};dm_snapshot snap{};std::array<dm_endpoint,DM_MAX_ENDPOINTS> endpoints{};
    check(snapshot(ctx.ptr,&snap,endpoints.data(),DM_MAX_ENDPOINTS,&e)==DM_OK&&!snap.valid&&!snap.count&&e.domain,"nonauthoritative inventory diagnostic without active route");
    std::cout<<"Native fault checkpoint: unexpected stop observed; refresh owner\n";
    {
        std::lock_guard lock(c.mutex);
        ctx.ptr->test_activation_fault={BootstrapStage::EnumerationFactory,CO_E_SERVER_STOPPING,1};
    }
    check(refresh(ctx.ptr,&e)==DM_OK,"explicit reobserver");
    check(ctx.ptr->test_activation.injected==1&&ctx.ptr->test_activation.retries>=1&&
        ctx.ptr->test_activation.watch_starts==2,"explicit observer recovery tolerates one injected infrastructure failure");
    std::cout<<"Native fault checkpoint: reobserver returned\n";
    check(snapshot(ctx.ptr,&snap,endpoints.data(),DM_MAX_ENDPOINTS,&e)==DM_OK&&snap.valid,"authoritative reobserver");
    {
        std::lock_guard lock(c.mutex);
        check(c.epoch!=epoch&&!presence(c,old_presence),"fresh epoch/presence after actual stop");
    }
    enumerated_callback(old_ticket,DM_INPUT,epoch); // old callback modeled
    {
        std::lock_guard lock(c.mutex);check(c.valid&&c.ready,"old watcher callback cannot invalidate new observation");
    }
    dm_change change_record{};
    check(get_change(ctx.ptr,&change_record)==DM_OK&&change_record.kind==DM_INVALIDATED,"sticky invalidation retained during recovery");
    check(get_change(ctx.ptr,&change_record)==DM_OK&&change_record.kind==DM_RECOVERED,"recovery revision queued");
    std::cout<<"B2-T8: PASS actual unexpected watcher Stop, diagnostic, explicit reobserver, modeled old epoch\n";
}
unsigned attempts(const TestActivationTrace& trace,BootstrapStage stage){
    return trace.attempts[static_cast<size_t>(stage)];
}
void check_preflight_failure(HRESULT hr,unsigned failures,unsigned retries,const char* why){
    test_next_activation_fault={BootstrapStage::InputFactory,hr,failures};
    dm_context* failed=nullptr;dm_error error{};
    auto status=create(&failed,&error);
    if(failed)destroy(failed);
    check(status==DM_FAILED&&!failed,why);
    check(error.domain==DM_DOMAIN_HRESULT&&error.code==hr,"exact HRESULT on bootstrap failure");
    check(std::string_view(reinterpret_cast<const char*>(error.text),error.length).starts_with("RoGetActivationFactory(MidiInPort)"),
        "failure identifies actual stage");
    check(test_failed_activation.injected==retries+1&&test_failed_activation.retries==retries&&
        attempts(test_failed_activation,BootstrapStage::InputFactory)==retries+1,"exact bounded attempt count");
    check(test_failed_activation.watch_starts==0&&!attempts(test_failed_activation,BootstrapStage::InputSelector),
        "no selector/registered watcher after failed preflight");
    check(test_failed_startup.worker_finished&&test_failed_startup.watchers_released&&!test_failed_startup.cleanup_error.domain,
        "failed bootstrap leaves no owner or watcher");
}
void activation_recovery_tests(){
    // Fault injection only at the exact pre-watcher operation boundary. Real
    // factories, selectors and watchers run on the succeeding attempt.
    {
        test_next_activation_fault={BootstrapStage::InputFactory,CO_E_SERVER_STOPPING,2};
        Context ctx;
        const auto& trace=ctx.ptr->test_activation;
        check(trace.injected==2&&trace.retries>=2&&trace.retries<=ActivationBackoffMs.size()&&
            attempts(trace,BootstrapStage::InputFactory)>=3&&trace.watch_starts==2,"factory recovers then starts exactly two watchers");
        ctx.verify_shutdown();
    }
    {
        test_next_activation_fault={BootstrapStage::OutputSelector,CO_E_SERVER_STOPPING,1};
        Context ctx;
        const auto& trace=ctx.ptr->test_activation;
        check(trace.injected==1&&trace.retries>=1&&attempts(trace,BootstrapStage::OutputFactory)>=2&&
            attempts(trace,BootstrapStage::OutputSelector)>=2&&trace.watch_starts==2,"selector retry repeats affected factory acquisition");
        ctx.verify_shutdown();
    }
    check_preflight_failure(CO_E_SERVER_STOPPING,7,6,"persistent transient failure is bounded");
    check(test_failed_activation.wait_ms==1575,"exact total scheduled retry wait");
    check_preflight_failure(E_ACCESSDENIED,1,0,"access denied fails immediately");
    check_preflight_failure(REGDB_E_CLASSNOTREG,1,0,"class unavailable fails immediately");
    // The very same HRESULT after native watcher startup must NOT repeat
    // bootstrap or register/start again. Normal partial-start cleanup applies.
    test_partial_start=CO_E_SERVER_STOPPING;
    dm_context* failed=nullptr;dm_error error{};
    auto status=create(&failed,&error);
    if(failed)destroy(failed);
    check(status==DM_FAILED&&!failed&&error.domain==DM_DOMAIN_HRESULT&&error.code==CO_E_SERVER_STOPPING,
        "server stopping after Start is not retried");
    check(test_failed_activation.watch_starts==1&&test_failed_startup.input_stop_ack&&
        test_failed_startup.worker_finished&&test_failed_startup.watchers_released&&!test_failed_startup.cleanup_error.domain,
        "one actual watcher start, normal cleanup");
    std::cout<<"B2-R1: PASS injected factory/selector recovery, exact bounded exhaustion, nontransient and post-Start failures\n";
}
void activation_backoff_shutdown(){
    Context ctx;auto& c=ctx.core();
    {
        std::lock_guard lock(c.mutex);
        ctx.ptr->test_activation_fault={BootstrapStage::InputFactory,CO_E_SERVER_STOPPING,7};
        c.test_activation_pause=true;
        lose(c,local_error(DM_HISTORY,"injected observation loss before Refresh"));
    }
    dm_status status=DM_FAILED;dm_error error{};
    std::thread caller([&]{status=refresh(ctx.ptr,&error);});
    try{
        until(*ctx.ptr,[&]{return c.test_activation_reached;},"bootstrap retry wait reached");
        {std::lock_guard lock(c.mutex);check(!c.ready,"no authoritative inventory while retrying");}
        shutdown(ctx.ptr);
    }catch(...){shutdown(ctx.ptr);caller.join();throw;}
    caller.join();ctx.ptr->worker.join();
    check(status==DM_CLOSED,"shutdown interrupts refresh backoff");
    check(ctx.ptr->test_activation.injected==1&&ctx.ptr->test_activation.watch_starts==0&&
        c.worker_finished&&!ctx.ptr->watchers[0].object&&!ctx.ptr->watchers[1].object&&
        !c.cleanup_error.domain,"no reattempt/new watcher after canceled backoff, owner joined");
    std::cout<<"B2-R2: PASS shutdown interrupts injected refresh bootstrap backoff\n";
}
void actual_fault(Context& ctx,const dm_endpoint& selected,TestOpenFault fault) {
    auto& c=ctx.core();
    {std::lock_guard lock(c.mutex);ctx.ptr->test_open_fault=fault;}
    auto gen=begin_selected(ctx,selected);
    until(*ctx.ptr,[&]{auto* r=route(c,gen);return r&&r->terminal.reason;},"injected native result failure not recorded");
    dm_error e{};check(publish(ctx.ptr,gen,&e)==DM_FAILED&&e.domain,"injected candidate result rejects publish");
    dm_terminal t{};check(terminal(ctx.ptr,gen,&t)==DM_EMPTY,"unpublished candidate exposes no terminal");
    if(fault==TestOpenFault::Error)check(e.domain==DM_DOMAIN_HRESULT&&e.code==E_ACCESSDENIED,"injected native HRESULT");
    else check(e.domain==DM_DOMAIN_ABI,"injected local null/mismatch diagnostic");
    cancel(ctx.ptr,gen);reclaimed(ctx,gen);
}
bool fixture_name(std::string_view label,std::string_view name) {
    if(label==name)return true;
    if(label.size()<=name.size()+3||!label.starts_with(name)||label.substr(name.size(),2)!=" ["||label.back()!=']')return false;
    const auto digits=label.substr(name.size()+2,label.size()-name.size()-3);
    return std::all_of(digits.begin(),digits.end(),[](char d){return d>='0'&&d<='9';});
}
struct WinmmSender {
    HMIDIOUT output=nullptr;
    explicit WinmmSender(const std::string& name){
        unsigned count=0,index=0;
        for(unsigned i=0;i<midiOutGetNumDevs();i++){
            MIDIOUTCAPSA caps{};check(midiOutGetDevCapsA(i,&caps,sizeof(caps))==MMSYSERR_NOERROR,"WinMM peer caps");
            if(fixture_name(caps.szPname,name)){++count;index=i;}
        }
        check(count==1,"WinMM sender fixture unique");
        check(midiOutOpen(&output,index,0,0,CALLBACK_NULL)==MMSYSERR_NOERROR,"WinMM sender open");
    }
    ~WinmmSender(){if(output)midiOutClose(output);}
};
void actual_receive_close(Context& ctx,const std::string& name,const FixtureIds& ids){
    auto& c=ctx.core();auto selected=select_id(ctx,ids.input,DM_INPUT);auto gen=begin_selected(ctx,selected);
    publish_selected(ctx,gen);
    WinmmSender source(name);
    {std::lock_guard lock(c.mutex);c.test_receive_pause=true;c.test_receive_reached=false;c.test_receive_draining=false;}
    MMRESULT result=MMSYSERR_ERROR;
    std::thread sender([&]{result=midiOutShortMsg(source.output,0x34c0);});
    try{
        until(*ctx.ptr,[&]{return c.test_receive_reached;},"actual MIDI callback did not reach barrier");
        dm_terminal t{};close_route(ctx.ptr,gen,&t);check(t.reason==DM_CLOSE,"logical close while real callback paused");
        dm_message b{};check(read(ctx.ptr,gen,&b)==DM_TERMINAL,"read fenced before revocation");
        release(ctx.ptr,gen);
        until(*ctx.ptr,[&]{return c.test_receive_draining;},"owner did not defer native close");
        {
            std::lock_guard lock(c.mutex);
            check(route(c,gen)!=nullptr,"admitted callback prevents physical reclamation");
        }
        dm_error e{};check(refresh(ctx.ptr,&e)==DM_OK,"owner services independent refresh during deferred close");
    }catch(...){
        {std::lock_guard lock(c.mutex);c.test_receive_pause=false;c.cv.notify_all();}
        sender.join();throw;
    }
    {std::lock_guard lock(c.mutex);c.test_receive_pause=false;c.cv.notify_all();}
    sender.join();check(result==MMSYSERR_NOERROR,"WinMM peer accepted callback stimulus");
    reclaimed(ctx,gen);
    auto fresh=begin_selected(ctx,selected);publish_selected(ctx,fresh);
    dm_message b{};check(read(ctx.ptr,fresh,&b)==DM_EMPTY,"old callback not delivered to fresh generation");
    release(ctx.ptr,fresh);reclaimed(ctx,fresh);
    std::cout<<"B2-T7: PASS actual virtual receive callback paused across logical close, native drain, independent owner refresh, generation reclaimed\n";
}
void actual_receive_shutdown(const std::string& name,const FixtureIds& ids){
    Context ctx;
    auto& c=ctx.core();auto gen=begin_selected(ctx,select_id(ctx,ids.input,DM_INPUT));
    publish_selected(ctx,gen);
    WinmmSender source(name);
    {std::lock_guard lock(c.mutex);c.test_receive_pause=true;}
    MMRESULT result=MMSYSERR_ERROR;
    std::thread sender([&]{result=midiOutShortMsg(source.output,0x34c0);});
    try {
        until(*ctx.ptr,[&]{return c.test_receive_reached;},"receive shutdown barrier");
        shutdown(ctx.ptr);
        until(*ctx.ptr,[&]{return c.test_receive_draining;},"shutdown deferred for admitted receive");
        {std::lock_guard lock(c.mutex);check(!c.worker_finished,"shutdown cannot finish while native receive is admitted");}
    }catch(...){
        {std::lock_guard lock(c.mutex);c.test_receive_pause=false;c.cv.notify_all();}
        sender.join();throw;
    }
    {std::lock_guard lock(c.mutex);c.test_receive_pause=false;c.cv.notify_all();}
    sender.join();check(result==MMSYSERR_NOERROR,"WinMM stimulus for shutdown");
    ctx.verify_shutdown();
    std::cout<<"B2-T7: PASS real receive admitted during shutdown, owner drains before apartment teardown\n";
}
void actual_stop_drain(){
    Context ctx;auto& c=ctx.core();
    {std::lock_guard lock(c.mutex);c.test_stop_pause=true;}
    shutdown(ctx.ptr);
    try{
        until(*ctx.ptr,[&]{return c.test_stop_reached&&c.test_stop_draining;},"actual Stopped callback drain barrier");
        {std::lock_guard lock(c.mutex);check(!c.worker_finished&&c.stop_ack[0]&&c.stop_ack[1],"Stopped ack does not imply argument access drained");}
    }catch(...){
        {std::lock_guard lock(c.mutex);c.test_stop_pause=false;c.cv.notify_all();}
        throw;
    }
    {std::lock_guard lock(c.mutex);c.test_stop_pause=false;c.cv.notify_all();}
    ctx.verify_shutdown();
    std::cout<<"B2-T7: PASS actual Stopped acknowledgment precedes native access drain\n";
}

// A controlled projected operation, not an OS MIDI FromIdAsync timeout.
// This verifies transfer of exclusive operation ownership and MTA continuity
// across release of the original apartment even without a virtual fixture.
IAsyncOperation<MidiInPort> delayed_model(HANDLE ready){
    co_await winrt::resume_on_signal(ready);
    co_return MidiInPort{nullptr};
}
void late_cleanup_model(){
    winrt::handle ready{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    check(bool(ready),"create late operation barrier");
    auto before=test_late_cleaned.load();
    {
        Apartment issuing;
        check(SUCCEEDED(issuing.result),"initialize original test MTA");
        auto core=std::shared_ptr<Core>(new Core);
        auto completion=std::make_shared<Completion>(core);
        auto op=delayed_model(ready.get());
        op.Completed([p=completion](auto const&,auto) noexcept {p->callback();});
        check(transfer_late(op,completion)&&!op,"handoff exclusive operation ownership to other MTA");
        core.reset();
        check(completion->t->core.expired(),"late owner does not retain Core");
    }
    check(test_late_workers.load()==1&&test_late_cleaned.load()==before,"late owner remains while issuing MTA is gone and result is pending");
    check(SetEvent(ready.get())!=FALSE,"allow controlled operation completion");
    const auto deadline=Clock::now()+std::chrono::seconds(20);
    while(test_late_workers.load()&&Clock::now()<deadline)std::this_thread::sleep_for(PendingPoll);
    check(!test_late_workers.load()&&test_late_cleaned.load()==before+1,"late result consumed and separate MTA released");
    std::cout<<"B2-T6: PASS modeled delayed operation, MTA handoff and eventual cleanup\n";
}
void actual_pending(Context& ctx,const FixtureIds& ids) {
    auto& c=ctx.core();auto selected=select_id(ctx,ids.input,DM_INPUT);
    actual_fault(ctx,selected,TestOpenFault::NullResult);
    actual_fault(ctx,selected,TestOpenFault::Mismatch);
    actual_fault(ctx,selected,TestOpenFault::Error);
    std::cout<<"B2-T6: PASS injected null/mismatch/HRESULT at real native result validation\n";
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
    auto replacement=select_id(ctx,ids.input,DM_INPUT);
    gen=begin_selected(ctx,replacement);publish_selected(ctx,gen);
    dm_terminal t{};close_route(ctx.ptr,gen,&t);check(t.reason==DM_CLOSE,"fresh candidate closes");
    release(ctx.ptr,gen);reclaimed(ctx,gen);
    std::cout<<"B2-T6: PASS injected loss/reappearance across actual native result boundary, explicit reopen\n";

    // Output is explicitly identified fixture. Inject observed retirement before
    // actual SendBuffer guard; no traffic should be emitted.
    auto output=select_id(ctx,ids.output,DM_OUTPUT);auto outgen=begin_selected(ctx,output);publish_selected(ctx,outgen);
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
    // CTest pipes stdout: without flushing, a crash could discard all evidence
    // of which test phase completed. Only the test/command thread emits traces.
    std::cout<<std::unitbuf;
    std::cerr<<std::unitbuf;
    // Preserve fault address diagnostics even where WER is disabled on CI.
    // First-chance reports alone are not failures; CTest still checks exit.
    const auto exception_handler=AddVectoredExceptionHandler(1,trace_access_violation);
    try {
        check(exception_handler!=nullptr,"native diagnostic exception observer installed");
        std::cout<<"Native fault checkpoint: begin test process\n";
        check(argc==1||argc==3,"usage: windows_native_fault_tests [fixture-name exact-id-file]");
        dm_api api{};check(dqd_midi_get_api(DM_VERSION,sizeof(api),&api)==DM_OK&&api.flags==1,"test-only table");
        callback_model();
        late_cleanup_model();
        std::cout<<"B2-T7: PASS late generation and expired weak core (modeled error/callback)\n";
        std::cout<<"Native fault checkpoint: inject partial watcher startup failure\n";
        test_partial_start=E_ACCESSDENIED;dm_context* failed=nullptr;dm_error e{};
        check(create(&failed,&e)!=DM_OK&&!failed,"partial start fails");
        std::cout<<"Native fault checkpoint: partial startup failure returned\n";
        check(e.domain==DM_DOMAIN_HRESULT&&e.code==E_ACCESSDENIED,"injected startup HRESULT preserved");
        const auto& cleanup=test_failed_startup;
        std::cout<<"Partial-start cleanup: bootstrap and first watcher start ms="<<cleanup.input_start_ms
            <<"; cleanup ms="<<cleanup.cleanup_ms<<"; input Stopped ack="<<cleanup.input_stop_ack
            <<"; owner joined="<<cleanup.worker_finished<<"; watchers released="<<cleanup.watchers_released
            <<"; cleanup error domain="<<cleanup.cleanup_error.domain<<"; code="<<cleanup.cleanup_error.code<<'\n';
        if(cleanup.cleanup_error.domain)std::cerr<<"Partial-start cleanup error: "
            <<std::string(reinterpret_cast<const char*>(cleanup.cleanup_error.text),cleanup.cleanup_error.length)<<'\n';
        check(cleanup.worker_finished&&cleanup.watchers_released,"failed startup owner joined and watchers released");
        check(cleanup.input_stop_ack&&!cleanup.cleanup_error.domain,"failed startup actual Stopped acknowledgment and no cleanup error");
        {
            std::cout<<"Native fault checkpoint: create ordinary context\n";
            Context ctx;
            std::cout<<"Native fault checkpoint: ordinary context created\n";
            actual_observer_recovery(ctx);
            std::cout<<"B2-T1: PASS injected partial start and fresh actual watcher create\n";
            if(argc==3){
                const auto ids=load_fixture_ids(argv[2]);
                actual_receive_close(ctx,argv[1],ids);
                actual_receive_shutdown(argv[1],ids);
                actual_pending(ctx,ids);
                // A separate context has the real fixture name, not the injected replacement label.
                Context pending;
                arm(*pending.ptr,TestPhase::AfterIssue);
                auto g=begin_selected(pending,select_id(pending,ids.input,DM_INPUT));
                wait_barrier(*pending.ptr);
                dm_error pending_error{};check(publish(pending.ptr,g,&pending_error)==DM_PENDING,"not publishable while native issue paused");
                pending.verify_shutdown(); // stop releases test barrier and cancels/reclaims
                std::cout<<"B2-T6: PASS shutdown after actual async issue before publication (OS may already have completed)\n";
            }
            else std::cout<<"B2-T6: UNEXERCISED (no explicitly selected virtual fixture)\n";
            ctx.verify_shutdown();
            std::cout<<"Native fault checkpoint: destroy joined context\n";
        }
        activation_recovery_tests();
        activation_backoff_shutdown();
        actual_stop_drain();
        // Exercise the last-owner teardown/recreate boundary repeatedly on
        // the native-only caller, without relying on a .NET caller COM apartment
        // or keeping an MTA anchor alive between independent sessions.
        for(unsigned i=0;i<8;++i){
            std::cout<<"Native fault checkpoint: standalone owner recreation "<<i+1<<"/8\n";
            Context standalone;
            standalone.verify_shutdown();
        }
        std::cout<<"B2-T7: PASS eight standalone owner teardown/recreate cycles\n";
        std::cout<<"native fault tests PASS; assertions="<<assertions<<"; provider-held tickets at exit="<<tickets.load()<<"\n";
        return 0;
    } catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<'\n';return 1;}
}
