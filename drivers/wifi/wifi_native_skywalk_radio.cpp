#include "wifi_native_skywalk.hpp"
#include "cyw43455_link.hpp"

namespace pectin::wifi::native {

PacketTransmission transmit_skywalk_packet(ControlLink &radio, IOSkywalkTxCompletionQueue &queue,
                                           IOSkywalkPacket &packet) noexcept {
    const auto send = [](void *context, ByteView frame) noexcept {
        const auto status = static_cast<ControlLink *>(context)->send_data(frame);
        if (status == ControlLink::Tx::Blocked) return PacketTransmission::Retry;
        return status == ControlLink::Tx::Sent ? PacketTransmission::Sent : PacketTransmission::Dropped;
    };
    return transmit_skywalk_packet(queue, packet, send, &radio);
}

} // namespace pectin::wifi::native
