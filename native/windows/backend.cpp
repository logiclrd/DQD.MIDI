// The DLL image is pinned before any delegate crosses the native ABI.
// Callback closures hold only a bounded ticket, weak core and immutable epoch/
// generation. WinRT may keep a reference after revocation; no raw slot pointers.
#include "state.hpp"
#include <windows.h>
#include <roapi.h>
#include <windows.devices.enumeration.h>
#include <windows.devices.midi.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Devices.Midi.h>
#include <winrt/Windows.Storage.Streams.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <optional>
#include <list>
#include <future>
#include <utility>

using namespace dm_windows;
using namespace winrt;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Devices::Enumeration;
using namespace winrt::Windows::Devices::Midi;
using namespace winrt::Windows::Storage::Streams;
namespace {
using Clock=std::chrono::steady_clock;
static_assert(uint32_t(CO_E_SERVER_STOPPING)==ServerStopping);
enum class BootstrapStage { InputFactory, InputSelector, OutputFactory, OutputSelector, EnumerationFactory, Count };
const char* bootstrap_stage(BootstrapStage stage) noexcept {
    switch(stage){
        case BootstrapStage::InputFactory:return "RoGetActivationFactory(MidiInPort)";
        case BootstrapStage::InputSelector:return "MidiInPort.GetDeviceSelector";
        case BootstrapStage::OutputFactory:return "RoGetActivationFactory(MidiOutPort)";
        case BootstrapStage::OutputSelector:return "MidiOutPort.GetDeviceSelector";
        case BootstrapStage::EnumerationFactory:return "RoGetActivationFactory(DeviceInformation)";
        default:return "watcher infrastructure";
    }
}
#ifdef DM_WINDOWS_TEST_ONLY
enum class TestPhase { None, BeforeIssue, AfterIssue, BeforeReady, BeforeSend };
std::atomic<HRESULT> test_partial_start{S_OK};
struct TestActivationFault {
    BootstrapStage stage=BootstrapStage::Count;
    HRESULT error=S_OK;
    unsigned remaining=0;
};
struct TestActivationTrace {
    std::array<unsigned,static_cast<size_t>(BootstrapStage::Count)> attempts{};
    unsigned injected=0,retries=0,wait_ms=0,watch_starts=0;
};
thread_local TestActivationFault test_next_activation_fault;
thread_local TestActivationTrace test_failed_activation;
// Only populated by the create() caller after joining a failed startup owner.
// The test must verify cleanup independently of the preserved first HRESULT.
struct TestStartupCleanup {
    dm_error cleanup_error{};
    bool worker_finished=false,watchers_released=false,input_stop_ack=false;
    long long input_start_ms=0,cleanup_ms=0;
};
void test_owner_checkpoint(const char* phase) noexcept {
    std::fprintf(stderr,"Native owner thread %lu: %s\n",GetCurrentThreadId(),phase);
    std::fflush(stderr);
}
thread_local TestStartupCleanup test_failed_startup;
enum class TestOpenFault { None, NullResult, Mismatch, Error };
struct TestControl {
    TestPhase phase=TestPhase::None;
    bool reached=false, released=false;
};
#endif

constexpr auto StartTimeout=std::chrono::seconds(20);
constexpr auto StopTimeout=std::chrono::seconds(10);
constexpr auto CancelTimeout=std::chrono::seconds(10);
constexpr auto PendingPoll=std::chrono::milliseconds(25);

// Count provider-held closures too. Never retain a large Core through weak_ptr
// allocation (Core is allocated separately from the control block).
constexpr unsigned TicketCapacity=4096;
std::atomic<unsigned> tickets{0};
struct Ticket {
    std::weak_ptr<Core> core;
    NativeAccessGate access;
    explicit Ticket(const std::shared_ptr<Core>& c):core(c) {
        auto n=tickets.fetch_add(1,std::memory_order_relaxed);
        if(n>=TicketCapacity){tickets.fetch_sub(1,std::memory_order_relaxed);throw std::bad_alloc();}
    }
    ~Ticket(){tickets.fetch_sub(1,std::memory_order_relaxed);}
};
using TicketPtr=std::shared_ptr<Ticket>;
TicketPtr ticket(const std::shared_ptr<Core>& c){return std::make_shared<Ticket>(c);}
dm_error hr_error(HRESULT hr,const char* operation) noexcept {
    dm_error e=local_error(DM_FAILED,operation);e.domain=DM_DOMAIN_HRESULT;e.code=static_cast<int32_t>(hr);
    try {
        if(e.length+2<=DM_TEXT){e.text[e.length++]=':';e.text[e.length++]=' ';}
        auto s=hresult_error(hr).message();utf8(e.text,e.length,std::wstring_view(s));
    } catch(...) {}
    return e;
}
dm_error caught(const char* operation) noexcept {
    try {throw;}
    catch(const hresult_error& ex){return hr_error(static_cast<HRESULT>(ex.code()),operation);}
    catch(const dm_error& e){return e;}
    catch(const std::bad_alloc&){return local_error(DM_CAPACITY,operation);}
    catch(...){return local_error(DM_FAILED,operation);}
}
dm_error win32_error(DWORD code,const char* op) noexcept {
    auto e=local_error(DM_FAILED,op);e.domain=DM_DOMAIN_WIN32;e.code=code;return e;
}
bool pin(dm_error& e) noexcept {
    static std::mutex mutex;
    static bool pinned=false;
    std::lock_guard lock(mutex);
    if(pinned)return true;
    HMODULE module=nullptr;
    // Static storage address in this image; pin irrevocably before registration.
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCWSTR>(&tickets),&module)) {
        e=win32_error(GetLastError(),"pin native callback code");return false;
    }
    pinned=true;return true;
}
struct Apartment {
    HRESULT result=RoInitialize(RO_INIT_MULTITHREADED);
    ~Apartment(){if(SUCCEEDED(result))RoUninitialize();}
};
// Static class helpers in C++/WinRT use a module-global activation factory
// cache. Its pointers can outlive the last COM apartment (this DLL is not a
// COM server and intentionally stays mapped). Get exact statics/factory
// interfaces via RoGetActivationFactory instead, and own these references only
// for the lifetime of this worker apartment. No implicit COM initialization,
// shared cache-clear race, or retained MTA usage cookie.
struct OwnerFactories {
    IMidiInPortStatics input{nullptr};
    IMidiOutPortStatics output{nullptr};
    IDeviceInformationStatics2 enumeration{nullptr};
    IBufferFactory buffer{nullptr};
    template<class Class,class Interface> static Interface const& get(Interface& instance) {
        if(!instance){
            hstring name{name_of<Class>()};
            Interface factory{nullptr};
            check_hresult(::RoGetActivationFactory(reinterpret_cast<HSTRING>(get_abi(name)),
                guid_of<Interface>(),put_abi(factory)));
            if(!factory)throw local_error(DM_FAILED,"RoGetActivationFactory returned null");
            instance=std::move(factory);
        }
        return instance;
    }
    auto const& in(){return get<MidiInPort>(input);}
    auto const& out(){return get<MidiOutPort>(output);}
    auto const& info(){return get<DeviceInformation>(enumeration);}
    auto const& buffers(){return get<Buffer>(buffer);}
};
struct Ingress {
    TicketPtr t;
    unsigned dir;
    uint64_t epoch;
    bool active=false;
    Ingress(const TicketPtr& x,unsigned d,uint64_t e):t(x),dir(d),epoch(e) {
        if(auto c=t->core.lock()){std::lock_guard lock(c->mutex);active=enter(*c,dir,epoch);}
    }
    ~Ingress(){if(active)if(auto c=t->core.lock()){std::lock_guard lock(c->mutex);leave(*c,dir,epoch);}}
    template<class F> void apply(F&& f) {
        if(auto c=t->core.lock()){
            std::lock_guard lock(c->mutex);
            if(active&&current(*c,dir,epoch))f(*c);
        }
    }
    void fail(dm_error e) noexcept {
        if(auto c=t->core.lock()){
            std::lock_guard lock(c->mutex);
            if(epoch==c->epoch&&!c->stopped&&c->valid)lose(*c,e);
        }
    }
};
void add_callback(const TicketPtr& t,unsigned dir,uint64_t epoch,DeviceInformation const& info) noexcept {
    NativeAccess access(t->access);if(!access)return;
    Ingress g(t,dir,epoch);if(!g.active)return;
    try {
        auto id=info.Id();auto name=info.Name();bool is_enabled=info.IsEnabled();
        if(id.size()>MaxId||name.size()>MaxId){g.fail(local_error(DM_CAPACITY,"WinRT ID/label too long"));return;}
        std::wstring exact(id.c_str(),id.size());
        g.apply([&](Core& c){added(c,dir,std::move(exact),std::wstring_view(name),is_enabled);});
    } catch(...){g.fail(caught("DeviceWatcher Added"));}
}
void update_callback(const TicketPtr& t,unsigned dir,uint64_t epoch,DeviceInformationUpdate const& item) noexcept {
    NativeAccess access(t->access);if(!access)return;
    Ingress g(t,dir,epoch);if(!g.active)return;
    try {
        auto id=item.Id();auto props=item.Properties();
        bool he=props.HasKey(L"System.Devices.InterfaceEnabled"),enabled=false;
        bool hn=props.HasKey(L"System.ItemNameDisplay");hstring name;
        if(he)enabled=unbox_value<bool>(props.Lookup(L"System.Devices.InterfaceEnabled"));
        if(hn)name=unbox_value<hstring>(props.Lookup(L"System.ItemNameDisplay"));
        g.apply([&](Core& c){updated(c,dir,std::wstring_view(id),he,enabled,hn,std::wstring_view(name));});
    } catch(...){g.fail(caught("DeviceWatcher Updated delta"));}
}
void remove_callback(const TicketPtr& t,unsigned dir,uint64_t epoch,DeviceInformationUpdate const& item) noexcept {
    NativeAccess access(t->access);if(!access)return;
    Ingress g(t,dir,epoch);if(!g.active)return;
    try {
        auto id=item.Id();g.apply([&](Core& c){removed(c,dir,std::wstring_view(id));});
    } catch(...){g.fail(caught("DeviceWatcher Removed"));}
}
void enumerated_callback(const TicketPtr& t,unsigned dir,uint64_t epoch) noexcept {
    NativeAccess access(t->access);if(!access)return;
    Ingress g(t,dir,epoch);if(!g.active)return;
    g.apply([&](Core& c){if(c.enumerated[dir])lose(c,local_error(DM_HISTORY,"Repeated EnumerationCompleted"));
        else c.enumerated[dir]=true;});
}
void stopped_callback(const TicketPtr& t,unsigned dir,uint64_t epoch,DeviceWatcher const& sender) noexcept {
    NativeAccess access(t->access);if(!access)return;
    // Status is queried outside the guard. Unexpected stop fences immediately.
    if(auto c=t->core.lock()){
        std::lock_guard lock(c->mutex);
        if(epoch!=c->epoch)return;
        if(!c->stop_requested[dir]&&!c->stopped)lose(*c,local_error(DM_HISTORY,"Unexpected DeviceWatcher Stopped"));
    } else return;
    dm_error e{};bool ack=false;
    try {
        auto status=sender.Status();ack=status==DeviceWatcherStatus::Stopped||status==DeviceWatcherStatus::Aborted;
        if(status!=DeviceWatcherStatus::Stopped)e=local_error(DM_HISTORY,
            status==DeviceWatcherStatus::Aborted?"DeviceWatcher Aborted":"Unexpected Stopped event status");
    } catch(...){e=caught("DeviceWatcher Stopped status");}
    if(auto c=t->core.lock()){
        std::unique_lock lock(c->mutex);if(epoch!=c->epoch)return;
        c->stop_ack[dir]=ack;
        if(e.domain&&!c->stopped)lose(*c,e);
        kick(*c);
#ifdef DM_WINDOWS_TEST_ONLY
        if(c->test_stop_pause&&c->stop_ack[0]&&c->stop_ack[1]){
            c->test_stop_reached=true;c->cv.notify_all();
            c->cv.wait(lock,[&]{return !c->test_stop_pause;});
        }
#endif
    }
}
struct Watch {
    DeviceWatcher object{nullptr};
    event_token token[5]{};
    std::array<TicketPtr,5> handlers{};
    unsigned registered=0;
    bool started=false;
    void start(const std::shared_ptr<Core>& c,IDeviceInformationStatics2 const& enumeration,
        hstring const& selector,unsigned dir,uint64_t epoch) {
        auto properties=single_threaded_vector<hstring>({L"System.Devices.InterfaceEnabled",L"System.ItemNameDisplay"});
#ifdef DM_WINDOWS_TEST_ONLY
        test_owner_checkpoint(dir==DM_INPUT?"create input watcher":"create output watcher");
#endif
        object=enumeration.CreateWatcher(selector,properties,DeviceInformationKind::DeviceInterface);
        if(!object)throw local_error(DM_FAILED,"CreateWatcher returned null");
#ifdef DM_WINDOWS_TEST_ONLY
        test_owner_checkpoint(dir==DM_INPUT?"register input callbacks":"register output callbacks");
#endif
        handlers[0]=ticket(c);
        token[0]=object.Added([t=handlers[0],dir,epoch](auto const&,DeviceInformation const& a) noexcept {add_callback(t,dir,epoch,a);});++registered;
        handlers[1]=ticket(c);
        token[1]=object.Updated([t=handlers[1],dir,epoch](auto const&,DeviceInformationUpdate const& a) noexcept {update_callback(t,dir,epoch,a);});++registered;
        handlers[2]=ticket(c);
        token[2]=object.Removed([t=handlers[2],dir,epoch](auto const&,DeviceInformationUpdate const& a) noexcept {remove_callback(t,dir,epoch,a);});++registered;
        handlers[3]=ticket(c);
        token[3]=object.EnumerationCompleted([t=handlers[3],dir,epoch](auto const&,auto const&) noexcept {enumerated_callback(t,dir,epoch);});++registered;
        handlers[4]=ticket(c);
        token[4]=object.Stopped([t=handlers[4],dir,epoch](DeviceWatcher const& sender,auto const&) noexcept {stopped_callback(t,dir,epoch,sender);});++registered;
#ifdef DM_WINDOWS_TEST_ONLY
        test_owner_checkpoint(dir==DM_INPUT?"start input watcher":"start output watcher");
#endif
        object.Start();started=true;
#ifdef DM_WINDOWS_TEST_ONLY
        test_owner_checkpoint(dir==DM_INPUT?"input Start returned":"output Start returned");
#endif
    }
    void seal() noexcept {for(auto& t:handlers)if(t)t->access.seal();}
    void drain() noexcept {for(auto& t:handlers)if(t)t->access.drain();}
    dm_error revoke() noexcept {
        dm_error e{};
        if(object) {
            // C++/WinRT's projection revocation is noexcept and can discard the
            // HRESULT. Use the SDK default interface for checked removals.
            auto* abi=reinterpret_cast<ABI::Windows::Devices::Enumeration::IDeviceWatcher*>(get_abi(object));
            HRESULT hr=S_OK;
            for(unsigned i=registered;i;i--) {
                ::EventRegistrationToken tok{token[i-1].value};
                switch(i-1){
                    case 0:hr=abi->remove_Added(tok);break;
                    case 1:hr=abi->remove_Updated(tok);break;
                    case 2:hr=abi->remove_Removed(tok);break;
                    case 3:hr=abi->remove_EnumerationCompleted(tok);break;
                    case 4:hr=abi->remove_Stopped(tok);break;
                }
                if(FAILED(hr)&&!e.domain)e=hr_error(hr,"revoke DeviceWatcher");
            }
        }
        object=nullptr;handlers={};registered=0;started=false;return e;
    }
};
void route_error(const std::shared_ptr<Core>& c,uint64_t gen,dm_error e,uint32_t op) noexcept {
    std::lock_guard lock(c->mutex);
    if(auto* r=route(*c,gen)){retire(*r,error_reason(e,op),e,op);kick(*c);}
}
void receive_callback(const TicketPtr& t,uint64_t gen,MidiMessageReceivedEventArgs const& arg) noexcept {
    int64_t ticks=timestamp(); // first action at entry, not IMidiMessage.Timestamp
    NativeAccess access(t->access);if(!access)return;
    if(auto c=t->core.lock()){
        std::unique_lock lock(c->mutex);auto* r=route(*c,gen);
        if(!r||!r->published||r->terminal.reason||c->stopped)return;
#ifdef DM_WINDOWS_TEST_ONLY
        if(c->test_receive_pause){
            c->test_receive_reached=true;c->cv.notify_all();
            c->cv.wait(lock,[&]{return !c->test_receive_pause;});
        }
#endif
    } else return;
    uint8_t bytes[3]{};uint32_t size=0;dm_error error{};
    try {
        auto message=arg.Message();if(!message)throw local_error(DM_FAILED,"MessageReceived returned null IMidiMessage");
        auto raw=message.RawData();if(!raw)throw local_error(DM_FAILED,"MessageReceived returned null RawData");
        size=raw.Length();
        if(!size||size>raw.Capacity())error=local_error(DM_FAILED,"Invalid MIDI RawData length");
        else {
            auto data=raw.data();
            if(!data)error=local_error(DM_FAILED,"Null MIDI RawData bytes");
            else if(data[0]>=0xf0)return; // unsupported system frame, not a channel value
            else if(size>3||!valid_message(data,size))error=local_error(DM_FAILED,"Malformed MIDI channel frame");
            else std::memcpy(bytes,data,size);
        }
    } catch(...){error=caught("MessageReceived RawData");}
    if(auto c=t->core.lock()){
        std::lock_guard lock(c->mutex);auto* r=route(*c,gen);
        if(!r||!r->published||r->terminal.reason||c->stopped)return;
        if(error.domain||ticks<0){retire(*r,DM_ROUTE_FAILURE,error.domain?error:local_error(DM_FAILED,"QPC receive failure"),DM_OP_RECEIVE);kick(*c);}
        else {
            capture(*c,*r,ticks,bytes,size);
            if(r->terminal.reason)kick(*c);
        }
    }
}
struct Request {
    bool done=false;
    dm_status status=DM_PENDING;
    dm_error error{};
    uint64_t gen=0;
    uint8_t bytes[3]{};
    uint32_t length=0;
};
struct Completion {
    TicketPtr t;
    explicit Completion(const std::shared_ptr<Core>& c):t(ticket(c)){}
    // No native argument accesses in any completion, including after timeout.
    // Status/results/Close belong exclusively to the current operation owner.
    void callback() noexcept {
        if(auto c=t->core.lock()){std::lock_guard lock(c->mutex);kick(*c);}
    }
};
// Only exceptional non-completing operations are transferred here. An
// independent MTA owner exists until the last quarantined operation is done.
// Queue entries retain their existing bounded operation ticket, not Core,
// routes, watchers, factories or managed objects. Completion delegates never
// call GetResults/Close. No permanent worker or MTA usage cookie.
struct LateOpen {
    IAsyncOperation<MidiInPort> input{nullptr};
    IAsyncOperation<IMidiOutPort> output{nullptr};
    std::shared_ptr<Completion> completion;
};
struct LateQueue {std::list<LateOpen> jobs;};
std::mutex late_mutex;
LateQueue* late_queue=nullptr; // owned by the active late-cleanup thread
#ifdef DM_WINDOWS_TEST_ONLY
std::atomic<unsigned> test_late_workers{0},test_late_cleaned{0};
#endif

template<class T> bool clean_late(IAsyncOperation<T>& op) noexcept {
    if(!op)return true;
    winrt::Windows::Foundation::AsyncStatus status;
    try{status=op.Status();}
    catch(const hresult_error& e){
        // A closed operation no longer exposes a native result.
        if(static_cast<HRESULT>(e.code())!=RO_E_CLOSED)return false;
        op=nullptr;return true;
    } catch(...){return false;}
    if(status!=winrt::Windows::Foundation::AsyncStatus::Completed&&status!=winrt::Windows::Foundation::AsyncStatus::Canceled&&status!=winrt::Windows::Foundation::AsyncStatus::Error)return false;
    // Terminal cancellation may still return a successful native port.
    // Consume a successful result exactly once on this MTA, then Close.
    // Any cleanup exception here is exceptional provider behavior: the
    // original context already reported backend failure before transfer.
    if(status==winrt::Windows::Foundation::AsyncStatus::Completed){
        try{auto port=op.GetResults();if(port)port.Close();}catch(...){}
    }
    try{op.Close();}catch(...){}
    op=nullptr;return true;
}
void late_owner(LateQueue* queue) noexcept {
    std::list<LateOpen> work;
    for(;;){
        {
            std::lock_guard lock(late_mutex);
            work.splice(work.end(),queue->jobs);
            if(work.empty()){
                late_queue=nullptr;delete queue;return;
            }
        }
        for(auto i=work.begin();i!=work.end();){
            if(clean_late(i->input)&&clean_late(i->output)){
#ifdef DM_WINDOWS_TEST_ONLY
                ++test_late_cleaned;
#endif
                i=work.erase(i);
            } else ++i;
        }
        if(!work.empty())std::this_thread::sleep_for(PendingPoll);
    }
}
template<class T> bool transfer_late(IAsyncOperation<T>& op,const std::shared_ptr<Completion>& completion) noexcept {
    // The issuing owner remains initialized while the separate owner starts.
    // Both threads are in the process MTA: there is no apartment gap and no
    // transfer across distinct apartments. Allocate before moving the op.
    try {
        std::list<LateOpen> job;
        job.emplace_back();
        job.front().completion=completion;
        std::lock_guard lock(late_mutex);
        if(!late_queue){
            auto queue=std::make_unique<LateQueue>();
            std::promise<HRESULT> ready;
            auto started=ready.get_future();
            std::thread worker([q=queue.get(),ready=std::move(ready)]() mutable {
                {
                    Apartment apartment;
#ifdef DM_WINDOWS_TEST_ONLY
                    if(SUCCEEDED(apartment.result))++test_late_workers;
#endif
                    ready.set_value(apartment.result);
                    if(FAILED(apartment.result))return;
                    late_owner(q);
                } // balance COM only after releasing the final job and result
#ifdef DM_WINDOWS_TEST_ONLY
                --test_late_workers;
#endif
            });
            if(FAILED(started.get())){worker.join();return false;}
            late_queue=queue.release();
            worker.detach();
        }
        if constexpr(std::is_same_v<T,MidiInPort>)job.front().input=std::move(op);
        else job.front().output=std::move(op);
        late_queue->jobs.splice(late_queue->jobs.end(),job);
        return true;
    }catch(...){return false;}
}
struct NativeRoute {
    uint64_t gen=0;
    hstring id;
    IAsyncOperation<MidiInPort> in_op{nullptr};
    IAsyncOperation<IMidiOutPort> out_op{nullptr};
    std::shared_ptr<Completion> completion;
    TicketPtr receive;
    bool cancel_requested=false,registered=false;
    Clock::time_point cancel_deadline{};
    MidiInPort input{nullptr};
    IMidiOutPort output{nullptr};
    event_token token{};
    bool pending() const noexcept {return bool(in_op)||bool(out_op);}
};
}
struct dm_context {
    std::shared_ptr<Core> state{new Core};
    // Native objects and request execution confined to the dedicated owner MTA.
    std::thread worker;
    std::array<Watch,2> watchers{};
    std::array<NativeRoute,DM_MAX_CONNECTIONS> native{};
    std::array<Request*,DM_MAX_CONNECTIONS> sends{};
    Request* refresh_request=nullptr;
#ifdef DM_WINDOWS_TEST_ONLY
    TestControl test;
    TestActivationFault test_activation_fault;
    TestActivationTrace test_activation;
    TestOpenFault test_open_fault=TestOpenFault::None;
    int test_stop_direction=-1;
    HRESULT test_init_result=E_FAIL, test_apartment_result=E_FAIL;
    APTTYPE test_apartment=APTTYPE_CURRENT;
    APTTYPEQUALIFIER test_qualifier=APTTYPEQUALIFIER_NONE;
    long long test_input_start_ms=0,test_start_cleanup_ms=0;
#endif
};
namespace {
#ifdef DM_WINDOWS_TEST_ONLY
void test_barrier(dm_context& ctx,TestPhase phase) noexcept {
    auto& c=*ctx.state;std::unique_lock lock(c.mutex);
    if(ctx.test.phase!=phase)return;
    ctx.test.reached=true;c.cv.notify_all();
    c.cv.wait(lock,[&]{return ctx.test.released||c.stopped;});
    ctx.test.phase=TestPhase::None;c.cv.notify_all();
}
#else
#define test_barrier(ctx,phase) ((void)0)
#endif
void finish(Core& c,Request& r,dm_status status,dm_error e={}) noexcept {
    r.status=status;r.error=e;r.done=true;signal(c);
}
void cleanup_failure(Core& c,dm_error e) noexcept {
    if(!e.domain)return;
    std::lock_guard lock(c.mutex);
    if(!c.cleanup_error.domain)c.cleanup_error=e;
    if(!c.stopped)lose(c,e,DM_BACKEND_FAILURE);
}
void stop_watchers(dm_context& ctx) noexcept {
    auto& c=*ctx.state;
    {std::lock_guard lock(c.mutex);c.stop_requested={true,true};}
    std::array<bool,2> wait{};
    for(unsigned i=0;i<2;++i){
        auto& w=ctx.watchers[i];if(!w.object)continue;
        try {
            auto status=w.object.Status();
            if(status==DeviceWatcherStatus::Started||status==DeviceWatcherStatus::EnumerationCompleted){w.object.Stop();wait[i]=true;}
            else if(status==DeviceWatcherStatus::Stopping||status==DeviceWatcherStatus::Stopped||status==DeviceWatcherStatus::Aborted)
                wait[i]=w.started||status==DeviceWatcherStatus::Stopping;
            else if(status!=DeviceWatcherStatus::Created)cleanup_failure(c,local_error(DM_HISTORY,"Invalid watcher stop status"));
        } catch(...){cleanup_failure(c,caught("DeviceWatcher Stop"));}
    }
    {
        std::unique_lock lock(c.mutex);
        bool done=c.cv.wait_for(lock,StopTimeout,[&]{return (!wait[0]||c.stop_ack[0])&&(!wait[1]||c.stop_ack[1]);});
        if(!done){lock.unlock();cleanup_failure(c,local_error(DM_HISTORY,"DeviceWatcher Stopped timeout"));}
    }
    // Epoch is advanced before revoking tokens, so a late old callback cannot
    // affect subsequent fresh observations. No COM calls under the guard.
    {std::lock_guard lock(c.mutex);++c.epoch;c.ingress={};}
    for(auto& w:ctx.watchers)w.seal();
#ifdef DM_WINDOWS_TEST_ONLY
    {std::lock_guard lock(c.mutex);c.test_stop_draining=true;c.cv.notify_all();}
#endif
    // A Stopped notification may itself still be using native arguments.
    // Never revoke/release these objects or leave the apartment until all
    // admitted argument accesses have finished, including on timeout.
    for(auto& w:ctx.watchers)w.drain();
    for(auto& w:ctx.watchers)cleanup_failure(c,w.revoke());
}
// Retry only statics acquisition and read-only device selectors BEFORE either
// watcher is constructed, registered or started. No caller can select/open
// against this unready epoch. Do not wrap CreateWatcher, Start, FromIdAsync,
// SendBuffer, callback registration, or any teardown operation in this policy.
struct WatchBootstrap {
    dm_context& ctx;
    OwnerFactories& factories;
    ActivationRetryBudget budget{};
    template<class F> decltype(auto) step(BootstrapStage stage,F&& operation) {
        const char* label=bootstrap_stage(stage);
        try{
#ifdef DM_WINDOWS_TEST_ONLY
            test_owner_checkpoint(label);
            ++ctx.test_activation.attempts[static_cast<size_t>(stage)];
            auto& fault=ctx.test_activation_fault;
            if(fault.stage==stage&&fault.remaining){
                --fault.remaining;++ctx.test_activation.injected;
                std::fprintf(stderr,"Injected bootstrap failure: %s HRESULT=0x%08lx\n",label,
                    static_cast<unsigned long>(fault.error));
                throw hresult_error(fault.error);
            }
#endif
            return operation();
        }catch(...){
            auto error=caught(label);
#ifdef DM_WINDOWS_TEST_ONLY
            std::fprintf(stderr,"Bootstrap failure: %s domain=%u code=%ld\n",label,
                static_cast<unsigned>(error.domain),static_cast<long>(error.code));
#endif
            throw error;
        }
    }
    template<class F,class Reset> decltype(auto) retry(F&& operation,Reset&& reset) {
        for(;;){
            try{return operation();}
            catch(const dm_error& error){
                if(error.domain!=DM_DOMAIN_HRESULT||uint32_t(error.code)!=ServerStopping)throw;
                // Release only the affected worker-local factory, including on
                // exhaustion. A selector failure must not reuse that proxy.
                reset();
                auto delay=budget.next_delay_ms(error);
                if(!delay)throw;
                auto& c=*ctx.state;
                std::unique_lock lock(c.mutex);
#ifdef DM_WINDOWS_TEST_ONLY
                ++ctx.test_activation.retries;ctx.test_activation.wait_ms+=delay;
                std::fprintf(stderr,"Bootstrap recovery: CO_E_SERVER_STOPPING, retry %u after %u ms\n",
                    budget.used,delay);
                if(c.test_activation_pause){
                    c.test_activation_reached=true;c.cv.notify_all();
                    c.cv.wait(lock,[&]{return !c.test_activation_pause||c.stopped||!c.valid;});
                }
#endif
                if(c.cv.wait_for(lock,std::chrono::milliseconds(delay),[&]{return c.stopped||!c.valid;}))throw;
            }
        }
    }
    template<class Class,class Interface> hstring selector(Interface& factory,BootstrapStage acquire,BootstrapStage read) {
        return retry([&]{
            auto const& f=step(acquire,[&]()->auto const& {return OwnerFactories::get<Class>(factory);});
            return step(read,[&]{return f.GetDeviceSelector();});
        },[&]{factory=nullptr;});
    }
    auto const& enumeration() {
        return retry([&]()->auto const& {
            return step(BootstrapStage::EnumerationFactory,[&]()->auto const& {return factories.info();});
        },[&]{factories.enumeration=nullptr;});
    }
};
bool start_watchers(dm_context& ctx,OwnerFactories& factories,bool recovery) noexcept {
    auto& c=*ctx.state;uint64_t epoch;
    {
        std::lock_guard lock(c.mutex);
        if(c.stopped||c.cleanup_error.domain)return false;
        c.ready=false;c.valid=true;c.starting=true;c.history_error={};c.observed={};c.identities={};
        c.ingress={};c.enumerated={};c.stop_requested={};c.stop_ack={};epoch=++c.epoch;
    }
    try {
#ifdef DM_WINDOWS_TEST_ONLY
        ctx.test_activation={};
        const auto test_start=Clock::now();
#endif
        WatchBootstrap bootstrap{ctx,factories};
        auto input=bootstrap.selector<MidiInPort>(factories.input,BootstrapStage::InputFactory,BootstrapStage::InputSelector);
        auto output=bootstrap.selector<MidiOutPort>(factories.output,BootstrapStage::OutputFactory,BootstrapStage::OutputSelector);
        auto const& enumeration=bootstrap.enumeration();
        {
            std::lock_guard lock(c.mutex);
            if(c.stopped||!c.valid)throw local_error(DM_CLOSED,"watcher bootstrap canceled");
        }
#ifdef DM_WINDOWS_TEST_ONLY
        ++ctx.test_activation.watch_starts;
#endif
        ctx.watchers[0].start(ctx.state,enumeration,input,DM_INPUT,epoch);
#ifdef DM_WINDOWS_TEST_ONLY
        ctx.test_input_start_ms=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-test_start).count();
        if(auto failure=test_partial_start.exchange(S_OK);FAILED(failure))throw hresult_error(failure);
#endif
#ifdef DM_WINDOWS_TEST_ONLY
        ++ctx.test_activation.watch_starts;
#endif
        ctx.watchers[1].start(ctx.state,enumeration,output,DM_OUTPUT,epoch);
    } catch(...){
        std::lock_guard lock(c.mutex);lose(c,caught("activate/start MIDI DeviceWatcher"),DM_BACKEND_FAILURE);
    }
    bool ok;
    {
        std::unique_lock lock(c.mutex);
        if(!c.cv.wait_for(lock,StartTimeout,[&]{return c.stopped||!c.valid||
            (c.enumerated[0]&&c.enumerated[1]&&!c.ingress[0]&&!c.ingress[1]);}))
            lose(c,local_error(DM_HISTORY,"Initial DeviceWatcher enumeration timeout"));
        ok=c.valid&&!c.stopped&&c.enumerated[0]&&c.enumerated[1];
        if(ok){c.ready=true;if(recovery)change(c,DM_RECOVERED);ok=c.valid;}
        c.starting=false;kick(c);
    }
    if(!ok){
#ifdef DM_WINDOWS_TEST_ONLY
        const auto test_cleanup_start=Clock::now();
#endif
        stop_watchers(ctx);
#ifdef DM_WINDOWS_TEST_ONLY
        ctx.test_start_cleanup_ms=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-test_cleanup_start).count();
#endif
    }
    return ok;
}
bool alive(Core& c,uint64_t gen) noexcept {
    std::lock_guard lock(c.mutex);auto* r=route(c,gen);
    return r&&!c.stopped&&!r->terminal.reason&&!r->abandoned;
}
void close_port(dm_context& ctx,NativeRoute& n) noexcept {
    dm_error e{};
    if(n.input){
        if(n.registered){
            auto* abi=reinterpret_cast<ABI::Windows::Devices::Midi::IMidiInPort*>(get_abi(n.input));
            HRESULT hr=abi->remove_MessageReceived(::EventRegistrationToken{n.token.value});
            if(FAILED(hr))e=hr_error(hr,"revoke MIDI receive");
        }
        try{n.input.Close();}catch(...){if(!e.domain)e=caught("close MIDI input");}
        n.input=nullptr;n.registered=false;
    }
    if(n.output){
        try{n.output.Close();}catch(...){if(!e.domain)e=caught("close MIDI output");}
        n.output=nullptr;
    }
    if(e.domain){
        // Existing terminal first cause is immutable. Native cleanup failure
        // affects trust in future registrations; make it visible in inventory.
        cleanup_failure(*ctx.state,e);
    }
}
template<class T> void install_completion(NativeRoute& n,IAsyncOperation<T> const& op) {
    op.Completed([p=n.completion](IAsyncOperation<T> const&,winrt::Windows::Foundation::AsyncStatus) noexcept {p->callback();});
}
void issue_open(dm_context& ctx,OwnerFactories& factories,size_t i) noexcept {
    auto& c=*ctx.state;auto& n=ctx.native[i];uint64_t gen=0;
    try {
        std::wstring id;unsigned dir;
        {
            std::lock_guard lock(c.mutex);auto& r=c.routes[i];
            if(n.gen||!r.gen||!r.pending||!usable(c,r)||!can_publish(c,r))return;
            auto* o=presence(c,r.presence);auto* exact=o?find_key(c,o->key):nullptr;
            if(!exact){lose(c,local_error(DM_HISTORY,"Missing exact ID mapping"));return;}
            gen=r.gen;dir=r.direction;id=exact->id;
        }
        hstring selected(id);
        test_barrier(ctx,TestPhase::BeforeIssue);
        // Last guard before native issue. The following call is an in-flight
        // operation, not an atomic compare-and-open in the OS.
        {
            std::lock_guard lock(c.mutex);auto& r=c.routes[i];
            if(r.gen!=gen||!usable(c,r)||!can_publish(c,r))return;
            n.gen=gen;n.id=std::move(selected);
        }
        // Reserve the bounded operation/late-cleanup ticket before any native issue.
        n.completion=std::make_shared<Completion>(ctx.state);
        if(dir==DM_INPUT){
            n.in_op=factories.in().FromIdAsync(n.id);
            if(!n.in_op)throw local_error(DM_FAILED,"Input FromIdAsync returned null operation");
            install_completion(n,n.in_op);
        } else {
            n.out_op=factories.out().FromIdAsync(n.id);
            if(!n.out_op)throw local_error(DM_FAILED,"Output FromIdAsync returned null operation");
            install_completion(n,n.out_op);
        }
        test_barrier(ctx,TestPhase::AfterIssue);
    } catch(...){
        if(gen)route_error(ctx.state,gen,caught("FromIdAsync issue/register completion"),DM_OP_BACKEND);
    }
}
template<class T> bool check_completion(dm_context& ctx,NativeRoute& n,IAsyncOperation<T>& op,T& port) noexcept {
    if(!op)return false;
    bool dead=!alive(*ctx.state,n.gen);
    if(dead&&!n.cancel_requested) {
        n.cancel_requested=true;n.cancel_deadline=Clock::now()+CancelTimeout;
        try {op.Cancel();}catch(...){route_error(ctx.state,n.gen,caught("cancel FromIdAsync"),DM_OP_BACKEND);}
    }
    winrt::Windows::Foundation::AsyncStatus status=winrt::Windows::Foundation::AsyncStatus::Started;
    bool known=false;
    try{status=op.Status();known=true;}
    catch(const hresult_error& e){
        route_error(ctx.state,n.gen,hr_error(static_cast<HRESULT>(e.code()),"FromIdAsync status"),DM_OP_BACKEND);
        if(static_cast<HRESULT>(e.code())==RO_E_CLOSED){op=nullptr;n.completion.reset();return true;}
    }catch(...){route_error(ctx.state,n.gen,caught("FromIdAsync status"),DM_OP_BACKEND);}
    const bool terminal_status=known&&(status==winrt::Windows::Foundation::AsyncStatus::Completed||status==winrt::Windows::Foundation::AsyncStatus::Canceled||status==winrt::Windows::Foundation::AsyncStatus::Error);
    if(!terminal_status){
        if(known&&status!=winrt::Windows::Foundation::AsyncStatus::Started)
            route_error(ctx.state,n.gen,local_error(DM_FAILED,"Unexpected FromIdAsync status"),DM_OP_BACKEND);
        if(dead&&n.cancel_requested&&Clock::now()>=n.cancel_deadline){
            cleanup_failure(*ctx.state,local_error(DM_FAILED,"FromIdAsync cancellation completion timeout"));
            // Do not Close a nonterminal operation, release the last MTA
            // apartment underneath it, or let a detached callback do native
            // work. Transfer exclusive ownership to a separate MTA.
            if(transfer_late(op,n.completion)){n.completion.reset();return true;}
            // Even inability to start the exceptional cleanup owner cannot
            // justify unsafe teardown. Remain on this owner and retry.
            n.cancel_deadline=Clock::now()+CancelTimeout;
        }
        return false;
    }
    try{
        if(status==winrt::Windows::Foundation::AsyncStatus::Completed){
            port=op.GetResults();
            if(!port)route_error(ctx.state,n.gen,local_error(DM_FAILED,"FromIdAsync completed with null port"),DM_OP_BACKEND);
        }else{
            auto hr=op.ErrorCode();
            dm_error e=hr.value<0?hr_error(hr.value,"FromIdAsync completion"):
                local_error(DM_FAILED,status==winrt::Windows::Foundation::AsyncStatus::Canceled?"FromIdAsync canceled":"FromIdAsync Error without failure HRESULT");
            route_error(ctx.state,n.gen,e,DM_OP_BACKEND);
        }
    }catch(...){route_error(ctx.state,n.gen,caught("FromIdAsync results"),DM_OP_BACKEND);}
    try{op.Close();}catch(...){route_error(ctx.state,n.gen,caught("close FromIdAsync operation"),DM_OP_BACKEND);}
    op=nullptr;n.completion.reset();return true;
}
void finish_open(dm_context& ctx,NativeRoute& n) noexcept {
    if(!n.pending())return;
    bool complete=n.in_op?check_completion(ctx,n,n.in_op,n.input):check_completion(ctx,n,n.out_op,n.output);
    if(!complete)return;
    auto& c=*ctx.state;
    try {
        if(alive(c,n.gen)){
#ifdef DM_WINDOWS_TEST_ONLY
            TestOpenFault fault;
            {std::lock_guard lock(c.mutex);fault=ctx.test_open_fault;ctx.test_open_fault=TestOpenFault::None;}
            if(fault==TestOpenFault::NullResult)close_port(ctx,n);
            if(fault==TestOpenFault::Error)throw hresult_error(E_ACCESSDENIED);
const bool result_mismatch=fault==TestOpenFault::Mismatch;
#else
constexpr bool result_mismatch=false;
#endif
            if(n.input){
                if(result_mismatch||n.input.DeviceId()!=n.id)route_error(ctx.state,n.gen,local_error(DM_FAILED,"Input DeviceId mismatch"),DM_OP_BACKEND);
                else {
                    // The callback carries generation, not the NativeRoute address.
                    n.receive=ticket(ctx.state);
                    n.token=n.input.MessageReceived([t=n.receive,gen=n.gen](auto const&,MidiMessageReceivedEventArgs const& a) noexcept {
                        receive_callback(t,gen,a);
                    });n.registered=true;
                }
            } else if(n.output){
                if(result_mismatch||n.output.DeviceId()!=n.id)route_error(ctx.state,n.gen,local_error(DM_FAILED,"Output DeviceId mismatch"),DM_OP_BACKEND);
            } else route_error(ctx.state,n.gen,local_error(DM_FAILED,"No native port result"),DM_OP_BACKEND);
        }
    } catch(...){route_error(ctx.state,n.gen,caught("verify/register opened native MIDI port"),DM_OP_BACKEND);}
    test_barrier(ctx,TestPhase::BeforeReady);
    std::lock_guard lock(c.mutex);
    if(auto* r=route(c,n.gen)){
        // Publish independently rechecks current presence after completion.
        r->pending=false;signal(c);
    }
}
void send_one(dm_context& ctx,OwnerFactories& factories,size_t i) noexcept {
    auto& c=*ctx.state;auto& n=ctx.native[i];Request* request=nullptr;
    {
        std::lock_guard lock(c.mutex);request=ctx.sends[i];if(!request)return;
        auto& r=c.routes[i];
        if(c.stopped||r.gen!=request->gen||!r.published||r.terminal.reason||!n.output||n.gen!=r.gen) {
            ctx.sends[i]=nullptr;finish(c,*request,DM_TERMINAL);return;
        }
        if(c.ingress[r.direction])return;
        // Owner exclusively owns the actual port, and cannot close it until
        // this request returns. Retirement may overlap this in-flight send.
    }
    dm_status status=DM_OK;dm_error e{};
    try{
        auto buffer=factories.buffers().Create(request->length);buffer.Length(request->length);
        std::memcpy(buffer.data(),request->bytes,request->length);
        test_barrier(ctx,TestPhase::BeforeSend);
        // Buffer allocation may have taken time; fence again before SendBuffer.
        bool permitted;
        {
            std::lock_guard lock(c.mutex);auto& r=c.routes[i];
            permitted=usable(c,r)&&r.gen==request->gen&&r.published;
            if(!permitted&&c.valid&&!c.stopped&&!r.terminal.reason&&c.ingress[r.direction])return; // defer
        }
        if(permitted)n.output.SendBuffer(buffer);
        else status=DM_TERMINAL;
    } catch(...){
        e=caught("IMidiOutPort.SendBuffer");status=DM_FAILED;route_error(ctx.state,n.gen,e,DM_OP_SEND);
    }
    std::lock_guard lock(c.mutex);ctx.sends[i]=nullptr;finish(c,*request,status,e);
}
bool reclaim(dm_context& ctx,size_t i) noexcept {
    auto& c=*ctx.state;auto& n=ctx.native[i];bool dead;
    {
        std::lock_guard lock(c.mutex);auto& r=c.routes[i];
        dead=c.stopped||!r.gen||r.terminal.reason||r.abandoned;
    }
    if(!dead||n.pending())return false;
    if(n.receive){
        n.receive->access.seal();
        if(!n.receive->access.idle()){
#ifdef DM_WINDOWS_TEST_ONLY
            {std::lock_guard lock(c.mutex);c.test_receive_draining=true;c.cv.notify_all();}
#endif
            // Keep servicing other routes while this retired callback finishes.
            // The owner uses PendingPoll until the gate is drained.
            return true;
        }
    }
    if(n.gen){close_port(ctx,n);n=NativeRoute{};}
    std::lock_guard lock(c.mutex);auto& r=c.routes[i];
    if(r.gen&&r.abandoned&&!ctx.sends[i]){r={};signal(c);}
    return false;
}
void refresh_owner(dm_context& ctx,OwnerFactories& factories,Request& request) noexcept {
    auto& c=*ctx.state;bool needs_recovery;
    {
        std::lock_guard lock(c.mutex);needs_recovery=!c.valid;
    }
    if(!needs_recovery){
        try {
            for(auto& w:ctx.watchers)if(!w.object||w.object.Status()!=DeviceWatcherStatus::EnumerationCompleted){
                std::lock_guard lock(c.mutex);lose(c,local_error(DM_HISTORY,"Refresh: watcher not enumerated"));break;
            }
        } catch(...){std::lock_guard lock(c.mutex);lose(c,caught("Refresh watcher status"));}
    }
    {std::lock_guard lock(c.mutex);needs_recovery=!c.valid&&!c.stopped;}
    if(needs_recovery){stop_watchers(ctx);start_watchers(ctx,factories,true);}
    std::lock_guard lock(c.mutex);
    ctx.refresh_request=nullptr;finish(c,request,c.stopped?DM_CLOSED:c.valid&&c.ready?DM_OK:DM_HISTORY,c.history_error);
}
void owner(dm_context& ctx) noexcept {
    auto& c=*ctx.state;
#ifdef DM_WINDOWS_TEST_ONLY
    test_owner_checkpoint("RoInitialize");
#endif
    Apartment apartment;
#ifdef DM_WINDOWS_TEST_ONLY
    test_owner_checkpoint("RoInitialize returned");
    ctx.test_init_result=apartment.result;
    ctx.test_apartment_result=CoGetApartmentType(&ctx.test_apartment,&ctx.test_qualifier);
#endif
    if(FAILED(apartment.result)){
        std::lock_guard lock(c.mutex);lose(c,hr_error(apartment.result,"RoInitialize(MTA)"),DM_BACKEND_FAILURE);
        c.initial_done=true;c.worker_finished=true;kick(c);return;
    }
    // Declared after Apartment: every factory Release runs before RoUninitialize,
    // even after a partial initialization failure and when other contexts exist.
    OwnerFactories factories;
    auto initial=start_watchers(ctx,factories,false);
#ifdef DM_WINDOWS_TEST_ONLY
    test_owner_checkpoint(initial?"initial watchers reconciled":"initial watcher start failed");
#endif
    {std::lock_guard lock(c.mutex);c.initial_done=true;kick(c);}
    if(initial)for(;;) {
        uint64_t version;bool stop;Request* refresh;
        {std::lock_guard lock(c.mutex);version=c.work;stop=c.stopped;refresh=ctx.refresh_request;}
        if(refresh)refresh_owner(ctx,factories,*refresh);
#ifdef DM_WINDOWS_TEST_ONLY
        int direction;
        {std::lock_guard lock(c.mutex);direction=ctx.test_stop_direction;ctx.test_stop_direction=-1;}
        if(direction>=0){
            try{ctx.watchers[size_t(direction)].object.Stop();}
            catch(...){std::lock_guard lock(c.mutex);lose(c,caught("injected watcher Stop call"));}
        }
#endif
        // Observe cancellations and release resources independently of public pulls.
        bool pending=false;
        for(size_t i=0;i<ctx.native.size();++i){
            reclaim(ctx,i);
            if(!stop)issue_open(ctx,factories,i);
            finish_open(ctx,ctx.native[i]);
            send_one(ctx,factories,i);
            pending|=reclaim(ctx,i);
            pending|=ctx.native[i].pending();
        }
        bool valid;
        {std::lock_guard lock(c.mutex);stop=c.stopped;valid=c.valid;}
        if((stop||!valid)&&(ctx.watchers[0].object||ctx.watchers[1].object))stop_watchers(ctx);
        // Shutdown may have arrived after an earlier slot was visited.
        // Revisit until *all* native ownership has actually been reclaimed.
        if(stop&&!pending&&std::none_of(ctx.native.begin(),ctx.native.end(),
            [](auto const& n){return n.gen!=0;}))break;
        std::unique_lock lock(c.mutex);
        if(pending)c.cv.wait_for(lock,PendingPoll,[&]{return c.work!=version;});
        else c.cv.wait(lock,[&]{return c.work!=version;});
    }
    std::lock_guard lock(c.mutex);
    for(auto*& r:ctx.sends)if(r){finish(c,*r,DM_CLOSED,c.history_error);r=nullptr;}
    if(ctx.refresh_request){finish(c,*ctx.refresh_request,DM_CLOSED,c.history_error);ctx.refresh_request=nullptr;}
    c.worker_finished=true;kick(c);
}
dm_status DM_CALL create(dm_context** out,dm_error* e) noexcept {
    *out=nullptr;
    try{
        if(!pin(*e))return DM_FAILED;
        auto ctx=std::make_unique<dm_context>();
#ifdef DM_WINDOWS_TEST_ONLY
        ctx->test_activation_fault=std::exchange(test_next_activation_fault,TestActivationFault{});
#endif
        ctx->worker=std::thread(owner,std::ref(*ctx));
        auto& c=*ctx->state;
        {
            std::unique_lock lock(c.mutex);c.cv.wait(lock,[&]{return c.initial_done;});
            if(c.valid&&c.ready){*out=ctx.release();return DM_OK;}
            *e=c.history_error;c.stopped=true;kick(c);
        }
        ctx->worker.join();
#ifdef DM_WINDOWS_TEST_ONLY
        // No owner or current-epoch callback can mutate these observations
        // after join/epoch retirement. Record before the context is destroyed.
        test_failed_activation=ctx->test_activation;
        test_failed_startup={c.cleanup_error,c.worker_finished,
            !ctx->watchers[0].object&&!ctx->watchers[1].object,c.stop_ack[DM_INPUT],
            ctx->test_input_start_ms,ctx->test_start_cleanup_ms};
#endif
        return DM_FAILED;
    } catch(...){*e=caught("initialize Windows owner");return DM_FAILED;}
}
void DM_CALL shutdown(dm_context* ctx) noexcept {
    auto& c=*ctx->state;std::lock_guard lock(c.mutex);c.stopped=true;
    for(auto& r:c.routes)if(r.gen)retire(r,DM_DISPOSE);
    kick(c);
}
void DM_CALL destroy(dm_context* ctx) noexcept {shutdown(ctx);if(ctx->worker.joinable())ctx->worker.join();delete ctx;}
uint64_t DM_CALL activity(dm_context* ctx) noexcept {auto& c=*ctx->state;std::lock_guard lock(c.mutex);return c.activity;}
void DM_CALL wake(dm_context* ctx) noexcept {auto& c=*ctx->state;std::lock_guard lock(c.mutex);signal(c);}
void DM_CALL wait(dm_context* ctx,uint64_t observed) noexcept {
    auto& c=*ctx->state;std::unique_lock lock(c.mutex);c.cv.wait(lock,[&]{return c.stopped||c.activity!=observed;});
}
dm_status DM_CALL snapshot(dm_context* ctx,dm_snapshot* s,dm_endpoint* endpoints,uint32_t cap,dm_error* e) noexcept {
    auto& c=*ctx->state;std::lock_guard lock(c.mutex);
    if(c.stopped)return DM_CLOSED;
    bool valid=c.valid&&c.ready;*s={c.revision,0,valid?1u:0u};
    if(!valid){*e=c.history_error;return DM_OK;}
    for(auto const& o:c.observed)if(o.key){if(s->count==cap)return DM_CAPACITY;endpoints[s->count++]=o.info;}
    return DM_OK;
}
dm_status DM_CALL refresh(dm_context* ctx,dm_error* e) noexcept {
    auto& c=*ctx->state;Request r;std::unique_lock lock(c.mutex);
    if(c.stopped||c.worker_finished)return DM_CLOSED;
    if(ctx->refresh_request)return DM_CAPACITY;
    ctx->refresh_request=&r;kick(c);c.cv.wait(lock,[&]{return r.done;});*e=r.error;return r.status;
}
dm_status DM_CALL get_change(dm_context* ctx,dm_change* change) noexcept {
    auto& c=*ctx->state;std::lock_guard lock(c.mutex);
    if(c.stopped)return DM_CLOSED;
    if(c.invalidation){*change=c.lost;c.invalidation=false;return DM_OK;}
    return c.changes.pop(*change)?DM_OK:DM_EMPTY;
}
dm_status DM_CALL begin(dm_context* ctx,uint64_t token,uint64_t selection,uint32_t dir,uint32_t group,uint64_t* gen,dm_error* e) noexcept {
    auto& c=*ctx->state;std::lock_guard lock(c.mutex);*gen=0;
    if(!c.ready){*e=c.history_error;return c.stopped?DM_CLOSED:DM_HISTORY;}
    if(group!=0)return DM_UNSUPPORTED;
    auto rc=reserve(c,token,selection,dir,group,gen);
    if(rc==DM_OK){route(c,*gen)->pending=true;kick(c);}
    else if(rc==DM_HISTORY){*e=c.history_error;kick(c);}
    return rc;
}
dm_status DM_CALL publish(dm_context* ctx,uint64_t gen,dm_error* e) noexcept {
    auto& c=*ctx->state;std::lock_guard lock(c.mutex);
    if(c.stopped)return DM_CLOSED;
    auto* r=route(c,gen);if(!r||r->abandoned)return DM_STALE;
    if(r->terminal.reason){
        *e=r->terminal.error;
        return r->terminal.reason==DM_ROUTE_FAILURE?DM_FAILED:
            (r->terminal.reason==DM_HISTORY_LOST||r->terminal.reason==DM_BACKEND_FAILURE)?DM_HISTORY:DM_STALE;
    }
    if(r->pending||c.ingress[r->direction])return DM_PENDING;
    if(!c.ready||!can_publish(c,*r))return DM_STALE;
    r->published=true;signal(c);return DM_OK;
}
void DM_CALL cancel(dm_context* ctx,uint64_t gen) noexcept {
    auto& c=*ctx->state;std::lock_guard lock(c.mutex);
    if(auto* r=route(c,gen)){retire(*r,DM_CLOSE);r->abandoned=true;kick(c);}
}
dm_status DM_CALL send(dm_context* ctx,uint64_t gen,const uint8_t* b,uint32_t length,dm_error* e) noexcept {
    if(!valid_message(b,length))return DM_FAILED;
    auto& c=*ctx->state;Request request;std::unique_lock lock(c.mutex);
    auto* r=route(c,gen);
    if(c.stopped||!r||!r->published||r->terminal.reason)return DM_TERMINAL;
    if(r->direction!=DM_OUTPUT)return DM_FAILED;
    size_t i=size_t(r-c.routes.data());if(ctx->sends[i])return DM_CAPACITY;
    request.gen=gen;request.length=length;std::memcpy(request.bytes,b,length);
    ctx->sends[i]=&request;kick(c);c.cv.wait(lock,[&]{return request.done;});
    *e=request.error;return request.status;
}
dm_status DM_CALL read(dm_context* ctx,uint64_t gen,dm_message* value) noexcept {
    auto& c=*ctx->state;std::lock_guard lock(c.mutex);auto* r=route(c,gen);
    if(!r||!r->published||r->terminal.reason)return DM_TERMINAL;
    if(r->direction!=DM_INPUT)return DM_FAILED;
    if(c.ingress[r->direction])return DM_EMPTY;
    return r->data.pop(*value)?DM_OK:DM_EMPTY;
}
dm_status DM_CALL terminal(dm_context* ctx,uint64_t gen,dm_terminal* value) noexcept {
    auto& c=*ctx->state;std::lock_guard lock(c.mutex);auto* r=route(c,gen);
    if(!r||!r->published||!r->terminal.reason)return DM_EMPTY;
    *value=r->terminal;return DM_OK;
}
void DM_CALL close_route(dm_context* ctx,uint64_t gen,dm_terminal* out) noexcept {
    auto& c=*ctx->state;std::lock_guard lock(c.mutex);
    if(auto* r=route(c,gen)){retire(*r,DM_CLOSE);*out=r->terminal;kick(c);}
    else *out={DM_CLOSE,0,{}};
}
void DM_CALL release(dm_context* ctx,uint64_t gen) noexcept {cancel(ctx,gen);}
}
extern "C" DM_EXPORT dm_status DM_CALL dqd_midi_get_api(uint32_t version,uint32_t size,dm_api* result) {
    if(version!=DM_VERSION||size!=sizeof(dm_api)||!result)return DM_INCOMPATIBLE;
    *result={DM_VERSION,sizeof(dm_api),
#ifdef DM_WINDOWS_TEST_ONLY
        1,
#else
        0,
#endif
        0,frequency,timestamp,initialize_process_noop,create,shutdown,destroy,activity,wake,wait,
        snapshot,refresh,get_change,begin,publish,cancel,send,read,terminal,close_route,release};
    return DM_OK;
}
