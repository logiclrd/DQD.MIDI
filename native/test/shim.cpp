#include "../common/policy.hpp"
#include <atomic>
using namespace dm_policy;
namespace {
std::atomic<uint32_t> fixture_mode{0};
std::atomic<uint32_t> contexts{0}, retained_infrastructure{0};
constexpr unsigned data_capacity=64, control_capacity=32;
void diagnostic(dm_error* e, int64_t code, const char* text) noexcept {
    if (!e) return;
    *e={}; e->domain=DM_DOMAIN_TEST; e->code=code;
    e->length=static_cast<uint32_t>(std::strlen(text)); std::memcpy(e->text,text,e->length);
}
dm_status DM_CALL initialize_process(uint32_t stage,uint64_t* token,dm_error* e) noexcept {
    if(stage!=DM_PREP_BEGIN&&stage!=DM_PREP_BEGIN_DISPATCH)return DM_FAILED;
    *token=0;
    if(fixture_mode.load()&128){diagnostic(e,8,"injected process preparation failure");return DM_FAILED;}
    return DM_OK;
}
int64_t DM_CALL bad_frequency() noexcept {return frequency()+1;}
template<class R> void retire(R& r,uint32_t reason,int64_t code,const char* msg,uint32_t operation) noexcept {
    dm_error e{}; diagnostic(&e,code,msg); dm_policy::retire(r,reason,e,operation);
}
}
struct dm_context : State<data_capacity,control_capacity> {
    bool observer_failed=false;
    bool hold_open=false, fail_open=false, fail_send=false, fail_close=false;
    bool prime_capture=false, reverse_snapshot=false, hold_send=false, send_waiting=false, snapshot_warning=false;
    unsigned waiters=0;
    std::array<Physical,DM_MAX_ENDPOINTS> physical{};
    uint64_t sends=0, last_generation=0;
    uint32_t last_group=0, last_length=0;
    uint8_t last_bytes[3]{};
};
namespace {
dm_status DM_CALL create(dm_context** result,dm_error* error) noexcept {
    *result=nullptr;
    if(fixture_mode.load()&256){diagnostic(error,9,"process preparation required");return DM_INITIALIZATION_REQUIRED;}
    if(fixture_mode.load()&8){diagnostic(error,7,"injected initialization failure");return DM_FAILED;}
    try {
        auto* c=new dm_context;
        if(fixture_mode.load()&16) {c->valid=false;c->observer_failed=true;diagnostic(&c->history_error,2,"observer failed");}
        if(fixture_mode.load()&32) {
            // Model subscribe-before-snapshot: candidate disappeared and same key
            // reappeared before initial reconciliation. Only replacement is published.
            Physical candidate{};candidate.key=42;candidate.info.addressable=1;
            candidate.info.supported=1;candidate.info.unsupported=65534;
            add_observation(*c,candidate,false);
            c->observed={};candidate.info.name_length=1;candidate.info.name[0]='B';
            c->physical[0]=candidate;add_observation(*c,candidate,false);
        }
        if(fixture_mode.load()&64)retained_infrastructure.store(1);
        ++contexts;*result=c;return DM_OK;
    }
    catch(...) { diagnostic(error,1,"context allocation failed");return DM_FAILED; }
}
void DM_CALL shutdown(dm_context* c) noexcept {
    std::lock_guard lock(c->mutex); c->stopped=true;
    for(auto& r:c->routes) if(r.gen) retire(r,DM_DISPOSE);
    signal(*c);
}
void DM_CALL destroy(dm_context* c) noexcept { delete c; --contexts; }
uint64_t DM_CALL activity(dm_context* c) noexcept {std::lock_guard lock(c->mutex);return c->activity;}
void DM_CALL wake(dm_context* c) noexcept {std::lock_guard lock(c->mutex);signal(*c);}
void DM_CALL wait(dm_context* c,uint64_t observed_version) noexcept {
    std::unique_lock lock(c->mutex);
    ++c->waiters;
    c->cv.wait(lock,[&]{return c->stopped || c->activity!=observed_version;});
    --c->waiters;
}
dm_status DM_CALL snapshot(dm_context* c,dm_snapshot* s,dm_endpoint* endpoints,uint32_t cap,dm_error* e) noexcept {
    std::lock_guard lock(c->mutex);
    if(c->stopped)return DM_CLOSED;
    *s={c->revision,0,c->valid?1u:0u};
    if(!c->valid && e)*e=c->history_error;
    if(c->valid&&c->snapshot_warning)diagnostic(e,10,"injected omitted endpoint warning");
    if(c->valid) for(unsigned i=0;i<c->observed.size();++i) {
        const auto& o=c->observed[c->reverse_snapshot?c->observed.size()-1-i:i];
        if(!o.key)continue;
        if(s->count==cap)return DM_CAPACITY;
        endpoints[s->count++]=o.info;
    }
    return DM_OK;
}
dm_status DM_CALL refresh(dm_context* c,dm_error* e) noexcept {
    std::lock_guard lock(c->mutex);
    if(c->stopped)return DM_CLOSED;
    if(c->observer_failed){diagnostic(e,2,"observer failed");return DM_HISTORY;}
    if(!c->valid) {
        c->valid=true;c->history_error={};
        for(const auto& p:c->physical) if(p.key) add_observation(*c,p,false);
        if(c->valid) change(*c,DM_RECOVERED);
    }
    return c->valid?DM_OK:DM_HISTORY;
}
dm_status DM_CALL get_change(dm_context* c,dm_change* result) noexcept {
    std::lock_guard lock(c->mutex);
    if(c->stopped)return DM_CLOSED;
    if(c->invalidation){*result=c->lost;c->invalidation=false;return DM_OK;}
    return c->changes.pop(*result)?DM_OK:DM_EMPTY;
}
dm_status DM_CALL begin(dm_context* c,uint64_t token,uint64_t selection,
    uint32_t direction,uint32_t group,uint64_t* generation,dm_error*) noexcept {
    std::lock_guard lock(c->mutex);
    auto status=reserve(*c,token,selection,direction,group,generation);
    if(status==DM_OK)route(*c,*generation)->pending=c->hold_open;
    return status;
}
dm_status DM_CALL publish(dm_context* c,uint64_t gen,dm_error* e) noexcept {
    std::lock_guard lock(c->mutex);
    if(c->stopped)return DM_CLOSED;
    auto* r=route(*c,gen);
    if(!r || r->terminal.reason || r->abandoned)return DM_STALE;
    if(r->pending)return DM_PENDING;
    if(c->fail_open){diagnostic(e,3,"injected open failure");return DM_FAILED;}
    if(!can_publish(*c,*r))return DM_STALE;
    r->published=true;
    if(c->prime_capture && r->direction==DM_INPUT) {
        dm_message m{gen,++r->sequence,123,3,{0x90,60,1},0};
        r->data.push(m);
    }
    signal(*c);return DM_OK;
}
void DM_CALL cancel(dm_context* c,uint64_t gen) noexcept {
    std::lock_guard lock(c->mutex);
    if(auto* r=route(*c,gen)){retire(*r,DM_CLOSE);r->abandoned=true;signal(*c);}
}
dm_status DM_CALL send(dm_context* c,uint64_t gen,const uint8_t* bytes,uint32_t length,dm_error* e) noexcept {
    std::unique_lock lock(c->mutex);
    auto* r=route(*c,gen);
    if(!r || !r->published || r->terminal.reason)return DM_TERMINAL;
    if(r->direction!=DM_OUTPUT || !valid_message(bytes,length))return DM_FAILED;
    if(c->hold_send) {
        c->send_waiting=true;signal(*c);
        c->cv.wait(lock,[&]{return !c->hold_send || c->stopped || r->terminal.reason;});
        c->send_waiting=false;
        if(r->terminal.reason || c->stopped)return DM_TERMINAL;
    }
    if(c->fail_send){
        diagnostic(e,4,"injected send failure");retire(*r,DM_ROUTE_FAILURE,4,"injected send failure",DM_OP_SEND);
        signal(*c);return DM_FAILED;
    }
    ++c->sends;c->last_group=r->group;c->last_generation=gen;c->last_length=length;
    std::memcpy(c->last_bytes,bytes,length);return DM_OK;
}
dm_status DM_CALL read(dm_context* c,uint64_t gen,dm_message* value) noexcept {
    std::lock_guard lock(c->mutex);
    auto* r=route(*c,gen);
    if(!r || !r->published || r->terminal.reason)return DM_TERMINAL;
    if(r->direction!=DM_INPUT)return DM_FAILED;
    return r->data.pop(*value)?DM_OK:DM_EMPTY;
}
dm_status DM_CALL terminal(dm_context* c,uint64_t gen,dm_terminal* value) noexcept {
    std::lock_guard lock(c->mutex);
    auto* r=route(*c,gen);
    if(!r || !r->published || !r->terminal.reason)return DM_EMPTY;
    *value=r->terminal;return DM_OK;
}
void DM_CALL close(dm_context* c,uint64_t gen,dm_terminal* value) noexcept {
    std::lock_guard lock(c->mutex);
    if(auto* r=route(*c,gen)) {
        if(c->fail_close && !r->terminal.reason)retire(*r,DM_CLOSE,5,"injected cleanup failure",DM_OP_CLOSE);
        else retire(*r,DM_CLOSE);
        *value=r->terminal;signal(*c);
    } else *value={DM_CLOSE,0,{}};
}
void DM_CALL release(dm_context* c,uint64_t gen) noexcept {
    std::lock_guard lock(c->mutex);
    if(auto* r=route(*c,gen)){
        if(r->pending)r->abandoned=true;else *r={};
        signal(*c);
    }
}
}
extern "C" DM_EXPORT dm_status DM_CALL dqd_midi_get_api(uint32_t version,uint32_t size,dm_api* result) {
    if((fixture_mode.load()&1) || version!=DM_VERSION || size!=sizeof(dm_api) || !result)return DM_INCOMPATIBLE;
    *result={DM_VERSION,sizeof(dm_api),1,0,frequency,timestamp,initialize_process,create,shutdown,destroy,activity,wake,wait,
        snapshot,refresh,get_change,begin,publish,cancel,send,read,terminal,close,release};
    if(fixture_mode.load()&2)result->read=nullptr;
    if(fixture_mode.load()&4)result->frequency=bad_frequency;
    if(fixture_mode.load()&512)result->initialize_process=nullptr;
    if(fixture_mode.load()&1024)result->version=1;
    if(fixture_mode.load()&2048)result->size-=8;
    if(fixture_mode.load()&4096)result->reserved=1;
    return DM_OK;
}
extern "C" DM_EXPORT void DM_CALL dm_test_mode(uint32_t mode) noexcept {fixture_mode.store(mode);}
extern "C" DM_EXPORT uint32_t DM_CALL dm_test_contexts() noexcept {return contexts.load();}

/* Fixture-only controls. Caller holds its context alive. Keys deliberately reusable;
 * operations affect native state directly, with no managed dequeue involved. */
extern "C" DM_EXPORT int DM_CALL dm_test_upsert(dm_context* c,uint64_t key,uint32_t dir,
    uint32_t addressable,uint32_t supported,uint32_t unsupported,const uint8_t* name,uint32_t length) noexcept {
    if(!key || dir>1 || length>DM_TEXT || (addressable|supported|unsupported)>65535 || (supported&unsupported))return 0;
    std::lock_guard lock(c->mutex);
    Physical* p=nullptr;
    for(auto& x:c->physical) if(x.key==key && x.info.direction==dir){p=&x;break;}
    if(!p)for(auto& x:c->physical)if(!x.key){p=&x;break;}
    if(!p)return 0;
    p->key=key;p->info={};p->info.direction=dir;p->info.addressable=addressable;p->info.supported=supported;p->info.unsupported=unsupported;
    p->info.name_length=length;if(length)std::memcpy(p->info.name,name,length);
    // Synthetic opaque disambiguator, never used for selection.
    p->info.detail_length=16;
    for(unsigned i=0;i<16;++i)p->info.detail[i]=static_cast<uint8_t>("0123456789abcdef"[(key>>(4*(15-i)))&15]);
    if(c->valid)add_observation(*c,*p,true);
    return 1;
}
extern "C" DM_EXPORT void DM_CALL dm_test_remove(dm_context* c,uint64_t key,uint32_t dir) noexcept {
    std::lock_guard lock(c->mutex);
    for(auto& p:c->physical) if(p.key==key && p.info.direction==dir)p={};
    remove_observation(*c,key,dir);
}
extern "C" DM_EXPORT void DM_CALL dm_test_invalidate(dm_context* c,int observer) noexcept {
    std::lock_guard lock(c->mutex);c->observer_failed=observer!=0;dm_error e{};if(observer)diagnostic(&e,2,"observer failed");invalidate(*c,observer?DM_BACKEND_FAILURE:DM_HISTORY_LOST,e);
}
extern "C" DM_EXPORT void DM_CALL dm_test_flags(dm_context* c,uint32_t flags) noexcept {
    std::lock_guard lock(c->mutex);
    c->hold_open=(flags&1)!=0;c->fail_open=(flags&2)!=0;c->fail_send=(flags&4)!=0;c->fail_close=(flags&8)!=0;
    c->prime_capture=(flags&16)!=0;c->reverse_snapshot=(flags&32)!=0;c->hold_send=(flags&64)!=0;c->snapshot_warning=(flags&128)!=0;
    // Complete all pending operations when hold cleared; canceled slot reclaimed only now.
    if(!c->hold_open)for(auto& r:c->routes)if(r.pending){r.pending=false;if(r.abandoned)r={};}
    signal(*c);
}
extern "C" DM_EXPORT uint64_t DM_CALL dm_test_pending(dm_context* c) noexcept {
    std::lock_guard lock(c->mutex);for(auto& r:c->routes)if(r.pending&&!r.abandoned)return r.gen;return 0;
}
extern "C" DM_EXPORT unsigned DM_CALL dm_test_slots(dm_context* c) noexcept {
    std::lock_guard lock(c->mutex);unsigned n=0;for(auto& r:c->routes)if(r.gen)++n;return n;
}
extern "C" DM_EXPORT int DM_CALL dm_test_capture(dm_context* c,uint64_t gen,uint32_t group,int64_t ticks,
    const uint8_t* bytes,uint32_t length) noexcept {
    std::lock_guard lock(c->mutex);
    auto* r=route(*c,gen);
    if(!r || !r->published || r->terminal.reason || r->direction!=DM_INPUT || r->group!=group)return 0;
    if(length && bytes[0]>=0xf0)return 0; // fixture supplies complete unsupported frames
    if(!valid_message(bytes,length)){retire(*r,DM_ROUTE_FAILURE,6,"malformed incoming channel frame",DM_OP_RECEIVE);signal(*c);return 0;}
    return capture(*c,*r,ticks,bytes,length);
}
extern "C" DM_EXPORT uint64_t DM_CALL dm_test_sent(dm_context* c,uint64_t* gen,uint32_t* group,uint32_t* length,uint8_t* bytes) noexcept {
    std::lock_guard lock(c->mutex);*gen=c->last_generation;*group=c->last_group;*length=c->last_length;
    std::memcpy(bytes,c->last_bytes,3);return c->sends;
}

extern "C" DM_EXPORT uint32_t DM_CALL dm_test_waiters(dm_context* c) noexcept {
    std::lock_guard lock(c->mutex);return c->waiters;
}
extern "C" DM_EXPORT uint32_t DM_CALL dm_test_send_waiting(dm_context* c) noexcept {
    std::lock_guard lock(c->mutex);return c->send_waiting?1u:0u;
}
extern "C" DM_EXPORT uint32_t DM_CALL dm_test_retained() noexcept {return retained_infrastructure.load();}
extern "C" DM_EXPORT void DM_CALL dm_test_group_ambiguity(dm_context* c,uint64_t key,uint32_t dir,uint32_t group) noexcept {
    std::lock_guard lock(c->mutex);
    auto* o=observed(*c,key,dir);
    if(!o || group>15 || !o->info.selection[group])return;
    for(auto& r:c->routes)if(r.gen && r.selection==o->info.selection[group])retire(r,DM_GROUP_LOST);
    if(c->next==UINT64_MAX){invalidate(*c,DM_HISTORY_LOST);return;}
    o->info.selection[group]=c->next++;change(*c,DM_UPSERT,o->info);
}
