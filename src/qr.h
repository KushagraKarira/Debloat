/*
 * Android Debloater - Minimal Pure-C QR Code Encoder (ISO/IEC 18004)
 *
 * Self-contained Byte-mode QR encoder for Error Correction Level M,
 * Versions 1..4 (up to 62 bytes), with zero external dependencies.
 * Used for Android 11+ Wireless Debugging QR pairing payloads
 * ("WIFI:T:ADB;S:...;P:...;;").
 */

#ifndef DEBLOAT_QR_H
#define DEBLOAT_QR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Version 4 side length (4 * 4 + 17 = 33). */
#define QR_MAX_SIZE 33

typedef struct {
    int version;                                 /* 1..4 */
    int size;                                    /* 21, 25, 29, or 33 */
    uint8_t modules[QR_MAX_SIZE * QR_MAX_SIZE];  /* row-major: 1 = dark, 0 = light */
} QrCode;

/*
 * Encodes `data` (`len` bytes) into a QR code at Error Correction Level M.
 * Returns true on success, or false if inputs are invalid or len > 62 bytes.
 */
bool qr_encode(const uint8_t *data, size_t len, QrCode *out);

/* Returns true if module (x, y) is dark; out-of-bounds returns false (light). */
bool qr_get_module(const QrCode *qr, int x, int y);

#endif /* DEBLOAT_QR_H */
