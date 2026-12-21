#include "protocol.hpp"
#include <cassert>
#include <cstdio>
#include <vector>
int main() {
    using namespace p3;
    std::vector<Message> messages;
    auto append = [&](Message m) { messages.push_back(m); };
    const std::uint32_t words[] = {
        cv(0x90, 60, 0), 0x30110000, cv(0x90, 99, 99),
        cv(0xcf, 127), cv(0xe0, 42, 91, 3), cv(0xd0, 128),
        cv(0xc0, 1, 1), cv(0x70, 0), cv(0x90, 60, 0)
    };
    assert(decode(words, sizeof(words)/sizeof(*words), append));
    assert(messages.size() == 8 && messages[0].supported && !messages[1].supported);
    assert(messages[2].supported && messages[2].length == 2 && messages[2].a == 127);
    assert(messages[3].supported && messages[3].group == 3 && messages[3].a == 42 && messages[3].b == 91);
    assert(!messages[4].supported && !messages[5].supported && !messages[6].supported);
    assert(messages[7].word == messages[0].word);
    messages.clear();
    const std::uint32_t truncated[] = {cv(0xc0, 0), 0x50000000, cv(0x90, 1, 1)};
    assert(!decode(truncated, 3, append) && messages.size() == 1);
    const std::uint32_t reserved[] = {0x60000000, cv(0xc0, 0)};
    assert(!decode(reserved, 2, append) && messages.size() == 1);
    assert(pcValid(0,0) && pcValid(15,127) && !pcValid(-1,0) && !pcValid(16,0) &&
           !pcValid(0,-1) && !pcValid(0,128));
    std::puts("SELFTEST protocol framing, validity, group and duplicates PASS");
}
