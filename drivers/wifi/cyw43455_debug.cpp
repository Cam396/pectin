#include "cyw43455_debug.hpp"
#include "cyw43455_debug_ioctl.h"
#include "cyw43455_link.hpp"

inline void *operator new(size_t, void *memory) noexcept { return memory; }

namespace pectin::wifi {
namespace {

constexpr uint16_t kUp = 1, kRunning = 0x40, kEtherFlags = 0x8802;
constexpr uint32_t kEtherFamily = 2;
constexpr uint8_t kEtherType = 6, kAfLink = 18;
constexpr unsigned long kDebugIoctl = 0xc0000000ul | (sizeof(wifi_debug_request) << 16) |
                                       ('i' << 8) | WIFI_DEBUG_IOCTL_INDEX;
constexpr unsigned long kSetFlags = 0x80206910ul;
constexpr unsigned long kAddMulti = 0x80206931ul, kDelMulti = 0x80206932ul;
constexpr unsigned kQueueLength = 32;
constexpr uint64_t kJoinDeadline = 20000000;
constexpr uint64_t kOwnerDeadline = 10000000;
constexpr errno_t kStaleAssociation = 70; // ESTALE on Darwin.

constexpr unsigned kEapolQueue = 8, kSaeQueue = 8;
constexpr uint32_t kThreadUninterruptible = 0;

struct EapolFrame {
    unsigned size;
    uint8_t data[WIFI_DEBUG_DATA_MAX];
};

struct SaeFrame {
    unsigned event;
    unsigned size;
    uint8_t data[kSaeFrameMax];
};

struct DebugStation {
    sdio::Bcm2712Host host;
    Backplane bus{host};
    ControlLink link{bus};
    IOSimpleLock *lock = nullptr;
    IOLock *request_lock = nullptr;
    ifnet_t interface = nullptr;
    wifi_debug_request pending;
    enum class Request : uint8_t { Idle, Queued, Busy, Done, Abandoned };
    Request request = Request::Idle;
    errno_t result = 0;
    mbuf_t output[kQueueLength]{};
    unsigned head = 0, queued = 0;
    unsigned worker_gate = 0;
    unsigned state = WIFI_DEBUG_IDLE;
    bool admin_up = false;
    bool transport_failed = false;
    uint32_t owner = 0;
    uint64_t owner_until = 0;
    uint8_t mac[6]{};
    StationBss bss{};
    uint8_t association_rsn[kRsnIeMax];
    unsigned association_rsn_bytes = 0;
    int16_t rssi = 0;
    uint64_t rssi_next = 0;
    uint8_t association_rsnxe[kRsnxeMax];
    unsigned association_rsnxe_bytes = 0;
    unsigned eapol_rx = 0, eapol_drop = 0, eapol_taken = 0, eapol_tx = 0;
    bool peer_check_pending = false;
    unsigned dhcp_rx = 0, dhcp_tx = 0;
    EapolFrame eapol[kEapolQueue];
    unsigned eapol_head = 0, eapol_queued = 0;
    SaeFrame sae_frames[kSaeQueue];
    unsigned sae_head = 0, sae_queued = 0;
    bool sae = false;
};

struct QueueGuard {
    explicit QueueGuard(DebugStation &station) noexcept
        : lock(station.lock), interrupts(kpi_ml_set_interrupts_enabled(false)) { kpi_IOSimpleLockLock(lock); }
    ~QueueGuard() { kpi_IOSimpleLockUnlock(lock); kpi_ml_set_interrupts_enabled(interrupts); }
    IOSimpleLock *const lock;
    const bool interrupts;
};

void publish(DebugStation &station, unsigned status) noexcept {
    unsigned previous;
    {
        QueueGuard guard(station);
        if (station.state == status) return;
        previous = station.state;
        station.state = status;
    }
    const bool up = status == WIFI_DEBUG_CONNECTED;
    if (up != (previous == WIFI_DEBUG_CONNECTED)) {
        kpi_ifnet_set_flags(station.interface, up ? kRunning : 0, kRunning);
        // XNU kern_event_msg and net_event_data, the same link notification used by Ethernet.
        struct {
            uint32_t size, vendor, event_class, subclass, id, code, family, unit;
            char name[16];
        } event{48, 1, 1, 2, 0, up ? 13u : 12u, kEtherFamily, 0, "wdbg"};
        static_assert(sizeof(event) == 48);
        const auto error = kpi_ifnet_event(station.interface, &event);
        if (error) klog("[pectin:wifi] BSD link event failed (err=%d)\n", error);
    }
    klog("[pectin:wifi] wifi-debug station state=%u\n", status);
}

void log_eapol(const char *lane, ByteView packet, unsigned count) noexcept {
    if (count > 12) return;
    const unsigned info = packet.count >= 21 && packet.bytes[15] == 3 ? net_u16(packet.bytes + 19) : 0;
    klog("[pectin:wifi] EAPOL %s #%u (v=%u type=%u key_info=%04x bytes=%zu)\n",
         lane, count, packet.bytes[14], packet.bytes[15], info, packet.count);
}

void input(void *context, ByteView packet) noexcept {
    auto &station = *static_cast<DebugStation *>(context);
    if (eapol_frame(packet)) {
        const bool receiver = same_bytes(packet.bytes, station.mac, 6);
        const auto *expected = station.link.eapol_peer();
        const bool peer = same_bytes(packet.bytes + 6, expected, 6);
        if (station.owner && receiver && peer &&
            station.eapol_queued < kEapolQueue) {
            auto &frame = station.eapol[(station.eapol_head + station.eapol_queued) % kEapolQueue];
            frame.size = static_cast<unsigned>(packet.count);
            mem_copy(frame.data, packet.bytes, packet.count);
            ++station.eapol_queued;
            log_eapol("RX", packet, ++station.eapol_rx);
        } else if (++station.eapol_drop <= 4) {
            const unsigned key_info = packet.count >= 21 && packet.bytes[15] == 3 ? net_u16(packet.bytes + 19) : 0;
            klog("[pectin:wifi] EAPOL RX dropped (owner=%u receiver=%u peer=%u queued=%u "
                 "src=%012llx expected=%012llx key_info=%04x)\n",
                 station.owner != 0, receiver, peer, station.eapol_queued,
                 static_cast<unsigned long long>(mac_number(packet.bytes + 6)),
                 static_cast<unsigned long long>(mac_number(expected)), key_info);
            if (station.owner && receiver && !peer) station.peer_check_pending = true;
        }
        return;
    }
    if (!(kpi_ifnet_flags(station.interface) & kUp)) return;
    mbuf_t mbuf = nullptr;
    unsigned chunks = 1;
    if (kpi_mbuf_allocpacket(1, packet.count, &chunks, &mbuf) || !mbuf) return;
    auto *frame = static_cast<uint8_t *>(kpi_mbuf_data(mbuf));
    if (!frame) {
        kpi_mbuf_freem(mbuf);
        return;
    }
    mem_copy(frame, packet.bytes, packet.count);
    kpi_mbuf_pkthdr_setheader(mbuf, frame);
    if (kpi_mbuf_setdata(mbuf, frame + 14, packet.count - 14) ||
        kpi_mbuf_pkthdr_setrcvif(mbuf, station.interface)) {
        kpi_mbuf_freem(mbuf);
        return;
    }
    kpi_mbuf_pkthdr_setlen(mbuf, packet.count - 14);
    ifnet_stat_increment_param stats{};
    stats.packets_in = 1;
    stats.bytes_in = packet.count;
    const bool dhcp = dhcp_frame(packet);
    const auto error = kpi_ifnet_input_extended(station.interface, mbuf, mbuf, &stats);
    if (dhcp && ++station.dhcp_rx <= 8)
        klog("[pectin:wifi] DHCP RX #%u (bytes=%zu ifnet=%d)\n", station.dhcp_rx, packet.count, error);
}

void roam_started(void *context) noexcept {
    auto &station = *static_cast<DebugStation *>(context);
    station.eapol_head = station.eapol_queued = 0;
    station.peer_check_pending = false;
}

void input_sae(void *context, unsigned event, ByteView packet) noexcept {
    auto &station = *static_cast<DebugStation *>(context);
    if (!station.owner || !station.sae || packet.count > kSaeFrameMax) return;
    if (station.sae_queued == kSaeQueue) {
        klog("[pectin:wifi] SAE RX queue full\n");
        return;
    }
    auto &frame = station.sae_frames[(station.sae_head + station.sae_queued) % kSaeQueue];
    frame.event = event;
    frame.size = static_cast<unsigned>(packet.count);
    if (packet.count) mem_copy(frame.data, packet.bytes, packet.count);
    ++station.sae_queued;
}

errno_t output(ifnet_t interface, mbuf_t mbuf) noexcept {
    auto &station = *static_cast<DebugStation *>(kpi_ifnet_softc(interface));
    errno_t error;
    {
        QueueGuard guard(station);
        if (!station.admin_up || station.state != WIFI_DEBUG_CONNECTED) {
            error = 50; // ENETDOWN.
        } else if (station.queued == kQueueLength) {
            error = 55; // ENOBUFS.
        } else {
            station.output[(station.head + station.queued) % kQueueLength] = mbuf;
            ++station.queued;
            return 0;
        }
    }
    kpi_mbuf_freem(mbuf);
    return error;
}

errno_t ioctl(ifnet_t interface, unsigned long command, void *data) noexcept {
    auto &station = *static_cast<DebugStation *>(kpi_ifnet_softc(interface));
    if (command == kSetFlags) {
        const bool up = (kpi_ifnet_flags(interface) & kUp) != 0;
        QueueGuard guard(station);
        station.admin_up = up;
        return 0;
    }
    if (command == kAddMulti || command == kDelMulti) return 0;
    if (command != kDebugIoctl)
        return kpi_ether_ioctl(interface, static_cast<uint32_t>(command), data);
    if (!data) return 22;
    auto &request = *static_cast<wifi_debug_request *>(data);
    if (request.version != WIFI_DEBUG_VERSION || request.operation > WIFI_DEBUG_FINISH_SAE ||
        request.data_bytes > sizeof(request.data)) return 22; // EINVAL.
    if (request.operation != WIFI_DEBUG_STATUS && kpi_kauth_getuid() != 0) return 1; // EPERM.

    uint64_t deadline = 0, interval = 0;
    kpi_clock_get_uptime(&deadline);
    kpi_nanoseconds_to_absolutetime(15000000000ULL, &interval);
    deadline += interval;
    kpi_IOLockLock(station.request_lock);
    if (station.transport_failed || station.request != DebugStation::Request::Idle) {
        const errno_t error = station.transport_failed ? 5 : 16;
        kpi_IOLockUnlock(station.request_lock);
        return error;
    }
    mem_copy(&station.pending, &request, sizeof(request));
    station.request = DebugStation::Request::Queued;
    while (station.request != DebugStation::Request::Done) {
        kpi_IOLockSleepDeadline(station.request_lock, &station.pending, deadline, kThreadUninterruptible);
        uint64_t now = 0;
        kpi_clock_get_uptime(&now);
        if (station.request != DebugStation::Request::Done && now >= deadline) {
            if (station.request == DebugStation::Request::Queued) {
                erase_secret(&station.pending, sizeof(station.pending));
                station.request = DebugStation::Request::Idle;
            } else {
                station.request = DebugStation::Request::Abandoned;
            }
            kpi_IOLockUnlock(station.request_lock);
            return 60; // ETIMEDOUT.
        }
    }
    mem_copy(&request, &station.pending, sizeof(request));
    erase_secret(&station.pending, sizeof(station.pending));
    station.request = DebugStation::Request::Idle;
    const errno_t error = station.result;
    kpi_IOLockUnlock(station.request_lock);
    return error;
}

void drain_output(DebugStation &station, bool ready) noexcept {
    for (unsigned n = 0; n < kQueueLength; ++n) {
        mbuf_t mbuf;
        {
            QueueGuard guard(station);
            if (!station.queued) return;
            mbuf = station.output[station.head];
        }
        const size_t bytes = kpi_mbuf_pkthdr_len(mbuf);
        ControlLink::Tx result = ControlLink::Tx::Failed;
        uint8_t frame[kStationFrameMax];
        if (ready && bytes >= 14 && bytes <= sizeof(frame) && !kpi_mbuf_copydata(mbuf, 0, bytes, frame))
            result = station.link.send_data({frame, bytes});
        if (result == ControlLink::Tx::Blocked) return;
        {
            QueueGuard guard(station);
            station.output[station.head] = nullptr;
            station.head = (station.head + 1) % kQueueLength;
            --station.queued;
        }
        kpi_mbuf_freem(mbuf);
        const bool sent = result == ControlLink::Tx::Sent;
        kpi_ifnet_stat_increment_out(station.interface, sent, sent ? bytes : 0, !sent);
        if (sent && dhcp_frame({frame, bytes}) && ++station.dhcp_tx <= 8)
            klog("[pectin:wifi] DHCP TX #%u (bytes=%zu)\n", station.dhcp_tx, bytes);
    }
}

bool disconnect(DebugStation &station) noexcept {
    if (station.owner)
        klog("[pectin:wifi] station traffic (eapol_rx=%u delivered=%u drop=%u tx=%u dhcp_rx=%u tx=%u)\n",
             station.eapol_rx, station.eapol_taken, station.eapol_drop, station.eapol_tx,
             station.dhcp_rx, station.dhcp_tx);
    station.owner = 0;
    station.owner_until = 0;
    station.peer_check_pending = false;
    station.eapol_head = station.eapol_queued = 0;
    station.sae_head = station.sae_queued = 0;
    const bool down = station.link.disconnect();
    publish(station, down ? WIFI_DEBUG_IDLE : WIFI_DEBUG_FAILED);
    drain_output(station, false);
    return down;
}

errno_t process(DebugStation &station, wifi_debug_request &request, bool admin_up,
                uint64_t &deadline) noexcept {
    if (request.operation == WIFI_DEBUG_STATUS) {
        request.sae = station.sae;
        if (station.state == WIFI_DEBUG_CONNECTED && now_usec() >= station.rssi_next) {
            station.rssi = 0;
            station.link.read_rssi(station.rssi);
            station.rssi_next = now_usec() + 1000000;
        }
        request.state = station.link.station() == ControlLink::Station::Roaming ? WIFI_DEBUG_ROAMING : station.state;
        request.association_generation = station.link.association_generation();
        request.link_rssi_dbm = station.state == WIFI_DEBUG_CONNECTED ? station.rssi : 0;
        if (station.owner) {
            request.chanspec = station.bss.chanspec;
            mem_copy(request.bssid, station.bss.bssid, 6);
        }
        if (!station.owner || station.owner != request.token) {
            request.data_bytes = 0;
            return 0;
        }
        station.owner_until = now_usec() + kOwnerDeadline;
        request.data_bytes = station.bss.rsn_bytes;
        mem_copy(request.data, station.bss.rsn, request.data_bytes);
        request.wire_rsn_bytes = static_cast<uint16_t>(station.association_rsn_bytes);
        mem_copy(request.data + request.data_bytes, station.association_rsn, request.wire_rsn_bytes);
        request.ap_rsnxe_bytes = station.bss.rsnxe_bytes;
        request.wire_rsnxe_bytes = static_cast<uint8_t>(station.association_rsnxe_bytes);
        auto *extensions = request.data + request.data_bytes + request.wire_rsn_bytes;
        if (request.ap_rsnxe_bytes) mem_copy(extensions, station.bss.rsnxe, request.ap_rsnxe_bytes);
        if (request.wire_rsnxe_bytes)
            mem_copy(extensions + request.ap_rsnxe_bytes, station.association_rsnxe, request.wire_rsnxe_bytes);
        request.sae_h2e = station.bss.sae_h2e;
        request.scan_rssi_dbm = station.bss.rssi;
        mem_copy(request.mac, station.mac, 6);
        return 0;
    }
    if (request.operation == WIFI_DEBUG_DISCONNECT) {
        if (!station.owner) return 0;
        if (request.token && station.owner != request.token) return 1;
        return disconnect(station) ? 0 : 5;
    }
    if (request.operation == WIFI_DEBUG_CONNECT) {
        if (!admin_up) return 50;
        if (station.owner) return 16;
        if (!request.token || !request.ssid_bytes || request.ssid_bytes > sizeof(request.ssid) ||
            request.data_bytes > kRsnIeMax || request.sae > 1 ||
            (!unicast_bssid(request.bssid) && !same_bytes(request.bssid, kAnyBssid, 6))) return 22;
        station.owner = request.token;
        station.sae = request.sae;
        station.rssi = 0;
        station.rssi_next = 0;
        station.association_rsn_bytes = station.association_rsnxe_bytes = 0;
        station.eapol_rx = station.eapol_drop = station.eapol_taken = station.eapol_tx = 0;
        station.dhcp_rx = station.dhcp_tx = 0;
        mem_zero(&station.bss, sizeof(station.bss));
        publish(station, WIFI_DEBUG_JOINING);
        if (!station.link.join_personal({request.ssid, request.ssid_bytes}, {request.data, request.data_bytes},
                                        request.bssid, station.bss, station.sae)) {
            disconnect(station);
            publish(station, WIFI_DEBUG_FAILED);
            return 5;
        }
        station.owner_until = now_usec() + kOwnerDeadline;
        deadline = now_usec() + kJoinDeadline;
        return 0;
    }
    if (!station.owner || station.owner != request.token) return 1;
    station.owner_until = now_usec() + kOwnerDeadline;
    if (request.operation >= WIFI_DEBUG_RX_SAE) {
        if (!station.sae || station.link.station() != ControlLink::Station::Joining) return 57;
        switch (request.operation) {
            case WIFI_DEBUG_RX_SAE: {
                request.data_bytes = 0;
                request.auth_event = 0;
                if (!station.sae_queued) return 0;
                const auto &frame = station.sae_frames[station.sae_head];
                request.auth_event = static_cast<uint8_t>(frame.event);
                request.data_bytes = frame.size;
                mem_copy(request.data, frame.data, frame.size);
                station.sae_head = (station.sae_head + 1) % kSaeQueue;
                --station.sae_queued;
                return 0;
            }
            case WIFI_DEBUG_TX_SAE:
                return station.link.send_sae({request.data, request.data_bytes}, station.bss) ? 0 : 5;
            case WIFI_DEBUG_FINISH_SAE:
                if (request.data_bytes && request.data_bytes != 16) return 22;
                return station.link.finish_sae(request.data_bytes ? request.data : nullptr) ? 0 : 5;
            default:
                return 22;
        }
    }
    const auto link = station.link.station();
    if (link == ControlLink::Station::Roaming || request.association_generation != station.link.association_generation())
        return kStaleAssociation;
    if (link != ControlLink::Station::Associated && link != ControlLink::Station::Connected) return 57;
    switch (request.operation) {
        case WIFI_DEBUG_RX_EAPOL: {
            request.data_bytes = 0;
            if (!station.eapol_queued) return 0;
            const auto &frame = station.eapol[station.eapol_head];
            request.data_bytes = frame.size;
            mem_copy(request.data, frame.data, frame.size);
            station.eapol_head = (station.eapol_head + 1) % kEapolQueue;
            --station.eapol_queued;
            ++station.eapol_taken;
            return 0;
        }
        case WIFI_DEBUG_TX_EAPOL: {
            const ByteView frame{request.data, request.data_bytes};
            if (!eapol_frame(frame) || !same_bytes(frame.bytes, station.bss.bssid, 6) ||
                !same_bytes(frame.bytes + 6, station.mac, 6)) return 22;
            const auto end = now_usec() + 150000;
            do {
                const auto result = station.link.send_data(frame);
                if (result == ControlLink::Tx::Sent) {
                    log_eapol("TX", frame, ++station.eapol_tx);
                    return 0;
                }
                if (result == ControlLink::Tx::Failed) return 5;
                kpi_IOSleep(1);
                if (!station.link.service()) return 5;
                if (request.association_generation != station.link.association_generation()) return kStaleAssociation;
            } while (now_usec() < end);
            return 60;
        }
        case WIFI_DEBUG_SET_CCMP: {
            if (request.pairwise > 1 || request.has_rsc > 1 || request.data_bytes != 16 ||
                (request.pairwise ? request.key_index != 0 : request.key_index > (station.sae ? 5 : 3))) return 22;
            const bool installed = station.link.set_ccmp_key(request.pairwise != 0, request.key_index,
                                  request.data, request.has_rsc ? request.rsc : nullptr);
            erase_secret(request.data, request.data_bytes);
            if (request.association_generation != station.link.association_generation()) return kStaleAssociation;
            klog("[pectin:wifi] CCMP %s key index=%u (result=%s)\n",
                 request.pairwise ? "pairwise" : "group", request.key_index, installed ? "accepted" : "error");
            return installed ? 0 : 5;
        }
        case WIFI_DEBUG_AUTHORIZE:
            if (!station.link.authorize()) return 22;
            publish(station, WIFI_DEBUG_CONNECTED);
            return 0;
        default:
            return 22;
    }
}

void service_request(DebugStation &station, bool admin_up, uint64_t &deadline) noexcept {
    kpi_IOLockLock(station.request_lock);
    if (station.request != DebugStation::Request::Queued) {
        kpi_IOLockUnlock(station.request_lock);
        return;
    }
    wifi_debug_request request;
    mem_copy(&request, &station.pending, sizeof(request));
    erase_secret(&station.pending, sizeof(station.pending));
    station.request = DebugStation::Request::Busy;
    kpi_IOLockUnlock(station.request_lock);
    const auto result = process(station, request, admin_up, deadline);
    if (request.operation == WIFI_DEBUG_SET_CCMP) erase_secret(request.data, sizeof(request.data));
    kpi_IOLockLock(station.request_lock);
    const bool abandoned = station.request == DebugStation::Request::Abandoned;
    if (abandoned) {
        station.request = DebugStation::Request::Idle;
    } else {
        mem_copy(&station.pending, &request, sizeof(request));
        station.result = result;
        station.request = DebugStation::Request::Done;
        kpi_IOLockWakeup(station.request_lock, &station.pending, true);
    }
    kpi_IOLockUnlock(station.request_lock);
    if (abandoned && request.operation != WIFI_DEBUG_STATUS && station.owner == request.token)
        disconnect(station);
}

void worker(void *context) {
    auto &station = *static_cast<DebugStation *>(context);
    unsigned gate;
    while (!(gate = __atomic_load_n(&station.worker_gate, __ATOMIC_ACQUIRE))) kpi_IOSleep(1);
    if (gate != 1) {
        __atomic_store_n(&station.worker_gate, 3, __ATOMIC_RELEASE);
        kpi_IOExitThread();
        return;
    }
    uint64_t join_until = 0;
    for (;;) {
        station.host.begin_firmware_probe(); // Renew only at the start of this worker's bounded pass.
        bool admin_up;
        {
            QueueGuard guard(station);
            admin_up = station.admin_up;
        }
        service_request(station, admin_up, join_until);
        if (station.owner && (!admin_up || now_usec() >= station.owner_until)) {
            if (admin_up) klog("[pectin:wifi] wifi-debug authentication owner expired\n");
            disconnect(station);
        }
        if (!station.link.service()) {
            publish(station, WIFI_DEBUG_TRANSPORT_FAILED);
            kpi_IOLockLock(station.request_lock);
            station.transport_failed = true;
            if (station.request == DebugStation::Request::Queued) {
                erase_secret(&station.pending, sizeof(station.pending));
                station.request = DebugStation::Request::Done;
                station.result = 5;
                kpi_IOLockWakeup(station.request_lock, &station.pending, true);
            }
            kpi_IOLockUnlock(station.request_lock);
            drain_output(station, false);
            kpi_IOExitThread();
            return;
        }
        if (station.peer_check_pending) {
            station.peer_check_pending = false;
            station.link.log_current_peer();
        }
        if (station.link.station() == ControlLink::Station::Roaming) {
            publish(station, WIFI_DEBUG_ROAMING);
            drain_output(station, false);
            station.association_rsn_bytes = station.association_rsnxe_bytes = 0;
            station.rssi = 0;
            station.rssi_next = 0;
            if (station.link.confirm_wpa2_roam(station.bss, station.association_rsn, station.association_rsn_bytes)) {
                join_until = now_usec() + kJoinDeadline;
                publish(station, WIFI_DEBUG_ASSOCIATED);
            } else {
                disconnect(station);
                publish(station, WIFI_DEBUG_FAILED);
            }
        }
        const auto status = station.link.station();
        if (status == ControlLink::Station::Failed ||
            ((status == ControlLink::Station::Joining || status == ControlLink::Station::Associated) &&
             now_usec() >= join_until)) {
            disconnect(station);
            publish(station, WIFI_DEBUG_FAILED);
        } else if (status == ControlLink::Station::Associated && station.state != WIFI_DEBUG_ASSOCIATED) {
            station.link.log_current_peer();
            station.association_rsn_bytes = station.link.association_rsn(station.association_rsn,
                                                station.association_rsnxe, station.association_rsnxe_bytes);
            if (!station.association_rsn_bytes)
                klog("[pectin:wifi] firmware did not provide the association request RSNE\n");
            if (station.link.station() == ControlLink::Station::Associated) publish(station, WIFI_DEBUG_ASSOCIATED);
        }
        drain_output(station, admin_up && status == ControlLink::Station::Connected);
        kpi_IOSleep(status == ControlLink::Station::Idle ? 12 : 2);
    }
}

bool attach(DebugStation &station, const uint8_t (&mac)[6]) noexcept {
    static constexpr uint8_t broadcast[]{255, 255, 255, 255, 255, 255};
    ifnet_init_params init{};
    init.uniqueid = "cyw43455-wifi-debug";
    init.uniqueid_len = sizeof("cyw43455-wifi-debug") - 1;
    init.name = "wdbg";
    init.family = kEtherFamily;
    init.type = kEtherType;
    init.output = output;
    init.demux = kpi_ether_demux;
    init.add_proto = kpi_ether_add_proto;
    init.del_proto = kpi_ether_del_proto;
    init.check_multi = kpi_ether_check_multi;
    init.framer = kpi_ether_frameout;
    init.softc = &station;
    init.ioctl = ioctl;
    init.broadcast_addr = broadcast;
    init.broadcast_len = sizeof(broadcast);
    if (kpi_ifnet_allocate(&init, &station.interface)) return false;
    kpi_ifnet_set_mtu(station.interface, 1500);
    kpi_ifnet_set_addrlen(station.interface, 6);
    kpi_ifnet_set_hdrlen(station.interface, 14);
    kpi_ifnet_set_flags(station.interface, kEtherFlags, 0xffffu);
    sockaddr_dl address{};
    address.sdl_len = sizeof(address);
    address.sdl_family = kAfLink;
    address.sdl_type = kEtherType;
    address.sdl_alen = sizeof(mac);
    mem_copy(address.sdl_data, mac, sizeof(mac));
    if (!kpi_IOCreateThread(worker, &station)) return false;
    if (kpi_ifnet_attach(station.interface, &address)) {
        __atomic_store_n(&station.worker_gate, 2, __ATOMIC_RELEASE);
        while (__atomic_load_n(&station.worker_gate, __ATOMIC_ACQUIRE) != 3) kpi_IOSleep(1);
        return false;
    }
    kpi_bpfattach(station.interface, 1, 14);
    __atomic_store_n(&station.worker_gate, 1, __ATOMIC_RELEASE);
    return true;
}

} // namespace

bool start_debug_station(bool is_d0, const MmioRegion &firmware, const FirmwareDescriptor &descriptor,
                         IdentifyRadio identify) noexcept {
    void *memory = kpi_IOMallocData(sizeof(DebugStation));
    if (!memory) return false;
    auto *station = new (memory) DebugStation;
    WlanCores cores{};
    station->request_lock = kpi_IOLockAlloc();
    station->lock = kpi_IOSimpleLockAlloc();
    if (station->request_lock && station->lock && station->host.initialize(is_d0) &&
        identify(station->host, station->bus, cores, true)) {
        station->host.begin_firmware_probe();
        if (start_radio(station->host, station->bus, cores, firmware, descriptor, station->link, station->mac) &&
            station->link.prepare_station(input, input_sae, roam_started, station) && attach(*station, station->mac)) {
            klog("[pectin:wifi] wifi-debug ready (BSD interface " WIFI_DEBUG_IFNAME ")\n");
            return true;
        }
    }
    if (station->interface) kpi_ifnet_release(station->interface);
    if (station->lock) kpi_IOSimpleLockFree(station->lock);
    if (station->request_lock) kpi_IOLockFree(station->request_lock);
    station->~DebugStation();
    kpi_IOFreeData(station, sizeof(DebugStation));
    return false;
}

} // namespace pectin::wifi
