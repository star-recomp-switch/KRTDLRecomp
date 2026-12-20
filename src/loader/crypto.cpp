#include "crypto.h"

#include <openssl/evp.h>

#include <array>
#include <cstring>
#include <vector>

namespace krdtl::game::detail {

namespace {

bool EcbBlock(const uint8_t* key, const uint8_t* in, uint8_t* out, bool encrypt) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;

    bool ok = encrypt ? EVP_EncryptInit_ex(ctx, EVP_aes_128_ecb(), nullptr, key, nullptr) == 1
                      : EVP_DecryptInit_ex(ctx, EVP_aes_128_ecb(), nullptr, key, nullptr) == 1;
    if (ok) ok = EVP_CIPHER_CTX_set_padding(ctx, 0) == 1;

    int out_len = 0;
    if (ok) {
        ok = encrypt ? EVP_EncryptUpdate(ctx, out, &out_len, in, 16) == 1
                     : EVP_DecryptUpdate(ctx, out, &out_len, in, 16) == 1;
    }
    if (ok) ok = out_len == 16;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}

void MultiplyTweak(uint8_t tweak[16]) {
    uint8_t carry = static_cast<uint8_t>(tweak[15] >> 7);
    for (int i = 15; i > 0; --i) {
        tweak[i] = static_cast<uint8_t>((tweak[i] << 1) | (tweak[i - 1] >> 7));
    }
    tweak[0] = static_cast<uint8_t>(tweak[0] << 1);
    if (carry) tweak[0] ^= 0x87;
}

} // namespace

bool Aes128EcbCrypt(const uint8_t* key, const uint8_t* in, uint8_t* out,
                    size_t len, bool encrypt) {
    if (!key || !in || !out || len % 16 != 0) return false;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;

    bool ok = encrypt ? EVP_EncryptInit_ex(ctx, EVP_aes_128_ecb(), nullptr, key, nullptr) == 1
                      : EVP_DecryptInit_ex(ctx, EVP_aes_128_ecb(), nullptr, key, nullptr) == 1;
    if (ok) ok = EVP_CIPHER_CTX_set_padding(ctx, 0) == 1;

    size_t done = 0;
    while (ok && done < len) {
        size_t chunk = len - done;
        if (chunk > (1u << 20)) chunk = 1u << 20;
        int out_len = 0;
        ok = encrypt ? EVP_EncryptUpdate(ctx, out + done, &out_len, in + done,
                                         static_cast<int>(chunk)) == 1
                     : EVP_DecryptUpdate(ctx, out + done, &out_len, in + done,
                                         static_cast<int>(chunk)) == 1;
        if (!ok || static_cast<size_t>(out_len) != chunk) {
            ok = false;
            break;
        }
        done += chunk;
    }
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}

bool Aes128CtrXor(const uint8_t* key, const uint8_t iv[16], size_t skip,
                  uint8_t* data, size_t len) {
    if (!key || !iv || skip >= 16 || (len > 0 && !data)) return false;
    if (len == 0) return true;

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    if (EVP_EncryptInit_ex(ctx, EVP_aes_128_ctr(), nullptr, key, iv) != 1) {
        EVP_CIPHER_CTX_free(ctx);
        return false;
    }

    // Generate the keystream for [skip, skip + len) from a zero buffer.
    std::vector<uint8_t> zeros(skip + len, 0);
    std::vector<uint8_t> stream(skip + len, 0);
    int out_len = 0;
    bool ok = EVP_EncryptUpdate(ctx, stream.data(), &out_len, zeros.data(),
                                static_cast<int>(zeros.size())) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok || static_cast<size_t>(out_len) != zeros.size()) return false;

    for (size_t i = 0; i < len; ++i) {
        data[i] ^= stream[skip + i];
    }
    return true;
}

bool XtsDecryptNintendo(const uint8_t* key32, uint8_t* data, size_t len) {
    if (!key32 || !data || len % 0x200 != 0) return false;

    const uint8_t* key1 = key32;
    const uint8_t* key2 = key32 + 16;
    std::array<uint8_t, 16> tweak{};
    std::array<uint8_t, 16> block{};
    std::array<uint8_t, 16> plain{};

    for (size_t sector = 0; sector < len / 0x200; ++sector) {
        tweak.fill(0);
        uint64_t sector_number = sector;
        for (int i = 7; i >= 0; --i) {
            tweak[8 + i] = static_cast<uint8_t>(sector_number & 0xFF);
            sector_number >>= 8;
        }
        if (!EcbBlock(key2, tweak.data(), tweak.data(), true)) return false;

        for (size_t off = sector * 0x200; off < (sector + 1) * 0x200; off += 16) {
            for (size_t i = 0; i < 16; ++i) block[i] = data[off + i] ^ tweak[i];
            if (!EcbBlock(key1, block.data(), plain.data(), false)) return false;
            for (size_t i = 0; i < 16; ++i) data[off + i] = plain[i] ^ tweak[i];
            MultiplyTweak(tweak.data());
        }
    }
    return true;
}

} // namespace krdtl::game::detail
