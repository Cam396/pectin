#include "requests.hpp"
#include "line.hpp"
#include "transaction.hpp"
#include "ssi.hpp"
#include <cassert>
#include <vector>
#include <cstdio>
using namespace pectin;

struct Registers {
    uint32_t data[128]{};
    unsigned rd32(unsigned r) const { return data[r/4]; }
    void wr32(unsigned r,unsigned v) {
        if (r >= 0x3000) data[(r-0x3000)/4] &= ~v;
        else if (r >= 0x2000) data[(r-0x2000)/4] |= v;
        else data[r/4]=v & ~(1u<<28);
    }
};
struct Wire {
    bool abort=false, stuck=false;
    unsigned active=0, pending=0;
    std::vector<unsigned> commands;
    unsigned rd32(unsigned r) {
        using namespace i2c;
        switch(r) {
        case kDwIcEnable: case kDwIcEnableStatus: return active;
        case kDwIcStatus: return (stuck ? 0u : kDwStatusTfnf) | (pending ? kDwStatusRfne : 0u);
        case kDwIcTxAbrtSource: return abort ? 1u : 0u;
        case kDwIcRawIntrStat: return abort ? kDwIntrTxAbrt :
            commands.size() && (commands.back()&kDwCmdStop) ? kDwIntrStopDet : 0;
        case kDwIcDataCmd: assert(pending==1); pending--; return 44;
        default: return 0;
        }
    }
    void wr32(unsigned r, unsigned v) {
        if (r==i2c::kDwIcEnable) active=v&1;
        if (r==i2c::kDwIcDataCmd) {
            commands.push_back(v);
            if (v&i2c::kDwCmdRead) pending++;
        }
    }
};
struct Ssi {
    unsigned config=0, active=0, selected=0, width=7, frequency=0;
    bool stuck=false, overflow=false;
    std::vector<unsigned> fifo;
    unsigned rd32(unsigned off) {
        switch(off) {
        case 0: return config;
        case 0x28: return (stuck ? 0 : 2) | (fifo.empty()?0:8);
        case 0x34: return overflow ? 8 : 0;
        case 0x60: { auto v=fifo.front(); fifo.erase(fifo.begin()); return v; }
        default: return 0;
        }
    }
    void wr32(unsigned off,unsigned val) {
        if (off==0) config=val&(width|0xc0);
        if (off==8) active=val;
        if (off==0x10) selected=val;
        if (off==0x14) frequency=val;
        if (off==0x60) { assert(active && selected && fifo.size()<4); fifo.push_back(val); }
    }
};
int main(){
    using namespace header;
    constexpr serial::Line wire{230400,16,1,2,false};
    static_assert(wire.valid() && wire.format()==0x70 && wire.divisor()==1736);
    static_assert(serial::Line{19200,14,3,4,false}.format()==0x5e);
    static_assert(!serial::Line{0,16,1,2,false}.valid());
    static_assert(!serial::Line{94,16,1,2,false}.valid());
    static_assert(!serial::Line{230400,15,1,2,false}.valid());
    static_assert(serial::receiveEvent(0x872)==serial::pd_op(26));
    static_assert(serial::receiveEvent(0x221)==serial::pd_op(24));
    static_assert(serial::receiveEvent(0x1ff)==serial::pd_op(23));
    serial::Queue q{};
    for (unsigned i=0;i<q.capacity;++i) q.push(uint8_t(i));
    assert(q.flags()&serial::kPdSTxqFull);
    for (unsigned i=0;i<150;++i) { assert(q.pop()==i); q.push(i); }
    for (unsigned i=0;i<q.capacity;++i) assert(q.pop()==uint8_t(i+150));
    assert(q.flags()&serial::kPdSTxqEmpty);
    Bank<Registers> pins{};
    Claims claims{};
    int owner, other;
    pins.control.wr32(17*8+4,31);
    pins.pads.wr32(72,0x56);
    pins.rio.wr32(0,1<<10);
    claims.reserved=bit(14);
    assert(!claims.claim(pins,14,&owner,0,true,true));
    assert(!claims.claim(pins,28,&owner,0,true,true));
    assert(!claims.claim(pins,4,&owner,0,true,true)); // alternate function
    assert(claims.claim(pins,17,&owner,0,true,true));
    assert(pins.rio.rd32(0)==(bit(17)|bit(10)) && pins.rio.rd32(4)==bit(17));
    assert(!claims.claim(pins,17,&other,0,false,false));
    claims.release(pins,17,&other);
    assert(claims.used==bit(17));
    claims.release(pins,17,&owner);
    assert(!claims.used && pins.rio.rd32(0)==bit(10) && !pins.rio.rd32(4));
    assert(pins.pads.rd32(72)==0x56 && pins.control.rd32(17*8+4)==31);
    assert(claims.claim(pins,17,&owner,1,false,false));
    pins.control.wr32(17*8,3u<<20);
    assert(pins.edges(17)==3 && (pins.pads.rd32(72)&12)==8);
    RP1Request r{};
    assert(!valid(0,r)); r.version=1;
    assert(valid(0,r) && !valid(99,r));
    r.timeoutMs=1;
    assert(valid(RP1Edges,r) && !valid(RP1Read,r));
    r.timeoutMs=1001;
    assert(!valid(RP1Edges,r));
    r.timeoutMs=0;
    r.target=0x44; r.writeCount=1; r.readCount=4;
    assert(valid(RP1I2CTransfer,r)); r.readCount=257;
    assert(!valid(RP1I2CTransfer,r));
    r.target=0x78; r.readCount=1;
    assert(!valid(RP1I2CTransfer,r)); r.target=1; r.hz=1000000;
    assert(valid(RP1SPITransfer,r)); r.mode=4; assert(!valid(RP1SPITransfer,r));
    unsigned ticks=0;
    auto now=[&](){ return ++ticks; };
    uint8_t input[256]{1,2,3,4}, output[256]{};
    for (unsigned kind=0;kind<5;kind++) {
        Wire bus;
        bus.abort=kind==3; bus.stuck=kind==4;
        auto status=i2c::transfer(bus,now,200000000,100000,0x44,input,kind==1?0:2,output,kind==2?0:2);
        assert(status==(kind<3 ? i2c::Result::success : kind==3 ? i2c::Result::noDevice : i2c::Result::failed) && !bus.active);
        if (!kind) assert((bus.commands==std::vector<unsigned>{1,2,0x500,0x300}) && output[1]==44);
        if (kind==1) assert((bus.commands==std::vector<unsigned>{0x100,0x300}));
        if (kind==2) assert((bus.commands==std::vector<unsigned>{1,0x202}));
    }
    assert(spi::divisor(200000000,3000000)==68);
    assert(!spi::divisor(200000000,1));
    for(unsigned mode=0;mode<4;mode++) for(unsigned kind=0;kind<4;kind++) {
        Ssi bus;
        if (kind==1) bus.width=7<<16;
        bus.stuck=kind==2;bus.overflow=kind==3;
        std::vector<bool> cs;
        auto select=[&](bool on){cs.push_back(on);};
        auto ok=spi::exchange(bus,now,select,200000000,1000000,mode,1,input,output,256);
        assert(ok==(kind<2) && !bus.active && !bus.selected && bus.frequency==200);
        assert((cs==std::vector<bool>{true,false}));
        if (ok) for (unsigned i=0;i<256;i++) assert(input[i]==output[i]);
    }
    puts("RP1 pin ownership, requests, repeated starts, SPI modes and aborts passed");
}
