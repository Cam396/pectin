#pragma once
#include "stream.hpp"

namespace pectin::serial {
// IOSerialFamily gives rates and frame lengths in half units. PL011
// latches the full 16.6 divisor on the following LCR_H write.
struct Line {
    uint32_t rate, bits, parity, stops;
    bool sendBreak;
    constexpr uint32_t divisor() const {
        if (!rate || rate>6250000) return 0;
        const auto d=(400000000u+rate/2)/rate; // RP1's verified 50 MHz XOSC
        return d>=64 && d<0x400000 ? d : 0;
    }
    constexpr bool valid() const {
        return divisor() && bits>=10 && bits<=16 && !(bits&1) &&
               (stops==2 || stops==4) && parity>=1 && parity<=5;
    }
    constexpr uint32_t format() const {
        return ((bits/2-5)<<5) | 16 | (stops==4 ? 8 : 0) |
               (parity>1 ? 2 : 0) | (parity==3 || parity==5 ? 4 : 0) |
               (parity>=4 ? 128 : 0) | sendBreak;
    }
};

// PL011 DR can flag a previous overrun on an otherwise valid byte.
// Give IOSerialFamily the overflow event before handing it that byte.
constexpr unsigned receiveEvent(unsigned sample) {
    if (sample&0x800) return pd_op(26); // PD_E_HW_OVERRUN_ERROR
    if (sample&0x400) return kPdRs232ELineBreak;
    if (sample&0x200) return pd_op(24); // PD_E_INTEGRITY_ERROR
    if (sample&0x100) return pd_op(23); // PD_E_FRAMING_ERROR
    return kPdEValidDataByte;
}
struct Queue {
    static constexpr unsigned capacity=4096;
    unsigned first, count;
    uint16_t bytes[capacity];
    void clear() { first=count=0; }
    void push(uint16_t c) { bytes[(first+count++)%capacity]=c; }
    unsigned event() const { return count ? receiveEvent(bytes[first]) : kPdEEoq; }
    uint8_t pop() {
        auto c=bytes[first];
        first=(first+1)%capacity;
        --count;
        return c;
    }
    unsigned flags() const {
        return (count==0 ? kPdSTxqEmpty : 0) | (count<=capacity/4 ? kPdSTxqLowWater : 0) |
               (count>=capacity*3/4 ? kPdSTxqHighWater : 0) | (count==capacity ? kPdSTxqFull : 0);
    }
};
} // namespace pectin::serial
