#include "../../native/linux/codec.hpp"
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
int main(){
    snd_midi_event_t* oracle=nullptr;CHECK(snd_midi_event_new(1024,&oracle)==0);
    snd_midi_event_no_status(oracle,1);
    unsigned count=0;
    for(unsigned family=8;family<=14;++family)
    for(unsigned channel=0;channel<16;++channel)
    for(unsigned a:{0u,1u,64u,127u})
    for(unsigned b:{0u,1u,65u,127u}){
        uint8_t bytes[]={uint8_t(family*16+channel),uint8_t(a),uint8_t(b)};
        unsigned len=family==12||family==13?2:3;
        snd_seq_event_t ev{};
        snd_midi_event_reset_encode(oracle);
        CHECK(snd_midi_event_encode(oracle,bytes,len,&ev)==long(len));
        uint8_t actual[3]{};
        CHECK(dm_linux::decode(ev,actual)==int(len)&&!std::memcmp(bytes,actual,len));
        CHECK(dm_linux::encode(ev,bytes,len));
        snd_midi_event_reset_decode(oracle);
        CHECK(snd_midi_event_decode(oracle,actual,3,&ev)==long(len)&&!std::memcmp(bytes,actual,len));
        ++count;
    }
    snd_seq_event_t e{};snd_seq_ev_set_noteon(&e,16,2,3);uint8_t b[3]{};
    CHECK(dm_linux::decode(e,b)==-1);
    snd_seq_ev_set_pitchbend(&e,0,8192);CHECK(dm_linux::decode(e,b)==-1);
    snd_seq_ev_set_controller(&e,0,128,2);CHECK(dm_linux::decode(e,b)==-1);
    snd_seq_ev_set_noteon(&e,0,128,0);CHECK(dm_linux::decode(e,b)==-1);
    e.type=SND_SEQ_EVENT_CLOCK;CHECK(dm_linux::decode(e,b)==0);
    uint8_t malformed[]={0xc0,128,0};CHECK(!dm_linux::encode(e,malformed,2));
    snd_midi_event_free(oracle);std::printf("Independent ALSA codec comparison PASS: %u cases (NOT sequencer I/O)\n",count);
}
