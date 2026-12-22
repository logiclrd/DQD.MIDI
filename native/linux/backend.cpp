#include "codec.hpp"
#include <cerrno>
#include <cstdio>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <thread>
#include <memory>
#ifdef DQD_LINUX_FAULT_QUALIFICATION
#include <atomic>
#include <chrono>
#endif

using namespace dm_policy;
using namespace dm_linux;
namespace dm_linux_impl {
constexpr unsigned DataCapacity=1024, ControlCapacity=256, Batch=128, ReconcileBudget=8192;
constexpr unsigned Source=SND_SEQ_PORT_CAP_READ|SND_SEQ_PORT_CAP_SUBS_READ;
constexpr unsigned Sink=SND_SEQ_PORT_CAP_WRITE|SND_SEQ_PORT_CAP_SUBS_WRITE;
// These stable UAPI bit values also work when building with pre-UMP headers.
constexpr unsigned Inactive=1u<<8, UmpEndpoint=1u<<9;
constexpr unsigned LegacyMidi=SND_SEQ_PORT_TYPE_MIDI_GENERIC|SND_SEQ_PORT_TYPE_MIDI_GM|
    SND_SEQ_PORT_TYPE_MIDI_GS|SND_SEQ_PORT_TYPE_MIDI_XG|SND_SEQ_PORT_TYPE_MIDI_MT32|SND_SEQ_PORT_TYPE_MIDI_GM2;
constexpr snd_seq_addr_t Announce{0,SND_SEQ_PORT_SYSTEM_ANNOUNCE};
bool same(snd_seq_addr_t a,snd_seq_addr_t b) noexcept {return a.client==b.client && a.port==b.port;}
uint64_t key(snd_seq_addr_t a) noexcept {return 1u+(unsigned(a.client)<<8)+a.port;}
snd_seq_addr_t address(uint64_t k) noexcept {--k;return {uint8_t(k>>8),uint8_t(k)};}
bool absent(int rc) noexcept {return rc==-ENOENT || rc==-ENXIO;}
// GET_SUBSCRIPTION returns EINVAL when the addressed sender client or port
// no longer exists, and ENOENT when an existing sender has no such
// subscription. These exact queries use known-valid arguments, so classify
// either result as a lost route, preserving the actual native diagnostic.
bool subscription_lost(int rc) noexcept {return absent(rc)||rc==-EINVAL||rc==-ENOTCONN;}
void copy_text(uint8_t* dst,uint32_t& length,const char* src) noexcept {
    length=src?uint32_t(strnlen(src,DM_TEXT)):0;
    if(length)std::memcpy(dst,src,length);
}
dm_error error(int rc,const char* op,uint32_t domain=DM_DOMAIN_ALSA) noexcept {
    dm_error e{};e.code=rc;e.domain=domain;
    char b[DM_TEXT]{};
    std::snprintf(b,sizeof b,"%s: %s",op,domain==DM_DOMAIN_ALSA?snd_strerror(rc):std::strerror(-rc));
    copy_text(e.text,e.length,b);return e;
}
struct Handle {
    snd_seq_t* seq=nullptr;
    snd_seq_addr_t local{};
    snd_seq_addr_t from{},to{};
    bool port=false, subscribed=false;
    pollfd pfd{};
    int setup(const char* name,unsigned caps) noexcept {
        int rc=snd_seq_open(&seq,"default",SND_SEQ_OPEN_DUPLEX,SND_SEQ_NONBLOCK);
        if(rc<0){seq=nullptr;return rc;}
        rc=snd_seq_client_id(seq);if(rc<0)return rc;local.client=uint8_t(rc);
        rc=snd_seq_set_client_name(seq,name);if(rc<0)return rc;
        rc=snd_seq_create_simple_port(seq,name,caps|SND_SEQ_PORT_CAP_NO_EXPORT,SND_SEQ_PORT_TYPE_APPLICATION);
        if(rc<0)return rc;
        local.port=uint8_t(rc);port=true;
        rc=snd_seq_poll_descriptors_count(seq,POLLIN);
        if(rc!=1)return rc<0?rc:-ENOTSUP;
        rc=snd_seq_poll_descriptors(seq,&pfd,1,POLLIN);
        return rc==1?0:rc<0?rc:-EIO;
    }
    int subscribe(snd_seq_addr_t a,snd_seq_addr_t b) noexcept {
        from=a;to=b;
        snd_seq_port_subscribe_t* p;snd_seq_port_subscribe_alloca(&p);
        snd_seq_port_subscribe_set_sender(p,&from);snd_seq_port_subscribe_set_dest(p,&to);
        int rc=snd_seq_subscribe_port(seq,p);subscribed=rc>=0;return rc;
    }
    int check(bool input) noexcept {
        snd_seq_port_subscribe_t* p;snd_seq_port_subscribe_alloca(&p);
        snd_seq_port_subscribe_set_sender(p,&from);snd_seq_port_subscribe_set_dest(p,&to);
        int rc=snd_seq_get_port_subscription(seq,p);if(rc<0)return rc;
        snd_seq_query_subscribe_t* q;snd_seq_query_subscribe_alloca(&q);
        snd_seq_query_subscribe_set_root(q,&local);
        snd_seq_query_subscribe_set_type(q,input?SND_SEQ_QUERY_SUBS_WRITE:SND_SEQ_QUERY_SUBS_READ);
        snd_seq_query_subscribe_set_index(q,0);
        rc=snd_seq_query_port_subscribers(seq,q);
        if(rc<0)return rc;
        if(snd_seq_query_subscribe_get_num_subs(q)!=1 ||
           !same(*snd_seq_query_subscribe_get_addr(q),input?from:to))return -EPROTO;
        return 0;
    }
    // All calls here belong to the sole worker (or startup before it exists).
    // Remote removal can already have cleared the subscription.
    dm_error cleanup() noexcept {
        dm_error e{};
        if(!seq)return e;
        if(subscribed) {
            snd_seq_port_subscribe_t* p;snd_seq_port_subscribe_alloca(&p);
            snd_seq_port_subscribe_set_sender(p,&from);snd_seq_port_subscribe_set_dest(p,&to);
            int rc=snd_seq_unsubscribe_port(seq,p);
            if(rc<0 && !absent(rc) && rc!=-EINVAL)e=error(rc,"unsubscribe");
        }
        if(port) {
            int rc=snd_seq_delete_simple_port(seq,local.port);
            if(rc<0 && !absent(rc) && !e.domain)e=error(rc,"delete private port");
        }
        int rc=snd_seq_close(seq);
        if(rc<0 && !e.domain)e=error(rc,"close sequencer");
        *this={};return e;
    }
};
struct NativeRoute {
    Handle handle;
    uint64_t gen=0;
    snd_seq_addr_t remote{};
    bool input=false;
};
struct Request {
    bool done=false;
    dm_status status=DM_PENDING;
    dm_error diagnostic{};
    uint8_t bytes[3]{};
    uint32_t length=0;
    uint64_t generation=0;
};
using Inventory=std::array<Physical,DM_MAX_ENDPOINTS>;
}
using namespace dm_linux_impl;
struct dm_context : State<DataCapacity,ControlCapacity> {
    // All ALSA calls are on one exclusive owner; context mutex protects only
    // logical state and bounded commands, never poll / ALSA / join.
    std::array<NativeRoute,DM_MAX_CONNECTIONS> native{};
    std::array<Request*,DM_MAX_CONNECTIONS> sends{};
    Request* refresh_request=nullptr;
    Handle observer;
    int wakefd=-1;
    bool reconciling=false, worker_failed=false;
    dm_error cleanup_failure{};
    std::thread worker;
#ifdef DQD_LINUX_FAULT_QUALIFICATION
    // Only the separate native qualification executable contains these hooks.
    int test_hold=0,test_at=0, test_observer_error=0, test_input_error=0;
    uint64_t test_input_generation=0;
#endif
};
namespace {
#ifdef DQD_LINUX_FAULT_QUALIFICATION
std::atomic<int> test_startup_hold{0};
void hold_startup() noexcept {
    int expected=1;
    if(test_startup_hold.compare_exchange_strong(expected,2))
        while(test_startup_hold.load()==2)std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
void hold_point(dm_context& c,int point) noexcept {
    std::unique_lock lock(c.mutex);
    if(c.test_hold!=point)return;
    c.test_at=point;c.cv.notify_all();
    c.cv.wait(lock,[&]{return c.test_hold!=point||c.stopped;});
    c.test_at=0;c.cv.notify_all();
}
int read_event(dm_context& c,Handle& h,uint64_t gen,snd_seq_event_t** event) noexcept {
    {
        std::lock_guard lock(c.mutex);
        if(!gen && c.test_observer_error){int rc=c.test_observer_error;c.test_observer_error=0;return rc;}
        if(gen && c.test_input_generation==gen && c.test_input_error){int rc=c.test_input_error;c.test_input_error=0;return rc;}
    }
    return snd_seq_event_input(h.seq,event);
}
#else
inline void hold_startup() noexcept {}
inline void hold_point(dm_context&,int) noexcept {}
inline int read_event(dm_context&,Handle& h,uint64_t,snd_seq_event_t** event) noexcept {
    return snd_seq_event_input(h.seq,event);
}
#endif
void kick(dm_context& c) noexcept {
    uint64_t v=1;ssize_t rc;
    do {rc=write(c.wakefd,&v,sizeof v);} while(rc<0 && errno==EINTR);
    // EAGAIN means an existing wake is pending. The fd cannot be closed while
    // an ABI call holds context ownership.
}
void finish(dm_context& c,Request& r,dm_status status,dm_error e={}) noexcept {
    r.diagnostic=e;r.status=status;r.done=true;signal(c);
}
void lose(dm_context& c,uint32_t reason,dm_error e) noexcept {
    std::lock_guard lock(c.mutex);
    if(c.valid)invalidate(c,reason,e);
    else if(!c.history_error.domain)c.history_error=e;
}
void cleanup_failed(dm_context& c,dm_error e) noexcept {
    if(!e.domain)return;
    std::lock_guard lock(c.mutex);
    if(!c.cleanup_failure.domain)c.cleanup_failure=e;
    if(c.valid)invalidate(c,DM_BACKEND_FAILURE,e);
}
void route_loss(dm_context& c,uint64_t generation,uint32_t reason,dm_error e={},uint32_t op=DM_OP_RECEIVE) noexcept {
    std::lock_guard lock(c.mutex);
    if(auto* r=route(c,generation)){retire(*r,reason,e,op);signal(c);}
}
bool valid(dm_context& c) noexcept {std::lock_guard lock(c.mutex);return c.valid && !c.stopped;}
bool alive(dm_context& c,uint64_t gen) noexcept {
    std::lock_guard lock(c.mutex);auto* r=route(c,gen);
    return !c.stopped && r && !r->terminal.reason && !r->abandoned;
}
void remove(dm_context& c,uint64_t k,uint32_t dir) noexcept {
    if(!c.valid)return;
    if(!c.reconciling)remove_observation(c,k,dir);
    else if(auto* o=observed(c,k,dir))*o={}; // no published route on fresh reconciliation
}
void remove_address(dm_context& c,snd_seq_addr_t a) noexcept {
    std::lock_guard lock(c.mutex);remove(c,key(a),DM_INPUT);remove(c,key(a),DM_OUTPUT);
}
void remove_client(dm_context& c,unsigned client) noexcept {
    std::lock_guard lock(c.mutex);
    for(auto& o:c.observed)if(o.key && address(o.key).client==client)remove(c,o.key,o.info.direction);
}
bool equal_metadata(const dm_endpoint& a,const dm_endpoint& b) noexcept {
    return a.name_length==b.name_length && a.detail_length==b.detail_length &&
        !std::memcmp(a.name,b.name,a.name_length) && !std::memcmp(a.detail,b.detail,a.detail_length);
}
void upsert(dm_context& c,const Physical& p) noexcept {
    if(!c.valid)return;
    auto* o=observed(c,p.key,p.info.direction);
    if(!o || !equal_metadata(o->info,p.info))add_observation(c,p,!c.reconciling);
}
int collect_port(Inventory& out,const snd_seq_port_info_t* p,const char* client_name) noexcept {
    auto caps=snd_seq_port_info_get_capability(p),type=snd_seq_port_info_get_type(p);
    auto a=*snd_seq_port_info_get_addr(p);
    if(a.client==0 || (caps&(Inactive|UmpEndpoint|SND_SEQ_PORT_CAP_NO_EXPORT)) || !(type&LegacyMidi))return 0;
    for(unsigned dir=0;dir<2;++dir) {
        unsigned mask=dir==DM_INPUT?Source:Sink;
        if((caps&mask)!=mask)continue;
        Physical* slot=nullptr;for(auto& item:out)if(!item.key){slot=&item;break;}
        if(!slot)return -ENOSPC;
        slot->key=key(a);auto& e=slot->info;e.direction=dir;
        e.addressable=e.supported=1;e.unsupported=65534;
        copy_text(e.name,e.name_length,snd_seq_port_info_get_name(p));
        char detail[DM_TEXT]{};std::snprintf(detail,sizeof detail,"ALSA %u:%u — %s",a.client,a.port,client_name?client_name:"");
        copy_text(e.detail,e.detail_length,detail);
    }
    return 0;
}
int scan_client(Handle& h,Inventory& out,int id,const char* name) noexcept {
    snd_seq_port_info_t* p;snd_seq_port_info_alloca(&p);
    snd_seq_port_info_set_client(p,id);snd_seq_port_info_set_port(p,-1);
    int rc;
    while((rc=snd_seq_query_next_port(h.seq,p))>=0) {
        rc=collect_port(out,p,name);if(rc<0)return rc;
    }
    return absent(rc)?0:rc;
}
int scan(Handle& h,Inventory& out) noexcept {
    snd_seq_client_info_t* info;snd_seq_client_info_alloca(&info);
    snd_seq_client_info_set_client(info,-1);
    int rc;
    while((rc=snd_seq_query_next_client(h.seq,info))>=0) {
        rc=scan_client(h,out,snd_seq_client_info_get_client(info),snd_seq_client_info_get_name(info));
        if(rc<0)return rc;
    }
    return rc==-ENOENT?0:rc;
}
void reconcile(dm_context& c,const Inventory& out,int client=-1,int port=-1) noexcept {
    std::lock_guard lock(c.mutex);
    for(auto& o:c.observed)if(o.key) {
        auto a=address(o.key);
        if(client>=0 && a.client!=client)continue;
        if(port>=0 && a.port!=port)continue;
        bool found=false;
        for(const auto& p:out)if(p.key==o.key && p.info.direction==o.info.direction){found=true;break;}
        if(!found)remove(c,o.key,o.info.direction);
    }
    for(const auto& p:out)if(p.key)upsert(c,p);
}
void rescan(dm_context& c,snd_seq_addr_t a,bool client) noexcept {
    Inventory out{};
    snd_seq_client_info_t* info;snd_seq_client_info_alloca(&info);
    int rc=snd_seq_get_any_client_info(c.observer.seq,a.client,info);
    if(rc==-EINVAL)rc=-ENOENT; // old kernel absent-address result
    if(rc>=0) {
        auto name=snd_seq_client_info_get_name(info);
        if(client)rc=scan_client(c.observer,out,a.client,name);
        else {
            snd_seq_port_info_t* p;snd_seq_port_info_alloca(&p);
            rc=snd_seq_get_any_port_info(c.observer.seq,a.client,a.port,p);
            if(rc==-EINVAL)rc=-ENOENT;
            if(rc>=0)rc=collect_port(out,p,name);
        }
    }
    if(rc<0 && !absent(rc)){lose(c,rc==-ENOSPC?DM_HISTORY_LOST:DM_BACKEND_FAILURE,error(rc,"query announce endpoint"));return;}
    reconcile(c,out,a.client,client?-1:a.port);
}
// Return true if a control notification refers to this exact currently owned route.
bool route_notice(dm_context& c,const NativeRoute& n,const snd_seq_event_t& e) noexcept {
    auto from=e.data.connect.sender,to=e.data.connect.dest;
    bool involves=same(from,n.handle.local)||same(to,n.handle.local);
    if(!involves)return false;
    if(!same(from,n.handle.from)||!same(to,n.handle.to)||e.type==SND_SEQ_EVENT_PORT_UNSUBSCRIBED) {
        route_loss(c,n.gen,DM_ROUTE_LOST,error(-ENOTCONN,"subscription lost or unexpected route"),DM_OP_OBSERVER);
    }
    return true;
}
void notice(dm_context& c,const snd_seq_event_t& e) noexcept {
    if(!same(e.source,Announce)||!same(e.dest,c.observer.local)) {
        lose(c,DM_BACKEND_FAILURE,error(-EPROTO,"unexpected topology source/destination"));return;
    }
    if(e.type==SND_SEQ_EVENT_PORT_SUBSCRIBED || e.type==SND_SEQ_EVENT_PORT_UNSUBSCRIBED) {
        auto a=e.data.connect.sender,b=e.data.connect.dest;
        if(same(a,Announce)&&same(b,c.observer.local)&&e.type==SND_SEQ_EVENT_PORT_UNSUBSCRIBED) {
            lose(c,DM_BACKEND_FAILURE,error(-ENOTCONN,"announce subscription lost"));return;
        }
        for(const auto& n:c.native)if(n.gen && n.handle.port)route_notice(c,n,e);
        return;
    }
    auto a=e.data.addr;
    if(e.type==SND_SEQ_EVENT_CLIENT_EXIT || e.type==SND_SEQ_EVENT_PORT_EXIT) {
        bool client=e.type==SND_SEQ_EVENT_CLIENT_EXIT;
        if(a.client==c.observer.local.client && (client||a.port==c.observer.local.port)) {
            lose(c,DM_BACKEND_FAILURE,error(-ENODEV,"observer client/port removed"));return;
        }
        for(const auto& n:c.native)if(n.gen && n.handle.port && a.client==n.handle.local.client &&
            (client||a.port==n.handle.local.port))
            route_loss(c,n.gen,DM_ROUTE_LOST,error(-ENODEV,"private client/port removed"),DM_OP_OBSERVER);
    }
    switch(e.type) {
    case SND_SEQ_EVENT_CLIENT_START:case SND_SEQ_EVENT_CLIENT_EXIT:
        remove_client(c,a.client);rescan(c,a,true);break;
    case SND_SEQ_EVENT_CLIENT_CHANGE:rescan(c,a,true);break;
    case SND_SEQ_EVENT_PORT_START:case SND_SEQ_EVENT_PORT_EXIT:
        remove_address(c,a);rescan(c,a,false);break;
    case SND_SEQ_EVENT_PORT_CHANGE:rescan(c,a,false);break;
    default:break;
    }
}
int drain_observer(dm_context& c,unsigned budget) noexcept {
    if(!c.observer.seq || !valid(c))return 0;
    for(unsigned i=0;i<budget;++i) {
        snd_seq_event_t* e=nullptr;int rc=read_event(c,c.observer,0,&e);
        if(rc==-EAGAIN)return 0;
        if(rc==-EINTR)continue;
        if(rc<0 || !e){if(rc>=0)rc=-EPROTO;lose(c,rc==-ENOSPC?DM_HISTORY_LOST:DM_BACKEND_FAILURE,error(rc,"announce receive"));return rc;}
        notice(c,*e);
        if(!valid(c))return -EIO;
    }
    return 1; // more may be prefetched even with no fd readiness
}
int drain_route(dm_context& c,NativeRoute& n) noexcept {
    if(!n.handle.seq || !alive(c,n.gen))return 0;
    bool checked_subscription=false;
    for(unsigned i=0;i<Batch;++i) {
        snd_seq_event_t* e=nullptr;int rc=read_event(c,n.handle,n.gen,&e);
        if(rc==-EAGAIN)return 0;
        if(rc==-EINTR)continue;
        int64_t ticks=timestamp();
        if(rc<0 || !e || ticks<0) {
            if(rc>=0)rc=-EIO;
            route_loss(c,n.gen,rc==-ENOSPC?DM_OVERLOAD:DM_ROUTE_FAILURE,error(rc,"route receive"));return 0;
        }
        if(same(e->source,Announce) && (e->type==SND_SEQ_EVENT_PORT_SUBSCRIBED || e->type==SND_SEQ_EVENT_PORT_UNSUBSCRIBED)) {
            if(!same(e->dest,n.handle.local)||!route_notice(c,n,*e))route_loss(c,n.gen,DM_ROUTE_FAILURE,error(-EPROTO,"unrelated subscription notification"));
            if(!alive(c,n.gen))return 0;
            continue;
        }
        if(!n.input || !same(e->source,n.remote)||!same(e->dest,n.handle.local)) {
            route_loss(c,n.gen,DM_ROUTE_FAILURE,error(-EPROTO,"unexpected route event address"));return 0;
        }
        uint8_t b[3]{};int length=decode(*e,b);
        if(length<0){route_loss(c,n.gen,DM_ROUTE_FAILURE,error(-EPROTO,"malformed channel event"));return 0;}
        if(length) {
            if(!checked_subscription) {
                checked_subscription=true;
                hold_point(c,4); // test-only: source can disappear before the subscription query
                int query=n.handle.check(true);
                if(query<0){route_loss(c,n.gen,subscription_lost(query)?DM_ROUTE_LOST:DM_ROUTE_FAILURE,error(query,"query input subscription"));return 0;}
            }
            std::lock_guard lock(c.mutex);
            auto* r=route(c,n.gen);
            if(!r||r->terminal.reason)return 0;
            capture(c,*r,ticks,b,unsigned(length));
            if(r->terminal.reason)return 0;
        }
    }
    return 1;
}
bool rebuild(dm_context& c,dm_error& e,bool recovery=false) noexcept {
    // Never trust the old FIFO after invalidation. A new subscription and a
    // fresh provisional snapshot are required before publishing new epochs.
    auto cleanup=c.observer.cleanup();
    if(cleanup.domain){cleanup_failed(c,cleanup);e=cleanup;return false;}
    int rc=c.observer.setup("DQD.MIDI topology",SND_SEQ_PORT_CAP_WRITE);
    if(rc>=0)rc=c.observer.subscribe(Announce,c.observer.local);
    if(rc<0){e=error(rc,"initialize ALSA announce observer");return false;}
    Inventory out{};
    rc=scan(c.observer,out);
    if(rc<0){e=error(rc,"enumerate ALSA ports");return false;}
    hold_startup(); // separate test-only variant controls snapshot/notice overlap
    {
        std::lock_guard lock(c.mutex);
        if(c.stopped)return false;
        c.valid=true;c.reconciling=true;c.observed={};c.history_error={};
    }
    reconcile(c,out);
    rc=drain_observer(c,ReconcileBudget);
    if(rc>0)lose(c,DM_HISTORY_LOST,error(-ENOSPC,"initial topology did not quiesce"));
    if(rc==0) {
        rc=c.observer.check(true);
        if(rc<0)lose(c,DM_BACKEND_FAILURE,error(rc,"verify announce subscription"));
    }
    std::lock_guard lock(c.mutex);
    c.reconciling=false;
    if(c.valid && !c.stopped){if(recovery)change(c,DM_RECOVERED);return c.valid;}
    e=c.history_error;return false;
}
void refresh_owner(dm_context& c,Request& request) noexcept {
    bool recovery=!valid(c);dm_error e{};
    {
        std::lock_guard lock(c.mutex);
        if(c.cleanup_failure.domain){c.refresh_request=nullptr;finish(c,request,DM_HISTORY,c.cleanup_failure);return;}
    }
    if(recovery) {
        if(!rebuild(c,e,true)) {
            lose(c,DM_BACKEND_FAILURE,e);
            auto cleanup=c.observer.cleanup();cleanup_failed(c,cleanup);
        }
    } else {
        Inventory out{};
        int rc=scan(c.observer,out);
        if(rc<0)lose(c,rc==-ENOSPC?DM_HISTORY_LOST:DM_BACKEND_FAILURE,error(rc,"refresh enumerate"));
        else reconcile(c,out);
        rc=drain_observer(c,ReconcileBudget);
        if(rc>0)lose(c,DM_HISTORY_LOST,error(-ENOSPC,"refresh topology did not quiesce"));
        if(valid(c)) {
            rc=c.observer.check(true);
            if(rc<0)lose(c,DM_BACKEND_FAILURE,error(rc,"refresh announce subscription"));
        }
    }
    std::lock_guard lock(c.mutex);
    c.refresh_request=nullptr;
    finish(c,request,c.stopped?DM_CLOSED:c.valid?DM_OK:DM_HISTORY,c.valid?dm_error{}:(e.domain?e:c.history_error));
}
bool reclaim(dm_context& c) noexcept {
    bool did=false;
    for(size_t i=0;i<c.native.size();++i) {
        auto& n=c.native[i];bool dead;
        {
            std::lock_guard lock(c.mutex);auto& r=c.routes[i];
            dead=c.stopped||!r.gen||r.terminal.reason||r.abandoned;
        }
        if(!dead)continue;
        if(n.gen) {
            auto e=n.handle.cleanup();n={};did=true;
            cleanup_failed(c,e);
        }
        std::lock_guard lock(c.mutex);auto& r=c.routes[i];
        if(r.gen && r.abandoned && !c.sends[i])r={};
    }
    return did;
}
void open_one(dm_context& c,size_t i) noexcept {
    auto& n=c.native[i];
    {
        std::lock_guard lock(c.mutex);auto& r=c.routes[i];
        if(!r.gen || !r.pending || r.terminal.reason || r.abandoned || n.gen || !can_publish(c,r))return;
        n.gen=r.gen;n.input=r.direction==DM_INPUT;n.remote=address(presence(c,r.presence)->key);
    }
    int rc=n.handle.setup(n.input?"DQD.MIDI input":"DQD.MIDI output",n.input?SND_SEQ_PORT_CAP_WRITE:SND_SEQ_PORT_CAP_READ);
    if(rc>=0 && alive(c,n.gen))
        rc=n.input?n.handle.subscribe(n.remote,n.handle.local):n.handle.subscribe(n.handle.local,n.remote);
    if(rc>=0 && alive(c,n.gen))rc=n.handle.check(n.input);
    hold_point(c,2);
    // The subscription can finish after remote loss. Apply pending announce
    // notices before announcing completion to the publisher.
    int pending=drain_observer(c,ReconcileBudget);
    if(pending>0)lose(c,DM_HISTORY_LOST,error(-ENOSPC,"open topology did not quiesce"));
    if(rc<0)route_loss(c,n.gen,DM_ROUTE_FAILURE,error(rc,"open private ALSA subscription"),DM_OP_BACKEND);
    std::lock_guard lock(c.mutex);
    if(auto* r=route(c,n.gen)){r->pending=false;signal(c);}
}
void send_one(dm_context& c,size_t i,Request& request) noexcept {
    auto& n=c.native[i];dm_status status=DM_TERMINAL;dm_error e{};
    if(n.gen==request.generation && alive(c,n.gen)) {
        int rc=n.handle.check(false);
        if(rc<0){e=error(rc,"query output subscription");route_loss(c,n.gen,subscription_lost(rc)?DM_ROUTE_LOST:DM_ROUTE_FAILURE,e,DM_OP_SEND);status=DM_FAILED;}
        else {
            // Drain notices potentially queued during the query. The final
            // generation guard pins the exact worker-owned handle; retirement
            // overlapping an already-started nonblocking native send is in flight.
            int pending=drain_observer(c,ReconcileBudget);
            if(pending>0)lose(c,DM_HISTORY_LOST,error(-ENOSPC,"send topology did not quiesce"));
            if(alive(c,n.gen)) {
                hold_point(c,3);
                snd_seq_event_t ev{};
                if(encode(ev,request.bytes,request.length)) {
                    snd_seq_ev_set_source(&ev,n.handle.local.port);snd_seq_ev_set_subs(&ev);snd_seq_ev_set_direct(&ev);
                    rc=snd_seq_event_output_direct(n.handle.seq,&ev);
                    if(rc>=0)status=DM_OK;
                    else {e=error(rc,"direct subscriber output");route_loss(c,n.gen,DM_ROUTE_FAILURE,e,DM_OP_SEND);status=DM_FAILED;}
                } else status=DM_FAILED;
            }
        }
    }
    std::lock_guard lock(c.mutex);c.sends[i]=nullptr;finish(c,request,status,e);
}
void worker(dm_context& c) noexcept {
    // All handles accessed exclusively here after create's synchronous setup.
    for(;;) {
        {std::lock_guard lock(c.mutex);if(c.stopped)break;}
        uint64_t wake;ssize_t rc;do{rc=read(c.wakefd,&wake,sizeof wake);}while(rc<0 && errno==EINTR);
        hold_point(c,1);
        int more=drain_observer(c,Batch);
        reclaim(c);
        if(!valid(c) && c.observer.seq) {
            auto e=c.observer.cleanup();cleanup_failed(c,e);
        }
        Request* refresh;
        {std::lock_guard lock(c.mutex);refresh=c.refresh_request;}
        if(refresh)refresh_owner(c,*refresh);
        // Reconcile before reusing a native client/port address after cleanup.
        int pending=drain_observer(c,ReconcileBudget);
        if(pending>0)lose(c,DM_HISTORY_LOST,error(-ENOSPC,"topology did not quiesce"));
        for(size_t i=0;i<c.native.size();++i) {
            if(valid(c))open_one(c,i);
            Request* request;
            {std::lock_guard lock(c.mutex);request=c.sends[i];}
            if(request)send_one(c,i,*request);
            if(drain_route(c,c.native[i])>0)more=1;
        }
        reclaim(c);
        // Drain immediately again after reclaim, before polling, including
        // libasound prefetched records. A saturated batch cannot starve stop.
        if(drain_observer(c,Batch)>0)more=1;
        if(reclaim(c))more=1;
        if(!valid(c) && c.observer.seq) {auto e=c.observer.cleanup();cleanup_failed(c,e);more=1;}
        std::array<pollfd,DM_MAX_CONNECTIONS+2> fds{};
        std::array<NativeRoute*,DM_MAX_CONNECTIONS+2> owner{};
        unsigned count=1;fds[0]={c.wakefd,POLLIN,0};
        if(c.observer.seq && valid(c))fds[count++]=c.observer.pfd;
        for(auto& n:c.native)if(n.handle.seq && alive(c,n.gen)){fds[count]=n.handle.pfd;owner[count++]=&n;}
        // Commands posted during processing will leave wakefd readable.
        int result=poll(fds.data(),count,more>0?0:-1);
        if(result<0) {
            if(errno==EINTR)continue;
            lose(c,DM_BACKEND_FAILURE,error(-errno,"poll sequencer",DM_DOMAIN_ERRNO));
            {std::lock_guard lock(c.mutex);c.worker_failed=true;}
            break;
        }
        for(unsigned i=1;i<count;++i)if(fds[i].revents&(POLLERR|POLLHUP|POLLNVAL)) {
            // Try the actual input syscall first so FIFO ENOSPC is classified.
            if(owner[i]) {
                drain_route(c,*owner[i]);
                if(alive(c,owner[i]->gen))route_loss(c,owner[i]->gen,DM_ROUTE_FAILURE,error(-EIO,"route poll failure"));
            } else {
                drain_observer(c,ReconcileBudget);
                if(valid(c))lose(c,DM_BACKEND_FAILURE,error(-EIO,"observer poll failure"));
            }
        }
    }
    reclaim(c);
    cleanup_failed(c,c.observer.cleanup());
    std::lock_guard lock(c.mutex);
    for(auto*& r:c.sends)if(r){finish(c,*r,c.stopped?DM_CLOSED:DM_HISTORY,c.history_error);r=nullptr;}
    if(c.refresh_request){finish(c,*c.refresh_request,c.stopped?DM_CLOSED:DM_HISTORY,c.history_error);c.refresh_request=nullptr;}
}
dm_status DM_CALL create(dm_context** out,dm_error* e) noexcept {
    *out=nullptr;
    try {
        auto c=std::make_unique<dm_context>();c->wakefd=eventfd(0,EFD_NONBLOCK|EFD_CLOEXEC);
        if(c->wakefd<0){*e=error(-errno,"eventfd",DM_DOMAIN_ERRNO);return DM_FAILED;}
        dm_error diagnostic{};
        if(!rebuild(*c,diagnostic)) {
            auto cleanup=c->observer.cleanup();close(c->wakefd);*e=diagnostic.domain?diagnostic:cleanup;return DM_FAILED;
        }
        try {c->worker=std::thread(worker,std::ref(*c));}
        catch(...) {c->observer.cleanup();close(c->wakefd);throw;}
        *out=c.release();return DM_OK;
    } catch(...) {*e=error(-ENOMEM,"allocate/start ALSA context",DM_DOMAIN_ERRNO);return DM_FAILED;}
}
void DM_CALL shutdown(dm_context* c) noexcept {
    std::lock_guard lock(c->mutex);c->stopped=true;
    for(auto& r:c->routes)if(r.gen)retire(r,DM_DISPOSE);
    signal(*c);kick(*c);
}
void DM_CALL destroy(dm_context* c) noexcept {
    shutdown(c);if(c->worker.joinable())c->worker.join();close(c->wakefd);delete c;
}
uint64_t DM_CALL activity(dm_context* c) noexcept {std::lock_guard lock(c->mutex);return c->activity;}
void DM_CALL wake(dm_context* c) noexcept {std::lock_guard lock(c->mutex);signal(*c);}
void DM_CALL wait(dm_context* c,uint64_t observed) noexcept {
    std::unique_lock lock(c->mutex);c->cv.wait(lock,[&]{return c->stopped||c->activity!=observed;});
}
dm_status DM_CALL snapshot(dm_context* c,dm_snapshot* s,dm_endpoint* endpoints,uint32_t cap,dm_error* e) noexcept {
    std::lock_guard lock(c->mutex);
    if(c->stopped)return DM_CLOSED;
    bool authoritative=c->valid&&!c->reconciling;
    *s={c->revision,0,authoritative?1u:0u};
    if(!authoritative){*e=c->history_error;return DM_OK;}
    for(const auto& o:c->observed)if(o.key){if(s->count==cap)return DM_CAPACITY;endpoints[s->count++]=o.info;}
    return DM_OK;
}
dm_status DM_CALL refresh(dm_context* c,dm_error* e) noexcept {
    Request r;std::unique_lock lock(c->mutex);
    if(c->stopped)return DM_CLOSED;
    if(c->refresh_request)return DM_CAPACITY;
    c->refresh_request=&r;kick(*c);
    c->cv.wait(lock,[&]{return r.done;});*e=r.diagnostic;return r.status;
}
dm_status DM_CALL get_change(dm_context* c,dm_change* value) noexcept {
    std::lock_guard lock(c->mutex);
    if(c->stopped)return DM_CLOSED;
    if(c->invalidation){*value=c->lost;c->invalidation=false;return DM_OK;}
    return c->changes.pop(*value)?DM_OK:DM_EMPTY;
}
dm_status DM_CALL begin(dm_context* c,uint64_t token,uint64_t selection,uint32_t dir,uint32_t group,uint64_t* gen,dm_error* e) noexcept {
    std::lock_guard lock(c->mutex);*gen=0;
    if(c->reconciling)return DM_HISTORY;
    auto status=reserve(*c,token,selection,dir,group,gen);
    if(status==DM_OK){route(*c,*gen)->pending=true;kick(*c);}
    else if(status==DM_HISTORY)*e=c->history_error;
    return status;
}
dm_status DM_CALL publish(dm_context* c,uint64_t gen,dm_error* e) noexcept {
    std::lock_guard lock(c->mutex);
    if(c->stopped)return DM_CLOSED;
    auto* r=route(*c,gen);if(!r||r->abandoned)return DM_STALE;
    if(r->terminal.reason) {
        *e=r->terminal.error;
        return r->terminal.reason==DM_ROUTE_FAILURE?DM_FAILED:r->terminal.reason==DM_HISTORY_LOST?DM_HISTORY:DM_STALE;
    }
    if(r->pending)return DM_PENDING;
    if(!can_publish(*c,*r))return DM_STALE;
    r->published=true;signal(*c);return DM_OK;
}
void DM_CALL cancel(dm_context* c,uint64_t gen) noexcept {
    std::lock_guard lock(c->mutex);
    if(auto* r=route(*c,gen)){retire(*r,DM_CLOSE);r->abandoned=true;signal(*c);kick(*c);}
}
dm_status DM_CALL send(dm_context* c,uint64_t gen,const uint8_t* bytes,uint32_t length,dm_error* e) noexcept {
    if(!bytes||!valid_message(bytes,length))return DM_FAILED;
    Request request;std::unique_lock lock(c->mutex);
    auto* r=route(*c,gen);
    if(c->stopped||!r||!r->published||r->terminal.reason)return DM_TERMINAL;
    if(r->direction!=DM_OUTPUT)return DM_FAILED;
    size_t i=size_t(r-c->routes.data());if(c->sends[i])return DM_CAPACITY;
    request.generation=gen;request.length=length;std::memcpy(request.bytes,bytes,length);
    c->sends[i]=&request;kick(*c);c->cv.wait(lock,[&]{return request.done;});
    *e=request.diagnostic;return request.status;
}
dm_status DM_CALL read(dm_context* c,uint64_t gen,dm_message* value) noexcept {
    std::lock_guard lock(c->mutex);auto* r=route(*c,gen);
    if(!r||!r->published||r->terminal.reason)return DM_TERMINAL;
    if(r->direction!=DM_INPUT)return DM_FAILED;
    return r->data.pop(*value)?DM_OK:DM_EMPTY;
}
dm_status DM_CALL terminal(dm_context* c,uint64_t gen,dm_terminal* value) noexcept {
    std::lock_guard lock(c->mutex);auto* r=route(*c,gen);
    if(!r||!r->published||!r->terminal.reason)return DM_EMPTY;
    *value=r->terminal;return DM_OK;
}
void DM_CALL close_route(dm_context* c,uint64_t gen,dm_terminal* value) noexcept {
    std::lock_guard lock(c->mutex);
    if(auto* r=route(*c,gen)){retire(*r,DM_CLOSE);*value=r->terminal;signal(*c);kick(*c);}
    else *value={DM_CLOSE,0,{}};
}
void DM_CALL release(dm_context* c,uint64_t gen) noexcept {
    std::lock_guard lock(c->mutex);
    if(auto* r=route(*c,gen)){retire(*r,DM_CLOSE);r->abandoned=true;signal(*c);kick(*c);}
}
}
extern "C" DM_EXPORT dm_status DM_CALL dqd_midi_get_api(uint32_t version,uint32_t size,dm_api* result) {
    if(version!=DM_VERSION||size!=sizeof(dm_api)||!result)return DM_INCOMPATIBLE;
#ifdef DQD_LINUX_FAULT_QUALIFICATION
    constexpr uint32_t flags=1;
#else
    constexpr uint32_t flags=0;
#endif
    *result={DM_VERSION,sizeof(dm_api),flags,0,frequency,timestamp,initialize_process_noop,create,shutdown,destroy,activity,wake,wait,
        snapshot,refresh,get_change,begin,publish,cancel,send,read,terminal,close_route,release};
    return DM_OK;
}
