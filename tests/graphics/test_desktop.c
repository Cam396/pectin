#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "desktop.h"

int main(void) {
    PectinDesktopLayer layer = {
        .target = {.width=1920, .height=1080, .format=80},
        .area = {0, 0, 1920, 1080},
        .shader = "Xhfcx",
    };
    assert(pectin_desktop_action(layer) == PECTIN_FILL_LAYER);
    layer.origin = true;
    layer.x = 100;
    assert(pectin_desktop_action(layer) == PECTIN_SKIP_LAYER);

    layer.bound = true;
    layer.shader = "TcimXhfc_Isrc";
    layer.source = (PectinBitmap){.width=1536, .height=128};
    // A blank texture cannot authorize painting a synthetic background.
    assert(pectin_desktop_action(layer) == PECTIN_SKIP_LAYER);
    layer.samples = 32;
    assert(pectin_desktop_action(layer) == PECTIN_SKIP_LAYER);
    uint8_t sample = 0;
    layer.source.base = &sample;
    assert(pectin_desktop_action(layer) == PECTIN_IMAGE_LAYER);

    layer.shader = "TmuaXhfc_IsrcFx";
    layer.source.width = 448;
    layer.source.height = 192;
    layer.area = (PectinLayer){100, 50, 448, 192};
    // A populated texture with the old banner signature is ordinary image content.
    assert(pectin_desktop_action(layer) == PECTIN_IMAGE_LAYER);
    layer.source.height = 256;
    assert(pectin_desktop_action(layer) == PECTIN_IMAGE_LAYER);
    layer.shader = "glass_background";
    assert(pectin_desktop_action(layer) == PECTIN_SKIP_LAYER);
    layer.shader = NULL;
    layer.source.width = 164;
    layer.source.height = 360;
    layer.x = 12;
    assert(pectin_desktop_action(layer) == PECTIN_SKIP_LAYER);
    layer.x = 13;
    assert(pectin_desktop_action(layer) == PECTIN_IMAGE_LAYER);
    layer.target.width = 1023;
    layer.origin = false;
    assert(pectin_desktop_action(layer) == PECTIN_SKIP_LAYER);
    layer.quad = true;
    assert(pectin_desktop_action(layer) == PECTIN_IMAGE_LAYER);
    layer.source.width = layer.source.height = 32;
    layer.source.format = 80;
    assert(pectin_desktop_action(layer) == PECTIN_SKIP_LAYER);
    layer.surface = true;
    assert(pectin_desktop_action(layer) == PECTIN_IMAGE_LAYER);
    puts("PASS desktop fills, Dock, banners, widget edges, lookup textures and offscreen placement");
}
