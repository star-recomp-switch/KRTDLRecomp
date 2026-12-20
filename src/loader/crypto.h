// AES helpers for Nintendo content formats (AES-128 ECB, CTR, XTS).

#pragma once

#include <cstddef>
#include <cstdint>

namespace krdtl::game::detail {

bool Aes128EcbCrypt(const uint8_t* key, const uint8_t* in, uint8_t* out,
                    size_t len, bool encrypt);

// XORs data with the AES-128-CTR keystream. skip is the offset in the first
// keystream block (0-15); the counter increments as a big-endian 128-bit value.
bool Aes128CtrXor(const uint8_t* key, const uint8_t iv[16], size_t skip,
                  uint8_t* data, size_t len);

// Decrypts whole 0x200-byte sectors with Nintendo's big-endian sector tweak.
bool XtsDecryptNintendo(const uint8_t* key32, uint8_t* data, size_t len);

} // namespace krdtl::game::detail
