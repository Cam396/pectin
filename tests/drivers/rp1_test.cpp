#include "rp1_endpoint.hpp"
#include "requests.hpp"
#include <initializer_list>
#include <cassert>
#include <cstdio>

using namespace pectin;

struct Bridge {
    uint32_t regs[0x9004/4]{};
    uint32_t &at(unsigned offset) { return regs[offset/4]; }
    uint32_t rd32(unsigned offset) {
        if (offset>=0x8000 && offset<0x9000)
            assert(at(0x9000)==(((at(0x18)>>8)&255)<<20));
        return at(offset);
    }
    void wr32(unsigned offset,uint32_t value) {
        assert(offset==0x18 || offset==0x9000);
        at(offset)=value;
    }
    Bridge() {
        at(0x9000)=0xc0ffee;
        at(0x4068)=0x30;
        at(0x8000)=0x00011de4;
        at(0x8004)=0x100006;
        at(0x8008)=0x02000002;
        at(0x8014)=at(0x400c)=0x80000000;
        at(0x4080)=at(0x4084)=0x1c;
        at(0x4070)=0xf00000;
    }
    rp1::Endpoint inspect() {
        const auto buses=at(0x18), index=at(0x9000);
        auto ep=rp1::discover(*this);
        assert(at(0x18)==buses && at(0x9000)==index);
        return ep;
    }
};

int main() {
    Bridge h;
    auto ep=h.inspect();
    assert(ep.base==0x1c00000000 && ep.classRevision==0x02000002);
    // Retain a different firmware bus, class and BAR offset. The RP1 probe
    // must not read any MAC registers or require an Ethernet class.
    h.at(0x18)=0x30300;
    h.at(0x8008)=0x08800003;
    h.at(0x8014)+=0x400000;
    ep=h.inspect();
    assert(ep.base==0x1c00400000 && ep.classRevision==0x08800003);
    for (auto off : {0x4068,0x8000,0x8004,0x8014,0x4070}) {
        Bridge missing;
        missing.at(off)=0;
        assert(!missing.inspect().base);
    }
    h.at(0x8014)=0x81000000;
    assert(!h.inspect().base);
    using namespace header;
    for (unsigned op=0;op<=RP1Watch+1;++op) {
        assert(accepts(Interface::i2c,op)==(op==RP1Inventory || op==RP1I2CTransfer));
        assert(accepts(Interface::spi,op)==(op==RP1Inventory || op==RP1SPITransfer));
        assert(accepts(Interface::gpio,op)==(op<=RP1Edges || op==RP1Watch));
    }
    puts("PASS RP1 discovery, bus restoration, ranges and controller isolation");
}
