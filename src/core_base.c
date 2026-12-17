#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <process.h>
#else
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#endif

#include "lci.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define LCI_X86_SHANI_CAPABLE 1
#endif

/* =========================================================================
 * 1. Canary-Checked Memory Arena
 * ========================================================================= */

void lci_arena_init(lci_arena_t *a, size_t block_size) {
    if (!a) return;
    a->head = NULL;
    a->default_block_size = block_size > 0 ? block_size : 65536u;
    a->total_allocated = 0;
    a->peak_allocated = 0;
}

static lci_arena_block_t *arena_new_block(size_t cap) {
    lci_arena_block_t *blk = (lci_arena_block_t *)malloc(sizeof(lci_arena_block_t) + cap);
    if (!blk) {
        fprintf(stderr, "lci: fatal out of memory allocating arena block (%zu bytes)\n", cap);
        exit(3);
    }
    blk->canary = LCI_ARENA_CANARY;
    blk->next = NULL;
    blk->capacity = cap;
    blk->used = 0;
    return blk;
}

void *lci_arena_alloc(lci_arena_t *a, size_t size) {
    if (!a) return NULL;
    size_t aligned = (size == 0) ? 8u : ((size + 7u) & ~(size_t)7u);
    size_t def_cap = a->default_block_size > 0 ? a->default_block_size : 65536u;

    if (a->head && a->head->used + aligned <= a->head->capacity) {
        void *ptr = a->head->data + a->head->used;
        a->head->used += aligned;
        memset(ptr, 0, aligned);
        a->total_allocated += aligned;
        if (a->total_allocated > a->peak_allocated) {
            a->peak_allocated = a->total_allocated;
        }
        return ptr;
    }

    /* Dedicated jumbo block linked behind head if head still has headroom */
    if (a->head && aligned > def_cap / 2u && (a->head->capacity - a->head->used) > 256u) {
        lci_arena_block_t *jumbo = arena_new_block(aligned);
        jumbo->used = aligned;
        jumbo->next = a->head->next;
        a->head->next = jumbo;
        memset(jumbo->data, 0, aligned);
        a->total_allocated += aligned;
        if (a->total_allocated > a->peak_allocated) {
            a->peak_allocated = a->total_allocated;
        }
        return jumbo->data;
    }

    size_t cap = aligned > def_cap ? aligned : def_cap;
    lci_arena_block_t *blk = arena_new_block(cap);
    blk->next = a->head;
    blk->used = aligned;
    a->head = blk;
    memset(blk->data, 0, aligned);
    a->total_allocated += aligned;
    if (a->total_allocated > a->peak_allocated) {
        a->peak_allocated = a->total_allocated;
    }
    return blk->data;
}

char *lci_arena_strdup(lci_arena_t *a, const char *s) {
    if (!a || !s) return NULL;
    size_t n = strlen(s);
    char *dst = (char *)lci_arena_alloc(a, n + 1u);
    memcpy(dst, s, n + 1u);
    return dst;
}

char *lci_arena_strndup(lci_arena_t *a, const char *s, size_t n) {
    if (!a || !s) return NULL;
    size_t len = 0;
    while (len < n && s[len] != '\0') {
        len++;
    }
    char *dst = (char *)lci_arena_alloc(a, len + 1u);
    if (len > 0) memcpy(dst, s, len);
    dst[len] = '\0';
    return dst;
}

bool lci_arena_check_integrity(const lci_arena_t *a) {
    if (!a) return false;
    const lci_arena_block_t *blk = a->head;
    while (blk) {
        if (blk->canary != LCI_ARENA_CANARY) return false;
        if (blk->used > blk->capacity) return false;
        blk = blk->next;
    }
    return true;
}

void lci_arena_destroy(lci_arena_t *a) {
    if (!a) return;
    lci_arena_block_t *blk = a->head;
    while (blk) {
        lci_arena_block_t *next = blk->next;
        blk->canary = 0;
        free(blk);
        blk = next;
    }
    a->head = NULL;
    a->total_allocated = 0;
}

/* =========================================================================
 * 2. Bounds-Checked Dynamic String / JSON Buffer
 * ========================================================================= */

static void buf_ensure(lci_buf_t *b, size_t extra) {
    if (!b->data) {
        lci_buf_init(b, 64u);
    }
    if (extra > SIZE_MAX - b->len - 1u) {
        fprintf(stderr, "lci: buffer size overflow\n");
        exit(3);
    }
    size_t needed = b->len + extra + 1u;
    if (needed <= b->cap) return;
    size_t new_cap = b->cap > 0 ? b->cap : 64u;
    while (new_cap < needed) {
        if (new_cap > SIZE_MAX / 2u) {
            new_cap = needed;
            break;
        }
        new_cap *= 2u;
    }
    char *p = (char *)realloc(b->data, new_cap);
    if (!p) {
        fprintf(stderr, "lci: fatal out of memory growing buffer (%zu bytes)\n", new_cap);
        exit(3);
    }
    b->data = p;
    b->cap = new_cap;
}

void lci_buf_init(lci_buf_t *b, size_t initial_cap) {
    if (!b) return;
    b->cap = initial_cap >= 16u ? initial_cap : 64u;
    b->len = 0;
    b->data = (char *)malloc(b->cap);
    if (!b->data) {
        fprintf(stderr, "lci: fatal out of memory initializing buffer\n");
        exit(3);
    }
    b->data[0] = '\0';
}

void lci_buf_free(lci_buf_t *b) {
    if (!b) return;
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void lci_buf_clear(lci_buf_t *b) {
    if (!b) return;
    b->len = 0;
    if (b->data) b->data[0] = '\0';
}

void lci_buf_append_bytes(lci_buf_t *b, const void *src, size_t n) {
    if (!b) return;
    buf_ensure(b, n);
    if (n > 0 && src) {
        memcpy(b->data + b->len, src, n);
    }
    b->len += n;
    b->data[b->len] = '\0';
}

void lci_buf_append_str(lci_buf_t *b, const char *s) {
    if (!b || !s) return;
    lci_buf_append_bytes(b, s, strlen(s));
}

void lci_buf_append_char(lci_buf_t *b, char c) {
    if (!b) return;
    buf_ensure(b, 1u);
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 0)))
#endif
static void buf_append_vfmt(lci_buf_t *b, const char *fmt, va_list ap) {
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int needed = vsnprintf(NULL, 0, fmt, ap_copy);
    va_end(ap_copy);
    if (needed < 0) return;

    buf_ensure(b, (size_t)needed);
    vsnprintf(b->data + b->len, (size_t)needed + 1u, fmt, ap);
    b->len += (size_t)needed;
}

void lci_buf_append_fmt(lci_buf_t *b, const char *fmt, ...) {
    if (!b || !fmt) return;
    va_list ap;
    va_start(ap, fmt);
    buf_append_vfmt(b, fmt, ap);
    va_end(ap);
}

static size_t valid_utf8_seq_len(const unsigned char *u) {
    unsigned char b0 = u[0];
    if (b0 < 0x80u) return 1u;
    if (b0 >= 0xC2u && b0 <= 0xDFu) {
        if ((u[1] & 0xC0u) == 0x80u) return 2u;
        return 0u;
    }
    if (b0 >= 0xE0u && b0 <= 0xEFu) {
        unsigned char b1 = u[1], b2 = u[2];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return 0u;
        if (b0 == 0xE0u && b1 < 0xA0u) return 0u; /* overlong */
        if (b0 == 0xEDu && b1 >= 0xA0u) return 0u; /* UTF-16 surrogate */
        return 3u;
    }
    if (b0 >= 0xF0u && b0 <= 0xF4u) {
        unsigned char b1 = u[1], b2 = u[2], b3 = u[3];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return 0u;
        if (b0 == 0xF0u && b1 < 0x90u) return 0u; /* overlong */
        if (b0 == 0xF4u && b1 >= 0x90u) return 0u; /* > U+10FFFF */
        return 4u;
    }
    return 0u;
}

void lci_buf_append_json_str(lci_buf_t *b, const char *s) {
    static const char hex_digits[] = "0123456789abcdef";
    if (!b) return;
    if (!s) s = "";
    lci_buf_append_char(b, '"');
    size_t i = 0;
    while (s[i] != '\0') {
        /* Bulk-copy contiguous printable safe ASCII runs (0x20..0x7E except '"' and '\\') */
        size_t run_start = i;
        while (s[i] != '\0') {
            unsigned char sc = (unsigned char)s[i];
            if (sc < 0x20u || sc >= 0x80u || sc == '"' || sc == '\\') break;
            i++;
        }
        if (i > run_start) {
            lci_buf_append_bytes(b, s + run_start, i - run_start);
            if (s[i] == '\0') break;
        }
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  lci_buf_append_bytes(b, "\\\"", 2u); i++; break;
            case '\\': lci_buf_append_bytes(b, "\\\\", 2u); i++; break;
            case '\b': lci_buf_append_bytes(b, "\\b", 2u); i++; break;
            case '\f': lci_buf_append_bytes(b, "\\f", 2u); i++; break;
            case '\n': lci_buf_append_bytes(b, "\\n", 2u); i++; break;
            case '\r': lci_buf_append_bytes(b, "\\r", 2u); i++; break;
            case '\t': lci_buf_append_bytes(b, "\\t", 2u); i++; break;
            default:
                if (c < 0x20u) {
                    char esc[6] = {
                        '\\', 'u', '0', '0',
                        hex_digits[(c >> 4) & 0x0Fu],
                        hex_digits[c & 0x0Fu]
                    };
                    lci_buf_append_bytes(b, esc, 6u);
                    i++;
                } else {
                    size_t slen = valid_utf8_seq_len((const unsigned char *)(s + i));
                    if (slen > 0u) {
                        lci_buf_append_bytes(b, s + i, slen);
                        i += slen;
                    } else {
                        lci_buf_append_bytes(b, "\\ufffd", 6u);
                        i++;
                    }
                }
                break;
        }
    }
    lci_buf_append_char(b, '"');
}

/* =========================================================================
 * 3. FIPS 180-4 SHA-256 & IEEE 802.3 CRC32
 * ========================================================================= */

static inline uint32_t rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static void sha256_transform_scalar(uint32_t state[8], const uint8_t block[64]) {
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7u) ^ rotr32(w[i - 15], 18u) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17u) ^ rotr32(w[i - 2], 19u) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6u) ^ rotr32(e, 11u) ^ rotr32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + k[i] + w[i];
        uint32_t S0 = rotr32(a, 2u) ^ rotr32(a, 13u) ^ rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

#ifdef LCI_X86_SHANI_CAPABLE
__attribute__((target("sha,sse4.1,ssse3")))
static void sha256_transform_blocks_shani(uint32_t state[8], const uint8_t *data, size_t num_blocks) {
    const __m128i shuf_mask = _mm_set_epi64x(0x0c0d0e0f08090a0bULL, 0x0405060700010203ULL);
    __m128i tmp = _mm_loadu_si128((const __m128i *)&state[0]);
    __m128i s1  = _mm_loadu_si128((const __m128i *)&state[4]);
    tmp = _mm_shuffle_epi32(tmp, 0xB1); /* CDAB */
    s1  = _mm_shuffle_epi32(s1,  0x1B); /* EFGH */
    __m128i s0  = _mm_alignr_epi8(tmp, s1, 8); /* ABEF */
    s1  = _mm_blend_epi16(s1, tmp, 0xF0);      /* CDGH */

    while (num_blocks-- > 0) {
        __m128i abef_save = s0;
        __m128i cdgh_save = s1;
        __m128i msg, msg0, msg1, msg2, msg3;

        msg0 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(data +  0)), shuf_mask);
        msg  = _mm_add_epi32(msg0, _mm_set_epi64x(0xE9B5DBA5B5C0FBCFULL, 0x71374491428A2F98ULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);

        msg1 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(data + 16)), shuf_mask);
        msg  = _mm_add_epi32(msg1, _mm_set_epi64x(0xAB1C5ED5923F82A4ULL, 0x59F111F13956C25BULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg0 = _mm_sha256msg1_epu32(msg0, msg1);

        msg2 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(data + 32)), shuf_mask);
        msg  = _mm_add_epi32(msg2, _mm_set_epi64x(0x550C7DC3243185BEULL, 0x12835B01D807AA98ULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg1 = _mm_sha256msg1_epu32(msg1, msg2);

        msg3 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(data + 48)), shuf_mask);
        msg  = _mm_add_epi32(msg3, _mm_set_epi64x(0xC19BF1749BDC06A7ULL, 0x80DEB1FE72BE5D74ULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg0 = _mm_add_epi32(msg0, _mm_alignr_epi8(msg3, msg2, 4));
        msg0 = _mm_sha256msg2_epu32(msg0, msg3);
        msg2 = _mm_sha256msg1_epu32(msg2, msg3);

        msg  = _mm_add_epi32(msg0, _mm_set_epi64x(0x240CA1CC0FC19DC6ULL, 0xEFBE4786E49B69C1ULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg1 = _mm_add_epi32(msg1, _mm_alignr_epi8(msg0, msg3, 4));
        msg1 = _mm_sha256msg2_epu32(msg1, msg0);
        msg3 = _mm_sha256msg1_epu32(msg3, msg0);

        msg  = _mm_add_epi32(msg1, _mm_set_epi64x(0x76F988DA5CB0A9DCULL, 0x4A7484AA2DE92C6FULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg2 = _mm_add_epi32(msg2, _mm_alignr_epi8(msg1, msg0, 4));
        msg2 = _mm_sha256msg2_epu32(msg2, msg1);
        msg0 = _mm_sha256msg1_epu32(msg0, msg1);

        msg  = _mm_add_epi32(msg2, _mm_set_epi64x(0xBF597FC7B00327C8ULL, 0xA831C66D983E5152ULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg3 = _mm_add_epi32(msg3, _mm_alignr_epi8(msg2, msg1, 4));
        msg3 = _mm_sha256msg2_epu32(msg3, msg2);
        msg1 = _mm_sha256msg1_epu32(msg1, msg2);

        msg  = _mm_add_epi32(msg3, _mm_set_epi64x(0x1429296706CA6351ULL, 0xD5A79147C6E00BF3ULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg0 = _mm_add_epi32(msg0, _mm_alignr_epi8(msg3, msg2, 4));
        msg0 = _mm_sha256msg2_epu32(msg0, msg3);
        msg2 = _mm_sha256msg1_epu32(msg2, msg3);

        msg  = _mm_add_epi32(msg0, _mm_set_epi64x(0x53380D134D2C6DFCULL, 0x2E1B213827B70A85ULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg1 = _mm_add_epi32(msg1, _mm_alignr_epi8(msg0, msg3, 4));
        msg1 = _mm_sha256msg2_epu32(msg1, msg0);
        msg3 = _mm_sha256msg1_epu32(msg3, msg0);

        msg  = _mm_add_epi32(msg1, _mm_set_epi64x(0x92722C8581C2C92EULL, 0x766A0ABB650A7354ULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg2 = _mm_add_epi32(msg2, _mm_alignr_epi8(msg1, msg0, 4));
        msg2 = _mm_sha256msg2_epu32(msg2, msg1);
        msg0 = _mm_sha256msg1_epu32(msg0, msg1);

        msg  = _mm_add_epi32(msg2, _mm_set_epi64x(0xC76C51A3C24B8B70ULL, 0xA81A664BA2BFE8A1ULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg3 = _mm_add_epi32(msg3, _mm_alignr_epi8(msg2, msg1, 4));
        msg3 = _mm_sha256msg2_epu32(msg3, msg2);
        msg1 = _mm_sha256msg1_epu32(msg1, msg2);

        msg  = _mm_add_epi32(msg3, _mm_set_epi64x(0x106AA070F40E3585ULL, 0xD6990624D192E819ULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg0 = _mm_add_epi32(msg0, _mm_alignr_epi8(msg3, msg2, 4));
        msg0 = _mm_sha256msg2_epu32(msg0, msg3);
        msg2 = _mm_sha256msg1_epu32(msg2, msg3);

        msg  = _mm_add_epi32(msg0, _mm_set_epi64x(0x34B0BCB52748774CULL, 0x1E376C0819A4C116ULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg1 = _mm_add_epi32(msg1, _mm_alignr_epi8(msg0, msg3, 4));
        msg1 = _mm_sha256msg2_epu32(msg1, msg0);

        msg  = _mm_add_epi32(msg1, _mm_set_epi64x(0x682E6FF35B9CCA4FULL, 0x4ED8AA4A391C0CB3ULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg2 = _mm_add_epi32(msg2, _mm_alignr_epi8(msg1, msg0, 4));
        msg2 = _mm_sha256msg2_epu32(msg2, msg1);

        msg  = _mm_add_epi32(msg2, _mm_set_epi64x(0x8CC7020884C87814ULL, 0x78A5636F748F82EEULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);
        msg3 = _mm_add_epi32(msg3, _mm_alignr_epi8(msg2, msg1, 4));
        msg3 = _mm_sha256msg2_epu32(msg3, msg2);

        msg  = _mm_add_epi32(msg3, _mm_set_epi64x(0xC67178F2BEF9A3F7ULL, 0xA4506CEB90BEFFFAULL));
        s1   = _mm_sha256rnds2_epu32(s1, s0, msg);
        msg  = _mm_shuffle_epi32(msg, 0x0E);
        s0   = _mm_sha256rnds2_epu32(s0, s1, msg);

        s0 = _mm_add_epi32(s0, abef_save);
        s1 = _mm_add_epi32(s1, cdgh_save);
        data += 64;
    }

    tmp = _mm_shuffle_epi32(s0, 0x1B);       /* FEBA */
    s1  = _mm_shuffle_epi32(s1, 0xB1);       /* DCHG */
    s0  = _mm_blend_epi16(tmp, s1, 0xF0);    /* DCBA */
    s1  = _mm_alignr_epi8(s1, tmp, 8);       /* HGFE */
    _mm_storeu_si128((__m128i *)&state[0], s0);
    _mm_storeu_si128((__m128i *)&state[4], s1);
}

static bool lci_cpu_has_shani(void) {
    static int g_shani = 0; /* 0=uninit, 1=yes, -1=no */
    if (g_shani != 0) return g_shani == 1;
    if (__builtin_cpu_supports("sha") &&
        __builtin_cpu_supports("sse4.1") &&
        __builtin_cpu_supports("ssse3")) {
        /* FIPS 180-4 "abc" runtime self-verification before enabling hardware SHA-NI */
        uint32_t st_hw[8] = {
            0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
        };
        uint32_t st_sw[8] = {
            0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
        };
        uint8_t blk[64] = {0};
        blk[0] = 'a'; blk[1] = 'b'; blk[2] = 'c'; blk[3] = 0x80u; blk[63] = 24u;
        sha256_transform_blocks_shani(st_hw, blk, 1u);
        sha256_transform_scalar(st_sw, blk);
        if (memcmp(st_hw, st_sw, sizeof(st_hw)) == 0) {
            g_shani = 1;
            return true;
        }
    }
    g_shani = -1;
    return false;
}
#endif

static void sha256_transform_blocks(uint32_t state[8], const uint8_t *data, size_t num_blocks) {
#ifdef LCI_X86_SHANI_CAPABLE
    if (lci_cpu_has_shani()) {
        sha256_transform_blocks_shani(state, data, num_blocks);
        return;
    }
#endif
    for (size_t b = 0; b < num_blocks; b++) {
        sha256_transform_scalar(state, data + b * 64u);
    }
}

void lci_sha256_init(lci_sha256_ctx_t *ctx) {
    if (!ctx) return;
    ctx->state[0] = 0x6a09e667u;
    ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u;
    ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu;
    ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu;
    ctx->state[7] = 0x5be0cd19u;
    ctx->bitcount = 0;
    memset(ctx->buffer, 0, sizeof(ctx->buffer));
}

void lci_sha256_update(lci_sha256_ctx_t *ctx, const void *data, size_t len) {
    if (!ctx || (!data && len > 0)) return;
    const uint8_t *in = (const uint8_t *)data;
    size_t idx = (size_t)((ctx->bitcount >> 3) & 63u);
    ctx->bitcount += (uint64_t)len * 8ULL;

    size_t i = 0;
    if (idx > 0 && idx + len >= 64u) {
        size_t take = 64u - idx;
        memcpy(ctx->buffer + idx, in, take);
        sha256_transform_blocks(ctx->state, ctx->buffer, 1u);
        i = take;
        idx = 0;
    }
    if (i + 64u <= len) {
        size_t nblk = (len - i) / 64u;
        sha256_transform_blocks(ctx->state, in + i, nblk);
        i += nblk * 64u;
    }
    if (i < len) {
        memcpy(ctx->buffer + idx, in + i, len - i);
    }
}

void lci_sha256_final(lci_sha256_ctx_t *ctx, uint8_t out_digest[32]) {
    if (!ctx || !out_digest) return;
    uint8_t len_be[8];
    uint64_t bits = ctx->bitcount;
    for (int i = 0; i < 8; i++) {
        len_be[7 - i] = (uint8_t)(bits & 0xffu);
        bits >>= 8;
    }

    size_t idx = (size_t)((ctx->bitcount >> 3) & 63u);
    uint8_t pad_one = 0x80u;
    lci_sha256_update(ctx, &pad_one, 1u);
    idx = (idx + 1u) & 63u;

    static const uint8_t zeros[64] = {0};
    if (idx > 56u) {
        lci_sha256_update(ctx, zeros, 64u - idx);
        idx = 0;
    }
    lci_sha256_update(ctx, zeros, 56u - idx);
    lci_sha256_update(ctx, len_be, 8u);

    for (int i = 0; i < 8; i++) {
        out_digest[i * 4]     = (uint8_t)((ctx->state[i] >> 24) & 0xffu);
        out_digest[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 16) & 0xffu);
        out_digest[i * 4 + 2] = (uint8_t)((ctx->state[i] >> 8) & 0xffu);
        out_digest[i * 4 + 3] = (uint8_t)(ctx->state[i] & 0xffu);
    }
}

void lci_sha256_to_hex(const uint8_t digest[32], char out_hex[65]) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out_hex[i * 2]     = hex[(digest[i] >> 4) & 0x0f];
        out_hex[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    out_hex[64] = '\0';
}

void lci_sha256_bytes_hex(const void *data, size_t len, char out_hex[65]) {
    lci_sha256_ctx_t ctx;
    uint8_t digest[32];
    lci_sha256_init(&ctx);
    lci_sha256_update(&ctx, data, len);
    lci_sha256_final(&ctx, digest);
    lci_sha256_to_hex(digest, out_hex);
}

bool lci_sha256_file_hex(const char *path, char out_hex[65], uint64_t *out_size) {
    if (!path || !out_hex) return false;
#ifdef _WIN32
    wchar_t wpath[2048];
    size_t ulen = strlen(path);
    bool w_ok = false;
    if (ulen >= 220u &&
        isalpha((unsigned char)path[0]) && path[1] == ':' && (path[2] == '/' || path[2] == '\\') &&
        strncmp(path, "\\\\?\\", 4u) != 0) {
        char *ext = (char *)malloc(ulen + 8u);
        if (ext) {
            memcpy(ext, "\\\\?\\", 4u);
            for (size_t i = 0; i < ulen; i++) ext[4u + i] = (path[i] == '/') ? '\\' : path[i];
            ext[4u + ulen] = '\0';
            w_ok = (MultiByteToWideChar(CP_UTF8, 0, ext, -1, wpath, 2048) > 0) ||
                   (MultiByteToWideChar(CP_ACP, 0, ext, -1, wpath, 2048) > 0);
            free(ext);
        }
    } else {
        w_ok = (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 2048) > 0) ||
               (MultiByteToWideChar(CP_ACP, 0, path, -1, wpath, 2048) > 0);
    }
    if (!w_ok) return false;

    HANDLE hFile = CreateFileW(
        wpath,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        NULL
    );
    if (hFile == INVALID_HANDLE_VALUE) return false;

    lci_sha256_ctx_t ctx;
    lci_sha256_init(&ctx);
    uint8_t buf[65536];
    uint64_t total = 0;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(hFile, buf, (DWORD)sizeof(buf), &got, NULL)) {
            CloseHandle(hFile);
            return false;
        }
        if (got == 0) break;
        lci_sha256_update(&ctx, buf, (size_t)got);
        total += (uint64_t)got;
    }
    CloseHandle(hFile);
    uint8_t digest[32];
    lci_sha256_final(&ctx, digest);
    lci_sha256_to_hex(digest, out_hex);
    if (out_size) *out_size = total;
    return true;
#else
    FILE *fp = lci_fopen_utf8(path, "rb");
    if (!fp) return false;

    lci_sha256_ctx_t ctx;
    lci_sha256_init(&ctx);
    uint8_t buf[65536];
    uint64_t total = 0;
    for (;;) {
        size_t n = fread(buf, 1u, sizeof(buf), fp);
        if (n > 0) {
            lci_sha256_update(&ctx, buf, n);
            total += (uint64_t)n;
        }
        if (n < sizeof(buf)) {
            if (ferror(fp)) {
                fclose(fp);
                return false;
            }
            break;
        }
    }
    fclose(fp);
    uint8_t digest[32];
    lci_sha256_final(&ctx, digest);
    lci_sha256_to_hex(digest, out_hex);
    if (out_size) *out_size = total;
    return true;
#endif
}

uint32_t lci_crc32(const void *data, size_t len) {
    static const uint32_t crc_lut[256] = {
        0x00000000u, 0x77073096u, 0xEE0E612Cu, 0x990951BAu, 0x076DC419u, 0x706AF48Fu, 0xE963A535u, 0x9E6495A3u,
        0x0EDB8832u, 0x79DCB8A4u, 0xE0D5E91Eu, 0x97D2D988u, 0x09B64C2Bu, 0x7EB17CBDu, 0xE7B82D07u, 0x90BF1D91u,
        0x1DB71064u, 0x6AB020F2u, 0xF3B97148u, 0x84BE41DEu, 0x1ADAD47Du, 0x6DDDE4EBu, 0xF4D4B551u, 0x83D385C7u,
        0x136C9856u, 0x646BA8C0u, 0xFD62F97Au, 0x8A65C9ECu, 0x14015C4Fu, 0x63066CD9u, 0xFA0F3D63u, 0x8D080DF5u,
        0x3B6E20C8u, 0x4C69105Eu, 0xD56041E4u, 0xA2677172u, 0x3C03E4D1u, 0x4B04D447u, 0xD20D85FDu, 0xA50AB56Bu,
        0x35B5A8FAu, 0x42B2986Cu, 0xDBBBC9D6u, 0xACBCF940u, 0x32D86CE3u, 0x45DF5C75u, 0xDCD60DCFu, 0xABD13D59u,
        0x26D930ACu, 0x51DE003Au, 0xC8D75180u, 0xBFD06116u, 0x21B4F4B5u, 0x56B3C423u, 0xCFBA9599u, 0xB8BDA50Fu,
        0x2802B89Eu, 0x5F058808u, 0xC60CD9B2u, 0xB10BE924u, 0x2F6F7C87u, 0x58684C11u, 0xC1611DABu, 0xB6662D3Du,
        0x76DC4190u, 0x01DB7106u, 0x98D220BCu, 0xEFD5102Au, 0x71B18589u, 0x06B6B51Fu, 0x9FBFE4A5u, 0xE8B8D433u,
        0x7807C9A2u, 0x0F00F934u, 0x9609A88Eu, 0xE10E9818u, 0x7F6A0DBBu, 0x086D3D2Du, 0x91646C97u, 0xE6635C01u,
        0x6B6B51F4u, 0x1C6C6162u, 0x856530D8u, 0xF262004Eu, 0x6C0695EDu, 0x1B01A57Bu, 0x8208F4C1u, 0xF50FC457u,
        0x65B0D9C6u, 0x12B7E950u, 0x8BBEB8EAu, 0xFCB9887Cu, 0x62DD1DDFu, 0x15DA2D49u, 0x8CD37CF3u, 0xFBD44C65u,
        0x4DB26158u, 0x3AB551CEu, 0xA3BC0074u, 0xD4BB30E2u, 0x4ADFA541u, 0x3DD895D7u, 0xA4D1C46Du, 0xD3D6F4FBu,
        0x4369E96Au, 0x346ED9FCu, 0xAD678846u, 0xDA60B8D0u, 0x44042D73u, 0x33031DE5u, 0xAA0A4C5Fu, 0xDD0D7CC9u,
        0x5005713Cu, 0x270241AAu, 0xBE0B1010u, 0xC90C2086u, 0x5768B525u, 0x206F85B3u, 0xB966D409u, 0xCE61E49Fu,
        0x5EDEF90Eu, 0x29D9C998u, 0xB0D09822u, 0xC7D7A8B4u, 0x59B33D17u, 0x2EB40D81u, 0xB7BD5C3Bu, 0xC0BA6CADu,
        0xEDB88320u, 0x9ABFB3B6u, 0x03B6E20Cu, 0x74B1D29Au, 0xEAD54739u, 0x9DD277AFu, 0x04DB2615u, 0x73DC1683u,
        0xE3630B12u, 0x94643B84u, 0x0D6D6A3Eu, 0x7A6A5AA8u, 0xE40ECF0Bu, 0x9309FF9Du, 0x0A00AE27u, 0x7D079EB1u,
        0xF00F9344u, 0x8708A3D2u, 0x1E01F268u, 0x6906C2FEu, 0xF762575Du, 0x806567CBu, 0x196C3671u, 0x6E6B06E7u,
        0xFED41B76u, 0x89D32BE0u, 0x10DA7A5Au, 0x67DD4ACCu, 0xF9B9DF6Fu, 0x8EBEEFF9u, 0x17B7BE43u, 0x60B08ED5u,
        0xD6D6A3E8u, 0xA1D1937Eu, 0x38D8C2C4u, 0x4FDFF252u, 0xD1BB67F1u, 0xA6BC5767u, 0x3FB506DDu, 0x48B2364Bu,
        0xD80D2BDAu, 0xAF0A1B4Cu, 0x36034AF6u, 0x41047A60u, 0xDF60EFC3u, 0xA867DF55u, 0x316E8EEFu, 0x4669BE79u,
        0xCB61B38Cu, 0xBC66831Au, 0x256FD2A0u, 0x5268E236u, 0xCC0C7795u, 0xBB0B4703u, 0x220216B9u, 0x5505262Fu,
        0xC5BA3BBEu, 0xB2BD0B28u, 0x2BB45A92u, 0x5CB36A04u, 0xC2D7FFA7u, 0xB5D0CF31u, 0x2CD99E8Bu, 0x5BDEAE1Du,
        0x9B64C2B0u, 0xEC63F226u, 0x756AA39Cu, 0x026D930Au, 0x9C0906A9u, 0xEB0E363Fu, 0x72076785u, 0x05005713u,
        0x95BF4A82u, 0xE2B87A14u, 0x7BB12BAEu, 0x0CB61B38u, 0x92D28E9Bu, 0xE5D5BE0Du, 0x7CDCEFB7u, 0x0BDBDF21u,
        0x86D3D2D4u, 0xF1D4E242u, 0x68DDB3F8u, 0x1FDA836Eu, 0x81BE16CDu, 0xF6B9265Bu, 0x6FB077E1u, 0x18B74777u,
        0x88085AE6u, 0xFF0F6A70u, 0x66063BCAu, 0x11010B5Cu, 0x8F659EFFu, 0xF862AE69u, 0x616BFFD3u, 0x166CCF45u,
        0xA00AE278u, 0xD70DD2EEu, 0x4E048354u, 0x3903B3C2u, 0xA7672661u, 0xD06016F7u, 0x4969474Du, 0x3E6E77DBu,
        0xAED16A4Au, 0xD9D65ADCu, 0x40DF0B66u, 0x37D83BF0u, 0xA9BCAE53u, 0xDEBB9EC5u, 0x47B2CF7Fu, 0x30B5FFE9u,
        0xBDBDF21Cu, 0xCABAC28Au, 0x53B39330u, 0x24B4A3A6u, 0xBAD03605u, 0xCDD70693u, 0x54DE5729u, 0x23D967BFu,
        0xB3667A2Eu, 0xC4614AB8u, 0x5D681B02u, 0x2A6F2B94u, 0xB40BBE37u, 0xC30C8EA1u, 0x5A05DF1Bu, 0x2D02EF8Du
    };
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc = (crc >> 8) ^ crc_lut[(crc ^ p[i]) & 0xFFu];
    }
    return crc ^ 0xFFFFFFFFu;
}

uint64_t lci_fnv1a_str(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    if (!s) return h;
    for (size_t i = 0; s[i] != '\0'; i++) {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h ? h : 1ULL;
}

/* =========================================================================
 * 4. Arena-Allocated Recursive-Descent JSON DOM Parser
 * ========================================================================= */

typedef struct {
    lci_arena_t *arena;
    const char *p;
    const char *end;
    const char *err;
    int depth;
} json_parser_t;

static void json_skip_ws(json_parser_t *jp) {
    while (jp->p < jp->end) {
        char c = *jp->p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            jp->p++;
        } else {
            break;
        }
    }
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool json_parse_hex4(json_parser_t *jp, uint32_t *out) {
    if (jp->p + 4 > jp->end) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int d = hex_val(jp->p[i]);
        if (d < 0) return false;
        v = (v << 4) | (uint32_t)d;
    }
    jp->p += 4;
    *out = v;
    return true;
}

static void buf_append_utf8(lci_buf_t *b, uint32_t cp) {
    if (cp <= 0x7Fu) {
        lci_buf_append_char(b, (char)cp);
    } else if (cp <= 0x7FFu) {
        char utf[2] = {
            (char)(0xC0u | (cp >> 6)),
            (char)(0x80u | (cp & 0x3Fu))
        };
        lci_buf_append_bytes(b, utf, 2u);
    } else if (cp <= 0xFFFFu) {
        char utf[3] = {
            (char)(0xE0u | (cp >> 12)),
            (char)(0x80u | ((cp >> 6) & 0x3Fu)),
            (char)(0x80u | (cp & 0x3Fu))
        };
        lci_buf_append_bytes(b, utf, 3u);
    } else if (cp <= 0x10FFFFu) {
        char utf[4] = {
            (char)(0xF0u | (cp >> 18)),
            (char)(0x80u | ((cp >> 12) & 0x3Fu)),
            (char)(0x80u | ((cp >> 6) & 0x3Fu)),
            (char)(0x80u | (cp & 0x3Fu))
        };
        lci_buf_append_bytes(b, utf, 4u);
    }
}

static const char *json_parse_string_raw(json_parser_t *jp) {
    if (jp->p >= jp->end || *jp->p != '"') {
        jp->err = "expected '\"'";
        return NULL;
    }
    jp->p++;

    /* Fast path: scan for unescaped string */
    const char *scan = jp->p;
    while (scan < jp->end) {
        unsigned char uc = (unsigned char)*scan;
        if (uc == '"') {
            const char *res = lci_arena_strndup(jp->arena, jp->p, (size_t)(scan - jp->p));
            jp->p = scan + 1;
            return res;
        }
        if (uc == '\\' || uc < 0x20u) {
            break;
        }
        scan++;
    }

    lci_buf_t sb;
    lci_buf_init(&sb, 64u);
    while (jp->p < jp->end) {
        unsigned char c = (unsigned char)*jp->p++;
        if (c == '"') {
            char *res = (char *)lci_arena_alloc(jp->arena, sb.len + 1u);
            if (sb.len > 0) memcpy(res, sb.data, sb.len);
            res[sb.len] = '\0';
            lci_buf_free(&sb);
            return res;
        }
        if (c < 0x20u) {
            jp->err = "unescaped control char in JSON string";
            lci_buf_free(&sb);
            return NULL;
        }
        if (c == '\\') {
            if (jp->p >= jp->end) {
                jp->err = "unterminated escape in JSON string";
                lci_buf_free(&sb);
                return NULL;
            }
            char esc = *jp->p++;
            switch (esc) {
                case '"':  lci_buf_append_char(&sb, '"'); break;
                case '\\': lci_buf_append_char(&sb, '\\'); break;
                case '/':  lci_buf_append_char(&sb, '/'); break;
                case 'b':  lci_buf_append_char(&sb, '\b'); break;
                case 'f':  lci_buf_append_char(&sb, '\f'); break;
                case 'n':  lci_buf_append_char(&sb, '\n'); break;
                case 'r':  lci_buf_append_char(&sb, '\r'); break;
                case 't':  lci_buf_append_char(&sb, '\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!json_parse_hex4(jp, &cp)) {
                        jp->err = "invalid \\uXXXX escape";
                        lci_buf_free(&sb);
                        return NULL;
                    }
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (jp->p + 2 <= jp->end && jp->p[0] == '\\' && jp->p[1] == 'u') {
                            const char *saved = jp->p;
                            jp->p += 2;
                            uint32_t low = 0;
                            if (json_parse_hex4(jp, &low) && low >= 0xDC00u && low <= 0xDFFFu) {
                                cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                            } else {
                                jp->p = saved;
                            }
                        }
                    }
                    buf_append_utf8(&sb, cp);
                    break;
                }
                default:
                    jp->err = "invalid escape sequence in JSON string";
                    lci_buf_free(&sb);
                    return NULL;
            }
        } else {
            lci_buf_append_char(&sb, (char)c);
        }
    }

    jp->err = "unterminated JSON string";
    lci_buf_free(&sb);
    return NULL;
}

static lci_json_val_t *json_parse_value(json_parser_t *jp);

static lci_json_val_t *json_parse_array(json_parser_t *jp) {
    jp->p++; /* skip '[' */
    json_skip_ws(jp);

    lci_json_val_t *v = (lci_json_val_t *)lci_arena_alloc(jp->arena, sizeof(lci_json_val_t));
    v->type = LCI_JSON_ARRAY;

    if (jp->p < jp->end && *jp->p == ']') {
        jp->p++;
        return v;
    }

    size_t cap = 8u;
    size_t cnt = 0;
    lci_json_val_t **tmp = (lci_json_val_t **)malloc(cap * sizeof(lci_json_val_t *));
    if (!tmp) exit(3);

    for (;;) {
        lci_json_val_t *item = json_parse_value(jp);
        if (!item) {
            free(tmp);
            return NULL;
        }
        if (cnt >= cap) {
            cap *= 2u;
            lci_json_val_t **nt = (lci_json_val_t **)realloc(tmp, cap * sizeof(lci_json_val_t *));
            if (!nt) { free(tmp); exit(3); }
            tmp = nt;
        }
        tmp[cnt++] = item;

        json_skip_ws(jp);
        if (jp->p < jp->end && *jp->p == ',') {
            jp->p++;
            json_skip_ws(jp);
            continue;
        }
        if (jp->p < jp->end && *jp->p == ']') {
            jp->p++;
            break;
        }
        jp->err = "expected ',' or ']' in JSON array";
        free(tmp);
        return NULL;
    }

    v->u.arr.count = cnt;
    v->u.arr.items = (lci_json_val_t **)lci_arena_alloc(jp->arena, cnt * sizeof(lci_json_val_t *));
    memcpy(v->u.arr.items, tmp, cnt * sizeof(lci_json_val_t *));
    free(tmp);
    return v;
}

static lci_json_val_t *json_parse_object(json_parser_t *jp) {
    jp->p++; /* skip '{' */
    json_skip_ws(jp);

    lci_json_val_t *v = (lci_json_val_t *)lci_arena_alloc(jp->arena, sizeof(lci_json_val_t));
    v->type = LCI_JSON_OBJECT;

    if (jp->p < jp->end && *jp->p == '}') {
        jp->p++;
        return v;
    }

    size_t cap = 8u;
    size_t cnt = 0;
    lci_json_kv_t *tmp = (lci_json_kv_t *)malloc(cap * sizeof(lci_json_kv_t));
    if (!tmp) exit(3);

    for (;;) {
        json_skip_ws(jp);
        const char *key = json_parse_string_raw(jp);
        if (!key) {
            free(tmp);
            return NULL;
        }
        for (size_t prev = 0; prev < cnt; prev++) {
            if (strcmp(tmp[prev].key, key) == 0) {
                jp->err = "duplicate key in JSON object";
                free(tmp);
                return NULL;
            }
        }
        json_skip_ws(jp);
        if (jp->p >= jp->end || *jp->p != ':') {
            jp->err = "expected ':' after JSON object key";
            free(tmp);
            return NULL;
        }
        jp->p++;
        lci_json_val_t *val = json_parse_value(jp);
        if (!val) {
            free(tmp);
            return NULL;
        }

        if (cnt >= cap) {
            cap *= 2u;
            lci_json_kv_t *nt = (lci_json_kv_t *)realloc(tmp, cap * sizeof(lci_json_kv_t));
            if (!nt) { free(tmp); exit(3); }
            tmp = nt;
        }
        tmp[cnt].key = key;
        tmp[cnt].val = val;
        cnt++;

        json_skip_ws(jp);
        if (jp->p < jp->end && *jp->p == ',') {
            jp->p++;
            continue;
        }
        if (jp->p < jp->end && *jp->p == '}') {
            jp->p++;
            break;
        }
        jp->err = "expected ',' or '}' in JSON object";
        free(tmp);
        return NULL;
    }

    v->u.obj.count = cnt;
    v->u.obj.pairs = (lci_json_kv_t *)lci_arena_alloc(jp->arena, cnt * sizeof(lci_json_kv_t));
    memcpy(v->u.obj.pairs, tmp, cnt * sizeof(lci_json_kv_t));
    free(tmp);
    return v;
}

static lci_json_val_t *json_parse_number(json_parser_t *jp) {
    const char *start = jp->p;
    if (jp->p < jp->end && *jp->p == '-') jp->p++;
    if (jp->p >= jp->end || !isdigit((unsigned char)*jp->p)) {
        jp->err = "invalid JSON number";
        return NULL;
    }
    if (*jp->p == '0') {
        jp->p++;
    } else {
        while (jp->p < jp->end && isdigit((unsigned char)*jp->p)) jp->p++;
    }
    if (jp->p < jp->end && *jp->p == '.') {
        jp->p++;
        if (jp->p >= jp->end || !isdigit((unsigned char)*jp->p)) {
            jp->err = "invalid fraction in JSON number";
            return NULL;
        }
        while (jp->p < jp->end && isdigit((unsigned char)*jp->p)) jp->p++;
    }
    if (jp->p < jp->end && (*jp->p == 'e' || *jp->p == 'E')) {
        jp->p++;
        if (jp->p < jp->end && (*jp->p == '+' || *jp->p == '-')) jp->p++;
        if (jp->p >= jp->end || !isdigit((unsigned char)*jp->p)) {
            jp->err = "invalid exponent in JSON number";
            return NULL;
        }
        while (jp->p < jp->end && isdigit((unsigned char)*jp->p)) jp->p++;
    }

    size_t nlen = (size_t)(jp->p - start);
    char stack_buf[64];
    char *nbuf = stack_buf;
    if (nlen >= sizeof(stack_buf)) {
        nbuf = (char *)malloc(nlen + 1u);
        if (!nbuf) exit(3);
    }
    memcpy(nbuf, start, nlen);
    nbuf[nlen] = '\0';
    double num = strtod(nbuf, NULL);
    if (nbuf != stack_buf) free(nbuf);

    lci_json_val_t *v = (lci_json_val_t *)lci_arena_alloc(jp->arena, sizeof(lci_json_val_t));
    v->type = LCI_JSON_NUMBER;
    v->u.num = num;
    return v;
}

static lci_json_val_t *json_parse_value(json_parser_t *jp) {
    json_skip_ws(jp);
    if (jp->p >= jp->end) {
        jp->err = "unexpected end of JSON input";
        return NULL;
    }
    if (jp->depth >= 128) {
        jp->err = "JSON nesting depth exceeded";
        return NULL;
    }

    char c = *jp->p;
    if (c == '{') {
        jp->depth++;
        lci_json_val_t *res = json_parse_object(jp);
        jp->depth--;
        return res;
    }
    if (c == '[') {
        jp->depth++;
        lci_json_val_t *res = json_parse_array(jp);
        jp->depth--;
        return res;
    }
    if (c == '"') {
        const char *s = json_parse_string_raw(jp);
        if (!s) return NULL;
        lci_json_val_t *v = (lci_json_val_t *)lci_arena_alloc(jp->arena, sizeof(lci_json_val_t));
        v->type = LCI_JSON_STRING;
        v->u.str = s;
        return v;
    }
    if (c == 't' && jp->p + 4 <= jp->end && memcmp(jp->p, "true", 4u) == 0) {
        jp->p += 4;
        lci_json_val_t *v = (lci_json_val_t *)lci_arena_alloc(jp->arena, sizeof(lci_json_val_t));
        v->type = LCI_JSON_BOOL;
        v->u.b = true;
        return v;
    }
    if (c == 'f' && jp->p + 5 <= jp->end && memcmp(jp->p, "false", 5u) == 0) {
        jp->p += 5;
        lci_json_val_t *v = (lci_json_val_t *)lci_arena_alloc(jp->arena, sizeof(lci_json_val_t));
        v->type = LCI_JSON_BOOL;
        v->u.b = false;
        return v;
    }
    if (c == 'n' && jp->p + 4 <= jp->end && memcmp(jp->p, "null", 4u) == 0) {
        jp->p += 4;
        lci_json_val_t *v = (lci_json_val_t *)lci_arena_alloc(jp->arena, sizeof(lci_json_val_t));
        v->type = LCI_JSON_NULL;
        return v;
    }
    if (c == '-' || isdigit((unsigned char)c)) {
        return json_parse_number(jp);
    }

    jp->err = "unexpected token in JSON";
    return NULL;
}

lci_json_val_t *lci_json_parse(lci_arena_t *a, const char *text, size_t len, const char **err_out) {
    if (err_out) *err_out = NULL;
    if (!a || !text) {
        if (err_out) *err_out = "null input to JSON parser";
        return NULL;
    }
    const char *start = text;
    if (len >= 3u && (unsigned char)start[0] == 0xEFu &&
        (unsigned char)start[1] == 0xBBu && (unsigned char)start[2] == 0xBFu) {
        start += 3;
        len -= 3u;
    }
    json_parser_t jp = { a, start, start + len, NULL, 0 };
    lci_json_val_t *root = json_parse_value(&jp);
    if (!root) {
        if (err_out) *err_out = jp.err ? jp.err : "JSON parse error";
        return NULL;
    }
    json_skip_ws(&jp);
    if (jp.p < jp.end) {
        if (err_out) *err_out = "trailing data after JSON root";
        return NULL;
    }
    return root;
}

lci_json_val_t *lci_json_obj_get(const lci_json_val_t *obj, const char *key) {
    if (!obj || obj->type != LCI_JSON_OBJECT || !key) return NULL;
    for (size_t i = 0; i < obj->u.obj.count; i++) {
        if (obj->u.obj.pairs[i].key && strcmp(obj->u.obj.pairs[i].key, key) == 0) {
            return obj->u.obj.pairs[i].val;
        }
    }
    return NULL;
}

const char *lci_json_obj_str(const lci_json_val_t *obj, const char *key, const char *def_val) {
    lci_json_val_t *v = lci_json_obj_get(obj, key);
    if (v && v->type == LCI_JSON_STRING && v->u.str) return v->u.str;
    return def_val;
}

int64_t lci_json_obj_int(const lci_json_val_t *obj, const char *key, int64_t def_val) {
    lci_json_val_t *v = lci_json_obj_get(obj, key);
    if (v && v->type == LCI_JSON_NUMBER) return (int64_t)v->u.num;
    return def_val;
}

bool lci_json_obj_bool(const lci_json_val_t *obj, const char *key, bool def_val) {
    lci_json_val_t *v = lci_json_obj_get(obj, key);
    if (v && v->type == LCI_JSON_BOOL) return v->u.b;
    return def_val;
}

/* =========================================================================
 * 5. Cross-Platform OS & Filesystem Primitives
 * ========================================================================= */

#ifdef _WIN32
static bool utf8_to_wide(const char *u8, wchar_t *wbuf, int wcap) {
    if (!u8 || !wbuf || wcap <= 0) return false;
    size_t ulen = strlen(u8);
    /* Automatic Win32 extended-length path (\\?\) so deep worktree/cache paths >260 chars never hit MAX_PATH */
    if (ulen >= 220u &&
        isalpha((unsigned char)u8[0]) && u8[1] == ':' && (u8[2] == '/' || u8[2] == '\\') &&
        strncmp(u8, "\\\\?\\", 4u) != 0) {
        char *ext = (char *)malloc(ulen + 8u);
        if (!ext) return false;
        memcpy(ext, "\\\\?\\", 4u);
        for (size_t i = 0; i < ulen; i++) {
            ext[4u + i] = (u8[i] == '/') ? '\\' : u8[i];
        }
        ext[4u + ulen] = '\0';
        int n = MultiByteToWideChar(CP_UTF8, 0, ext, -1, wbuf, wcap);
        if (n <= 0) {
            n = MultiByteToWideChar(CP_ACP, 0, ext, -1, wbuf, wcap);
        }
        free(ext);
        return n > 0;
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, u8, -1, wbuf, wcap);
    if (n > 0) return true;
    n = MultiByteToWideChar(CP_ACP, 0, u8, -1, wbuf, wcap);
    return n > 0;
}

static void sleep_ms_os(uint32_t ms) {
    Sleep(ms);
}
#else
static void sleep_ms_os(uint32_t ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    nanosleep(&ts, NULL);
}
#endif

double lci_now_ms(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq = {0};
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    LARGE_INTEGER cnt;
    QueryPerformanceCounter(&cnt);
    if (freq.QuadPart == 0) return 0.0;
    return ((double)cnt.QuadPart * 1000.0) / (double)freq.QuadPart;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0.0;
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
#endif
}

int64_t lci_epoch_sec(void) {
    return (int64_t)time(NULL);
}

uint64_t lci_epoch_ms(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER ui;
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    const uint64_t EPOCH_DIFF = 116444736000000000ULL;
    if (ui.QuadPart < EPOCH_DIFF) return 0ULL;
    return (ui.QuadPart - EPOCH_DIFF) / 10000ULL;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
    }
    return (uint64_t)time(NULL) * 1000ULL;
#endif
}

void lci_query_host_info(const char *disk_probe_path, lci_host_info_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

#ifdef _WIN32
    snprintf(out->os_name, sizeof(out->os_name), "windows");
#elif defined(__APPLE__)
    snprintf(out->os_name, sizeof(out->os_name), "macos");
#elif defined(__linux__)
    snprintf(out->os_name, sizeof(out->os_name), "linux");
#else
    snprintf(out->os_name, sizeof(out->os_name), "unix");
#endif

#if defined(__x86_64__) || defined(_M_X64)
    snprintf(out->arch_name, sizeof(out->arch_name), "x86_64");
#elif defined(__aarch64__) || defined(_M_ARM64)
    snprintf(out->arch_name, sizeof(out->arch_name), "aarch64");
#else
    snprintf(out->arch_name, sizeof(out->arch_name), "unknown");
#endif

    const char *probe = (disk_probe_path && disk_probe_path[0]) ? disk_probe_path : ".";

#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    out->cpu_cores = (si.dwNumberOfProcessors > 0) ? (int)si.dwNumberOfProcessors : 1;

    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        out->total_ram_mb = (uint64_t)(ms.ullTotalPhys / (1024ULL * 1024ULL));
        out->avail_ram_mb = (uint64_t)(ms.ullAvailPhys / (1024ULL * 1024ULL));
    }

    wchar_t wprobe[1024];
    if (utf8_to_wide(probe, wprobe, 1024)) {
        ULARGE_INTEGER avail_bytes;
        if (GetDiskFreeSpaceExW(wprobe, &avail_bytes, NULL, NULL)) {
            out->free_disk_mb = (uint64_t)(avail_bytes.QuadPart / (1024ULL * 1024ULL));
        }
    }

    PROCESS_MEMORY_COUNTERS pmc;
    memset(&pmc, 0, sizeof(pmc));
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        out->self_peak_ram_mb = (double)pmc.PeakWorkingSetSize / (1024.0 * 1024.0);
    }
#else
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    out->cpu_cores = (ncpu > 0) ? (int)ncpu : 1;

    FILE *memf = fopen("/proc/meminfo", "rb");
    if (memf) {
        char line[256];
        uint64_t mem_total_kb = 0;
        uint64_t mem_avail_kb = 0;
        uint64_t mem_free_kb = 0;
        while (fgets(line, sizeof(line), memf)) {
            unsigned long long val = 0;
            if (sscanf(line, "MemTotal: %llu kB", &val) == 1) mem_total_kb = (uint64_t)val;
            else if (sscanf(line, "MemAvailable: %llu kB", &val) == 1) mem_avail_kb = (uint64_t)val;
            else if (sscanf(line, "MemFree: %llu kB", &val) == 1) mem_free_kb = (uint64_t)val;
        }
        fclose(memf);
        out->total_ram_mb = mem_total_kb / 1024ULL;
        out->avail_ram_mb = (mem_avail_kb > 0 ? mem_avail_kb : mem_free_kb) / 1024ULL;
    } else {
#ifdef __APPLE__
        uint64_t mem_bytes = 0;
        size_t mlen = sizeof(mem_bytes);
        if (sysctlbyname("hw.memsize", &mem_bytes, &mlen, NULL, 0) == 0 && mem_bytes > 0) {
            out->total_ram_mb = mem_bytes / (1024ULL * 1024ULL);
            out->avail_ram_mb = out->total_ram_mb / 2ULL;
        }
#elif defined(_SC_PHYS_PAGES)
        long pages = sysconf(_SC_PHYS_PAGES);
        long psz = sysconf(_SC_PAGESIZE);
        if (pages > 0 && psz > 0) {
            out->total_ram_mb = ((uint64_t)pages * (uint64_t)psz) / (1024ULL * 1024ULL);
            out->avail_ram_mb = out->total_ram_mb / 2ULL;
        }
#endif
    }

    struct statvfs sv;
    if (statvfs(probe, &sv) == 0) {
        out->free_disk_mb = ((uint64_t)sv.f_bavail * (uint64_t)sv.f_frsize) / (1024ULL * 1024ULL);
    }

    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
#ifdef __APPLE__
        out->self_peak_ram_mb = (double)ru.ru_maxrss / (1024.0 * 1024.0);
#else
        out->self_peak_ram_mb = (double)ru.ru_maxrss / 1024.0;
#endif
    }
#endif
}

bool lci_file_exists(const char *path) {
    if (!path || !path[0]) return false;
#ifdef _WIN32
    wchar_t wp[1024];
    if (!utf8_to_wide(path, wp, 1024)) return false;
    DWORD attr = GetFileAttributesW(wp);
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
#endif
}

bool lci_dir_exists(const char *path) {
    if (!path || !path[0]) return false;
#ifdef _WIN32
    wchar_t wp[1024];
    if (!utf8_to_wide(path, wp, 1024)) return false;
    DWORD attr = GetFileAttributesW(wp);
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

FILE *lci_fopen_utf8(const char *path, const char *mode) {
    if (!path || !path[0] || !mode || !mode[0]) return NULL;
#ifdef _WIN32
    wchar_t wp[2048];
    wchar_t wm[16];
    if (!utf8_to_wide(path, wp, 2048)) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, 16) <= 0) return NULL;
    return _wfopen(wp, wm);
#else
    return fopen(path, mode);
#endif
}

static bool mkdir_single(const char *p) {
    if (!p || !p[0]) return true;
#ifdef _WIN32
    /* Skip bare drive letter like "C:" */
    if (isalpha((unsigned char)p[0]) && p[1] == ':' && p[2] == '\0') return true;
    wchar_t wp[1024];
    if (!utf8_to_wide(p, wp, 1024)) return false;
    if (CreateDirectoryW(wp, NULL)) return true;
    DWORD err = GetLastError();
    return (err == ERROR_ALREADY_EXISTS) && lci_dir_exists(p);
#else
    if (mkdir(p, 0755) == 0) return true;
    return (errno == EEXIST) && lci_dir_exists(p);
#endif
}

bool lci_mkdir_p(const char *dir_path) {
    if (!dir_path || !dir_path[0]) return false;
    if (lci_dir_exists(dir_path)) return true;

    size_t len = strlen(dir_path);
    char stack_buf[1024];
    char *tmp = stack_buf;
    if (len >= sizeof(stack_buf)) {
        tmp = (char *)malloc(len + 1u);
        if (!tmp) return false;
    }
    memcpy(tmp, dir_path, len + 1u);

    for (size_t i = 0; i < len; i++) {
        if (tmp[i] == '\\') tmp[i] = '/';
    }
    while (len > 1u && tmp[len - 1u] == '/') {
        if (len == 3u && tmp[1] == ':') break;
        tmp[--len] = '\0';
    }

    size_t start = 1u;
    if (len >= 3u && isalpha((unsigned char)tmp[0]) && tmp[1] == ':' && tmp[2] == '/') {
        start = 3u;
    } else if (len >= 2u && tmp[0] == '/' && tmp[1] == '/') {
        start = 2u;
    }

    for (size_t i = start; i <= len; i++) {
        if (tmp[i] == '/' || tmp[i] == '\0') {
            char saved = tmp[i];
            tmp[i] = '\0';
            if (tmp[0] != '\0' && !mkdir_single(tmp)) {
                if (tmp != stack_buf) free(tmp);
                return false;
            }
            tmp[i] = saved;
        }
    }

    bool ok = lci_dir_exists(tmp);
    if (tmp != stack_buf) free(tmp);
    return ok;
}

uint64_t lci_dir_total_bytes(const char *dir_path, size_t *out_file_count) {
    if (out_file_count) *out_file_count = 0;
    if (!dir_path || !lci_dir_exists(dir_path)) return 0;

    uint64_t total = 0;
    size_t files = 0;
    size_t dlen = strlen(dir_path);

#ifdef _WIN32
    char pat_stack[1024];
    char *pat_ptr = pat_stack;
    if (dlen + 4u >= sizeof(pat_stack)) {
        pat_ptr = (char *)malloc(dlen + 8u);
        if (!pat_ptr) return 0;
    }
    snprintf(pat_ptr, (pat_ptr == pat_stack) ? sizeof(pat_stack) : (dlen + 8u), "%s/*", dir_path);

    wchar_t wpat[2048];
    if (utf8_to_wide(pat_ptr, wpat, 2048)) {
        WIN32_FIND_DATAW ffd;
        HANDLE hFind = FindFirstFileExW(
            wpat,
            FindExInfoBasic,
            &ffd,
            FindExSearchNameMatch,
            NULL,
            FIND_FIRST_EX_LARGE_FETCH
        );
        if (hFind == INVALID_HANDLE_VALUE) {
            hFind = FindFirstFileW(wpat, &ffd);
        }
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (ffd.cFileName[0] == L'.' &&
                    (ffd.cFileName[1] == L'\0' || (ffd.cFileName[1] == L'.' && ffd.cFileName[2] == L'\0'))) {
                    continue;
                }
                if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    continue;
                }
                if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    char name_u8[512];
                    int nb = WideCharToMultiByte(CP_UTF8, 0, ffd.cFileName, -1, name_u8, (int)sizeof(name_u8), NULL, NULL);
                    if (nb <= 0) continue;
                    size_t sub_need = dlen + (size_t)nb + 4u;
                    char sub_stack[1024];
                    char *sub_ptr = sub_stack;
                    if (sub_need >= sizeof(sub_stack)) {
                        sub_ptr = (char *)malloc(sub_need);
                        if (!sub_ptr) continue;
                    }
                    snprintf(sub_ptr, (sub_ptr == sub_stack) ? sizeof(sub_stack) : sub_need, "%s/%s", dir_path, name_u8);
                    size_t sub_files = 0;
                    total += lci_dir_total_bytes(sub_ptr, &sub_files);
                    files += sub_files;
                    if (sub_ptr != sub_stack) free(sub_ptr);
                } else {
                    total += ((uint64_t)ffd.nFileSizeHigh << 32) | (uint64_t)ffd.nFileSizeLow;
                    files++;
                }
            } while (FindNextFileW(hFind, &ffd));
            FindClose(hFind);
        }
    }
    if (pat_ptr != pat_stack) free(pat_ptr);
#else
    DIR *dp = opendir(dir_path);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            size_t sub_need = dlen + strlen(de->d_name) + 4u;
            char sub_stack[1024];
            char *sub_ptr = sub_stack;
            if (sub_need >= sizeof(sub_stack)) {
                sub_ptr = (char *)malloc(sub_need);
                if (!sub_ptr) continue;
            }
            snprintf(sub_ptr, (sub_ptr == sub_stack) ? sizeof(sub_stack) : sub_need, "%s/%s", dir_path, de->d_name);
            struct stat st;
            if (lstat(sub_ptr, &st) == 0) {
                if (S_ISDIR(st.st_mode)) {
                    size_t sub_files = 0;
                    total += lci_dir_total_bytes(sub_ptr, &sub_files);
                    files += sub_files;
                } else if (S_ISREG(st.st_mode)) {
                    total += (uint64_t)st.st_size;
                    files++;
                }
            }
            if (sub_ptr != sub_stack) free(sub_ptr);
        }
        closedir(dp);
    }
#endif

    if (out_file_count) *out_file_count = files;
    return total;
}

char *lci_read_file_arena(lci_arena_t *a, const char *path, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!a || !path) return NULL;

#ifdef _WIN32
    wchar_t wpath[2048];
    if (!utf8_to_wide(path, wpath, 2048)) return NULL;
    FILE *fp = _wfopen(wpath, L"rb");
#else
    FILE *fp = fopen(path, "rb");
#endif
    if (!fp) return NULL;

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long fsz = ftell(fp);
    if (fsz < 0) {
        fclose(fp);
        return NULL;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }

    size_t len = (size_t)fsz;
    char *buf = (char *)lci_arena_alloc(a, len + 1u);
    size_t read_n = 0;
    if (len > 0) {
        read_n = fread(buf, 1u, len, fp);
        if (read_n != len && ferror(fp)) {
            fclose(fp);
            return NULL;
        }
    }
    fclose(fp);
    buf[read_n] = '\0';
    if (out_len) *out_len = read_n;
    return buf;
}

bool lci_atomic_write_file_ex(const char *path, const void *data, size_t len, bool write_through) {
    if (!path || !path[0]) return false;

    /* Ensure parent directory exists */
    const char *slash_f = strrchr(path, '/');
    const char *slash_b = strrchr(path, '\\');
    const char *last_sep = slash_f;
    if (slash_b && (!last_sep || slash_b > last_sep)) last_sep = slash_b;
    if (last_sep && last_sep > path) {
        size_t plen = (size_t)(last_sep - path);
        char pdir_stack[1024];
        char *pdir = (plen < sizeof(pdir_stack)) ? pdir_stack : (char *)malloc(plen + 1u);
        if (!pdir) return false;
        memcpy(pdir, path, plen);
        pdir[plen] = '\0';
        bool mk_ok = lci_mkdir_p(pdir);
        if (pdir != pdir_stack) free(pdir);
        if (!mk_ok) return false;
    }

    static uint32_t seq_counter = 0;
    uint32_t seq = __atomic_add_fetch(&seq_counter, 1u, __ATOMIC_RELAXED);
#ifdef _WIN32
    int pid = _getpid();
#else
    int pid = (int)getpid();
#endif

    lci_buf_t tmp_path;
    lci_buf_init(&tmp_path, strlen(path) + 32u);
    lci_buf_append_fmt(&tmp_path, "%s.%d.%u.tmp", path, pid, seq);

#ifdef _WIN32
    wchar_t wtmp[2048], wdst[2048];
    if (!utf8_to_wide(tmp_path.data, wtmp, 2048) || !utf8_to_wide(path, wdst, 2048)) {
        lci_buf_free(&tmp_path);
        return false;
    }
    HANDLE hOut = CreateFileW(
        wtmp,
        GENERIC_WRITE,
        0,
        NULL,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        NULL
    );
    if (hOut == INVALID_HANDLE_VALUE) {
        lci_buf_free(&tmp_path);
        return false;
    }
    size_t off = 0;
    const uint8_t *pbytes = (const uint8_t *)data;
    while (off < len && pbytes) {
        size_t rem = len - off;
        DWORD chunk = (rem > 1048576u) ? 1048576u : (DWORD)rem;
        DWORD wrote = 0;
        if (!WriteFile(hOut, pbytes + off, chunk, &wrote, NULL) || wrote != chunk) {
            CloseHandle(hOut);
            DeleteFileW(wtmp);
            lci_buf_free(&tmp_path);
            return false;
        }
        off += (size_t)wrote;
    }
    if (write_through) {
        (void)FlushFileBuffers(hOut);
    }
    CloseHandle(hOut);

    bool moved = false;
    DWORD move_flags = MOVEFILE_REPLACE_EXISTING | (write_through ? MOVEFILE_WRITE_THROUGH : 0u);
    for (int attempt = 0; attempt < 5; attempt++) {
        if (MoveFileExW(wtmp, wdst, move_flags)) {
            moved = true;
            break;
        }
        DWORD merr = GetLastError();
        if (merr != ERROR_ACCESS_DENIED && merr != ERROR_SHARING_VIOLATION) {
            break;
        }
        sleep_ms_os(2u);
    }
    if (!moved) {
        DeleteFileW(wtmp);
    }
#else
    FILE *fp = fopen(tmp_path.data, "wb");
    if (!fp) {
        lci_buf_free(&tmp_path);
        return false;
    }
    if (len > 0 && data) {
        size_t written = fwrite(data, 1u, len, fp);
        if (written != len) {
            fclose(fp);
            remove(tmp_path.data);
            lci_buf_free(&tmp_path);
            return false;
        }
    }
    if (fflush(fp) != 0) {
        fclose(fp);
        remove(tmp_path.data);
        lci_buf_free(&tmp_path);
        return false;
    }
    if (write_through) {
        (void)fsync(fileno(fp));
    }
    if (fclose(fp) != 0) {
        remove(tmp_path.data);
        lci_buf_free(&tmp_path);
        return false;
    }
    bool moved = false;
    if (rename(tmp_path.data, path) == 0) {
        moved = true;
    }
    if (!moved) {
        remove(tmp_path.data);
    }
#endif
    lci_buf_free(&tmp_path);
    return moved;
}

bool lci_atomic_write_file(const char *path, const void *data, size_t len) {
    return lci_atomic_write_file_ex(path, data, len, true);
}

bool lci_lock_acquire(lci_file_lock_t *lk, const char *lock_path, uint32_t timeout_ms) {
    if (!lk || !lock_path || !lock_path[0]) return false;
    memset(lk, 0, sizeof(*lk));
    snprintf(lk->lock_path, sizeof(lk->lock_path), "%s", lock_path);

    const char *slash_f = strrchr(lock_path, '/');
    const char *slash_b = strrchr(lock_path, '\\');
    const char *last_sep = slash_f;
    if (slash_b && (!last_sep || slash_b > last_sep)) last_sep = slash_b;
    if (last_sep && last_sep > lock_path) {
        size_t plen = (size_t)(last_sep - lock_path);
        char *pdir = (char *)malloc(plen + 1u);
        if (pdir) {
            memcpy(pdir, lock_path, plen);
            pdir[plen] = '\0';
            (void)lci_mkdir_p(pdir);
            free(pdir);
        }
    }

    double t0 = lci_now_ms();

#ifdef _WIN32
    wchar_t wp[1024];
    if (!utf8_to_wide(lock_path, wp, 1024)) return false;
    HANDLE h = CreateFileW(
        wp,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        NULL
    );
    if (h == INVALID_HANDLE_VALUE) return false;

    for (;;) {
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        if (LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1u, 0u, &ov)) {
            lk->os_handle = (void *)h;
            lk->locked = true;
            return true;
        }
        if (timeout_ms == 0 || (lci_now_ms() - t0) >= (double)timeout_ms) {
            CloseHandle(h);
            return false;
        }
        sleep_ms_os(5u);
    }
#else
    int fd = open(lock_path, O_CREAT | O_RDWR, 0644);
    if (fd < 0) return false;

    for (;;) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
            lk->os_handle = (void *)(intptr_t)fd;
            lk->locked = true;
            return true;
        }
        if (timeout_ms == 0 || (lci_now_ms() - t0) >= (double)timeout_ms) {
            close(fd);
            return false;
        }
        sleep_ms_os(5u);
    }
#endif
}

void lci_lock_release(lci_file_lock_t *lk) {
    if (!lk || !lk->locked) return;
#ifdef _WIN32
    HANDLE h = (HANDLE)lk->os_handle;
    if (h && h != INVALID_HANDLE_VALUE) {
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        UnlockFileEx(h, 0, 1u, 0u, &ov);
        CloseHandle(h);
    }
#else
    int fd = (int)(intptr_t)lk->os_handle;
    if (fd >= 0) {
        flock(fd, LOCK_UN);
        close(fd);
    }
#endif
    lk->os_handle = NULL;
    lk->locked = false;
}

static bool contains_ci(const char *haystack, const char *needle) {
    size_t nlen = strlen(needle);
    size_t hlen = strlen(haystack);
    if (nlen == 0 || hlen < nlen) return false;
    for (size_t i = 0; i <= hlen - nlen; i++) {
        bool match = true;
        for (size_t j = 0; j < nlen; j++) {
            if (toupper((unsigned char)haystack[i + j]) != toupper((unsigned char)needle[j])) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

bool lci_is_secret_env_name(const char *name) {
    if (!name || !name[0]) return false;
    static const char *const patterns[] = {
        "TOKEN", "SECRET", "PASSWORD", "CREDENTIAL", "API_KEY", "PRIVATE_KEY", "AUTH", "_KEY"
    };
    for (size_t i = 0; i < sizeof(patterns) / sizeof(patterns[0]); i++) {
        if (contains_ci(name, patterns[i])) return true;
    }
    return false;
}

void lci_normalize_rel_path(char *p) {
    if (!p) return;
    size_t w = 0;
    for (size_t r = 0; p[r] != '\0'; r++) {
        char c = (p[r] == '\\') ? '/' : p[r];
        if (c == '/' && w > 0 && p[w - 1] == '/') {
            continue;
        }
        p[w++] = c;
    }
    p[w] = '\0';

    while (p[0] == '.' && p[1] == '/') {
        size_t rem = strlen(p + 2);
        memmove(p, p + 2, rem + 1u);
    }
}

/* =========================================================================
 * 6. Enum String Mappers
 * ========================================================================= */

const char *lci_status_str(lci_status_t st) {
    switch (st) {
        case LCI_STATUS_PASSED:      return "passed";
        case LCI_STATUS_FAILED:      return "failed";
        case LCI_STATUS_SKIPPED:     return "skipped";
        case LCI_STATUS_CACHED:      return "cached";
        case LCI_STATUS_CANCELLED:   return "cancelled";
        case LCI_STATUS_TIMED_OUT:   return "timed_out";
        case LCI_STATUS_UNKNOWN:     return "unknown";
        case LCI_STATUS_BLOCKED:     return "blocked";
        case LCI_STATUS_UNSUPPORTED: return "unsupported";
        default:                     return "unknown";
    }
}

lci_status_t lci_status_from_str(const char *s) {
    if (!s) return LCI_STATUS_UNKNOWN;
    if (strcmp(s, "passed") == 0)      return LCI_STATUS_PASSED;
    if (strcmp(s, "failed") == 0)      return LCI_STATUS_FAILED;
    if (strcmp(s, "skipped") == 0)     return LCI_STATUS_SKIPPED;
    if (strcmp(s, "cached") == 0)      return LCI_STATUS_CACHED;
    if (strcmp(s, "cancelled") == 0)   return LCI_STATUS_CANCELLED;
    if (strcmp(s, "timed_out") == 0)   return LCI_STATUS_TIMED_OUT;
    if (strcmp(s, "blocked") == 0)     return LCI_STATUS_BLOCKED;
    if (strcmp(s, "unsupported") == 0) return LCI_STATUS_UNSUPPORTED;
    return LCI_STATUS_UNKNOWN;
}

const char *lci_mode_str(lci_mode_t m) {
    switch (m) {
        case LCI_MODE_ADAPTIVE:  return "adaptive";
        case LCI_MODE_FAST:      return "fast";
        case LCI_MODE_FULL:      return "full";
        case LCI_MODE_AUDIT:     return "audit";
        case LCI_MODE_PLAN_ONLY: return "plan_only";
        default:                 return "adaptive";
    }
}

const char *lci_strategy_str(lci_strategy_t s) {
    switch (s) {
        case LCI_STRAT_HYBRID_ADAPTIVE:        return "hybrid_adaptive";
        case LCI_STRAT_FIXED_RULES:            return "fixed_rules";
        case LCI_STRAT_PATH_FILTER:            return "path_filter";
        case LCI_STRAT_DEPENDENCY_CLOSURE:     return "dependency_closure";
        case LCI_STRAT_SAFE_RTS:               return "safe_rts";
        case LCI_STRAT_SAFE_RTS_HISTORY:       return "safe_rts_history";
        case LCI_STRAT_PROBABILISTIC_PRIORITY: return "probabilistic_priority";
        case LCI_STRAT_PREDICTIVE_PTS_OPTIN:   return "predictive_pts_optin";
        case LCI_STRAT_RESOURCE_ADAPTIVE:      return "resource_adaptive";
        default:                               return "hybrid_adaptive";
    }
}

bool lci_strategy_from_str(const char *s, lci_strategy_t *out) {
    if (!s || !out) return false;
    if (strcmp(s, "hybrid_adaptive") == 0)        { *out = LCI_STRAT_HYBRID_ADAPTIVE; return true; }
    if (strcmp(s, "fixed_rules") == 0)            { *out = LCI_STRAT_FIXED_RULES; return true; }
    if (strcmp(s, "path_filter") == 0)            { *out = LCI_STRAT_PATH_FILTER; return true; }
    if (strcmp(s, "dependency_closure") == 0)     { *out = LCI_STRAT_DEPENDENCY_CLOSURE; return true; }
    if (strcmp(s, "safe_rts") == 0)               { *out = LCI_STRAT_SAFE_RTS; return true; }
    if (strcmp(s, "safe_rts_history") == 0)       { *out = LCI_STRAT_SAFE_RTS_HISTORY; return true; }
    if (strcmp(s, "probabilistic_priority") == 0) { *out = LCI_STRAT_PROBABILISTIC_PRIORITY; return true; }
    if (strcmp(s, "predictive_pts_optin") == 0 ||
        strcmp(s, "predictive_pts") == 0)         { *out = LCI_STRAT_PREDICTIVE_PTS_OPTIN; return true; }
    if (strcmp(s, "resource_adaptive") == 0)      { *out = LCI_STRAT_RESOURCE_ADAPTIVE; return true; }
    return false;
}

const char *lci_confidence_str(lci_confidence_t c) {
    switch (c) {
        case LCI_CONF_KNOWN:     return "known";
        case LCI_CONF_ESTIMATED: return "estimated";
        case LCI_CONF_UNKNOWN:   return "unknown";
        default:                 return "unknown";
    }
}
