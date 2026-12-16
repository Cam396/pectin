#include "wifi_native_wpa2.hpp"

namespace pectin::wifi::native {
namespace {

inline uint32_t rotl32(uint32_t v, unsigned s) noexcept { return (v << s) | (v >> (32u - s)); }

inline uint32_t load_be32(const uint8_t *p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

inline void store_be16(uint8_t *p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v & 0xffu);
}

inline void store_be32(uint8_t *p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xffu);
    p[3] = static_cast<uint8_t>(v & 0xffu);
}

inline void copy_b(uint8_t *dst, const uint8_t *src, size_t n) noexcept {
    for (size_t i = 0; i < n; ++i) dst[i] = src[i];
}

inline void zero_b(uint8_t *dst, size_t n) noexcept {
    for (size_t i = 0; i < n; ++i) dst[i] = 0;
}

inline int cmp_b(const uint8_t *a, const uint8_t *b, size_t n) noexcept {
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

inline bool ct_equal(const uint8_t *a, const uint8_t *b, size_t n) noexcept {
    uint8_t diff = 0;
    for (size_t i = 0; i < n; ++i) diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

struct Sha1State {
    uint32_t h[5]{0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u};
    uint8_t buf[64]{};
    uint64_t total = 0;
    size_t fill = 0;

    void compress(const uint8_t block[64]) noexcept {
        uint32_t w[80];
        for (unsigned i = 0; i < 16; ++i) w[i] = load_be32(block + i * 4);
        for (unsigned i = 16; i < 80; ++i) w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (unsigned i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5a827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ed9eba1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdcu; }
            else { f = b ^ c ^ d; k = 0xca62c1d6u; }
            const uint32_t t = rotl32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rotl32(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }

    void update(const uint8_t *data, size_t len) noexcept {
        total += len;
        size_t off = 0;
        if (fill) {
            const size_t take = (64u - fill) < len ? (64u - fill) : len;
            copy_b(buf + fill, data, take);
            fill += take;
            off += take;
            if (fill == 64u) { compress(buf); fill = 0; }
        }
        while (off + 64u <= len) {
            compress(data + off);
            off += 64u;
        }
        if (off < len) {
            fill = len - off;
            copy_b(buf, data + off, fill);
        }
    }

    void finish(uint8_t out[20]) noexcept {
        const uint64_t bits = total * 8ULL;
        const uint8_t pad80 = 0x80u;
        update(&pad80, 1);
        const uint8_t zero = 0;
        while (fill != 56u) update(&zero, 1);
        uint8_t len_be[8];
        store_be32(len_be, static_cast<uint32_t>(bits >> 32));
        store_be32(len_be + 4, static_cast<uint32_t>(bits & 0xffffffffu));
        update(len_be, 8);
        for (unsigned i = 0; i < 5; ++i) store_be32(out + i * 4, h[i]);
    }
};

bool parse_gtk_kde(const uint8_t *data, size_t len, uint8_t gtk[16], uint8_t &gtk_index) noexcept {
    size_t off = 0;
    while (off + 2 <= len) {
        const uint8_t tag = data[off];
        const uint8_t elen = data[off + 1];
        if (tag == 0xddu && elen == 0u) break; // RFC 3394 padding sentinel.
        if (off + 2u + elen > len) break;
        if (tag == 0xddu && elen >= 22u &&
            data[off + 2] == 0x00u && data[off + 3] == 0x0fu &&
            data[off + 4] == 0xacu && data[off + 5] == 0x01u) {
            gtk_index = static_cast<uint8_t>(data[off + 6] & 0x03u);
            copy_b(gtk, data + off + 8, 16);
            return true;
        }
        off += 2u + elen;
    }
    return false;
}

size_t build_eapol_reply(uint8_t *out, const uint8_t aa[6], const uint8_t spa[6],
                         uint8_t eapol_ver, uint16_t key_info, const uint8_t replay[8],
                         const uint8_t *nonce, const uint8_t *key_data, size_t key_data_len,
                         const uint8_t kck[16]) noexcept {
    const size_t body_len = 95u + key_data_len;
    const size_t total_len = 14u + 4u + body_len;
    zero_b(out, total_len);
    copy_b(out + 0, aa, 6);
    copy_b(out + 6, spa, 6);
    out[12] = 0x88u;
    out[13] = 0x8eu;
    out[14] = eapol_ver ? eapol_ver : 1u;
    out[15] = 3u; // EAPOL-Key
    store_be16(out + 16, static_cast<uint16_t>(body_len));
    out[18] = 2u; // RSN Key Descriptor
    store_be16(out + 19, key_info);
    store_be16(out + 21, 0u); // key_length = 0 in M2/M4/G2
    copy_b(out + 23, replay, 8);
    if (nonce) copy_b(out + 31, nonce, 32);
    store_be16(out + 111, static_cast<uint16_t>(key_data_len));
    if (key_data && key_data_len) copy_b(out + 113, key_data, key_data_len);
    uint8_t mac[20];
    Wpa2Supplicant::hmac_sha1(kck, 16, out + 14, 4u + body_len, mac);
    copy_b(out + 95, mac, 16);
    erase_secret(mac, sizeof(mac));
    return total_len;
}

} // namespace

void Wpa2Supplicant::sha1(const uint8_t *data, size_t len, uint8_t out[20]) noexcept {
    Sha1State st{};
    st.update(data, len);
    st.finish(out);
    erase_secret(&st, sizeof(st));
}

void Wpa2Supplicant::hmac_sha1(const uint8_t *key, size_t key_len,
                               const uint8_t *data, size_t data_len, uint8_t out[20]) noexcept {
    uint8_t kblock[64];
    zero_b(kblock, sizeof(kblock));
    if (key_len > 64u) sha1(key, key_len, kblock);
    else copy_b(kblock, key, key_len);

    uint8_t pad[64];
    for (size_t i = 0; i < 64u; ++i) pad[i] = static_cast<uint8_t>(kblock[i] ^ 0x36u);
    Sha1State inner{};
    inner.update(pad, 64u);
    inner.update(data, data_len);
    uint8_t inner_hash[20];
    inner.finish(inner_hash);

    for (size_t i = 0; i < 64u; ++i) pad[i] = static_cast<uint8_t>(kblock[i] ^ 0x5cu);
    Sha1State outer{};
    outer.update(pad, 64u);
    outer.update(inner_hash, 20u);
    outer.finish(out);

    erase_secret(kblock, sizeof(kblock));
    erase_secret(pad, sizeof(pad));
    erase_secret(inner_hash, sizeof(inner_hash));
    erase_secret(&inner, sizeof(inner));
    erase_secret(&outer, sizeof(outer));
}

void Wpa2Supplicant::derive_ptk(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6],
                                const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[48]) noexcept {
    // IEEE 802.11i PRF-384("Pairwise key expansion", min(AA,SPA)||max(AA,SPA)||min(AN,SN)||max(AN,SN))
    static constexpr uint8_t kLabel[] = "Pairwise key expansion"; // 22 chars + NUL = 23 bytes
    uint8_t msg[23 + 76 + 1];
    copy_b(msg, kLabel, 23);
    const bool aa_first = cmp_b(aa, spa, 6) < 0;
    copy_b(msg + 23, aa_first ? aa : spa, 6);
    copy_b(msg + 29, aa_first ? spa : aa, 6);
    const bool an_first = cmp_b(anonce, snonce, 32) < 0;
    copy_b(msg + 35, an_first ? anonce : snonce, 32);
    copy_b(msg + 67, an_first ? snonce : anonce, 32);

    uint8_t block[20];
    for (uint8_t i = 0; i < 3; ++i) {
        msg[99] = i;
        hmac_sha1(pmk, 32, msg, sizeof(msg), block);
        const size_t take = (i == 2) ? 8u : 20u;
        copy_b(ptk + i * 20u, block, take);
    }
    erase_secret(block, sizeof(block));
    erase_secret(msg, sizeof(msg));
}

bool Wpa2Supplicant::aes_key_unwrap(const uint8_t kek[16], const uint8_t *cipher, size_t cipher_len,
                                    uint8_t *plain, size_t &plain_len, Aes128DecryptFn aes_dec) noexcept {
    if (!kek || !cipher || !plain || !aes_dec || cipher_len < 24u || (cipher_len & 7u) != 0u ||
        cipher_len > 256u) return false;
    const size_t n = (cipher_len / 8u) - 1u;
    uint8_t a[8];
    copy_b(a, cipher, 8);
    copy_b(plain, cipher + 8, n * 8u);
    uint8_t block[16], dec[16];
    for (int j = 5; j >= 0; --j) {
        for (size_t i = n; i >= 1; --i) {
            const uint64_t t = static_cast<uint64_t>(n) * static_cast<uint64_t>(j) + static_cast<uint64_t>(i);
            copy_b(block, a, 8);
            for (unsigned b = 0; b < 8; ++b)
                block[7 - b] ^= static_cast<uint8_t>((t >> (b * 8u)) & 0xffu);
            copy_b(block + 8, plain + (i - 1u) * 8u, 8);
            if (!aes_dec(kek, block, dec)) {
                erase_secret(block, sizeof(block));
                erase_secret(dec, sizeof(dec));
                return false;
            }
            copy_b(a, dec, 8);
            copy_b(plain + (i - 1u) * 8u, dec + 8, 8);
        }
    }
    erase_secret(block, sizeof(block));
    erase_secret(dec, sizeof(dec));
    uint8_t check = 0;
    for (unsigned b = 0; b < 8; ++b) check |= static_cast<uint8_t>(a[b] ^ 0xa6u);
    erase_secret(a, sizeof(a));
    if (check != 0u) {
        erase_secret(plain, n * 8u);
        plain_len = 0;
        return false;
    }
    plain_len = n * 8u;
    return true;
}

void Wpa2Supplicant::reset() noexcept {
    armed_ = false;
    have_ptk_ = false;
    ptk_installed_ = false;
    have_replay_ = false;
    erase_secret(pmk_, sizeof(pmk_));
    erase_secret(snonce_, sizeof(snonce_));
    erase_secret(anonce_, sizeof(anonce_));
    erase_secret(kck_, sizeof(kck_));
    erase_secret(kek_, sizeof(kek_));
    erase_secret(tk_, sizeof(tk_));
    zero_b(aa_, sizeof(aa_));
    zero_b(spa_, sizeof(spa_));
    zero_b(last_replay_, sizeof(last_replay_));
    zero_b(assoc_rsn_, sizeof(assoc_rsn_));
    assoc_rsn_len_ = 0;
}

bool Wpa2Supplicant::arm(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6],
                         ByteView assoc_rsn, uint64_t entropy_seed) noexcept {
    reset();
    if (!pmk || !aa || !spa || !assoc_rsn.bytes || !assoc_rsn.count || assoc_rsn.count > kRsnIeMax)
        return false;
    copy_b(pmk_, pmk, 32);
    copy_b(aa_, aa, 6);
    copy_b(spa_, spa, 6);
    copy_b(assoc_rsn_, assoc_rsn.bytes, assoc_rsn.count);
    assoc_rsn_len_ = assoc_rsn.count;

    // Derive unpredictable 32-byte SNonce using HMAC-SHA1(PMK, seed || counter || AA || SPA).
    uint8_t seed_in[28];
    store_be32(seed_in + 0, static_cast<uint32_t>(entropy_seed >> 32));
    store_be32(seed_in + 4, static_cast<uint32_t>(entropy_seed & 0xffffffffu));
    store_be32(seed_in + 8, ++nonce_counter_);
    copy_b(seed_in + 12, aa_, 6);
    copy_b(seed_in + 18, spa_, 6);
    store_be32(seed_in + 24, 0x534e4f31u);
    uint8_t h1[20], h2[20];
    hmac_sha1(pmk_, 32, seed_in, sizeof(seed_in), h1);
    store_be32(seed_in + 24, 0x534e4f32u);
    hmac_sha1(pmk_, 32, seed_in, sizeof(seed_in), h2);
    copy_b(snonce_, h1, 20);
    copy_b(snonce_ + 20, h2, 12);
    erase_secret(h1, sizeof(h1));
    erase_secret(h2, sizeof(h2));
    armed_ = true;
    return true;
}

void Wpa2Supplicant::process_eapol(ByteView frame, Aes128DecryptFn aes_dec, Result &out) noexcept {
    out.action = Action::None;
    out.reply_len = 0;
    out.have_gtk = false;
    if (!armed_ || !frame.bytes || frame.count < 113u) return;
    if (net_u16(frame.bytes + 12) != 0x888eu) return;
    if (!same_bytes(frame.bytes + 6, aa_, 6)) return; // Enforce peer BSSID match.
    const uint8_t eapol_ver = frame.bytes[14];
    if (frame.bytes[15] != 3u) return; // EAPOL-Key only.
    const size_t body_len = net_u16(frame.bytes + 16);
    if (body_len < 95u || 18u + body_len > frame.count) return;
    if (frame.bytes[18] != 2u) return; // RSN descriptor only.

    const uint16_t key_info = net_u16(frame.bytes + 19);
    const unsigned desc_ver = key_info & 0x0007u;
    if (desc_ver != 2u) return; // WPA2-PSK HMAC-SHA1-128 + AES Key Wrap.

    const bool pairwise = (key_info & 0x0008u) != 0u;
    const bool install = (key_info & 0x0040u) != 0u;
    const bool ack = (key_info & 0x0080u) != 0u;
    const bool mic = (key_info & 0x0100u) != 0u;
    const bool secure = (key_info & 0x0200u) != 0u;
    const bool encrypted = (key_info & 0x1000u) != 0u;
    if (!ack) return;

    const uint8_t *replay = frame.bytes + 23;
    const size_t kd_len = net_u16(frame.bytes + 111);
    if (95u + kd_len > body_len) return;
    const uint8_t *kd = frame.bytes + 113;

    // Message 1 of 4-Way Handshake: Pairwise=1, Ack=1, MIC=0, Install=0
    if (pairwise && !mic && !install) {
        copy_b(anonce_, frame.bytes + 31, 32);
        uint8_t ptk[48];
        derive_ptk(pmk_, aa_, spa_, anonce_, snonce_, ptk);
        copy_b(kck_, ptk + 0, 16);
        copy_b(kek_, ptk + 16, 16);
        copy_b(tk_, ptk + 32, 16);
        erase_secret(ptk, sizeof(ptk));
        have_ptk_ = true;

        out.reply_len = build_eapol_reply(out.reply, aa_, spa_, eapol_ver, 0x010au, replay,
                                          snonce_, assoc_rsn_, assoc_rsn_len_, kck_);
        out.action = Action::SendM2;
        return;
    }

    // All remaining messages require MIC verification with KCK.
    if (!mic || !have_ptk_) return;
    if (have_replay_ && cmp_b(replay, last_replay_, 8) <= 0) return;

    // Verify HMAC-SHA1-128 MIC over EAPOL frame with MIC bytes [95..110] zeroed.
    const size_t eapol_bytes = 4u + body_len;
    if (eapol_bytes > 512u) return;
    uint8_t verify_buf[512];
    copy_b(verify_buf, frame.bytes + 14, eapol_bytes);
    zero_b(verify_buf + 81, 16); // offset 95 - 14 = 81
    uint8_t expected_mic[20];
    hmac_sha1(kck_, 16, verify_buf, eapol_bytes, expected_mic);
    const bool mic_ok = ct_equal(expected_mic, frame.bytes + 95, 16);
    erase_secret(expected_mic, sizeof(expected_mic));
    erase_secret(verify_buf, eapol_bytes);
    if (!mic_ok) {
        out.action = Action::MicMismatch;
        return;
    }

    // Message 3 of 4-Way Handshake: Pairwise=1, Ack=1, MIC=1, Install=1
    if (pairwise && install) {
        if (!same_bytes(frame.bytes + 31, anonce_, 32)) return;
        if (encrypted && kd_len >= 24u) {
            uint8_t unwrapped[256];
            size_t unwrapped_len = 0;
            if (!aes_key_unwrap(kek_, kd, kd_len, unwrapped, unwrapped_len, aes_dec)) {
                out.action = Action::MicMismatch;
                return;
            }
            out.have_gtk = parse_gtk_kde(unwrapped, unwrapped_len, out.gtk, out.gtk_index);
            erase_secret(unwrapped, sizeof(unwrapped));
        }
        copy_b(out.tk, tk_, 16);
        copy_b(out.rsc, frame.bytes + 79, 8);
        copy_b(last_replay_, replay, 8);
        have_replay_ = true;
        ptk_installed_ = true;

        const uint16_t m4_info = static_cast<uint16_t>(0x010au | (secure ? 0x0200u : 0u));
        out.reply_len = build_eapol_reply(out.reply, aa_, spa_, eapol_ver, m4_info, replay,
                                          nullptr, nullptr, 0, kck_);
        out.action = Action::InstallPtkGtkAndSendM4;
        return;
    }

    // Group Key Message 1: Pairwise=0, Ack=1, MIC=1, Secure=1, Encrypted=1
    if (!pairwise && secure && encrypted && ptk_installed_ && kd_len >= 24u) {
        uint8_t unwrapped[256];
        size_t unwrapped_len = 0;
        if (!aes_key_unwrap(kek_, kd, kd_len, unwrapped, unwrapped_len, aes_dec)) return;
        const bool got_gtk = parse_gtk_kde(unwrapped, unwrapped_len, out.gtk, out.gtk_index);
        erase_secret(unwrapped, sizeof(unwrapped));
        if (!got_gtk) return;

        out.have_gtk = true;
        copy_b(out.rsc, frame.bytes + 79, 8);
        copy_b(last_replay_, replay, 8);
        have_replay_ = true;

        out.reply_len = build_eapol_reply(out.reply, aa_, spa_, eapol_ver, 0x0302u, replay,
                                          nullptr, nullptr, 0, kck_);
        out.action = Action::InstallGtkAndSendG2;
    }
}

} // namespace pectin::wifi::native
