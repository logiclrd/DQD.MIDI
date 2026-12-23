#pragma once
#include "dqd_midi.h"
#include <array>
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
static_assert(sizeof(dm_snapshot) == 16 && sizeof(dm_api) == 176);

namespace dm_policy {
// Windows/Linux do not acquire any infrastructure during process preparation.
inline dm_status DM_CALL initialize_process_noop(uint32_t stage,uint64_t* token,dm_error*) noexcept {
    if(stage!=DM_PREP_BEGIN&&stage!=DM_PREP_BEGIN_DISPATCH)return DM_FAILED;
    *token=0;return DM_OK;
}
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
template<unsigned DataCapacity> struct Route {
    uint64_t gen=0, presence=0, selection=0, sequence=0;
    uint32_t direction=0, group=0;
    bool pending=false, published=false, abandoned=false;
    dm_terminal terminal{};
    Ring<dm_message,DataCapacity> data;
};
template<unsigned DataCapacity, unsigned ControlCapacity> struct State {
    using RouteType=Route<DataCapacity>;
    std::mutex mutex;
    std::condition_variable cv;
    uint64_t activity=1, revision=0, next=1;
    bool stopped=false, valid=true, invalidation=false;
    dm_change lost{};
    dm_error history_error{};
    std::array<Observed,DM_MAX_ENDPOINTS> observed{};
    std::array<RouteType,DM_MAX_CONNECTIONS> routes{};
    Ring<dm_change,ControlCapacity> changes;
};
inline int64_t DM_CALL frequency() noexcept {
#ifdef _WIN32
    LARGE_INTEGER value; return QueryPerformanceFrequency(&value) ? value.QuadPart : 0;
#else
    return 1000000000;
#endif
}
inline int64_t DM_CALL timestamp() noexcept {
#ifdef _WIN32
    LARGE_INTEGER value; return QueryPerformanceCounter(&value) ? value.QuadPart : -1;
#elif defined(__APPLE__)
    return static_cast<int64_t>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
#else
    timespec value{}; if(clock_gettime(CLOCK_MONOTONIC,&value)) return -1;
    return int64_t(value.tv_sec)*1000000000+value.tv_nsec;
#endif
}
template<class C> void signal(C& c) noexcept { ++c.activity; c.cv.notify_all(); }
template<class C> auto* route(C& c,uint64_t gen) noexcept {
    if (!gen) return static_cast<typename C::RouteType*>(nullptr);
    for(auto& r:c.routes) if(r.gen==gen) return &r;
    return static_cast<typename C::RouteType*>(nullptr);
}
template<class R> void retire(R& r,uint32_t reason,dm_error error={},uint32_t operation=DM_OP_NONE) noexcept {
    if(r.terminal.reason) return;
    r.terminal.reason=reason; r.data.clear();
    if(error.domain) {r.terminal.operation=operation;r.terminal.error=error;}
}
template<class C> void invalidate(C& c,uint32_t reason,dm_error error={}) noexcept {
    if(!error.domain) {
        constexpr char message[]="Authoritative observation history lost (capacity or explicit invalidation)";
        error.domain=DM_DOMAIN_ABI;error.code=DM_HISTORY;error.length=sizeof(message)-1;
        std::memcpy(error.text,message,error.length);
    }
    c.history_error=error;
    c.valid=false; c.observed={}; c.changes.clear();
    c.invalidation=true; c.lost={++c.revision,DM_INVALIDATED,reason,{}};
    for(auto& r:c.routes) if(r.gen) retire(r,reason,error,DM_OP_OBSERVER);
    signal(c);
}
template<class C> void change(C& c,uint32_t kind,const dm_endpoint& e={}) noexcept {
    dm_change record{++c.revision,kind,0,e};
    if(!c.changes.push(record)) invalidate(c,DM_HISTORY_LOST);
    signal(c);
}
inline bool selectable(const dm_endpoint& e,unsigned group) noexcept {
    return (e.addressable & ~e.unsupported & (1u<<group))!=0;
}
template<class C> Observed* observed(C& c,uint64_t key,uint32_t dir) noexcept {
    for(auto& o:c.observed) if(o.key==key && o.info.direction==dir) return &o;
    return nullptr;
}
template<class C> Observed* presence(C& c,uint64_t token) noexcept {
    for(auto& o:c.observed) if(o.key && o.info.presence==token) return &o;
    return nullptr;
}
template<class C> void add_observation(C& c,const Physical& p,bool notify) noexcept {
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
inline bool valid_message(const uint8_t* bytes,uint32_t length) noexcept {
    if(!bytes || !length || bytes[0]<0x80 || bytes[0]>=0xf0)return false;
    unsigned family=bytes[0]&0xf0;
    if(length!=(family==0xc0 || family==0xd0?2u:3u))return false;
    for(unsigned i=1;i<length;++i)if(bytes[i]>=128)return false;
    return true;
}

template<class C> void remove_observation(C& c,uint64_t key,uint32_t dir) noexcept {
    if(auto* o=observed(c,key,dir)) {
        auto old=o->info; *o={};
        for(auto& r:c.routes) if(r.gen && r.presence==old.presence) retire(r,DM_ROUTE_LOST);
        change(c,DM_REMOVE,old);
    }
}
template<class C> dm_status reserve(C& c,uint64_t token,uint64_t selection,uint32_t direction,
    uint32_t group,uint64_t* generation) noexcept {
    *generation=0;
    if(c.stopped)return DM_CLOSED;
    if(!c.valid)return DM_HISTORY;
    if(c.next==UINT64_MAX){invalidate(c,DM_HISTORY_LOST);return DM_HISTORY;}
    auto* o=presence(c,token);
    if(!o || direction!=o->info.direction || group>15 || !selection || o->info.selection[group]!=selection)return DM_STALE;
    for(auto& r:c.routes) if(!r.gen) {
        r={};r.gen=c.next++;r.presence=token;r.selection=selection;r.group=group;r.direction=direction;
        *generation=r.gen;signal(c);return DM_OK;
    }
    return DM_CAPACITY;
}
template<class C,class R> bool can_publish(C& c,R& r) noexcept {
    auto* o=presence(c,r.presence);
    return !c.stopped && c.valid && !r.terminal.reason && !r.abandoned && o && o->info.selection[r.group]==r.selection;
}
template<class C,class R> bool capture(C& c,R& r,int64_t ticks,const uint8_t* bytes,uint32_t length) noexcept {
    if(!r.published || r.terminal.reason || r.direction!=DM_INPUT)return false;
    if(r.sequence==UINT64_MAX || ticks<0){retire(r,DM_ROUTE_FAILURE);signal(c);return false;}
    dm_message value{r.gen,++r.sequence,ticks,length,{},0};
    std::memcpy(value.bytes,bytes,length);
    if(!r.data.push(value)){retire(r,DM_OVERLOAD);signal(c);return false;}
    signal(c);return true;
}
}
