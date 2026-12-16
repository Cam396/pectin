#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <pthread.h>
#include "../../graphics/compiler/mfcs.h"
#define os_unfair_lock pthread_mutex_t
#define OS_UNFAIR_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
#define os_unfair_lock_lock pthread_mutex_lock
#define os_unfair_lock_unlock pthread_mutex_unlock
#include "../../graphics/compositor/stage_damage.inc"

static void region(uint32_t sid, unsigned w, unsigned h, unsigned x0, unsigned y0, unsigned x1, unsigned y1) {
    rv_sd_region(sid, w, h, &(struct mfrp_damage){x0, y0, x1, y1});
}

static void sparse(void) {
    const unsigned w = 1920, h = 1080;
    int boxes[RV_SD_MAX_RECTS][4];
    assert(rv_sd_take(2, w, h, 5, 0, boxes) == -1);
    uint32_t mask[8] = {0};
    struct mfrp_damage d = {0, 0, w, h, mask, 128, 64};
    for (unsigned i = 0; i < 255; ++i) {
        mask[i / 32] = 1u << (i % 32);
        rv_sd_region(2, w, h, &d);
        assert(rv_sd_take(2, w, h, 5, 0, boxes) == 1);
        assert(boxes[0][0] == i % 15 * 128 && boxes[0][1] == i / 15 * 64);
        assert(boxes[0][2] == boxes[0][0] + 128);
        assert(boxes[0][3] == (i >= 240 ? h : boxes[0][1] + 64));
        mask[i / 32] = 0;
    }
    mask[0] = 1;
    mask[7] = 1u << 30;
    for (unsigned i = 0; i < 2; ++i) {
        rv_sd_region(2, w, h, &d);
        assert(rv_sd_take(2, w, h, 5, 0, boxes) == 2);
        assert(boxes[0][2] == 128 && boxes[0][3] == 64);
        assert(boxes[1][0] == 1792 && boxes[1][1] == 1024);
    }
    d.x0 = 1792;
    d.y0 = 1024;
    rv_sd_region(2, w, h, &d);
    assert(rv_sd_take(2, w, h, 5, 0, boxes) == 1 && boxes[0][0] == 1792);
    mask[7] = 0;
    rv_sd_region(2, w, h, &d);
    assert(rv_sd_take(2, w, h, 5, 0, boxes) == -1);
    d.step_y = 32;
    rv_sd_region(2, w, h, &d);
    assert(rv_sd_take(2, w, h, 5, 0, boxes) == -1);
}

int main(void) {
    sparse();
    int boxes[RV_SD_MAX_RECTS][4];
    const unsigned w = 4096, h = 2160;
    assert(rv_sd_take(1, w, h, 5, 0, boxes) == -1);
    assert(rv_sd_take(1, w, h, 5, 0, boxes) == 0);
    region(1, w, h, 4095, 2159, w, h);
    region(1, w, h, 0, 0, w, 64);
    assert(rv_sd_take(1, w, h, 5, 0, boxes) == 2);
    assert(boxes[0][0] == 0 && boxes[0][2] == w && boxes[0][3] == 64);
    assert(boxes[1][0] == 3968 && boxes[1][1] == 2112 && boxes[1][2] == w && boxes[1][3] == h);

    const float tri[] = {4,4, 28,4, 4,28};
    rv_sd_draw(1, w, h, tri, 2, NULL, 3, 0, 0, 0, w, h);
    for (int pass = 0; pass < 2; ++pass) {
        // A conversion may consume damage between submission and completion.
        region(1, w, h, 128, 0, 256, 64);
        assert(rv_sd_take(1, w, h, 5, 0, boxes) == 1);
        assert(boxes[0][0] == pass * 128 && boxes[0][2] == 256);
    }
    region(1, w, h, 0, 0, w+1, 1);
    assert(rv_sd_take(1, w, h, 5, 0, boxes) == -1);
    region(1, w, h, 0, 0, 0, 0);
    assert(rv_sd_take(1, w, h, 5, 0, boxes) == -1);
    region(1, w-1, h, 0, 0, 1, 1);
    assert(rv_sd_take(1, w, h, 5, 0, boxes) == -1);
    rv_sd_break(1);
    assert(rv_sd_take(1, w, h, 5, 0, boxes) == -1);
    assert(rv_sd_take(1, w, h, 6, 0, boxes) == -1);
    assert(rv_sd_take(1, w, h, 6, 1, boxes) == -1);
    assert(rv_sd_take(1, w/2, h, 6, 0, boxes) == -1);
    puts("PASS scanout damage");
}
