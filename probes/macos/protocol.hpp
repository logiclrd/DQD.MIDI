#pragma once
#include <cstddef>
#include <cstdint>

// Probe-only protocol-1 UMP decoder. Never scan for status-like bytes inside
// an unsupported multiword message. Unknown/reserved type ends this packet.
namespace p3 {
struct Message {
    std::uint32_t word;
    unsigned group, length, status, a, b;
    bool supported;
};
inline unsigned width(unsigned type) {
    switch (type) {
        case 0: case 1: case 2: return 1;
        case 3: case 4: return 2;
        case 5: case 13: case 15: return 4;
        default: return 0;
    }
}
template<class F> bool decode(const std::uint32_t* words, std::size_t n, F emit) {
    for (std::size_t i = 0; i < n;) {
        const auto w = words[i];
        const unsigned type = w >> 28, count = width(type);
        if (!count || count > n - i) return false;
        const unsigned group = (w >> 24) & 15, status = (w >> 16) & 255;
        const unsigned a = (w >> 8) & 255, b = w & 255, family = status >> 4;
        const unsigned length = family == 12 || family == 13 ? 2 : 3;
        const bool valid = type == 2 && family >= 8 && family <= 14 &&
            a < 128 && (length == 2 ? b == 0 : b < 128);
        emit(Message{w, group, length, status, a, b, valid});
        i += count;
    }
    return true;
}
inline std::uint32_t cv(unsigned status, unsigned a, unsigned b = 0, unsigned group = 0) {
    return 0x20000000u | (group << 24) | (status << 16) | (a << 8) | b;
}
inline bool pcValid(int channel, int program) {
    return channel >= 0 && channel < 16 && program >= 0 && program < 128;
}
}
