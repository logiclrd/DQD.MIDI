#include "../../native/macos/protocol.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
using namespace dm_macos;

unsigned assertions=0;
void check(bool value,const char* what) {
    ++assertions;
    if(!value){std::fprintf(stderr,"FAIL: %s\n",what);std::exit(1);}
}
struct Message {
    std::array<uint8_t,3> bytes{};
    unsigned length{};
};
struct Capture {
    std::array<Message,32> messages{};
    unsigned count{};
    bool operator()(const uint8_t* b,unsigned n) noexcept {
        if(count==messages.size())return false;
        auto& m=messages[count++];
        m.length=n;
        for(unsigned i=0;i<n;++i)m.bytes[i]=b[i];
        return true;
    }
};
int main() {
    // Independent literal words and channel bytes: all seven families,
    // extrema, low/high channels, zero-velocity note-on, release velocity,
    // program/channel pressure padding and asymmetric pitch bend.
    constexpr uint32_t words[]{
        0x2080007fu,0x209f7f00u,0x20a07f01u,0x20bf007fu,0x20c00000u,
        0x20cf7f00u,0x20d07f00u,0x20ef2a5bu,0x20e00000u,0x20ef7f7fu,
        0x209f7f00u,0x209f7f00u
    };
    constexpr Message expected[]{
        {{0x80,0,127},3},{{0x9f,127,0},3},{{0xa0,127,1},3},{{0xbf,0,127},3},
        {{0xc0,0,0},2},{{0xcf,127,0},2},{{0xd0,127,0},2},{{0xef,42,91},3},
        {{0xe0,0,0},3},{{0xef,127,127},3},{{0x9f,127,0},3},{{0x9f,127,0},3}
    };
    for(unsigned group=0;group<16;++group) {
        uint32_t selected[std::size(words)]{};
        for(unsigned i=0;i<std::size(words);++i)
            selected[i]=words[i]|(group<<24);
        Capture c{};
        check(decode(selected,std::size(selected),group,c)==DecodeResult::Complete,"own group decode");
        check(c.count==std::size(expected),"exact message count");
        for(unsigned i=0;i<c.count;++i) {
            check(c.messages[i].bytes==expected[i].bytes&&c.messages[i].length==expected[i].length,"exact literal bytes");
            check(encode(group,expected[i].bytes.data(),expected[i].length)==selected[i],"exact literal word");
        }
        Capture other{};
        check(decode(selected,std::size(selected),(group+1)%16,other)==DecodeResult::Complete&&!other.count,"group filter");
    }
    constexpr uint32_t mixed[]{
        0x00000000u,0x10f80000u,0x30110000u,0x23907f7fu,
        0x50000000u,0x23907f7fu,0x23907f7fu,0x23907f7fu,
        0xd0000000u,0,0,0,0xf0000000u,0,0,0,
        0x23903c01u,0x20903c02u,0x2f903c03u,0x23903c01u
    };
    Capture m{};
    check(decode(mixed,std::size(mixed),3,m)==DecodeResult::Complete&&m.count==2,"unsupported widths and group isolation");
    check(m.messages[0].bytes==std::array<uint8_t,3>{0x90,60,1}&&
        m.messages[0].bytes==m.messages[1].bytes,"identical repeat survives");
    for(uint32_t bad:{0x20700101u,0x20f00101u,0x20908000u,0x20900080u,
        0x20c00001u,0x20d08000u,0x60000000u,0x80000000u,0xe0000000u,
        0x30000000u,0x50000000u,0xd0000000u,0xf0000000u}) {
        Capture c{};
        check(decode(&bad,1,0,c)==DecodeResult::Malformed&&!c.count,"malformed/reserved/truncated");
    }
    const uint32_t unexpected[]{0x40900000u,0};
    Capture c{};
    check(decode(unexpected,2,0,c)==DecodeResult::UnexpectedProtocol&&!c.count,"no private MIDI-2 conversion");
    check(decode(nullptr,1,0,c)==DecodeResult::Malformed,"null nonempty");
    check(decode(nullptr,0,0,c)==DecodeResult::Complete,"empty");
    check(decode(words,1,16,c)==DecodeResult::Malformed,"invalid group");
    auto retire=[](const uint8_t*,unsigned) noexcept{return false;};
    check(decode(words,std::size(words),0,retire)==DecodeResult::Retired,"capture termination stops parsing");
    {
        GroupKnowledge in{},out{};
        for(auto* k:{&in,&out}){
            unsigned dir=k==&in?2u:1u;
            k->add(1,3,1,true,dir);
            k->add(2,5,1,true,dir);
            k->add(3,15,1,false,dir);
        }
        check(in.supported==32&&in.unsupported==32768,"remote output, disabled bidirectional");
        check(out.supported==8&&out.unsupported==32768,"remote input, disabled bidirectional");
        check((in.covered|out.covered)==(32768|32|8),"uncovered complement unknown");
        GroupKnowledge empty{},full{},none{};
        full.add(3,0,16,true,1);none.add(3,0,16,false,2);
        check(empty.valid&&!empty.covered&&!empty.supported&&!empty.unsupported,"absent information unknown");
        check(full.supported==65535&&!full.unsupported,"explicit full support");
        check(none.unsupported==65535&&!none.supported,"explicit known empty support");
        in.add(2,5,1,false,2);check(!in.valid&&!in.supported&&!in.unsupported,"contradictory overlapping block invalidates knowledge");
        out.add(1,16,1,true,1);check(!out.valid&&!out.supported&&!out.unsupported,"invalid bounds invalidate partial knowledge");
        for(unsigned direction:{4,255}){
            GroupKnowledge invalid{};invalid.add(direction,0,1,true,1);
            check(!invalid.valid&&!invalid.covered,"invalid direction");
        }
        for(unsigned count:{0,2,17}){
            GroupKnowledge invalid{};invalid.add(3,15,count,true,2);
            check(!invalid.valid&&!invalid.covered,"invalid span");
        }
        GroupKnowledge partial{};
        partial.add(0,3,1,true,1);partial.add(1,5,1,true,1);partial.add(3,15,1,false,1);
        check(partial.valid&&partial.uncertain==8&&partial.supported==32&&partial.unsupported==32768,
            "SDK unknown direction leaves only that range unknown");
        partial.add(1,3,1,false,1);
        check(partial.valid&&partial.supported==32&&partial.unsupported==32768,
            "potential overlap with unknown direction does not invent directional facts");
        partial.add(0,5,1,true,1);
        check(partial.valid&&!partial.supported&&partial.unsupported==32768,
            "unknown direction range masks overlapping prior fact independent of order");
        partial.add(1,5,1,false,1);
        check(!partial.valid,"two explicit contradictory directional claims remain invalid");
        GroupKnowledge independent{};independent.add(1,0,1,true,1);independent.add(2,0,1,false,1);
        check(independent.valid&&independent.supported==1&&!independent.unsupported,"opposite directions may overlap without conflicting");
    }
    std::printf("B3 portable UMP parser and partial group masks: PASS %u assertions\n",assertions);
}
