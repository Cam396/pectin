#pragma once
#include "wifi_board_fdt.hpp"

// Non-owning view of the bounded firmware copy during platform discovery.
namespace pectin::firmware {
using wifi::FdtValue;
using wifi::load_be32;

template <size_t N> bool text(FdtValue v, const char (&s)[N]) noexcept {
    if (!v.bytes || v.size != N) return false;
    for (size_t i = 0; i < N; ++i) if (v.bytes[i] != static_cast<uint8_t>(s[i])) return false;
    return true;
}

template <size_t N> bool cells(FdtValue v, const uint32_t (&a)[N]) noexcept {
    if (!v.bytes || v.size != N * 4u) return false;
    for (size_t i = 0; i < N; ++i) if (load_be32(v.bytes + 4u * i) != a[i]) return false;
    return true;
}

struct Tree {
    constexpr Tree(const uint8_t *p, uint32_t n) noexcept : data(p), size(n) {}
    const uint8_t *data;
    uint32_t size;
    FdtValue get(const char *node, const char *key) const noexcept {
        return wifi::find_fdt_property(data, size, node, key);
    }
    bool enabled(const char *node) const noexcept {
        const auto v = get(node, "status");
        return !v.bytes || text(v, "okay") || text(v, "ok");
    }
    uint32_t ph(const char *node) const noexcept {
        const auto v = get(node, "phandle");
        const uint32_t h = v.size == 4u ? load_be32(v.bytes) : 0u;
        return h == 0xffffffffu ? 0u : h;
    }
};
} // namespace pectin::firmware
