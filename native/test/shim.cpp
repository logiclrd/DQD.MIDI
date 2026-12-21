#include "dqd_midi.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <cstring>
#include <new>
#include <type_traits>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif

static_assert(sizeof(void*) == 8);
static_assert(sizeof(dm_endpoint) == 1184 && sizeof(dm_change) == 1200);
static_assert(sizeof(dm_message) == 32 && sizeof(dm_error) == 528 && sizeof(dm_terminal) == 536);
static_assert(sizeof(dm_snapshot) == 16 && sizeof(dm_api) == 168);

namespace {
std::atomic<uint32_t> fixture_mode{0};
std::atomic<uint32_t> contexts{0}, retained_infrastructure{0};
constexpr unsigned data_capacity = 64, control_capacity = 32;
template<class T, unsigned N> struct Ring {
    std::array<T,N> data{};
    unsigned head=0, count=0;
    bool push(const T& value) noexcept {
        if(count==N) return false;
        data[(head+count)%N]=value; ++count; return true;
    }
    bool pop(T& value) noexcept {
        if(!count) return false;
        value=data[head]; head=(head+1)%N; --count; return true;
    }
    void clear() noexcept { head=count=0; }
};
struct Physical { uint64_t key=0; dm_endpoint info{}; };
struct Observed { uint64_t key=0; dm_endpoint info{}; };
struct Route {
    uint64_t gen=0, presence=0, selection=0, sequence=0;
    uint32_t direction=0, group=0;
    bool pending=false, published=false, abandoned=false;
    dm_terminal terminal{};
    Ring<dm_message,data_capacity> data;
};
void diagnostic(dm_error* e, int64_t code, const char* text) noexcept {
    if (!e) return;
    *e={}; e->domain=DM_DOMAIN_TEST; e->code=code;
    e->length=static_cast<uint32_t>(std::strlen(text)); std::memcpy(e->text,text,e->length);
}
int64_t DM_CALL frequency() noexcept {
#ifdef _WIN32
    LARGE_INTEGER value; return QueryPerformanceFrequency(&value) ? value.QuadPart : 0;
#else
    return 1000000000;
#endif
}
int64_t DM_CALL bad_frequency() noexcept {return frequency()+1;}
int64_t DM_CALL timestamp() noexcept {
#ifdef _WIN32
    LARGE_INTEGER value; return QueryPerformanceCounter(&value) ? value.QuadPart : -1;
#elif defined(__APPLE__)
    return static_cast<int64_t>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
#else
    timespec value{}; if(clock_gettime(CLOCK_MONOTONIC,&value)) return -1;
    return int64_t(value.tv_sec)*1000000000+value.tv_nsec;
#endif
}
}
struct dm_context {
    std::mutex mutex;
    std::condition_variable cv;
    uint64_t activity=1, revision=0, next=1;
    bool stopped=false, valid=true, observer_failed=false, invalidation=false;
    bool hold_open=false, fail_open=false, fail_send=false, fail_close=false;
    bool prime_capture=false, reverse_snapshot=false, hold_send=false, send_waiting=false;
    unsigned waiters=0;
    dm_change lost{};
    std::array<Physical,DM_MAX_ENDPOINTS> physical{};
    std::array<Observed,DM_MAX_ENDPOINTS> observed{};
    std::array<Route,DM_MAX_CONNECTIONS> routes{};
    Ring<dm_change,control_capacity> changes;
    uint64_t sends=0, last_generation=0;
    uint32_t last_group=0, last_length=0;
    uint8_t last_bytes[3]{};
};
namespace {
void signal(dm_context& c) noexcept { ++c.activity; c.cv.notify_all(); }
Route* route(dm_context& c,uint64_t gen) noexcept {
    if (!gen) return nullptr;
    for(auto& r:c.routes) if(r.gen==gen) return &r;
    return nullptr;
}
void retire(Route& r,uint32_t reason,int64_t code=0,const char* msg="",uint32_t operation=DM_OP_NONE) noexcept {
    if(r.terminal.reason) return;
    r.terminal.reason=reason; r.data.clear();
    if(code) {r.terminal.operation=operation;diagnostic(&r.terminal.error,code,msg);}
}
void invalidate(dm_context& c,uint32_t reason) noexcept {
    c.valid=false; c.observed={}; c.changes.clear();
    c.invalidation=true; c.lost={++c.revision,DM_INVALIDATED,reason,{}};
    for(auto& r:c.routes) if(r.gen) retire(r,reason);
    signal(c);
}
void change(dm_context& c,uint32_t kind,const dm_endpoint& e={}) noexcept {
    dm_change record{++c.revision,kind,0,e};
    if(!c.changes.push(record)) invalidate(c,DM_HISTORY_LOST);
    signal(c);
}
bool selectable(const dm_endpoint& e,unsigned group) noexcept {
    return (e.addressable & ~e.unsupported & (1u<<group))!=0;
}
Observed* observed(dm_context& c,uint64_t key,uint32_t dir) noexcept {
    for(auto& o:c.observed) if(o.key==key && o.info.direction==dir) return &o;
    return nullptr;
}
Observed* presence(dm_context& c,uint64_t token) noexcept {
    for(auto& o:c.observed) if(o.key && o.info.presence==token) return &o;
    return nullptr;
}
void add_observation(dm_context& c,const Physical& p,bool notify) noexcept {
    if(c.next>UINT64_MAX-17){invalidate(c,DM_HISTORY_LOST);return;}
    auto* old=observed(c,p.key,p.info.direction);
    if(!old) for(auto& candidate:c.observed) if(!candidate.key) {old=&candidate;break;}
    if(!old) {invalidate(c,DM_HISTORY_LOST);return;}
    auto previous=old->info;
    old->key=p.key; old->info=p.info;
    old->info.presence=previous.presence ? previous.presence : c.next++;
    for(unsigned i=0;i<16;++i) {
        if(selectable(old->info,i)) old->info.selection[i]=previous.selection[i] ? previous.selection[i] : c.next++;
        else if(previous.selection[i]) for(auto& r:c.routes)
            if(r.gen && r.selection==previous.selection[i]) retire(r,DM_GROUP_LOST);
    }
    if(notify) change(c,DM_UPSERT,old->info);
}
dm_status DM_CALL create(dm_context** result,dm_error* error) noexcept {
    *result=nullptr;
    if(fixture_mode.load()&8){diagnostic(error,7,"injected initialization failure");return DM_FAILED;}
    try {
        auto* c=new dm_context;
        if(fixture_mode.load()&16) {c->valid=false;c->observer_failed=true;}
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
dm_status DM_CALL snapshot(dm_context* c,dm_snapshot* s,dm_endpoint* endpoints,uint32_t cap,dm_error*) noexcept {
    std::lock_guard lock(c->mutex);
    if(c->stopped)return DM_CLOSED;
    *s={c->revision,0,c->valid?1u:0u};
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
        c->valid=true;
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
    std::lock_guard lock(c->mutex); *generation=0;
    if(c->stopped)return DM_CLOSED;
    if(!c->valid)return DM_HISTORY;
    if(c->next==UINT64_MAX){invalidate(*c,DM_HISTORY_LOST);return DM_HISTORY;}
    auto* o=presence(*c,token);
    if(!o || direction!=o->info.direction || group>15 || !selection || o->info.selection[group]!=selection) return DM_STALE;
    for(auto& r:c->routes) if(!r.gen) {
        r={}; r.gen=c->next++;r.presence=token;r.selection=selection;r.group=group;r.direction=direction;
        r.pending=c->hold_open;*generation=r.gen;signal(*c);return DM_OK;
    }
    return DM_CAPACITY;
}
dm_status DM_CALL publish(dm_context* c,uint64_t gen,dm_error* e) noexcept {
    std::lock_guard lock(c->mutex);
    if(c->stopped)return DM_CLOSED;
    auto* r=route(*c,gen);
    if(!r || r->terminal.reason || r->abandoned)return DM_STALE;
    if(r->pending)return DM_PENDING;
    if(c->fail_open){diagnostic(e,3,"injected open failure");return DM_FAILED;}
    auto* o=presence(*c,r->presence);
    if(!c->valid || !o || o->info.selection[r->group]!=r->selection)return DM_STALE;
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
bool valid_message(const uint8_t* bytes,uint32_t length) noexcept {
    if(!length || bytes[0]<0x80 || bytes[0]>=0xf0)return false;
    unsigned family=bytes[0]&0xf0;
    if(length!=(family==0xc0 || family==0xd0?2u:3u))return false;
    for(unsigned i=1;i<length;++i)if(bytes[i]>=128)return false;
    return true;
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
    *result={DM_VERSION,sizeof(dm_api),1,0,frequency,timestamp,create,shutdown,destroy,activity,wake,wait,
        snapshot,refresh,get_change,begin,publish,cancel,send,read,terminal,close,release};
    if(fixture_mode.load()&2)result->read=nullptr;
    if(fixture_mode.load()&4)result->frequency=bad_frequency;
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
    if(auto* o=observed(*c,key,dir)){
        auto old=o->info;*o={};
        for(auto& r:c->routes) if(r.gen && r.presence==old.presence)retire(r,DM_ROUTE_LOST);
        change(*c,DM_REMOVE,old);
    }
}
extern "C" DM_EXPORT void DM_CALL dm_test_invalidate(dm_context* c,int observer) noexcept {
    std::lock_guard lock(c->mutex);c->observer_failed=observer!=0;invalidate(*c,observer?DM_BACKEND_FAILURE:DM_HISTORY_LOST);
}
extern "C" DM_EXPORT void DM_CALL dm_test_flags(dm_context* c,uint32_t flags) noexcept {
    std::lock_guard lock(c->mutex);
    c->hold_open=(flags&1)!=0;c->fail_open=(flags&2)!=0;c->fail_send=(flags&4)!=0;c->fail_close=(flags&8)!=0;
    c->prime_capture=(flags&16)!=0;c->reverse_snapshot=(flags&32)!=0;c->hold_send=(flags&64)!=0;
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
    dm_message value{gen,++r->sequence,ticks,length,{},0};std::memcpy(value.bytes,bytes,length);
    if(!r->data.push(value)){retire(*r,DM_OVERLOAD);signal(*c);return 0;}
    signal(*c);return 1;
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
