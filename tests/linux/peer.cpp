// Independent ALSA fixture. Never links the production backend or codec.
// All operations explicitly target fixture ports or discovered private routes.
#include <alsa/asoundlib.h>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <new>
#include <poll.h>
#include <time.h>
#define PEER extern "C" __attribute__((visibility("default")))
namespace {
struct Peer {
    snd_seq_t* h=nullptr;
    snd_midi_event_t* midi=nullptr;
};
int packed(snd_seq_addr_t a){return int(a.client)*256+a.port;}
snd_seq_addr_t addr(int packed){return {static_cast<unsigned char>(packed>>8),static_cast<unsigned char>(packed)};}
}
PEER int peer_open(Peer** result) {
    *result=nullptr;
    auto* p=new(std::nothrow) Peer;
    if(!p)return -ENOMEM;
    int rc=snd_seq_open(&p->h,"default",SND_SEQ_OPEN_DUPLEX,SND_SEQ_NONBLOCK);
    if(rc>=0)rc=snd_seq_set_client_name(p->h,"DQD independent B1 fixture");
    if(rc>=0)rc=snd_midi_event_new(1024,&p->midi);
    if(rc<0){if(p->h)snd_seq_close(p->h);delete p;return rc;}
    snd_midi_event_no_status(p->midi,1);
    *result=p;return snd_seq_client_id(p->h);
}
PEER int peer_close(Peer* p) {
    snd_midi_event_free(p->midi);int rc=snd_seq_close(p->h);delete p;return rc;
}
PEER int peer_port(Peer* p,int number,const char* name,unsigned caps,unsigned type) {
    snd_seq_port_info_t* i;snd_seq_port_info_alloca(&i);
    snd_seq_port_info_set_port(i,number);snd_seq_port_info_set_port_specified(i,1);
    snd_seq_port_info_set_name(i,name);snd_seq_port_info_set_capability(i,caps);snd_seq_port_info_set_type(i,type);
    snd_seq_port_info_set_midi_channels(i,16);
    int rc=snd_seq_create_port(p->h,i);
    return rc<0?rc:snd_seq_port_info_get_port(i);
}
PEER int peer_change(Peer* p,int port,const char* name,unsigned caps) {
    snd_seq_port_info_t* i;snd_seq_port_info_alloca(&i);
    int rc=snd_seq_get_port_info(p->h,port,i);if(rc<0)return rc;
    snd_seq_port_info_set_name(i,name);snd_seq_port_info_set_capability(i,caps);
    return snd_seq_set_port_info(p->h,port,i);
}
PEER int peer_delete(Peer* p,int port){return snd_seq_delete_simple_port(p->h,port);}
PEER int peer_route(Peer* p,int port,int source,int index) {
    snd_seq_query_subscribe_t* q;snd_seq_query_subscribe_alloca(&q);
    snd_seq_addr_t a{static_cast<unsigned char>(snd_seq_client_id(p->h)),static_cast<unsigned char>(port)};
    snd_seq_query_subscribe_set_root(q,&a);snd_seq_query_subscribe_set_type(q,source?SND_SEQ_QUERY_SUBS_READ:SND_SEQ_QUERY_SUBS_WRITE);
    snd_seq_query_subscribe_set_index(q,index);int rc=snd_seq_query_port_subscribers(p->h,q);
    return rc<0?rc:packed(*snd_seq_query_subscribe_get_addr(q));
}
PEER int peer_caps(Peer* p,int address) {
    auto a=addr(address);snd_seq_port_info_t* i;snd_seq_port_info_alloca(&i);
    int rc=snd_seq_get_any_port_info(p->h,a.client,a.port,i);
    return rc<0?rc:int(snd_seq_port_info_get_capability(i));
}
PEER int peer_send(Peer* p,int port,const unsigned char* b,int length,int direct) {
    snd_midi_event_reset_encode(p->midi);
    snd_seq_event_t e{};long rc=snd_midi_event_encode(p->midi,b,length,&e);
    if(rc!=length || e.type==SND_SEQ_EVENT_NONE)return -EINVAL;
    snd_seq_ev_set_source(&e,port);snd_seq_ev_set_direct(&e);
    if(direct<0)snd_seq_ev_set_subs(&e);else {auto a=addr(direct);snd_seq_ev_set_dest(&e,a.client,a.port);}
    return snd_seq_event_output_direct(p->h,&e);
}
// Returns exact bytes from ALSA independent MIDI decoder, ignoring ordinary
// subscription notifications; 0 means no available channel event.
PEER int peer_read(Peer* p,unsigned char* b,int* source,int* dest) {
    for(int i=0;i<1024;++i) {
        snd_seq_event_t* e=nullptr;int rc=snd_seq_event_input(p->h,&e);
        if(rc==-EAGAIN)return 0;
        if(rc<0)return rc;
        if(!e)return -EPROTO;
        snd_midi_event_reset_decode(p->midi);
        long count=snd_midi_event_decode(p->midi,b,3,e);
        if(count<=0 || b[0]<0x80 || b[0]>=0xf0)continue;
        *source=packed(e->source);*dest=packed(e->dest);return int(count);
    }
    return -EOVERFLOW;
}
// Inject an explicitly malformed structured channel event, not a legal MIDI byte stream.
PEER int peer_malformed(Peer* p,int port) {
    snd_seq_event_t e{};snd_seq_ev_set_noteon(&e,0,200,1);
    snd_seq_ev_set_source(&e,port);snd_seq_ev_set_subs(&e);snd_seq_ev_set_direct(&e);
    return snd_seq_event_output_direct(p->h,&e);
}
PEER int peer_version(char* b,int cap){return std::snprintf(b,cap,"%s",snd_asoundlib_version());}
PEER int peer_invalid_name(Peer* p,int port) {
    const char name[]={'b','a','d',char(0xff),0};
    return peer_port(p,port,name,SND_SEQ_PORT_CAP_READ|SND_SEQ_PORT_CAP_SUBS_READ,SND_SEQ_PORT_TYPE_MIDI_GENERIC);
}
PEER int peer_exclusive(Peer* p,int source,int sink,int connect) {
    snd_seq_port_subscribe_t* s;snd_seq_port_subscribe_alloca(&s);
    unsigned char id=static_cast<unsigned char>(snd_seq_client_id(p->h));
    snd_seq_addr_t from{id,static_cast<unsigned char>(source)},to{id,static_cast<unsigned char>(sink)};
    snd_seq_port_subscribe_set_sender(s,&from);snd_seq_port_subscribe_set_dest(s,&to);
    snd_seq_port_subscribe_set_exclusive(s,1);
    return connect?snd_seq_subscribe_port(p->h,s):snd_seq_unsubscribe_port(p->h,s);
}
