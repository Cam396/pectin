#include "usb_storage_rp1.hpp"
#include <cassert>
#include <cstdio>
#include <thread>

using namespace pectin::usb_stor;

static constexpr auto drive = Attachment::ticket(17, 1, 3);
static constexpr auto next = Attachment::ticket(18, 1, 3);

static void cancel_unfinished(bool publishing, bool deferred) {
    Attachment slot{};
    assert(slot.claim(drive));
    BulkDeviceConfig transport{};
    transport.owner = &slot;
    transport.ticket = drive;
    assert(transport.connected() && !slot.available(17));
    if (deferred) assert(slot.defer(drive));
    if (publishing) assert(slot.begin(drive, deferred));
    assert(!slot.detach(0, 3, []{ assert(false); }));
    assert(!slot.detach(1, 2, []{ assert(false); }));
    assert(slot.detach(1, 3, []{ assert(false); }));
    assert(!slot.detach(1, 3, []{ assert(false); }));
    assert(!slot.claim(next));
    assert(!slot.defer(drive) && !slot.publish(drive));
    assert(!slot.available(17) && !transport.connected());
    slot.abandon(drive);
    assert(slot.claim(next));
    assert(!slot.available(17) && !transport.connected());
    assert(slot.begin(next, false));
    assert(slot.publish(next));
    slot.abandon(drive);
    assert(slot.available(18) && !slot.available(17));
    assert(!transport.connected());
}

static void reuse(bool deferred) {
    Attachment slot{};
    assert(slot.claim(drive));
    if (deferred) assert(slot.defer(drive));
    else {
        assert(slot.begin(drive, false));
        assert(slot.publish(drive));
    }
    const auto stale = slot.current();
    assert(slot.available(17));
    int calls = 0;
    assert(slot.detach(1, 3, [&] {
        assert(!slot.available(17));
        assert(!slot.claim(next));
        assert(!slot.detach(1, 3, []{ assert(false); }));
        ++calls;
    }));
    assert(calls == 1 && slot.claim(next));
    assert(slot.defer(next));
    assert(!slot.begin(stale, true));
    assert(slot.available(18));
    assert(slot.begin(next, true));
    slot.abandon(next);
    assert(slot.claim(drive));
    slot.abandon(drive);
    assert(slot.claim(next));
}

static void compete() {
    Attachment slot{};
    assert(slot.claim(drive));
    assert(!slot.begin(drive, true));
    assert(slot.defer(drive));
    assert(!slot.begin(drive, false));
    bool attaching = false, worker = false;
    std::thread other([&] { worker = slot.begin(slot.current(), true); });
    attaching = slot.begin(drive, true);
    other.join();
    assert(attaching != worker);
    assert(slot.publish(drive));
    assert(!slot.publish(drive));
}

int main() {
    cancel_unfinished(false, false);
    cancel_unfinished(true, false);
    cancel_unfinished(true, true);
    reuse(true);
    reuse(false);
    for (int n = 0; n < 128; ++n) compete();
    puts("PASS USB cancellation, service lifetime, controller reuse and competing publishers");
}
