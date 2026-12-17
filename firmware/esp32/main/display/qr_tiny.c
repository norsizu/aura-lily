#include "qr_tiny.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    int version;
    int size;
    int total_cw;
    int data_cw;
    int ec_cw;
    int align_pos; /* 0 for v1, else center coordinate (18, 22, 26) */
} qr_ver_spec_t;

static const qr_ver_spec_t s_ver_specs[] = {
    { 1, 21,  26, 19,  7,  0 },
    { 2, 25,  44, 34, 10, 18 },
    { 3, 29,  70, 55, 15, 22 },
    { 4, 33, 100, 80, 20, 26 },
};

static uint8_t gf_mul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1) {
            r ^= a;
        }
        bool hi = (a & 0x80) != 0;
        a <<= 1;
        if (hi) {
            a ^= 0x1D; /* 0x11D mod 256 */
        }
        b >>= 1;
    }
    return r;
}

static void rs_compute_ecc(const uint8_t *data, int data_len, int ec_len, uint8_t *ec_out)
{
    uint8_t gen[32];
    memset(gen, 0, sizeof(gen));
    gen[ec_len - 1] = 1;

    uint8_t root = 1;
    for (int i = 0; i < ec_len; i++) {
        for (int j = 0; j < ec_len; j++) {
            gen[j] = gf_mul(gen[j], root);
            if (j + 1 < ec_len) {
                gen[j] ^= gen[j + 1];
            }
        }
        root = gf_mul(root, 0x02);
    }

    memset(ec_out, 0, (size_t)ec_len);
    for (int i = 0; i < data_len; i++) {
        uint8_t factor = data[i] ^ ec_out[0];
        memmove(ec_out, ec_out + 1, (size_t)(ec_len - 1));
        ec_out[ec_len - 1] = 0;
        for (int j = 0; j < ec_len; j++) {
            ec_out[j] ^= gf_mul(gen[j], factor);
        }
    }
}

static void set_func_mod(uint8_t mod[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE],
                         uint8_t is_func[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE],
                         int size, int x, int y, bool dark)
{
    if (x < 0 || y < 0 || x >= size || y >= size) {
        return;
    }
    mod[y][x] = dark ? 1 : 0;
    is_func[y][x] = 1;
}

static void draw_finder(uint8_t mod[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE],
                        uint8_t is_func[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE],
                        int size, int cx, int cy)
{
    for (int dy = -4; dy <= 4; dy++) {
        for (int dx = -4; dx <= 4; dx++) {
            int adx = abs(dx);
            int ady = abs(dy);
            int dist = adx > ady ? adx : ady;
            bool dark = (dist != 2 && dist != 4);
            set_func_mod(mod, is_func, size, cx + dx, cy + dy, dark);
        }
    }
}

static void draw_alignment(uint8_t mod[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE],
                           uint8_t is_func[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE],
                           int size, int cx, int cy)
{
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            int adx = abs(dx);
            int ady = abs(dy);
            int dist = adx > ady ? adx : ady;
            set_func_mod(mod, is_func, size, cx + dx, cy + dy, dist != 1);
        }
    }
}

static void init_function_modules(const qr_ver_spec_t *spec,
                                  uint8_t mod[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE],
                                  uint8_t is_func[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE])
{
    int sz = spec->size;
    memset(mod, 0, sizeof(uint8_t) * QR_TINY_MAX_SIZE * QR_TINY_MAX_SIZE);
    memset(is_func, 0, sizeof(uint8_t) * QR_TINY_MAX_SIZE * QR_TINY_MAX_SIZE);

    /* Timing patterns */
    for (int i = 0; i < sz; i++) {
        set_func_mod(mod, is_func, sz, 6, i, (i & 1) == 0);
        set_func_mod(mod, is_func, sz, i, 6, (i & 1) == 0);
    }

    /* Three finder patterns + 1-module white separator */
    draw_finder(mod, is_func, sz, 3, 3);
    draw_finder(mod, is_func, sz, sz - 4, 3);
    draw_finder(mod, is_func, sz, 3, sz - 4);

    /* Alignment pattern (versions 2..4 have a single non-overlapping center) */
    if (spec->align_pos > 0) {
        draw_alignment(mod, is_func, sz, spec->align_pos, spec->align_pos);
    }

    /* Format info placeholder & dark module (reserved as function modules) */
    for (int i = 0; i <= 8; i++) {
        if (i != 6) {
            set_func_mod(mod, is_func, sz, 8, i, false);
            set_func_mod(mod, is_func, sz, i, 8, false);
        }
    }
    for (int i = 0; i < 8; i++) {
        set_func_mod(mod, is_func, sz, sz - 1 - i, 8, false);
        if (i < 7) {
            set_func_mod(mod, is_func, sz, 8, sz - 1 - i, false);
        }
    }
    set_func_mod(mod, is_func, sz, 8, sz - 8, true); /* Always-dark module */
}

static void draw_format_bits(uint8_t mod[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE],
                             int sz, int mask)
{
    /* ECC Level L = 01 */
    int data = (1 << 3) | (mask & 7);
    int rem = data;
    for (int i = 0; i < 10; i++) {
        rem = (rem << 1) ^ (((rem >> 9) & 1) * 0x537);
    }
    int bits = ((data << 10) | rem) ^ 0x5412;

    /* Copy 1 (top-left finder perimeter) */
    for (int i = 0; i <= 5; i++) {
        mod[i][8] = (uint8_t)((bits >> i) & 1);
    }
    mod[7][8] = (uint8_t)((bits >> 6) & 1);
    mod[8][8] = (uint8_t)((bits >> 7) & 1);
    mod[8][7] = (uint8_t)((bits >> 8) & 1);
    for (int i = 9; i < 15; i++) {
        mod[8][14 - i] = (uint8_t)((bits >> i) & 1);
    }

    /* Copy 2 (top-right and bottom-left strips) */
    for (int i = 0; i < 8; i++) {
        mod[8][sz - 1 - i] = (uint8_t)((bits >> i) & 1);
    }
    for (int i = 8; i < 15; i++) {
        mod[sz - 15 + i][8] = (uint8_t)((bits >> i) & 1);
    }
    mod[sz - 8][8] = 1;
}

static bool mask_bit(int mask, int x, int y)
{
    switch (mask) {
    case 0: return ((x + y) % 2) == 0;
    case 1: return (y % 2) == 0;
    case 2: return (x % 3) == 0;
    case 3: return ((x + y) % 3) == 0;
    case 4: return (((y / 2) + (x / 3)) % 2) == 0;
    case 5: return (((x * y) % 2) + ((x * y) % 3)) == 0;
    case 6: return ((((x * y) % 2) + ((x * y) % 3)) % 2) == 0;
    case 7: return ((((x + y) % 2) + ((x * y) % 3)) % 2) == 0;
    default: return false;
    }
}

static void place_codewords(const uint8_t *cw, int cw_bytes, int sz,
                            const uint8_t is_func[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE],
                            uint8_t mod[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE])
{
    int bit_idx = 0;
    int total_bits = cw_bytes * 8;

    for (int right = sz - 1; right >= 1; right -= 2) {
        if (right == 6) {
            right = 5;
        }
        for (int vert = 0; vert < sz; vert++) {
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                bool upward = (((right + 1) & 2) == 0);
                int y = upward ? (sz - 1 - vert) : vert;
                if (!is_func[y][x]) {
                    bool dark = false;
                    if (bit_idx < total_bits) {
                        dark = ((cw[bit_idx >> 3] >> (7 - (bit_idx & 7))) & 1) != 0;
                        bit_idx++;
                    }
                    mod[y][x] = dark ? 1 : 0;
                }
            }
        }
    }
}

static int penalty_score(const uint8_t mod[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE], int sz)
{
    int score = 0;

    /* N1: adjacent same-color modules in rows/cols */
    for (int y = 0; y < sz; y++) {
        int run_color = -1;
        int run_len = 0;
        for (int x = 0; x < sz; x++) {
            int c = mod[y][x];
            if (c == run_color) {
                run_len++;
            } else {
                if (run_len >= 5) score += 3 + (run_len - 5);
                run_color = c;
                run_len = 1;
            }
        }
        if (run_len >= 5) score += 3 + (run_len - 5);
    }
    for (int x = 0; x < sz; x++) {
        int run_color = -1;
        int run_len = 0;
        for (int y = 0; y < sz; y++) {
            int c = mod[y][x];
            if (c == run_color) {
                run_len++;
            } else {
                if (run_len >= 5) score += 3 + (run_len - 5);
                run_color = c;
                run_len = 1;
            }
        }
        if (run_len >= 5) score += 3 + (run_len - 5);
    }

    /* N2: 2x2 blocks of same color */
    for (int y = 0; y < sz - 1; y++) {
        for (int x = 0; x < sz - 1; x++) {
            uint8_t c = mod[y][x];
            if (mod[y][x + 1] == c && mod[y + 1][x] == c && mod[y + 1][x + 1] == c) {
                score += 3;
            }
        }
    }

    /* N3: finder-like 1:1:3:1:1 patterns (approximated with classic 11-bit pattern check) */
    for (int y = 0; y < sz; y++) {
        for (int x = 0; x <= sz - 11; x++) {
            uint32_t w = 0;
            for (int k = 0; k < 11; k++) {
                w = (w << 1) | (mod[y][x + k] & 1);
            }
            if (w == 0x5D0 || w == 0x05D) { /* 10111010000 or 00001011101 */
                score += 40;
            }
        }
    }
    for (int x = 0; x < sz; x++) {
        for (int y = 0; y <= sz - 11; y++) {
            uint32_t w = 0;
            for (int k = 0; k < 11; k++) {
                w = (w << 1) | (mod[y + k][x] & 1);
            }
            if (w == 0x5D0 || w == 0x05D) {
                score += 40;
            }
        }
    }

    /* N4: dark module balance */
    int dark = 0;
    for (int y = 0; y < sz; y++) {
        for (int x = 0; x < sz; x++) {
            dark += (mod[y][x] & 1);
        }
    }
    int total = sz * sz;
    int pct5 = abs((dark * 100) / total - 50) / 5;
    score += pct5 * 10;

    return score;
}

static void push_bits(uint8_t *buf, int *bit_pos, uint32_t val, int len)
{
    for (int i = len - 1; i >= 0; i--) {
        if ((val >> i) & 1U) {
            buf[*bit_pos >> 3] |= (uint8_t)(1U << (7 - (*bit_pos & 7)));
        }
        (*bit_pos)++;
    }
}

bool qr_tiny_encode(const char *text, qr_tiny_t *out)
{
    if (!text || !out) {
        return false;
    }
    size_t len = strlen(text);
    if (len == 0 || len > 78) {
        return false;
    }

    const qr_ver_spec_t *spec = NULL;
    for (size_t i = 0; i < sizeof(s_ver_specs) / sizeof(s_ver_specs[0]); i++) {
        /* 4-bit mode + 8-bit count = 12 bits overhead -> max bytes = data_cw - 2 */
        if ((int)len <= s_ver_specs[i].data_cw - 2) {
            spec = &s_ver_specs[i];
            break;
        }
    }
    if (!spec) {
        return false;
    }

    uint8_t cw[100];
    memset(cw, 0, sizeof(cw));
    int bit_pos = 0;

    /* Byte mode indicator (0100) + 8-bit character count */
    push_bits(cw, &bit_pos, 0x4, 4);
    push_bits(cw, &bit_pos, (uint32_t)len, 8);
    for (size_t i = 0; i < len; i++) {
        push_bits(cw, &bit_pos, (uint8_t)text[i], 8);
    }

    /* Terminator (up to 4 zero bits) + pad to byte boundary */
    int cap_bits = spec->data_cw * 8;
    int term = cap_bits - bit_pos;
    if (term > 4) {
        term = 4;
    }
    if (term > 0) {
        push_bits(cw, &bit_pos, 0, term);
    }
    while ((bit_pos & 7) != 0) {
        push_bits(cw, &bit_pos, 0, 1);
    }

    /* Alternate pad bytes 0xEC / 0x11 */
    int byte_pos = bit_pos / 8;
    int pad_idx = 0;
    while (byte_pos < spec->data_cw) {
        cw[byte_pos++] = (pad_idx & 1) ? 0x11 : 0xEC;
        pad_idx++;
    }

    /* Append single-block Level-L Reed-Solomon ECC */
    rs_compute_ecc(cw, spec->data_cw, spec->ec_cw, cw + spec->data_cw);

    uint8_t base_mod[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE];
    uint8_t is_func[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE];
    init_function_modules(spec, base_mod, is_func);
    place_codewords(cw, spec->total_cw, spec->size, is_func, base_mod);

    int best_mask = 0;
    int best_score = 0x7FFFFFFF;
    uint8_t cand[QR_TINY_MAX_SIZE][QR_TINY_MAX_SIZE];

    for (int mask = 0; mask < 8; mask++) {
        memcpy(cand, base_mod, sizeof(cand));
        for (int y = 0; y < spec->size; y++) {
            for (int x = 0; x < spec->size; x++) {
                if (!is_func[y][x] && mask_bit(mask, x, y)) {
                    cand[y][x] ^= 1;
                }
            }
        }
        draw_format_bits(cand, spec->size, mask);
        int sc = penalty_score(cand, spec->size);
        if (sc < best_score) {
            best_score = sc;
            best_mask = mask;
        }
    }

    memset(out, 0, sizeof(*out));
    out->size = spec->size;
    memcpy(out->modules, base_mod, sizeof(out->modules));
    for (int y = 0; y < spec->size; y++) {
        for (int x = 0; x < spec->size; x++) {
            if (!is_func[y][x] && mask_bit(best_mask, x, y)) {
                out->modules[y][x] ^= 1;
            }
        }
    }
    draw_format_bits(out->modules, spec->size, best_mask);
    return true;
}
