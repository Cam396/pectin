#include "h4.hpp"
#include <cassert>
#include <cstdio>
#include <vector>

using namespace pectin::bt;
using Bytes = std::vector<uint8_t>;

static const Bytes query{1, 0x79, 0xfc, 0};
static const Bytes response{4, 14, 10, 1, 0x79, 0xfc, 0, 0x6b, 9, 8, 7, 6, 5};
static const Bytes mapped{4, 14, 10, 1, 0x79, 0xfc, 0, 0x5c, 9, 8, 7, 6, 5};

struct Link {
    H4Commands tx{};
    H4Receive rx{};
    ChipReports counts{};
    Bytes output;

    void send(const Bytes &packet) {
        for (auto b : packet) if (tx.chipQuery(b)) ++counts.queries;
    }
    void read(const Bytes &packet) {
        for (auto b : packet)
            rx.receive(b, counts, [&](const uint8_t *p, unsigned n) {
                output.insert(output.end(), p, p+n);
            });
    }
};

static void fragmented() {
    for (unsigned split = 0; split < response.size(); ++split) {
        Link l;
        l.send({1, 0x79});
        assert(!l.counts.queries);
        l.send({0xfc, 0});
        l.read({response.begin(), response.begin()+split});
        assert(l.output.empty() && !l.counts.replies);
        l.read({response.begin()+split, response.end()});
        assert(l.counts.queries == 1 && l.counts.replies == 1);
        assert(l.output == mapped && l.counts.chip == 0x6b && l.counts.length == 10);
        assert(!l.counts.substituted && !l.counts.status);
        l.output.clear();
        l.read({response.begin(), response.begin()+split});
        l.rx = {}; // serial port closed mid-event
        l.read(response);
        assert(l.output == mapped && l.counts.replies == 2);
    }
}

static void payloads() {
    for (unsigned kind : {2,3,5}) {
        unsigned max = kind == 2 ? 65535 : kind == 3 ? 255 : 16383;
        for (unsigned n : {0u, 1u, 17u, 255u, max}) {
            Link l;
            Bytes packet{uint8_t(kind), 0x79, 0xfc, uint8_t(n)};
            if (kind != 3) packet.push_back(uint8_t(n >> 8));
            for (unsigned i = 0; i < n; ++i)
                packet.push_back(i < query.size() ? query[i] : response[(i-query.size()) % response.size()]);
            l.read(packet);
            l.send(packet);
            assert(l.output == packet && !l.counts.queries && !l.counts.replies);
            l.output.clear();
            l.send(query);
            l.read(response);
            assert(l.counts.queries == 1 && l.counts.replies == 1 && l.output == mapped);
        }
    }
}

static void events() {
    for (unsigned code : {14, 15, 255}) {
        for (unsigned len = 0; len <= 255; ++len) {
            Link l;
            Bytes packet{4, uint8_t(code), uint8_t(len)};
            for (unsigned i = 0; i < len; ++i) packet.push_back(response[i % response.size()]);
            l.read(packet);
            assert(l.output == packet && !l.counts.replies);
            l.output.clear();
            l.read(response);
            assert(l.output == mapped && l.counts.replies == 1);
        }
    }
    Link l;
    l.send({1, 3, 12, 4, 1, 0x79, 0xfc, 0});
    assert(l.counts.queries == 0);
    l.send({1, 0x79});
    l.tx = {};
    l.send(query);
    l.read({4, 14, 4, 1, 0x79, 0xfc, 1});
    assert(l.counts.queries == 1 && l.counts.replies == 1 && l.counts.substituted == 1);
    assert(l.counts.status == 1 && l.counts.length == 4 && !l.counts.chip);
    assert(l.output == Bytes({4,14,10,1,0x79,0xfc,0,0x5c,0,0,0,0,0}));
}

int main() {
    fragmented();
    payloads();
    events();
    puts("Bluetooth H4 framing, chip query accounting and reopen passed");
}
