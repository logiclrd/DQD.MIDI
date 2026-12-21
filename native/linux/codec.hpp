#pragma once
#include <alsa/asoundlib.h>
#include "../common/policy.hpp"

namespace dm_linux {
// -1 malformed, 0 unsupported, 2/3 exact channel frame.
inline int decode(const snd_seq_event_t& e,uint8_t (&b)[3]) noexcept {
    unsigned family=0;
    int channel=0, first=0, second=0;
    switch(e.type) {
    case SND_SEQ_EVENT_NOTEOFF: family=0x80; break;
    case SND_SEQ_EVENT_NOTEON: family=0x90; break;
    case SND_SEQ_EVENT_KEYPRESS: family=0xa0; break;
    case SND_SEQ_EVENT_CONTROLLER: family=0xb0; break;
    case SND_SEQ_EVENT_PGMCHANGE: family=0xc0; break;
    case SND_SEQ_EVENT_CHANPRESS: family=0xd0; break;
    case SND_SEQ_EVENT_PITCHBEND: family=0xe0; break;
    default:return 0;
    }
    if(family<=0xa0) {
        channel=e.data.note.channel;first=e.data.note.note;second=e.data.note.velocity;
    } else {
        channel=e.data.control.channel;
        if(family==0xb0) {
            if(e.data.control.param>127)return -1;
            first=int(e.data.control.param);second=e.data.control.value;
        } else if(family==0xe0) {
            int v=e.data.control.value;
            if(v< -8192 || v>8191)return -1;
            v+=8192;first=v&127;second=v>>7;
        } else first=e.data.control.value;
    }
    if(channel>15 || first<0 || first>127 || second<0 || second>127 ||
       (e.flags&SND_SEQ_EVENT_LENGTH_MASK)!=SND_SEQ_EVENT_LENGTH_FIXED)return -1;
    b[0]=uint8_t(family|unsigned(channel));b[1]=uint8_t(first);b[2]=uint8_t(second);
    return family==0xc0 || family==0xd0 ? 2 : 3;
}
inline bool encode(snd_seq_event_t& e,const uint8_t* b,uint32_t length) noexcept {
    if(!b || !dm_policy::valid_message(b,length))return false;
    snd_seq_ev_clear(&e);
    unsigned channel=b[0]&15;
    switch(b[0]&0xf0) {
    case 0x80:snd_seq_ev_set_noteoff(&e,channel,b[1],b[2]);break;
    case 0x90:snd_seq_ev_set_noteon(&e,channel,b[1],b[2]);break;
    case 0xa0:snd_seq_ev_set_keypress(&e,channel,b[1],b[2]);break;
    case 0xb0:snd_seq_ev_set_controller(&e,channel,b[1],b[2]);break;
    case 0xc0:snd_seq_ev_set_pgmchange(&e,channel,b[1]);break;
    case 0xd0:snd_seq_ev_set_chanpress(&e,channel,b[1]);break;
    case 0xe0:snd_seq_ev_set_pitchbend(&e,channel,int(b[1])+(int(b[2])<<7)-8192);break;
    default:return false;
    }
    return true;
}
}
