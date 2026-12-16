#pragma once
// Direct diagnostics for timeouts and faults when IOLog cannot make
// progress. Stage 1 supplies the one selected PL011 in the Apple tree.
#include "vma2_kpi.hpp"

namespace pectin::uartlog {
inline constexpr uint64_t headerPA=0x1c00030000ULL;
inline constexpr uint64_t debugPA=0x107d001000ULL;
inline constexpr uint32_t kUartDr=0, kUartFr=0x18, kUartFrTxff=1u<<5;

struct State {
    MmioRegion port;
    uint64_t physical;
    volatile uint32_t lock;
};
inline State g_uart{};
inline bool ready() { return g_uart.physical != 0; }

// Called once before any device driver can emit a direct diagnostic.
inline void init() noexcept {
    auto *node=kpi_IOBSDRegistryEntryForDeviceTree("/arm-io/uart0");
    if (!node) return;
    auto *reg=kpi_IORegistryEntry_copyProperty(node,"reg");
    kpi_OSObject_release(reinterpret_cast<OSObject *>(node));
    if (!reg) return;
    const auto *data=reinterpret_cast<const OSData *>(reg);
    uint64_t range[2]{};
    if (kpi_OSMetaClassBase_metaCast(reg,"OSData") && kpi_OSData_getLength(data)==sizeof(range))
        mem_copy(range,kpi_OSData_getBytesNoCopy(data),sizeof(range));
    kpi_OSObject_release(reg);
    const auto pa=range[0]+(1ULL<<36);
    if ((pa==debugPA || pa==headerPA) && range[1]==4096 &&
        g_uart.port.map(pa,0x100) && (g_uart.port.rd32(0x30)&0x101)==0x101)
        g_uart.physical=pa;
}

inline bool transmit(MmioRegion &reg, char c) noexcept {
    if (reg.rd32(kUartFr) & kUartFrTxff) {
        uint64_t start, now, freq;
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
        __asm__ volatile("isb\nmrs %0, cntvct_el0" : "=r"(start));
        while (reg.rd32(kUartFr) & kUartFrTxff) {
            __asm__ volatile("mrs %0, cntvct_el0" : "=r"(now));
            if (now - start >= (freq >> 9)) return false;
        }
    }
    reg.wr32(kUartDr, static_cast<unsigned char>(c));
    return true;
}

inline size_t fmt_num(char *out, uint64_t v, unsigned base, bool upper, bool neg,
                      unsigned width, bool zero) noexcept {
    char tmp[24];
    size_t n = 0;
    do {
        const unsigned d = static_cast<unsigned>(v % base);
        tmp[n++] = static_cast<char>(d < 10u ? '0' + d : (upper ? 'A' : 'a') + d - 10u);
        v /= base;
    } while (v && n < sizeof(tmp));
    size_t len = 0;
    const size_t digits = n + (neg ? 1u : 0u);
    if (neg && zero) out[len++] = '-';
    for (size_t p = digits; p < width && len < 22u; ++p) out[len++] = zero ? '0' : ' ';
    if (neg && !zero) out[len++] = '-';
    while (n) out[len++] = tmp[--n];
    return len;
}

/* Format fmt with args[] into buf (always NUL-terminated); returns the length. */
inline size_t vformat(char *buf, size_t cap, const char *fmt, const uint64_t *args,
                      size_t nargs) noexcept {
    size_t o = 0, ai = 0;
    auto put = [&](char c) noexcept { if (o + 1u < cap) buf[o++] = c; };
    for (const char *f = fmt; *f; ++f) {
        if (*f != '%') { put(*f); continue; }
        ++f;
        if (*f == '%') { put('%'); continue; }
        bool zero = false;
        unsigned width = 0, lcount = 0;
        if (*f == '0') { zero = true; ++f; }
        while (*f >= '0' && *f <= '9') width = width * 10u + static_cast<unsigned>(*f++ - '0');
        while (*f == 'l') { ++lcount; ++f; }
        const uint64_t a = ai < nargs ? args[ai++] : 0ULL;
        char num[48];
        size_t nl = 0;
        switch (*f) {
            case 'd': case 'i': {
                const int64_t sv = lcount ? static_cast<int64_t>(a)
                                          : static_cast<int64_t>(static_cast<int32_t>(a));
                nl = fmt_num(num, sv < 0 ? static_cast<uint64_t>(-sv) : static_cast<uint64_t>(sv),
                             10u, false, sv < 0, width, zero);
                break;
            }
            case 'u':
                nl = fmt_num(num, lcount ? a : (a & 0xffffffffULL), 10u, false, false, width, zero);
                break;
            case 'x': case 'X':
                nl = fmt_num(num, lcount ? a : (a & 0xffffffffULL), 16u, *f == 'X', false, width, zero);
                break;
            case 'p':
                put('0'); put('x');
                nl = fmt_num(num, a, 16u, false, false, 0u, false);
                break;
            case 'c':
                num[0] = static_cast<char>(a);
                nl = 1;
                break;
            case 's': {
                const char *str = reinterpret_cast<const char *>(a);
                if (!str) str = "(null)";
                for (; *str; ++str) put(*str);
                break;
            }
            case 0:
                --f;   /* trailing '%': stop at the NUL */
                break;
            default:
                put('%'); put(*f);
                break;
        }
        for (size_t i = 0; i < nl; ++i) put(num[i]);
    }
    buf[o] = 0;
    return o;
}

inline void write_line(const char *line, size_t len) noexcept {
    if (!ready()) return;
    auto &s=g_uart;
    if (__atomic_exchange_n(&s.lock,1u,__ATOMIC_ACQUIRE)) return;
    for (size_t i=0;i<len;++i) {
        if (line[i]=='\n' && !transmit(s.port,'\r')) break;
        if (!transmit(s.port,line[i])) break;
    }
    __atomic_store_n(&s.lock,0u,__ATOMIC_RELEASE);
}

template <typename... Args>
inline void log(const char *fmt, Args... args) noexcept {
    char buf[256];
    size_t len;
    if constexpr (sizeof...(Args) == 0) {
        len = vformat(buf, sizeof(buf), fmt, nullptr, 0u);
    } else {
        const uint64_t packed[sizeof...(Args)] = {to_darwin_vararg(args)...};
        len = vformat(buf, sizeof(buf), fmt, packed, sizeof...(Args));
    }
    write_line(buf, len);
}

}  // namespace pectin::uartlog

/* klog + direct UART copy, for V3D lines that must survive (faults, timeouts, resets). */
#define vlog(...)                              \
    do {                                       \
        ::pectin::klog(__VA_ARGS__);            \
        ::pectin::uartlog::log(__VA_ARGS__);    \
    } while (0)
