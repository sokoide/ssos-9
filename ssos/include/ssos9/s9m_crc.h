#ifndef SSOS9_S9M_CRC_H
#define SSOS9_S9M_CRC_H

#include <stdint.h>

#define SS_S9M_CRC_OFFSET 0x34u

/* IEEE CRC32, reflected. Each constant is its index advanced four bits
 * with polynomial 0xedb88320. The 64-byte table lives in read-only PIC
 * text in the linker module and needs no stack or runtime setup. */
static uint32_t ss_crc32_update(uint32_t crc, const uint8_t* data,
                                uint32_t size) {
    static const uint32_t table[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu,
    };
    for (uint32_t i = 0; i < size; i++) {
        crc ^= data[i];
        crc = (crc >> 4) ^ table[crc & 0xfu];
        crc = (crc >> 4) ^ table[crc & 0xfu];
    }
    return crc;
}

/* Treat the stored checksum as zero without modifying the image. */
static uint32_t ss_s9m_crc32(const uint8_t* image, uint32_t size) {
    static const uint8_t zeros[4] = {0};
    const uint32_t tail = SS_S9M_CRC_OFFSET + sizeof(zeros);
    if (!image || size < tail)
        return 0;
    uint32_t crc = ss_crc32_update(UINT32_MAX, image, SS_S9M_CRC_OFFSET);
    crc = ss_crc32_update(crc, zeros, sizeof(zeros));
    return ss_crc32_update(crc, image + tail, size - tail) ^ UINT32_MAX;
}

#endif
