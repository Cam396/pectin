#pragma once

#include "scanout.hpp"

namespace pectin::display::cursor {

// 26B131 submits a BGRA cursor surface independently of the size of its
// destination in output pixels. Match the display's advertised RGB scale.
constexpr unsigned layer = 1;
constexpr uint32_t mask = 1u << layer;
constexpr unsigned source_side = 128;
constexpr unsigned source_bytes = source_side * source_side * sizeof(uint32_t);
constexpr unsigned max_scale = 4;
constexpr unsigned output_side = source_side * max_scale;
constexpr unsigned bank_bytes = output_side * output_side * sizeof(uint32_t);
constexpr unsigned banks = 3;

// Pack the visible rows at the same alignment as the desktop scanout.
constexpr unsigned row_bytes(unsigned width) noexcept {
    return (width * sizeof(uint32_t) + 63u) & ~63u;
}
static_assert(row_bytes(output_side) * output_side <= bank_bytes);

struct Update {
    uint32_t surface;
    scanout::Rect source;
    scanout::Rect destination;

    // Called only for a complete 26B131 swap record. A missing update bit
    // preserves the last cursor, including during desktop-only flips.
    static Update read(const uint32_t *record) noexcept {
        const auto rect = [record](unsigned offset) {
            const auto *v = record + offset / 4 + layer * 4;
            return scanout::Rect{int32_t(v[0]), int32_t(v[1]), int32_t(v[2]), int32_t(v[3])};
        };
        if (record[0x150 / 4] & mask) return {};
        return {record[0x9c / 4 + layer], rect(0xac), rect(0x10c)};
    }

    bool accepts(const scanout::Image &image, uint32_t format) const noexcept {
        return format == 0x42475241u && image.pixels && !(uintptr_t(image.pixels) & 3u) &&
               !(image.pitch & 3u) && image.pitch >= uint64_t(image.width) * 4 &&
               source.fits(image.width, image.height) &&
               source.width <= int32_t(source_side) && source.height <= int32_t(source_side) &&
               (uint64_t(source.y) + source.height - 1) * image.pitch +
                   (uint64_t(source.x) + source.width) * 4 <= image.bytes &&
               destination.width > 0 && destination.width <= int32_t(output_side) &&
               destination.height > 0 && destination.height <= int32_t(output_side);
    }
};

// The destination is already relative to this output, with the click
// offset applied by macOS. Transparent pixels count towards its bounds.
// Compare in cached RAM. Position and image can change independently and
// QuartzCore can reuse the same IOSurface for successive images.
struct Snapshot {
    uint32_t *pixels{};
    scanout::Rect rect{};
    int32_t width{}, height{};

    enum Change { unchanged, position, bitmap };

    Change refresh(const Update &update, const scanout::Image &image) noexcept {
        const auto &source = update.source;
        const auto &destination = update.destination;
        bool changed = width != source.width || height != source.height ||
                       rect.width != destination.width || rect.height != destination.height;
        const bool moved = rect.x != destination.x || rect.y != destination.y;
        width = source.width;
        height = source.height;
        rect = destination;
        auto *dst = pixels;
        for (int y = 0; y < height; ++y) {
            const auto *row = reinterpret_cast<const uint32_t *>(
                image.pixels + (uint64_t(source.y) + y) * image.pitch) + source.x;
            for (int x = 0; x < width; ++x) {
                const uint32_t pixel = row[x];
                if (dst[x] != pixel) {
                    dst[x] = pixel;
                    changed = true;
                }
            }
            dst += source_side;
        }
        return changed ? bitmap : moved ? position : unchanged;
    }

    void upload(volatile uint32_t *dst) const noexcept {
        // Only a new image or size needs resampling. A move reuses this
        // bank, including when clipping exposes previously hidden pixels.
        scanout::Samples sy(height, rect.height);
        for (int y = 0; y < rect.height; ++y, sy.advance()) {
            const auto *row = pixels + sy.index * source_side;
            scanout::Samples sx(width, rect.width);
            for (int x = 0; x < rect.width; ++x, sx.advance()) dst[x] = row[sx.index];
            dst += row_bytes(rect.width) / sizeof(uint32_t);
        }
    }
};

struct Placement {
    uint32_t position, size, offset, pitch;
};

inline bool place(scanout::Rect rect, uint32_t width, uint32_t height, Placement &out) noexcept {
    const int64_t x = rect.x, y = rect.y;
    const int64_t left = x < 0 ? 0 : x, top = y < 0 ? 0 : y;
    const int64_t right = x + rect.width > width ? width : x + rect.width;
    const int64_t bottom = y + rect.height > height ? height : y + rect.height;
    if (left >= right || top >= bottom) return false;
    const uint32_t pitch = row_bytes(rect.width);
    out = {uint32_t(top << 16 | left), uint32_t((bottom - top - 1) << 16 | (right - left - 1)),
           uint32_t((top - y) * pitch + (left - x) * 4), pitch};
    return true;
}

// A desktop-only flip may reuse the image from an earlier display list.
// Keep track of which image the live and pending lists still reference.
struct Storage {
    unsigned images[banks]{};
    unsigned current{};

    unsigned available(unsigned live, unsigned pending) const noexcept {
        unsigned next = 0;
        while ((live < banks && images[live] == next) ||
               (pending < banks && images[pending] == next)) ++next;
        return next;
    }
};

} // namespace pectin::display::cursor
