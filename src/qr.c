/*
 * Android Debloater - Minimal Pure-C QR Code Encoder (ISO/IEC 18004)
 *
 * Supports Byte mode, Error Correction Level M (15% recovery), Versions 1..4.
 * Evaluates all 8 standard mask patterns and selects the lowest penalty score.
 */

#include "qr.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    int version;
    int size;
    int total_data;
    int ec_per_block;
    int num_blocks;
    int data_per_block;
    int align_pos; /* 0 if none (Version 1) */
} QrVersionInfo;

static const QrVersionInfo QR_VERSIONS[] = {
    { 1, 21, 16, 10, 1, 16,  0 }, /* max 14 bytes in Byte mode */
    { 2, 25, 28, 16, 1, 28, 18 }, /* max 26 bytes in Byte mode */
    { 3, 29, 44, 26, 1, 44, 22 }, /* max 42 bytes in Byte mode */
    { 4, 33, 64, 18, 2, 32, 26 }, /* max 62 bytes in Byte mode */
};

/* --- GF(256) arithmetic (primitive polynomial 0x11D) --- */

static uint8_t gf_exp[512];
static uint8_t gf_log[256];
static bool gf_ready = false;

static void gf_init(void) {
    if (gf_ready) return;
    int v = 1;
    for (int i = 0; i < 255; i++) {
        gf_exp[i] = (uint8_t)v;
        gf_log[v] = (uint8_t)i;
        v <<= 1;
        if (v & 0x100) v ^= 0x11D;
    }
    for (int i = 255; i < 512; i++) {
        gf_exp[i] = gf_exp[i - 255];
    }
    gf_log[0] = 0;
    gf_ready = true;
}

static uint8_t gf_mul(uint8_t a, uint8_t b) {
    if (a == 0 || b == 0) return 0;
    return gf_exp[(int)gf_log[a] + (int)gf_log[b]];
}

/* Computes `ec_len` Reed-Solomon EC codewords for `data[0..data_len-1]`. */
static void rs_compute_ec(const uint8_t *data, int data_len, int ec_len, uint8_t *ec_out) {
    gf_init();

    /* Generator polynomial coefficients, index 0 = highest degree term (x^ec_len = 1). */
    uint8_t gen[32];
    memset(gen, 0, sizeof(gen));
    gen[0] = 1;
    for (int i = 0; i < ec_len; i++) {
        uint8_t root = gf_exp[i];
        for (int j = i + 1; j >= 1; j--) {
            gen[j] ^= gf_mul(gen[j - 1], root);
        }
    }

    memset(ec_out, 0, (size_t)ec_len);
    for (int i = 0; i < data_len; i++) {
        uint8_t factor = data[i] ^ ec_out[0];
        memmove(ec_out, ec_out + 1, (size_t)(ec_len - 1));
        ec_out[ec_len - 1] = 0;
        if (factor != 0) {
            for (int j = 0; j < ec_len; j++) {
                ec_out[j] ^= gf_mul(gen[j + 1], factor);
            }
        }
    }
}

/* --- Bit-buffer helper --- */

static void bit_append(uint8_t *buf, int *bit_pos, uint32_t value, int nbits) {
    for (int i = nbits - 1; i >= 0; i--) {
        if ((value >> i) & 1u) {
            buf[*bit_pos >> 3] |= (uint8_t)(1u << (7 - (*bit_pos & 7)));
        }
        (*bit_pos)++;
    }
}

/* --- Matrix drawing helpers --- */

static inline void set_func(uint8_t *mat, uint8_t *is_func, int size, int x, int y, bool dark) {
    mat[y * size + x] = dark ? 1 : 0;
    if (is_func) is_func[y * size + x] = 1;
}

static void draw_finder(uint8_t *mat, uint8_t *is_func, int size, int ox, int oy) {
    for (int dy = -1; dy <= 7; dy++) {
        for (int dx = -1; dx <= 7; dx++) {
            int x = ox + dx;
            int y = oy + dy;
            if (x < 0 || x >= size || y < 0 || y >= size) continue;
            bool in_box = (dx >= 0 && dx <= 6 && dy >= 0 && dy <= 6);
            bool dark = false;
            if (in_box) {
                if (dx == 0 || dx == 6 || dy == 0 || dy == 6) dark = true;
                else if (dx >= 2 && dx <= 4 && dy >= 2 && dy <= 4) dark = true;
            }
            set_func(mat, is_func, size, x, y, dark);
        }
    }
}

static void draw_alignment(uint8_t *mat, uint8_t *is_func, int size, int cx, int cy) {
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            int dist = (abs(dx) > abs(dy)) ? abs(dx) : abs(dy);
            set_func(mat, is_func, size, cx + dx, cy + dy, dist != 1);
        }
    }
}

static void draw_format_bits(uint8_t *mat, uint8_t *is_func, int size, int mask) {
    /* EC Level M = 0b00. Format payload = (00 << 3) | mask. */
    int data = mask & 7;
    int rem = data;
    for (int i = 0; i < 10; i++) {
        rem = (rem << 1) ^ (((rem >> 9) & 1) * 0x537);
    }
    int bits = ((data << 10) | rem) ^ 0x5412;

    /* Copy 1: around top-left finder (bit 0 = LSB, bit 14 = MSB). */
    for (int i = 0; i <= 5; i++) set_func(mat, is_func, size, 8, i, ((bits >> i) & 1) != 0);
    set_func(mat, is_func, size, 8, 7, ((bits >> 6) & 1) != 0);
    set_func(mat, is_func, size, 8, 8, ((bits >> 7) & 1) != 0);
    set_func(mat, is_func, size, 7, 8, ((bits >> 8) & 1) != 0);
    for (int i = 9; i < 15; i++) set_func(mat, is_func, size, 14 - i, 8, ((bits >> i) & 1) != 0);

    /* Copy 2: top-right horizontal + bottom-left vertical. */
    for (int i = 0; i < 8; i++) set_func(mat, is_func, size, size - 1 - i, 8, ((bits >> i) & 1) != 0);
    for (int i = 8; i < 15; i++) set_func(mat, is_func, size, 8, size - 15 + i, ((bits >> i) & 1) != 0);
}

static bool mask_cond(int mask, int x, int y) {
    switch (mask) {
        case 0: return ((x + y) % 2) == 0;
        case 1: return (y % 2) == 0;
        case 2: return (x % 3) == 0;
        case 3: return ((x + y) % 3) == 0;
        case 4: return ((y / 2 + x / 3) % 2) == 0;
        case 5: return ((x * y) % 2 + (x * y) % 3) == 0;
        case 6: return (((x * y) % 2 + (x * y) % 3) % 2) == 0;
        case 7: return (((x + y) % 2 + (x * y) % 3) % 2) == 0;
        default: return false;
    }
}

/* --- ISO/IEC 18004 mask penalty scoring --- */

static int finder_penalty_count_patterns(const int run_hist[7]) {
    int n = run_hist[1];
    if (n <= 0) return 0;
    bool core = (run_hist[2] == n && run_hist[3] == n * 3 && run_hist[4] == n && run_hist[5] == n);
    if (!core) return 0;
    int score = 0;
    if (run_hist[0] >= n * 4 && run_hist[6] >= n) score += 40;
    if (run_hist[6] >= n * 4 && run_hist[0] >= n) score += 40;
    return score;
}

static int compute_penalty(const uint8_t *mat, int size) {
    int penalty = 0;

    /* N1 (runs >= 5) and N3 (finder-like patterns) on rows and columns. */
    for (int horiz = 0; horiz < 2; horiz++) {
        for (int a = 0; a < size; a++) {
            bool run_color = false;
            int run_len = 0;
            int hist[7] = {0, 0, 0, 0, 0, 0, 0};
            for (int b = 0; b < size; b++) {
                int x = horiz ? b : a;
                int y = horiz ? a : b;
                bool dark = (mat[y * size + x] != 0);
                if (dark == run_color) {
                    run_len++;
                    if (run_len == 5) penalty += 3;
                    else if (run_len > 5) penalty += 1;
                } else {
                    if (run_len > 0) {
                        memmove(hist + 1, hist, sizeof(int) * 6);
                        hist[0] = run_len;
                        if (!run_color) penalty += finder_penalty_count_patterns(hist);
                    }
                    run_color = dark;
                    run_len = 1;
                }
            }
            if (run_len > 0) {
                memmove(hist + 1, hist, sizeof(int) * 6);
                hist[0] = run_len;
                if (!run_color) {
                    penalty += finder_penalty_count_patterns(hist);
                } else {
                    memmove(hist + 1, hist, sizeof(int) * 6);
                    hist[0] = 0;
                    penalty += finder_penalty_count_patterns(hist);
                }
            }
        }
    }

    /* N2: 2x2 blocks of same color. */
    for (int y = 0; y < size - 1; y++) {
        for (int x = 0; x < size - 1; x++) {
            uint8_t c = mat[y * size + x];
            if (c == mat[y * size + x + 1] &&
                c == mat[(y + 1) * size + x] &&
                c == mat[(y + 1) * size + x + 1]) {
                penalty += 3;
            }
        }
    }

    /* N4: dark module balance. */
    int dark_count = 0;
    int total = size * size;
    for (int i = 0; i < total; i++) {
        if (mat[i]) dark_count++;
    }
    int k = (abs(dark_count * 20 - total * 10) + total - 1) / total - 1;
    if (k > 0) penalty += k * 10;

    return penalty;
}

bool qr_encode(const uint8_t *data, size_t len, QrCode *out) {
    if (!data || !out) return false;

    const QrVersionInfo *ver = NULL;
    for (size_t i = 0; i < sizeof(QR_VERSIONS) / sizeof(QR_VERSIONS[0]); i++) {
        /* Byte mode header = 4-bit mode + 8-bit length = 2 bytes. */
        if (len + 2 <= (size_t)QR_VERSIONS[i].total_data) {
            ver = &QR_VERSIONS[i];
            break;
        }
    }
    if (!ver) return false;

    /* 1. Encode payload into data codewords. */
    uint8_t data_cw[64];
    memset(data_cw, 0, sizeof(data_cw));
    int bit_pos = 0;
    bit_append(data_cw, &bit_pos, 0x4u, 4);               /* Byte mode */
    bit_append(data_cw, &bit_pos, (uint32_t)len, 8);      /* Character count */
    for (size_t i = 0; i < len; i++) {
        bit_append(data_cw, &bit_pos, data[i], 8);
    }

    int data_cap_bits = ver->total_data * 8;
    int term_bits = data_cap_bits - bit_pos;
    if (term_bits > 4) term_bits = 4;
    if (term_bits > 0) bit_append(data_cw, &bit_pos, 0, term_bits);
    while (bit_pos & 7) bit_append(data_cw, &bit_pos, 0, 1);

    int cw_idx = bit_pos >> 3;
    const uint8_t pad_bytes[2] = { 0xEC, 0x11 };
    for (int p = 0; cw_idx < ver->total_data; p++) {
        data_cw[cw_idx++] = pad_bytes[p & 1];
    }

    /* 2. Compute RS error-correction blocks and interleave. */
    uint8_t ec_blocks[2][32];
    for (int b = 0; b < ver->num_blocks; b++) {
        rs_compute_ec(
            data_cw + b * ver->data_per_block,
            ver->data_per_block,
            ver->ec_per_block,
            ec_blocks[b]
        );
    }

    uint8_t all_cw[100];
    int all_len = 0;
    for (int i = 0; i < ver->data_per_block; i++) {
        for (int b = 0; b < ver->num_blocks; b++) {
            all_cw[all_len++] = data_cw[b * ver->data_per_block + i];
        }
    }
    for (int i = 0; i < ver->ec_per_block; i++) {
        for (int b = 0; b < ver->num_blocks; b++) {
            all_cw[all_len++] = ec_blocks[b][i];
        }
    }

    /* 3. Build base matrix with function patterns. */
    int size = ver->size;
    uint8_t base[QR_MAX_SIZE * QR_MAX_SIZE];
    uint8_t is_func[QR_MAX_SIZE * QR_MAX_SIZE];
    memset(base, 0, sizeof(base));
    memset(is_func, 0, sizeof(is_func));

    draw_finder(base, is_func, size, 0, 0);
    draw_finder(base, is_func, size, size - 7, 0);
    draw_finder(base, is_func, size, 0, size - 7);

    /* Timing patterns (skipping finder separators already marked). */
    for (int i = 8; i < size - 8; i++) {
        if (!is_func[6 * size + i]) set_func(base, is_func, size, i, 6, (i & 1) == 0);
        if (!is_func[i * size + 6]) set_func(base, is_func, size, 6, i, (i & 1) == 0);
    }

    if (ver->align_pos > 0) {
        draw_alignment(base, is_func, size, ver->align_pos, ver->align_pos);
    }

    /* Dark module (always dark at x=8, y=4*version+9). */
    set_func(base, is_func, size, 8, 4 * ver->version + 9, true);

    /* Reserve format info areas before data placement. */
    draw_format_bits(base, is_func, size, 0);

    /* 4. Zigzag data codeword placement. */
    int cw_bit = 0;
    int total_bits = all_len * 8;
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < size; vert++) {
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                bool upward = (((right + 1) & 2) == 0);
                int y = upward ? (size - 1 - vert) : vert;
                if (!is_func[y * size + x] && cw_bit < total_bits) {
                    bool dark = ((all_cw[cw_bit >> 3] >> (7 - (cw_bit & 7))) & 1u) != 0;
                    base[y * size + x] = dark ? 1 : 0;
                    cw_bit++;
                }
            }
        }
    }

    /* 5. Pick best mask pattern (0..7). */
    int best_mask = 0;
    int best_penalty = 0x7FFFFFFF;
    uint8_t trial[QR_MAX_SIZE * QR_MAX_SIZE];
    uint8_t best_mat[QR_MAX_SIZE * QR_MAX_SIZE];

    for (int mask = 0; mask < 8; mask++) {
        memcpy(trial, base, (size_t)(size * size));
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) {
                if (!is_func[y * size + x] && mask_cond(mask, x, y)) {
                    trial[y * size + x] ^= 1;
                }
            }
        }
        draw_format_bits(trial, NULL, size, mask);
        int pen = compute_penalty(trial, size);
        if (pen < best_penalty) {
            best_penalty = pen;
            best_mask = mask;
            memcpy(best_mat, trial, (size_t)(size * size));
        }
    }
    (void)best_mask;

    memset(out, 0, sizeof(*out));
    out->version = ver->version;
    out->size = size;
    memcpy(out->modules, best_mat, (size_t)(size * size));
    return true;
}

bool qr_get_module(const QrCode *qr, int x, int y) {
    if (!qr || x < 0 || x >= qr->size || y < 0 || y >= qr->size) return false;
    return qr->modules[y * qr->size + x] != 0;
}
