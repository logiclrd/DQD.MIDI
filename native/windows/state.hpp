#pragma once
#include "../common/policy.hpp"
#include <string>
#include <string_view>
#include <cstdio>
#include <algorithm>
#include <atomic>

namespace dm_windows {
using namespace dm_policy;
constexpr unsigned DataCapacity=1024, ControlCapacity=256, MaxId=8192;
// One shared budget for a watcher-infrastructure bootstrap, not per call,
// direction, connection or context lifetime. Zero means fail without retry.
// These are scheduled waits, not a deadline on arbitrary native COM calls.
constexpr uint32_t ServerStopping=0x80080008u; // CO_E_SERVER_STOPPING
constexpr std::array<unsigned,6> ActivationBackoffMs{25,50,100,200,400,800};
struct ActivationRetryBudget {
    unsigned used=0;
    unsigned next_delay_ms(const dm_error& error) noexcept {
        if(error.domain!=DM_DOMAIN_HRESULT||uint32_t(error.code)!=ServerStopping||
            used>=ActivationBackoffMs.size())return 0;
        return ActivationBackoffMs[used++];
    }
};
inline dm_error local_error(dm_status status,const char* message) noexcept {
    dm_error e{};e.domain=DM_DOMAIN_ABI;e.code=status;
    e.length=static_cast<uint32_t>(std::min(std::strlen(message),size_t(DM_TEXT)));
    std::memcpy(e.text,message,e.length);return e;
}
// Convert UTF-16 without cutting a UTF-8 scalar or allocating a conversion buffer.
// The ID itself is never converted, normalized, shortened, or compared by label.
inline void utf8(uint8_t* out,uint32_t& used,std::wstring_view text) noexcept {
    for(size_t i=0;i<text.size();++i) {
        uint32_t c=static_cast<uint32_t>(text[i]);
        if(c>=0xd800 && c<=0xdbff && i+1<text.size() &&
            text[i+1]>=0xdc00 && text[i+1]<=0xdfff)
            c=0x10000+((c-0xd800)<<10)+(uint32_t(text[++i])-0xdc00);
        else if((c>=0xd800 && c<=0xdfff)||c>0x10ffff)c=0xfffd;
        uint8_t b[4];unsigned n;
        if(c<0x80){b[0]=uint8_t(c);n=1;}
        else if(c<0x800){b[0]=uint8_t(0xc0|(c>>6));b[1]=uint8_t(0x80|(c&63));n=2;}
        else if(c<0x10000){b[0]=uint8_t(0xe0|(c>>12));b[1]=uint8_t(0x80|((c>>6)&63));b[2]=uint8_t(0x80|(c&63));n=3;}
        else{b[0]=uint8_t(0xf0|(c>>18));b[1]=uint8_t(0x80|((c>>12)&63));b[2]=uint8_t(0x80|((c>>6)&63));b[3]=uint8_t(0x80|(c&63));n=4;}
        if(used+n>DM_TEXT)break;
        std::memcpy(out+used,b,n);used+=n;
    }
}
// A registration owns this gate independently of the native object and Core.
// Seal prohibits new provider accesses; idle means every admitted native
// access (including temporary projected object Releases) has returned.
class NativeAccessGate {
    static constexpr uint64_t Sealed=uint64_t{1}<<63;
    std::atomic<uint64_t> state{0};
public:
    bool enter() noexcept {
        auto value=state.load(std::memory_order_acquire);
        while(!(value&Sealed)){
            if(state.compare_exchange_weak(value,value+1,std::memory_order_acq_rel))return true;
        }
        return false;
    }
    void leave() noexcept {
        if(state.fetch_sub(1,std::memory_order_acq_rel)==(Sealed|1))state.notify_all();
    }
    void seal() noexcept {state.fetch_or(Sealed,std::memory_order_acq_rel);}
    bool idle() const noexcept {return (state.load(std::memory_order_acquire)&~Sealed)==0;}
    bool sealed() const noexcept {return (state.load(std::memory_order_acquire)&Sealed)!=0;}
    void drain() noexcept {
        // Caller must seal first. Never await with a Core lock held.
        auto value=state.load(std::memory_order_acquire);
        while(value!=Sealed){state.wait(value,std::memory_order_acquire);value=state.load(std::memory_order_acquire);}
    }
};
struct NativeAccess {
    NativeAccessGate* gate;
    explicit NativeAccess(NativeAccessGate& g) noexcept:gate(g.enter()?&g:nullptr){}
    ~NativeAccess(){if(gate)gate->leave();}
    NativeAccess(const NativeAccess&)=delete;
    NativeAccess& operator=(const NativeAccess&)=delete;
    explicit operator bool() const noexcept {return gate!=nullptr;}
};
struct Identity {
    uint64_t key=0;
    unsigned direction=0;
    bool enabled=false;
    std::wstring id;
    dm_endpoint labels{};
};
struct Core : State<DataCapacity,ControlCapacity> {
    // No WinRT objects, native owner thread or managed state in callback core.
    // Every field below and in State is protected by mutex.
    std::array<Identity,DM_MAX_ENDPOINTS> identities{};
    uint64_t next_key=1, epoch=0, work=0;
    bool ready=false, starting=false, worker_finished=false;
    bool initial_done=false;
    std::array<bool,2> ingress{}, enumerated{}, stop_requested{}, stop_ack{};
    dm_error cleanup_error{};
#ifdef DM_WINDOWS_TEST_ONLY
    bool test_receive_pause=false, test_receive_reached=false, test_receive_draining=false;
    bool test_stop_pause=false, test_stop_reached=false, test_stop_draining=false;
    bool test_activation_pause=false, test_activation_reached=false;
#endif
};
inline void kick(Core& c) noexcept {++c.work;signal(c);}
inline void lose(Core& c,dm_error error,uint32_t reason=DM_HISTORY_LOST) noexcept {
    if(c.valid)invalidate(c,reason,error);
    c.ready=false;
    if(!c.history_error.domain)c.history_error=error;
    kick(c);
}
inline Identity* find_id(Core& c,unsigned dir,std::wstring_view id) noexcept {
    for(auto& i:c.identities)if(i.key&&i.direction==dir&&i.id==id)return &i;
    return nullptr;
}
inline Identity* find_key(Core& c,uint64_t key) noexcept {
    for(auto& i:c.identities)if(key&&i.key==key)return &i;
    return nullptr;
}
inline void retire_identity(Core& c,Identity& id) noexcept {
    if(c.ready)remove_observation(c,id.key,id.direction);
    else if(auto* o=observed(c,id.key,id.direction))*o={}; // initial history, no published paths
    id.enabled=false;
}
inline void update_labels(Identity& id,std::wstring_view name) noexcept {
    auto& e=id.labels;e.name_length=0;utf8(e.name,e.name_length,name);
}
inline void upsert(Core& c,Identity& id) noexcept {
    if(!c.valid||!id.enabled)return;
    auto* old=observed(c,id.key,id.direction);
    if(old&&old->info.name_length==id.labels.name_length&&
        !std::memcmp(old->info.name,id.labels.name,id.labels.name_length))return;
    add_observation(c,Physical{id.key,id.labels},c.ready);
    if(!c.valid)c.ready=false;
}
// A duplicate Add is ambiguous, even if the exact ID has not changed.
inline void added(Core& c,unsigned dir,std::wstring id,std::wstring_view name,bool enabled) {
    if(!c.valid)return;
    if(id.empty()||id.size()>MaxId||name.size()>MaxId) {
        lose(c,local_error(DM_HISTORY,"Invalid or oversized watcher identity/label"));return;
    }
    auto* slot=find_id(c,dir,id);
    if(slot){retire_identity(c,*slot);*slot={};}
    else for(auto& candidate:c.identities)if(!candidate.key){slot=&candidate;break;}
    if(!slot||c.next_key==UINT64_MAX){lose(c,local_error(DM_CAPACITY,"WinRT observation capacity exhausted"));return;}
    if(!c.valid)return;
    slot->key=c.next_key++;slot->direction=dir;slot->id=std::move(id);slot->enabled=enabled;
    auto& e=slot->labels;e.direction=dir;e.addressable=e.supported=1;e.unsupported=65534;
    update_labels(*slot,name);
    // Session-local unique label, not an identity key. Prefix survives truncation.
    char prefix[80]{};
    int n=std::snprintf(prefix,sizeof(prefix),"WinRT %s #%llu: ",dir==DM_INPUT?"input":"output",
        static_cast<unsigned long long>(slot->key));
    e.detail_length=uint32_t(n);std::memcpy(e.detail,prefix,e.detail_length);
    utf8(e.detail,e.detail_length,slot->id);
    upsert(c,*slot);
}
inline void updated(Core& c,unsigned dir,std::wstring_view id,bool has_enabled,bool enabled,
    bool has_name,std::wstring_view name) noexcept {
    if(!c.valid)return;
    auto* slot=find_id(c,dir,id);
    if(!slot||name.size()>MaxId){lose(c,local_error(DM_HISTORY,"Unmatched/invalid watcher Updated"));return;}
    if(has_enabled&&!enabled)retire_identity(c,*slot);
    if(has_enabled)slot->enabled=enabled;
    if(has_name)update_labels(*slot,name);
    upsert(c,*slot);
}
inline void removed(Core& c,unsigned dir,std::wstring_view id) noexcept {
    if(!c.valid)return;
    auto* slot=find_id(c,dir,id);
    if(!slot){lose(c,local_error(DM_HISTORY,"Unmatched watcher Removed"));return;}
    retire_identity(c,*slot);*slot={};
}
// Must run before querying native event properties. Same-watcher overlap cannot
// be ordered reliably; fail closed, not a last-writer-wins metadata race.
// Different directions have independent ingress fences.
inline bool enter(Core& c,unsigned dir,uint64_t epoch) noexcept {
    if(epoch!=c.epoch||c.stopped||!c.valid||c.stop_requested[dir])return false;
    if(c.ingress[dir]){lose(c,local_error(DM_HISTORY,"Concurrent/reentrant watcher notification"));return false;}
    c.ingress[dir]=true;kick(c);return true;
}
inline void leave(Core& c,unsigned dir,uint64_t epoch) noexcept {
    if(epoch==c.epoch){c.ingress[dir]=false;kick(c);}
}
inline bool current(Core& c,unsigned dir,uint64_t epoch) noexcept {
    return c.valid&&!c.stopped&&epoch==c.epoch&&!c.stop_requested[dir];
}
// Only SendBuffer documents RO_E_CLOSED as a disconnected output route.
// Other operation errors remain route failures; no global HRESULT mapping.
inline uint32_t error_reason(const dm_error& e,uint32_t operation) noexcept {
    constexpr uint32_t ro_closed=0x80000013u;
    return operation==DM_OP_SEND&&e.domain==DM_DOMAIN_HRESULT&&uint32_t(e.code)==ro_closed
        ?DM_ROUTE_LOST:DM_ROUTE_FAILURE;
}
inline bool usable(Core& c,const Core::RouteType& r) noexcept {
    return c.ready&&c.valid&&!c.stopped&&!c.ingress[r.direction]&&!r.terminal.reason&&!r.abandoned;
}
}
