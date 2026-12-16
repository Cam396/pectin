// Starts the HEVC decoder of ../src when the GPU plug-in is loaded into an app.
// It waits for VideoToolbox to appear and loads nothing by itself.
#include <os/log.h>
#include <stdlib.h>
#include <string.h>
#include "../src/provider.h"
static void hevcNote(const char *what, int value) {
    static os_log_t log;
    if (!log) log = os_log_create("io.github.cosmo.pectin.hevc", "decoder");
    os_log(log, "%{public}s %{public}s %d", getprogname(), what, value);
}
__attribute__((constructor)) static void hevcStart(void) {
    const char *p = getprogname();
    if (p && !strcmp(p, "WindowServer")) return;
    mhp_note = hevcNote;
    mhp_install();
}
