#pragma once

#include "dqd_midi.h"
#include <cstddef>
#include <cstdint>

namespace dm_macos {

// Protocol-1 UMP framing. Reserved message types are rejected, not searched
// for status-like bytes. A MIDI 2.0 channel-voice word in a protocol-1 receive
// stream is a fidelity failure, not an invitation to convert it ourselves.
enum class DecodeResult { Complete, Malformed, UnexpectedProtocol, Retired };

constexpr unsigned width(unsigned type) noexcept {
    switch(type) {
        case 0:case 1:case 2:return 1;
        case 3:case 4:return 2;
        case 5:case 13:case 15:return 4;
        default:return 0;
    }
}

template<class Emit>
DecodeResult decode(const uint32_t* words,std::size_t count,unsigned group,Emit&& emit) noexcept {
    if((!words&&count)||group>15)return DecodeResult::Malformed;
    for(std::size_t i=0;i<count;) {
        const uint32_t word=words[i];
        const auto type=word>>28;
        const unsigned span=width(type);
        if(!span||span>count-i)return DecodeResult::Malformed;
        if(type==4)return DecodeResult::UnexpectedProtocol;
        if(type==2) {
            const uint8_t bytes[]{uint8_t(word>>16),uint8_t(word>>8),uint8_t(word)};
            const unsigned family=bytes[0]>>4;
            const unsigned length=family==12||family==13?2u:3u;
            if(family<8||family>14||bytes[1]>=128||
                (length==2?bytes[2]!=0:bytes[2]>=128))return DecodeResult::Malformed;
            if(((word>>24)&15u)==group && !emit(bytes,length))return DecodeResult::Retired;
        }
        i+=span;
    }
    return DecodeResult::Complete;
}

// Caller and native ABI validate bytes/length/group before use. Do not
// silently clamp group or infer the group from MIDI channel.
constexpr uint32_t encode(unsigned group,const uint8_t* bytes,unsigned length) noexcept {
    return 0x20000000u|(group<<24)|(uint32_t(bytes[0])<<16)|
        (uint32_t(bytes[1])<<8)|(length==3?bytes[2]:0u);
}

}
