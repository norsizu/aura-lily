#ifndef AUTHOR_QR_H
#define AUTHOR_QR_H

/*
 * Reusable "About Author" WeChat QR code & copy constants for AI Passport ESP32 apps.
 *
 * QR Specification:
 *   - Standard: ISO/IEC 18004 QR Code, Version 3, Error Correction Level L (7%)
 *   - Matrix dimensions: 29 x 29 modules (pure 1-bit monochrome, no center logo)
 *   - Recommended quiet zone: 4 modules (ISO standard; 2 modules minimum for tight layouts)
 *   - Bit layout: Tightly packed row-major 1-bit bitmap, MSB-first
 *       bit_index = y * AUTHOR_QR_SIZE + x
 *       bit = (AUTHOR_QR_BITS[bit_index >> 3] >> (7 - (bit_index & 7))) & 1
 *       1 = dark (black) module, 0 = light (white) module
 *   - Verified byte-exact match against the original WeChat personal QR payload.
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUTHOR_QR_VERSION        3
#define AUTHOR_QR_ECC_LEVEL      'L'
#define AUTHOR_QR_SIZE           29
#define AUTHOR_QR_QUIET_ZONE     4
#define AUTHOR_QR_QUIET_ZONE_MIN 2
#define AUTHOR_QR_TOTAL_MODULES  (AUTHOR_QR_SIZE + 2 * AUTHOR_QR_QUIET_ZONE)
#define AUTHOR_QR_BIT_COUNT      (AUTHOR_QR_SIZE * AUTHOR_QR_SIZE)
#define AUTHOR_QR_BYTE_COUNT     ((AUTHOR_QR_BIT_COUNT + 7) / 8)

/* Full "About Author" UTF-8 copy (use when screen space permits) */
#define AUTHOR_ABOUT_TITLE          "关于作者"
#define AUTHOR_ABOUT_XHS_TEXT       "小红书号：南闲 | 造物日记"
#define AUTHOR_ABOUT_BIO_TEXT       "用 AI 把想法做成能玩的作品"
#define AUTHOR_ABOUT_WECHAT_PROMPT  "微信扫码加好友"

/* Compact fallback UTF-8 copy (use when screen space is tight) */
#define AUTHOR_ABOUT_COMPACT_PROMPT "扫码加微信交流"

/* Packed 1-bit row-major QR module bitmap (841 bits -> 106 bytes, MSB-first) */
static const uint8_t AUTHOR_QR_BITS[AUTHOR_QR_BYTE_COUNT] = {
    0xFEu, 0x49u, 0x63u, 0xFCu, 0x11u, 0xEDu, 0xD0u, 0x6Eu, 0xBAu, 0xE8u, 0xBBu, 0x74u,
    0xEEu, 0xE5u, 0xDBu, 0xA2u, 0x64u, 0x2Eu, 0xC1u, 0x21u, 0x8Du, 0x07u, 0xFAu, 0xAAu,
    0xAFu, 0xE0u, 0x1Du, 0xE9u, 0x00u, 0xEFu, 0xBDu, 0x9Eu, 0x20u, 0xE5u, 0xBCu, 0x32u,
    0x60u, 0x92u, 0x88u, 0xEFu, 0x1Bu, 0x0Fu, 0xF4u, 0x23u, 0x28u, 0x09u, 0xE5u, 0xCCu,
    0xC2u, 0xF7u, 0x25u, 0xEDu, 0x99u, 0x05u, 0x69u, 0x2Fu, 0x8Du, 0x8Au, 0x12u, 0xB4u,
    0x9Fu, 0x5Au, 0x8Cu, 0x24u, 0x73u, 0x6Du, 0x90u, 0x98u, 0x86u, 0x92u, 0x4Cu, 0x81u,
    0xA8u, 0xAEu, 0x58u, 0xF8u, 0x00u, 0x57u, 0x6Cu, 0x5Fu, 0xFAu, 0x1Bu, 0xEBu, 0x70u,
    0x55u, 0xBDu, 0x1Au, 0xBAu, 0xF4u, 0x0Fu, 0x8Du, 0xD2u, 0x0Fu, 0xCDu, 0x6Eu, 0xA8u,
    0x25u, 0x33u, 0x05u, 0x1Au, 0xB0u, 0x2Fu, 0xE8u, 0xD4u, 0xBDu, 0x80u
};

/*
 * Query module at (x, y) in [0, AUTHOR_QR_SIZE - 1].
 * Returns true for a dark (black) module, false for a light (white) module.
 * Out-of-bounds coordinates safely return false (white), making quiet-zone loops trivial:
 *   for (int my = -q; my < AUTHOR_QR_SIZE + q; ++my)
 *       for (int mx = -q; mx < AUTHOR_QR_SIZE + q; ++mx)
 *           draw_module(mx, my, author_qr_get(mx, my));
 */
static inline bool author_qr_get(int x, int y) {
    if (x < 0 || y < 0 || x >= AUTHOR_QR_SIZE || y >= AUTHOR_QR_SIZE) {
        return false;
    }
    const int idx = y * AUTHOR_QR_SIZE + x;
    return (AUTHOR_QR_BITS[idx >> 3] & (uint8_t)(0x80u >> (idx & 7))) != 0;
}

/* Total pixel width/height for a given integer pixel scale and quiet-zone module count. */
static inline int author_qr_pixel_size(int scale, int quiet_zone) {
    return (AUTHOR_QR_SIZE + 2 * quiet_zone) * scale;
}

#ifdef __cplusplus
}
#endif

#endif /* AUTHOR_QR_H */
