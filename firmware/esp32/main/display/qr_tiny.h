#ifndef QR_TINY_H
#define QR_TINY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QR_TINY_MAX_SIZE 33 /* QR Version 4 (33x33) */
#define QR_TINY_MAX_BYTES ((QR_TINY_MAX_SIZE * QR_TINY_MAX_SIZE + 7) / 8)

typedef struct {
    int size;                         /* Module width/height (21, 25, 29, or 33) */
    uint8_t modules[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE]; /* 1 = dark, 0 = light */
} qr_tiny_t;

/**
 * Encode an ASCII/UTF-8 byte string into the smallest fitting QR Code
 * (Version 1..4, ECC Level L, up to 78 bytes).
 * Returns true on success.
 */
bool qr_tiny_encode(const char *text, qr_tiny_t *out);

/** Return true if module (x, y) is dark (in bounds). */
static inline bool qr_tiny_get(const qr_tiny_t *qr, int x, int y)
{
    if (!qr || x < 0 || y < 0 || x >= qr->size || y >= qr->size) {
        return false;
    }
    return qr->modules[y][x] != 0;
}

#ifdef __cplusplus
}
#endif

#endif /* QR_TINY_H */
