#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "lci.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define LCI_CD_X86_SHANI 1
#endif

/* =========================================================================
 * 1. Git Blob SHA-1 Helper (for in-process .git/index verification)
 * ========================================================================= */

typedef struct {
    uint32_t state[5];
    uint64_t bitcount;
    uint8_t buffer[64];
} sha1_ctx_t;

static inline uint32_t rotl32(uint32_t x, uint32_t n) {
    return (x << n) | (x >> (32u - n));
}

static void sha1_transform_scalar(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 80; i++) {
        w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1u);
    }

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        uint32_t tmp = rotl32(a, 5u) + f + e + k + w[i];
        e = d;
        d = c;
        c = rotl32(b, 30u);
        b = a;
        a = tmp;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d; state[4] += e;
}

#ifdef LCI_CD_X86_SHANI
__attribute__((target("sha,sse4.1,ssse3")))
static void sha1_transform_blocks_shani(uint32_t state[5], const uint8_t *data, size_t num_blocks) {
    const __m128i shuf_mask = _mm_set_epi64x(0x0001020304050607ULL, 0x08090a0b0c0d0e0fULL);
    __m128i abcd = _mm_loadu_si128((const __m128i *)&state[0]);
    __m128i e0   = _mm_set_epi32((int)state[4], 0, 0, 0);
    abcd = _mm_shuffle_epi32(abcd, 0x1B);

    while (num_blocks-- > 0) {
        __m128i abcd_save = abcd;
        __m128i e_save    = e0;
        __m128i msg0, msg1, msg2, msg3, e1;

        msg0 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(data +  0)), shuf_mask);
        e0   = _mm_add_epi32(e0, msg0);
        e1   = abcd;
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 0);

        msg1 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(data + 16)), shuf_mask);
        e1   = _mm_sha1nexte_epu32(e1, msg1);
        e0   = abcd;
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 0);
        msg0 = _mm_sha1msg1_epu32(msg0, msg1);

        msg2 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(data + 32)), shuf_mask);
        e0   = _mm_sha1nexte_epu32(e0, msg2);
        e1   = abcd;
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 0);
        msg1 = _mm_sha1msg1_epu32(msg1, msg2);
        msg0 = _mm_xor_si128(msg0, msg2);

        msg3 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(data + 48)), shuf_mask);
        e1   = _mm_sha1nexte_epu32(e1, msg3);
        e0   = abcd;
        msg0 = _mm_sha1msg2_epu32(msg0, msg3);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 0);
        msg2 = _mm_sha1msg1_epu32(msg2, msg3);
        msg1 = _mm_xor_si128(msg1, msg3);

        e0   = _mm_sha1nexte_epu32(e0, msg0);
        e1   = abcd;
        msg1 = _mm_sha1msg2_epu32(msg1, msg0);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 0);
        msg3 = _mm_sha1msg1_epu32(msg3, msg0);
        msg2 = _mm_xor_si128(msg2, msg0);

        e1   = _mm_sha1nexte_epu32(e1, msg1);
        e0   = abcd;
        msg2 = _mm_sha1msg2_epu32(msg2, msg1);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 1);
        msg0 = _mm_sha1msg1_epu32(msg0, msg1);
        msg3 = _mm_xor_si128(msg3, msg1);

        e0   = _mm_sha1nexte_epu32(e0, msg2);
        e1   = abcd;
        msg3 = _mm_sha1msg2_epu32(msg3, msg2);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 1);
        msg1 = _mm_sha1msg1_epu32(msg1, msg2);
        msg0 = _mm_xor_si128(msg0, msg2);

        e1   = _mm_sha1nexte_epu32(e1, msg3);
        e0   = abcd;
        msg0 = _mm_sha1msg2_epu32(msg0, msg3);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 1);
        msg2 = _mm_sha1msg1_epu32(msg2, msg3);
        msg1 = _mm_xor_si128(msg1, msg3);

        e0   = _mm_sha1nexte_epu32(e0, msg0);
        e1   = abcd;
        msg1 = _mm_sha1msg2_epu32(msg1, msg0);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 1);
        msg3 = _mm_sha1msg1_epu32(msg3, msg0);
        msg2 = _mm_xor_si128(msg2, msg0);

        e1   = _mm_sha1nexte_epu32(e1, msg1);
        e0   = abcd;
        msg2 = _mm_sha1msg2_epu32(msg2, msg1);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 1);
        msg0 = _mm_sha1msg1_epu32(msg0, msg1);
        msg3 = _mm_xor_si128(msg3, msg1);

        e0   = _mm_sha1nexte_epu32(e0, msg2);
        e1   = abcd;
        msg3 = _mm_sha1msg2_epu32(msg3, msg2);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 2);
        msg1 = _mm_sha1msg1_epu32(msg1, msg2);
        msg0 = _mm_xor_si128(msg0, msg2);

        e1   = _mm_sha1nexte_epu32(e1, msg3);
        e0   = abcd;
        msg0 = _mm_sha1msg2_epu32(msg0, msg3);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 2);
        msg2 = _mm_sha1msg1_epu32(msg2, msg3);
        msg1 = _mm_xor_si128(msg1, msg3);

        e0   = _mm_sha1nexte_epu32(e0, msg0);
        e1   = abcd;
        msg1 = _mm_sha1msg2_epu32(msg1, msg0);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 2);
        msg3 = _mm_sha1msg1_epu32(msg3, msg0);
        msg2 = _mm_xor_si128(msg2, msg0);

        e1   = _mm_sha1nexte_epu32(e1, msg1);
        e0   = abcd;
        msg2 = _mm_sha1msg2_epu32(msg2, msg1);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 2);
        msg0 = _mm_sha1msg1_epu32(msg0, msg1);
        msg3 = _mm_xor_si128(msg3, msg1);

        e0   = _mm_sha1nexte_epu32(e0, msg2);
        e1   = abcd;
        msg3 = _mm_sha1msg2_epu32(msg3, msg2);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 2);
        msg1 = _mm_sha1msg1_epu32(msg1, msg2);
        msg0 = _mm_xor_si128(msg0, msg2);

        e1   = _mm_sha1nexte_epu32(e1, msg3);
        e0   = abcd;
        msg0 = _mm_sha1msg2_epu32(msg0, msg3);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 3);
        msg2 = _mm_sha1msg1_epu32(msg2, msg3);
        msg1 = _mm_xor_si128(msg1, msg3);

        e0   = _mm_sha1nexte_epu32(e0, msg0);
        e1   = abcd;
        msg1 = _mm_sha1msg2_epu32(msg1, msg0);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 3);
        msg3 = _mm_sha1msg1_epu32(msg3, msg0);
        msg2 = _mm_xor_si128(msg2, msg0);

        e1   = _mm_sha1nexte_epu32(e1, msg1);
        e0   = abcd;
        msg2 = _mm_sha1msg2_epu32(msg2, msg1);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 3);
        msg3 = _mm_xor_si128(msg3, msg1);

        e0   = _mm_sha1nexte_epu32(e0, msg2);
        e1   = abcd;
        msg3 = _mm_sha1msg2_epu32(msg3, msg2);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 3);

        e1   = _mm_sha1nexte_epu32(e1, msg3);
        e0   = abcd;
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 3);

        e0   = _mm_sha1nexte_epu32(e0, e_save);
        abcd = _mm_add_epi32(abcd, abcd_save);
        data += 64;
    }

    abcd = _mm_shuffle_epi32(abcd, 0x1B);
    _mm_storeu_si128((__m128i *)&state[0], abcd);
    state[4] = (uint32_t)_mm_extract_epi32(e0, 3);
}

static bool cd_cpu_has_shani_sha1(void) {
    static int g_s1 = 0;
    if (g_s1 != 0) return g_s1 == 1;
    if (__builtin_cpu_supports("sha") &&
        __builtin_cpu_supports("sse4.1") &&
        __builtin_cpu_supports("ssse3")) {
        uint32_t hw[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
        uint32_t sw[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
        uint8_t blk[64] = {0};
        blk[0] = 'a'; blk[1] = 'b'; blk[2] = 'c'; blk[3] = 0x80u; blk[63] = 24u;
        sha1_transform_blocks_shani(hw, blk, 1u);
        sha1_transform_scalar(sw, blk);
        if (memcmp(hw, sw, sizeof(hw)) == 0) {
            g_s1 = 1;
            return true;
        }
    }
    g_s1 = -1;
    return false;
}
#endif

static void sha1_transform_blocks(uint32_t state[5], const uint8_t *data, size_t num_blocks) {
#ifdef LCI_CD_X86_SHANI
    if (cd_cpu_has_shani_sha1()) {
        sha1_transform_blocks_shani(state, data, num_blocks);
        return;
    }
#endif
    for (size_t b = 0; b < num_blocks; b++) {
        sha1_transform_scalar(state, data + b * 64u);
    }
}

static void sha1_init(sha1_ctx_t *ctx) {
    ctx->state[0] = 0x67452301u;
    ctx->state[1] = 0xEFCDAB89u;
    ctx->state[2] = 0x98BADCFEu;
    ctx->state[3] = 0x10325476u;
    ctx->state[4] = 0xC3D2E1F0u;
    ctx->bitcount = 0;
    memset(ctx->buffer, 0, sizeof(ctx->buffer));
}

static void sha1_update(sha1_ctx_t *ctx, const void *data, size_t len) {
    const uint8_t *in = (const uint8_t *)data;
    size_t idx = (size_t)((ctx->bitcount >> 3) & 63u);
    ctx->bitcount += (uint64_t)len * 8ULL;

    size_t i = 0;
    if (idx > 0 && idx + len >= 64u) {
        size_t take = 64u - idx;
        memcpy(ctx->buffer + idx, in, take);
        sha1_transform_blocks(ctx->state, ctx->buffer, 1u);
        i = take;
        idx = 0;
    }
    if (i + 64u <= len) {
        size_t nblk = (len - i) / 64u;
        sha1_transform_blocks(ctx->state, in + i, nblk);
        i += nblk * 64u;
    }
    if (i < len) {
        memcpy(ctx->buffer + idx, in + i, len - i);
    }
}

static void sha1_final(sha1_ctx_t *ctx, uint8_t out[20]) {
    uint8_t len_be[8];
    uint64_t bits = ctx->bitcount;
    for (int i = 0; i < 8; i++) {
        len_be[7 - i] = (uint8_t)(bits & 0xffu);
        bits >>= 8;
    }
    size_t idx = (size_t)((ctx->bitcount >> 3) & 63u);
    uint8_t pad_one = 0x80u;
    sha1_update(ctx, &pad_one, 1u);
    idx = (idx + 1u) & 63u;
    static const uint8_t zeros[64] = {0};
    if (idx > 56u) {
        sha1_update(ctx, zeros, 64u - idx);
        idx = 0;
    }
    sha1_update(ctx, zeros, 56u - idx);
    sha1_update(ctx, len_be, 8u);
    for (int i = 0; i < 5; i++) {
        out[i * 4]     = (uint8_t)((ctx->state[i] >> 24) & 0xffu);
        out[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 16) & 0xffu);
        out[i * 4 + 2] = (uint8_t)((ctx->state[i] >> 8) & 0xffu);
        out[i * 4 + 3] = (uint8_t)(ctx->state[i] & 0xffu);
    }
}

static void sha1_to_hex(const uint8_t dig[20], char out_hex[41]) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 20; i++) {
        out_hex[i * 2]     = hex[(dig[i] >> 4) & 0x0f];
        out_hex[i * 2 + 1] = hex[dig[i] & 0x0f];
    }
    out_hex[40] = '\0';
}

/* Computes Git blob SHA-1, optional CRLF->LF Git blob SHA-1 (1-pass for <=4MB), and file SHA-256 */
static bool hash_file_git_sha1_and_sha256_ex(
    const char *path,
    uint64_t disk_size,
    uint8_t out_sha1[20],
    char out_lf_sha1_hex[41],
    bool *out_has_lf_sha1,
    char out_sha256_hex[65]
) {
    if (out_has_lf_sha1) *out_has_lf_sha1 = false;
    if (out_lf_sha1_hex) out_lf_sha1_hex[0] = '\0';

    if (disk_size <= 4194304ULL) {
        size_t alloc_sz = (size_t)(disk_size > 0 ? disk_size : 1u);
        uint8_t *mem = (uint8_t *)malloc(alloc_sz);
        if (mem) {
            size_t total_rd = 0;
            bool rd_ok = true;
            FILE *fp = lci_fopen_utf8(path, "rb");
            if (!fp) {
                free(mem);
                return false;
            }
            while (total_rd < (size_t)disk_size) {
                size_t got = fread(mem + total_rd, 1u, (size_t)disk_size - total_rd, fp);
                if (got == 0) {
                    if (ferror(fp)) rd_ok = false;
                    break;
                }
                total_rd += got;
            }
            /* Check if file grew past disk_size */
            uint8_t extra;
            if (rd_ok && fread(&extra, 1u, 1u, fp) == 0 && !ferror(fp)) {
                fclose(fp);
                char hdr[64];
                int hlen = snprintf(hdr, sizeof(hdr), "blob %llu", (unsigned long long)total_rd);
                if (hlen < 0) {
                    free(mem);
                    return false;
                }
                sha1_ctx_t s1;
                sha1_init(&s1);
                sha1_update(&s1, hdr, (size_t)hlen + 1u);
                if (total_rd > 0) sha1_update(&s1, mem, total_rd);
                sha1_final(&s1, out_sha1);

                lci_sha256_ctx_t s256;
                lci_sha256_init(&s256);
                if (total_rd > 0) lci_sha256_update(&s256, mem, total_rd);
                uint8_t d256[32];
                lci_sha256_final(&s256, d256);
                lci_sha256_to_hex(d256, out_sha256_hex);

                if (out_lf_sha1_hex && out_has_lf_sha1 && total_rd >= 2u) {
                    size_t crlf_cnt = 0;
                    for (size_t i = 0; i + 1u < total_rd; i++) {
                        if (mem[i] == '\r' && mem[i + 1u] == '\n') crlf_cnt++;
                    }
                    if (crlf_cnt > 0) {
                        size_t lf_sz = total_rd - crlf_cnt;
                        char lfhdr[64];
                        int lfhlen = snprintf(lfhdr, sizeof(lfhdr), "blob %llu", (unsigned long long)lf_sz);
                        if (lfhlen > 0) {
                            sha1_ctx_t slf;
                            sha1_init(&slf);
                            sha1_update(&slf, lfhdr, (size_t)lfhlen + 1u);
                            uint8_t lfb[16384];
                            size_t w = 0;
                            for (size_t i = 0; i < total_rd; i++) {
                                if (mem[i] == '\r' && i + 1u < total_rd && mem[i + 1u] == '\n') {
                                    continue;
                                }
                                lfb[w++] = mem[i];
                                if (w == sizeof(lfb)) {
                                    sha1_update(&slf, lfb, w);
                                    w = 0;
                                }
                            }
                            if (w > 0) sha1_update(&slf, lfb, w);
                            uint8_t lfdig[20];
                            sha1_final(&slf, lfdig);
                            sha1_to_hex(lfdig, out_lf_sha1_hex);
                            *out_has_lf_sha1 = true;
                        }
                    }
                }
                free(mem);
                return true;
            }
            fclose(fp);
            free(mem);
        }
    }

    FILE *fp = lci_fopen_utf8(path, "rb");
    if (!fp) return false;

    char hdr[64];
    int hlen = snprintf(hdr, sizeof(hdr), "blob %llu", (unsigned long long)disk_size);
    if (hlen < 0) {
        fclose(fp);
        return false;
    }

    sha1_ctx_t s1;
    sha1_init(&s1);
    sha1_update(&s1, hdr, (size_t)hlen + 1u); /* include NUL byte */

    lci_sha256_ctx_t s256;
    lci_sha256_init(&s256);

    uint8_t buf[65536];
    for (;;) {
        size_t n = fread(buf, 1u, sizeof(buf), fp);
        if (n > 0) {
            sha1_update(&s1, buf, n);
            lci_sha256_update(&s256, buf, n);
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

    sha1_final(&s1, out_sha1);
    uint8_t d256[32];
    lci_sha256_final(&s256, d256);
    lci_sha256_to_hex(d256, out_sha256_hex);
    return true;
}

/* Computes CRLF->LF normalized Git blob SHA-1 for Windows core.autocrlf=true clean files */
static bool hash_file_git_lf_sha1_hex(const char *path, char out_sha1_hex[41]) {
    FILE *fp = lci_fopen_utf8(path, "rb");
    if (!fp) return false;

    uint64_t lf_size = 0;
    bool prev_cr = false;
    bool had_crlf = false;
    uint8_t buf[65536];
    for (;;) {
        size_t n = fread(buf, 1u, sizeof(buf), fp);
        for (size_t i = 0; i < n; i++) {
            if (prev_cr) {
                if (buf[i] == '\n') {
                    had_crlf = true;
                    lf_size += 1u; /* \r\n -> \n */
                } else if (buf[i] == '\r') {
                    lf_size += 1u; /* previous \r kept, new \r pending */
                } else {
                    lf_size += 2u; /* previous \r + current byte */
                }
                prev_cr = (buf[i] == '\r' && !had_crlf);
                if (buf[i] == '\n') prev_cr = false;
                else if (buf[i] == '\r') prev_cr = true;
                else prev_cr = false;
            } else {
                if (buf[i] == '\r') {
                    prev_cr = true;
                } else {
                    lf_size += 1u;
                }
            }
        }
        if (n < sizeof(buf)) {
            if (ferror(fp)) {
                fclose(fp);
                return false;
            }
            break;
        }
    }
    if (prev_cr) lf_size += 1u;
    if (!had_crlf) {
        fclose(fp);
        return false;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }

    char hdr[64];
    int hlen = snprintf(hdr, sizeof(hdr), "blob %llu", (unsigned long long)lf_size);
    if (hlen < 0) {
        fclose(fp);
        return false;
    }
    sha1_ctx_t s1;
    sha1_init(&s1);
    sha1_update(&s1, hdr, (size_t)hlen + 1u);

    prev_cr = false;
    uint8_t out_chunk[65536];
    for (;;) {
        size_t n = fread(buf, 1u, sizeof(buf), fp);
        size_t w = 0;
        for (size_t i = 0; i < n; i++) {
            if (prev_cr) {
                if (buf[i] == '\n') {
                    out_chunk[w++] = '\n';
                    prev_cr = false;
                } else if (buf[i] == '\r') {
                    out_chunk[w++] = '\r';
                    prev_cr = true;
                } else {
                    out_chunk[w++] = '\r';
                    if (w == sizeof(out_chunk)) {
                        sha1_update(&s1, out_chunk, w);
                        w = 0;
                    }
                    out_chunk[w++] = buf[i];
                    prev_cr = false;
                }
            } else {
                if (buf[i] == '\r') {
                    prev_cr = true;
                } else {
                    out_chunk[w++] = buf[i];
                }
            }
            if (w == sizeof(out_chunk)) {
                sha1_update(&s1, out_chunk, w);
                w = 0;
            }
        }
        if (w > 0) {
            sha1_update(&s1, out_chunk, w);
        }
        if (n < sizeof(buf)) break;
    }
    if (prev_cr) {
        uint8_t cr = '\r';
        sha1_update(&s1, &cr, 1u);
    }
    fclose(fp);

    uint8_t dig[20];
    sha1_final(&s1, dig);
    sha1_to_hex(dig, out_sha1_hex);
    return true;
}

/* =========================================================================
 * 2. Path, Git Ref & Classification Helpers
 * ========================================================================= */

static void cd_join_path(char *out, size_t cap, const char *base, const char *rel) {
    if (!rel || !rel[0] || strcmp(rel, ".") == 0) {
        snprintf(out, cap, "%s", base);
        return;
    }
    size_t blen = strlen(base);
    if (blen > 0 && (base[blen - 1u] == '/' || base[blen - 1u] == '\\')) {
        snprintf(out, cap, "%s%s", base, rel);
    } else {
        snprintf(out, cap, "%s/%s", base, rel);
    }
}

static bool read_line_trimmed(const char *path, char *out, size_t cap) {
    FILE *fp = lci_fopen_utf8(path, "rb");
    if (!fp) return false;
    size_t n = fread(out, 1u, cap - 1u, fp);
    fclose(fp);
    out[n] = '\0';
    char *nl = strpbrk(out, "\r\n");
    if (nl) *nl = '\0';
    size_t len = strlen(out);
    while (len > 0 && (out[len - 1u] == ' ' || out[len - 1u] == '\t')) {
        out[--len] = '\0';
    }
    return len > 0;
}

static bool resolve_git_ref_sha(const lci_project_t *proj, const char *ref_name, char out_sha[65]) {
    out_sha[0] = '\0';
    if (!proj->has_git || !ref_name || !ref_name[0]) return false;

    char cand[600];
    cd_join_path(cand, sizeof(cand), proj->git_dir, ref_name);
    if (read_line_trimmed(cand, out_sha, 65u)) return true;

    if (proj->git_common_dir[0] && strcmp(proj->git_common_dir, proj->git_dir) != 0) {
        cd_join_path(cand, sizeof(cand), proj->git_common_dir, ref_name);
        if (read_line_trimmed(cand, out_sha, 65u)) return true;
    }

    const char *common = proj->git_common_dir[0] ? proj->git_common_dir : proj->git_dir;
    cd_join_path(cand, sizeof(cand), common, "packed-refs");
    FILE *fp = lci_fopen_utf8(cand, "rb");
    if (!fp) return false;

    char line[512];
    size_t rlen = strlen(ref_name);
    while (fgets(line, (int)sizeof(line), fp)) {
        if (line[0] == '#' || line[0] == '^') continue;
        char *sp = strchr(line, ' ');
        if (!sp) continue;
        *sp = '\0';
        char *r = sp + 1;
        char *nl = strpbrk(r, "\r\n");
        if (nl) *nl = '\0';
        if (strlen(r) == rlen && strcmp(r, ref_name) == 0) {
            snprintf(out_sha, 65u, "%.64s", line);
            fclose(fp);
            return true;
        }
    }
    fclose(fp);
    return false;
}

static void read_head_and_main_refs(const lci_project_t *proj, const char *explicit_base_ref, lci_delta_t *out) {
    if (!proj->has_git) return;

    char head_path[600];
    cd_join_path(head_path, sizeof(head_path), proj->git_dir, "HEAD");
    char head_val[256];
    if (read_line_trimmed(head_path, head_val, sizeof(head_val))) {
        if (strncmp(head_val, "ref: ", 5u) == 0) {
            resolve_git_ref_sha(proj, head_val + 5, out->head_sha);
        } else if (strlen(head_val) >= 40u) {
            snprintf(out->head_sha, sizeof(out->head_sha), "%.64s", head_val);
        }
    }

    if (explicit_base_ref && explicit_base_ref[0] && strcmp(explicit_base_ref, "HEAD") != 0) {
        char ref_cand[256];
        if (resolve_git_ref_sha(proj, explicit_base_ref, out->main_sha)) return;
        snprintf(ref_cand, sizeof(ref_cand), "refs/heads/%s", explicit_base_ref);
        if (resolve_git_ref_sha(proj, ref_cand, out->main_sha)) return;
        snprintf(ref_cand, sizeof(ref_cand), "refs/remotes/%s", explicit_base_ref);
        if (resolve_git_ref_sha(proj, ref_cand, out->main_sha)) return;
        if (strlen(explicit_base_ref) == 40u) {
            bool hex_ok = true;
            for (size_t i = 0; i < 40u; i++) {
                char c = explicit_base_ref[i];
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
                    hex_ok = false;
                    break;
                }
            }
            if (hex_ok) {
                snprintf(out->main_sha, sizeof(out->main_sha), "%s", explicit_base_ref);
                return;
            }
        }
    }

    if (!resolve_git_ref_sha(proj, "refs/heads/main", out->main_sha)) {
        (void)resolve_git_ref_sha(proj, "refs/heads/master", out->main_sha);
    }
}

static bool run_cmd_capture(const char *cmd, lci_buf_t *out) {
    lci_buf_init(out, 4096u);
#ifdef _WIN32
    int wlen = MultiByteToWideChar(CP_UTF8, 0, cmd, -1, NULL, 0);
    if (wlen <= 0) return false;
    wchar_t *wcmd = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    if (!wcmd) return false;
    MultiByteToWideChar(CP_UTF8, 0, cmd, -1, wcmd, wlen);
    FILE *fp = _wpopen(wcmd, L"rb");
    free(wcmd);
#else
    FILE *fp = popen(cmd, "r");
#endif
    if (!fp) return false;

    char buf[4096];
    for (;;) {
        size_t n = fread(buf, 1u, sizeof(buf), fp);
        if (n > 0) lci_buf_append_bytes(out, buf, n);
        if (n < sizeof(buf)) break;
    }
#ifdef _WIN32
    int rc = _pclose(fp);
#else
    int rc = pclose(fp);
#endif
    return rc == 0;
}

static void cd_append_win32_quoted_arg(lci_buf_t *b, const char *arg) {
    if (!arg) arg = "";
    bool need_q = (arg[0] == '\0');
    for (const char *p = arg; *p; p++) {
        if (*p == ' ' || *p == '\t' || *p == '"' || *p == '&' || *p == '|' ||
            *p == '(' || *p == ')' || *p == '<' || *p == '>' || *p == '^') {
            need_q = true;
            break;
        }
    }
    if (!need_q) {
        lci_buf_append_str(b, arg);
        return;
    }
    lci_buf_append_char(b, '"');
    size_t bs = 0;
    for (const char *p = arg; *p; p++) {
        if (*p == '\\') {
            bs++;
        } else if (*p == '"') {
            for (size_t k = 0; k < bs * 2u + 1u; k++) lci_buf_append_char(b, '\\');
            lci_buf_append_char(b, '"');
            bs = 0;
        } else {
            for (size_t k = 0; k < bs; k++) lci_buf_append_char(b, '\\');
            lci_buf_append_char(b, *p);
            bs = 0;
        }
    }
    for (size_t k = 0; k < bs * 2u; k++) lci_buf_append_char(b, '\\');
    lci_buf_append_char(b, '"');
}

/* Direct git subprocess capture bypassing cmd.exe on Windows */
static bool run_git_argv_capture(const char *repo_root, const char *const *args, size_t argc, lci_buf_t *out) {
#ifdef _WIN32
    static int g_git_state = 0; /* 0=uninit, 1=found, -1=not_found */
    static wchar_t g_git_wpath[1024];
    static char g_git_u8[1024];
    if (g_git_state == 0) {
        DWORD n = SearchPathW(NULL, L"git.exe", NULL, 1024, g_git_wpath, NULL);
        if (n > 0 && n < 1024 &&
            WideCharToMultiByte(CP_UTF8, 0, g_git_wpath, -1, g_git_u8, (int)sizeof(g_git_u8), NULL, NULL) > 0) {
            g_git_state = 1;
        } else {
            g_git_state = -1;
        }
    }
    if (g_git_state == 1) {
        lci_buf_init(out, 4096u);
        lci_buf_t cmdline;
        lci_buf_init(&cmdline, 512u);
        cd_append_win32_quoted_arg(&cmdline, g_git_u8);
        lci_buf_append_str(&cmdline, " -c core.quotePath=false -C ");
        cd_append_win32_quoted_arg(&cmdline, repo_root ? repo_root : ".");
        for (size_t i = 0; i < argc; i++) {
            lci_buf_append_char(&cmdline, ' ');
            cd_append_win32_quoted_arg(&cmdline, args[i]);
        }

        int wlen = MultiByteToWideChar(CP_UTF8, 0, cmdline.data, -1, NULL, 0);
        wchar_t *wcmd = (wlen > 0) ? (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t)) : NULL;
        if (!wcmd) {
            lci_buf_free(&cmdline);
            return false;
        }
        MultiByteToWideChar(CP_UTF8, 0, cmdline.data, -1, wcmd, wlen);
        lci_buf_free(&cmdline);

        SECURITY_ATTRIBUTES sa;
        memset(&sa, 0, sizeof(sa));
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;

        HANDLE hRead = NULL, hWrite = NULL;
        if (!CreatePipe(&hRead, &hWrite, &sa, 65536)) {
            free(wcmd);
            return false;
        }
        SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

        HANDLE hNul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

        STARTUPINFOW si;
        memset(&si, 0, sizeof(si));
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdOutput = hWrite;
        si.hStdError = (hNul != INVALID_HANDLE_VALUE) ? hNul : hWrite;

        PROCESS_INFORMATION pi;
        memset(&pi, 0, sizeof(pi));
        BOOL ok = CreateProcessW(
            g_git_wpath,
            wcmd,
            NULL,
            NULL,
            TRUE,
            CREATE_NO_WINDOW,
            NULL,
            NULL,
            &si,
            &pi
        );
        free(wcmd);
        CloseHandle(hWrite);
        if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);
        if (!ok) {
            CloseHandle(hRead);
            return false;
        }
        CloseHandle(pi.hThread);

        char buf[16384];
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(hRead, buf, (DWORD)sizeof(buf), &got, NULL) || got == 0) break;
            lci_buf_append_bytes(out, buf, (size_t)got);
        }
        CloseHandle(hRead);
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD ec = 1;
        GetExitCodeProcess(pi.hProcess, &ec);
        CloseHandle(pi.hProcess);
        return ec == 0;
    }
#endif
    lci_buf_t fallback_cmd;
    lci_buf_init(&fallback_cmd, 512u);
    lci_buf_append_fmt(&fallback_cmd, "git -c core.quotePath=false -C \"%s\"", repo_root ? repo_root : ".");
    for (size_t i = 0; i < argc; i++) {
        lci_buf_append_char(&fallback_cmd, ' ');
        cd_append_win32_quoted_arg(&fallback_cmd, args[i]);
    }
    bool ok = run_cmd_capture(fallback_cmd.data, out);
    lci_buf_free(&fallback_cmd);
    return ok;
}

static bool contains_ci_cd(const char *hay, const char *ndl) {
    size_t nl = strlen(ndl);
    size_t hl = strlen(hay);
    if (nl == 0 || hl < nl) return false;
    for (size_t i = 0; i <= hl - nl; i++) {
        bool ok = true;
        for (size_t j = 0; j < nl; j++) {
            if (tolower((unsigned char)hay[i + j]) != tolower((unsigned char)ndl[j])) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

static bool ends_with(const char *s, const char *sfx) {
    size_t sl = strlen(s);
    size_t xl = strlen(sfx);
    return sl >= xl && strcmp(s + sl - xl, sfx) == 0;
}

static const char *basename_cd(const char *p) {
    const char *s = strrchr(p, '/');
    return s ? (s + 1) : p;
}

static const char *classify_change_path(const char *path) {
    if (!path || !path[0]) return "source";
    const char *base = basename_cd(path);

    if (strcmp(path, "lci.json") == 0 ||
        strncmp(path, ".github/", 8u) == 0 ||
        strncmp(path, ".circleci/", 10u) == 0 ||
        strcmp(base, ".gitlab-ci.yml") == 0) {
        return "ci_config";
    }
    if (contains_ci_cd(path, "toolchain")) {
        return "toolchain";
    }
    if (ends_with(base, ".lock") ||
        strcmp(base, "go.sum") == 0 ||
        strcmp(base, "package-lock.json") == 0 ||
        strcmp(base, "yarn.lock") == 0 ||
        strcmp(base, "pnpm-lock.yaml") == 0 ||
        strcmp(base, "requirements.txt") == 0) {
        return "dependency_lock";
    }
    if (strcmp(base, "pytest.ini") == 0 ||
        strcmp(base, "jest.config.js") == 0 ||
        strcmp(base, "jest.config.ts") == 0 ||
        strcmp(base, "vitest.config.ts") == 0 ||
        strcmp(base, "tox.ini") == 0) {
        return "test_config";
    }
    if (strcmp(base, "CMakeLists.txt") == 0 ||
        strncmp(base, "Makefile", 8u) == 0 ||
        strcmp(base, "Cargo.toml") == 0 ||
        strcmp(base, "package.json") == 0 ||
        strcmp(base, "pyproject.toml") == 0 ||
        strcmp(base, "build.zig") == 0 ||
        strcmp(base, "go.mod") == 0 ||
        strcmp(base, "pom.xml") == 0 ||
        strcmp(base, "build.gradle") == 0 ||
        strcmp(base, "build.gradle.kts") == 0 ||
        strcmp(base, "manifest.toml") == 0 ||
        ends_with(base, ".csproj") ||
        ends_with(base, ".cmake") ||
        ends_with(base, ".mk")) {
        return "build_config";
    }
    if (contains_ci_cd(path, "test") || contains_ci_cd(path, "spec")) {
        return "test";
    }
    return "source";
}

static bool is_always_hash_file(const char *path) {
    const char *cls = classify_change_path(path);
    return strcmp(cls, "source") != 0 && strcmp(cls, "test") != 0;
}

static bool is_declared_module_lockfile(const lci_project_t *proj, const char *rel_path) {
    if (!proj || !rel_path || !rel_path[0]) return false;
    for (size_t m = 0; m < proj->module_count; m++) {
        const lci_module_t *mod = &proj->modules[m];
        for (size_t k = 0; k < mod->lockfile_count; k++) {
            if (mod->lockfiles[k] && strcmp(mod->lockfiles[k], rel_path) == 0) return true;
        }
    }
    return false;
}

static bool is_declared_module_buildfile(const lci_project_t *proj, const char *rel_path) {
    if (!proj || !rel_path || !rel_path[0]) return false;
    for (size_t m = 0; m < proj->module_count; m++) {
        const lci_module_t *mod = &proj->modules[m];
        for (size_t k = 0; k < mod->build_file_count; k++) {
            if (mod->build_files[k] && strcmp(mod->build_files[k], rel_path) == 0) return true;
        }
    }
    return false;
}

static bool matches_global_invalidate(const lci_project_t *proj, const char *rel_path) {
    if (!proj || !rel_path || !rel_path[0]) return false;
    for (size_t i = 0; i < proj->global_invalidate_count; i++) {
        const char *gp = proj->global_invalidate_paths[i];
        if (!gp || !gp[0]) continue;
        size_t gl = strlen(gp);
        if (gp[gl - 1u] == '/') {
            if (strncmp(rel_path, gp, gl) == 0) return true;
        } else {
            if (strcmp(rel_path, gp) == 0) return true;
            if (strncmp(rel_path, gp, gl) == 0 && rel_path[gl] == '/') return true;
        }
    }
    return false;
}

/* =========================================================================
 * 3. Change Vector & Digest Cache Helpers
 * ========================================================================= */

typedef struct {
    lci_file_change_t *items;
    size_t count;
    size_t cap;
} change_vec_t;

static bool is_ephemeral_artifact_ext(const char *name) {
    return ends_with(name, ".exe") || ends_with(name, ".dll") ||
           ends_with(name, ".so") || ends_with(name, ".dylib") ||
           ends_with(name, ".o") || ends_with(name, ".obj") ||
           ends_with(name, ".a") || ends_with(name, ".lib") ||
           ends_with(name, ".pdb") || ends_with(name, ".ilk") ||
           ends_with(name, ".exp") || ends_with(name, ".pyc") ||
           ends_with(name, ".pyo");
}

static bool is_ignored_lci_or_artifact_rel(const char *p) {
    if (!p || !p[0]) return true;
    if (strcmp(p, ".lci") == 0 || strncmp(p, ".lci/", 5u) == 0 ||
        strcmp(p, ".git") == 0 || strncmp(p, ".git/", 5u) == 0 ||
        strncmp(p, "__pycache__/", 12u) == 0 || strstr(p, "/__pycache__/") != NULL) {
        return true;
    }
    return is_ephemeral_artifact_ext(p);
}

static void add_change(
    lci_arena_t *a,
    change_vec_t *cv,
    const lci_project_t *proj,
    lci_delta_t *out,
    const char *path,
    const char *old_path,
    const char *source_state,
    const char *op_kind,
    const char *precomputed_sha256
) {
    if (!path || !path[0]) return;
    char *norm_path = lci_arena_strdup(a, path);
    lci_normalize_rel_path(norm_path);
    if (is_ignored_lci_or_artifact_rel(norm_path)) return;

    /* Avoid duplicate entries for the same path + source_state */
    for (size_t i = 0; i < cv->count; i++) {
        if (strcmp(cv->items[i].path, norm_path) == 0 &&
            strcmp(cv->items[i].source_state, source_state) == 0) {
            return;
        }
    }

    if (cv->count >= cv->cap) {
        cv->cap = cv->cap > 0 ? cv->cap * 2u : 32u;
        lci_file_change_t *ni = (lci_file_change_t *)realloc(cv->items, cv->cap * sizeof(lci_file_change_t));
        if (!ni) exit(3);
        cv->items = ni;
    }

    lci_file_change_t *fc = &cv->items[cv->count++];
    memset(fc, 0, sizeof(*fc));
    fc->path = norm_path;
    if (old_path && old_path[0]) {
        char *nop = lci_arena_strdup(a, old_path);
        lci_normalize_rel_path(nop);
        fc->old_path = nop;
    }
    fc->source_state = source_state;
    fc->op_kind = op_kind;
    fc->change_class = classify_change_path(norm_path);
    if (strcmp(fc->change_class, "source") == 0 || strcmp(fc->change_class, "test") == 0) {
        if (is_declared_module_lockfile(proj, norm_path)) {
            fc->change_class = "dependency_lock";
        } else if (is_declared_module_buildfile(proj, norm_path)) {
            fc->change_class = "build_config";
        }
    }

    if (precomputed_sha256 && precomputed_sha256[0]) {
        snprintf(fc->content_sha256, sizeof(fc->content_sha256), "%s", precomputed_sha256);
    } else if (strcmp(op_kind, "deleted") != 0) {
        char abs_p[640];
        cd_join_path(abs_p, sizeof(abs_p), proj->repo_root, norm_path);
        if (!lci_sha256_file_hex(abs_p, fc->content_sha256, NULL)) {
            fc->content_sha256[0] = '\0';
        }
    }

    if (strcmp(source_state, "staged") == 0) out->staged_count++;
    else if (strcmp(source_state, "unstaged") == 0) out->unstaged_count++;
    else if (strcmp(source_state, "untracked") == 0) out->untracked_count++;
    else if (strcmp(source_state, "commit_range") == 0) out->range_count++;

    if (!out->global_invalidation) {
        if (strcmp(norm_path, "lci.json") == 0 ||
            strcmp(fc->change_class, "ci_config") == 0 ||
            matches_global_invalidate(proj, norm_path) ||
            (fc->old_path && matches_global_invalidate(proj, fc->old_path))) {
            out->global_invalidation = true;
            out->global_reason = norm_path;
        }
    }
}

typedef struct {
    char *path;
    uint64_t size;
    const char *git_sha1;
    const char *sha256;
    bool seen_in_index;
} digest_entry_t;

typedef struct {
    digest_entry_t *entries;
    size_t count;
    size_t *buckets;
    size_t bucket_cap;
    char head_sha[65];
    bool valid_for_head;
} digest_map_t;

static uint64_t fnv1a_hash(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; s[i] != '\0'; i++) {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h ? h : 1ULL;
}

static digest_entry_t *digest_map_find(const digest_map_t *dm, const char *path) {
    if (!dm || dm->bucket_cap == 0 || dm->count == 0) return NULL;
    uint64_t mask = (uint64_t)(dm->bucket_cap - 1u);
    size_t slot = (size_t)(fnv1a_hash(path) & mask);
    for (;;) {
        size_t idx = dm->buckets[slot];
        if (idx == SIZE_MAX) return NULL;
        if (strcmp(dm->entries[idx].path, path) == 0) return &dm->entries[idx];
        slot = (slot + 1u) & (size_t)mask;
    }
}

static void load_digest_cache(lci_arena_t *a, const char *cache_path, const char *cur_head, digest_map_t *dm) {
    memset(dm, 0, sizeof(*dm));
    size_t len = 0;
    char *text = lci_read_file_arena(a, cache_path, &len);
    if (!text) return;

    size_t cap = 64u;
    dm->entries = (digest_entry_t *)calloc(cap, sizeof(digest_entry_t));
    if (!dm->entries) exit(3);

    char *p = text;
    char *end = text + len;
    while (p < end) {
        char *nl = (char *)memchr(p, '\n', (size_t)(end - p));
        size_t llen = nl ? (size_t)(nl - p) : (size_t)(end - p);
        while (llen > 0 && p[llen - 1u] == '\r') llen--;
        p[llen] = '\0';

        if (strncmp(p, "# head ", 7u) == 0) {
            snprintf(dm->head_sha, sizeof(dm->head_sha), "%s", p + 7);
            dm->valid_for_head = (cur_head[0] && strcmp(dm->head_sha, cur_head) == 0);
        } else if (p[0] != '\0' && p[0] != '#') {
            char *t1 = strchr(p, '\t');
            char *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
            char *t3 = t2 ? strchr(t2 + 1, '\t') : NULL;
            if (t1 && t2 && t3) {
                *t1 = '\0';
                *t2 = '\0';
                *t3 = '\0';
                if (dm->count >= cap) {
                    cap *= 2u;
                    digest_entry_t *ne = (digest_entry_t *)realloc(dm->entries, cap * sizeof(digest_entry_t));
                    if (!ne) exit(3);
                    dm->entries = ne;
                }
                digest_entry_t *e = &dm->entries[dm->count++];
                memset(e, 0, sizeof(*e));
                e->path = p;
                e->size = (uint64_t)strtoull(t1 + 1, NULL, 10);
                e->git_sha1 = t2 + 1;
                e->sha256 = t3 + 1;
            }
        }
        p = nl ? (nl + 1) : end;
    }

    size_t bcap = 16u;
    while (bcap < dm->count * 2u + 8u) bcap *= 2u;
    dm->bucket_cap = bcap;
    dm->buckets = (size_t *)malloc(bcap * sizeof(size_t));
    if (!dm->buckets) exit(3);
    for (size_t i = 0; i < bcap; i++) dm->buckets[i] = SIZE_MAX;

    uint64_t mask = (uint64_t)(bcap - 1u);
    for (size_t i = 0; i < dm->count; i++) {
        size_t slot = (size_t)(fnv1a_hash(dm->entries[i].path) & mask);
        while (dm->buckets[slot] != SIZE_MAX) {
            slot = (slot + 1u) & (size_t)mask;
        }
        dm->buckets[slot] = i;
    }
}

static void free_digest_map(digest_map_t *dm) {
    free(dm->entries);
    free(dm->buckets);
    memset(dm, 0, sizeof(*dm));
}

/* =========================================================================
 * 4. Environment Input Drift Check
 * ========================================================================= */

static bool peek_digest_cache_matches_head(const char *dcache_path, const char *cur_head) {
    if (!cur_head || !cur_head[0]) return false;
    FILE *fp = lci_fopen_utf8(dcache_path, "rb");
    if (!fp) return false;
    char hdr[128] = {0};
    size_t n = fread(hdr, 1u, sizeof(hdr) - 1u, fp);
    fclose(fp);
    if (n < 8u || strncmp(hdr, "# head ", 7u) != 0) return false;
    char *nl = strpbrk(hdr + 7, "\r\n");
    if (nl) *nl = '\0';
    return strcmp(hdr + 7, cur_head) == 0;
}

static bool check_env_inputs_changed(const lci_project_t *proj, bool commit_state) {
    size_t vcap = 128u;
    const char **vars = (const char **)malloc(vcap * sizeof(const char *));
    if (!vars) return false;
    size_t vcnt = 0;
    for (size_t i = 0; i < proj->task_count; i++) {
        const lci_task_def_t *t = &proj->tasks[i];
        for (size_t j = 0; j < t->env_input_count; j++) {
            const char *vn = t->env_inputs[j];
            if (!vn || !vn[0]) continue;
            bool dup = false;
            for (size_t k = 0; k < vcnt; k++) {
                if (strcmp(vars[k], vn) == 0) { dup = true; break; }
            }
            if (!dup) {
                if (vcnt >= vcap) {
                    vcap *= 2u;
                    const char **nv = (const char **)realloc((void *)vars, vcap * sizeof(const char *));
                    if (!nv) { free((void *)vars); return false; }
                    vars = nv;
                }
                vars[vcnt++] = vn;
            }
        }
    }
    char env_path[600];
    cd_join_path(env_path, sizeof(env_path), proj->state_local_dir, "index/last_env.tsv");
    if (vcnt == 0) {
        free((void *)vars);
        if (commit_state && lci_file_exists(env_path)) {
            (void)lci_atomic_write_file(env_path, "", 0u);
        }
        return false;
    }

    /* Read prior env hashes dynamically */
    typedef struct { char name[128]; char hash[65]; } env_pair_t;
    size_t pcap = vcnt > 128u ? vcnt : 128u;
    env_pair_t *prev = (env_pair_t *)malloc(pcap * sizeof(env_pair_t));
    if (!prev) { free((void *)vars); return false; }
    size_t pcnt = 0;
    bool had_prev = false;

    FILE *fp = lci_fopen_utf8(env_path, "rb");
    if (fp) {
        had_prev = true;
        char line[256];
        while (fgets(line, (int)sizeof(line), fp)) {
            char *nl = strpbrk(line, "\r\n");
            if (nl) *nl = '\0';
            char *tab = strchr(line, '\t');
            if (!tab) continue;
            *tab = '\0';
            if (pcnt >= pcap) {
                pcap *= 2u;
                env_pair_t *np = (env_pair_t *)realloc(prev, pcap * sizeof(env_pair_t));
                if (!np) break;
                prev = np;
            }
            snprintf(prev[pcnt].name, sizeof(prev[pcnt].name), "%.127s", line);
            snprintf(prev[pcnt].hash, sizeof(prev[pcnt].hash), "%.64s", tab + 1);
            pcnt++;
        }
        fclose(fp);
    }

    bool changed = false;
    lci_buf_t out_buf;
    lci_buf_init(&out_buf, 1024u);

    for (size_t i = 0; i < vcnt; i++) {
        char literal_key[32];
        const char *key = vars[i];
        const char *val;
        if (strchr(key, '=')) {
            snprintf(literal_key, sizeof(literal_key), "=literal-%zu", i);
            val = key;
            key = literal_key;
        } else {
            val = getenv(key);
        }
        char cur_hex[65];
        if (val) {
            lci_sha256_bytes_hex(val, strlen(val), cur_hex);
        } else {
            lci_sha256_bytes_hex("<UNSET>", 7u, cur_hex);
        }
        lci_buf_append_fmt(&out_buf, "%s\t%s\n", key, cur_hex);

        if (had_prev) {
            bool found = false;
            for (size_t k = 0; k < pcnt; k++) {
                if (strcmp(prev[k].name, key) == 0) {
                    found = true;
                    if (strcmp(prev[k].hash, cur_hex) != 0) changed = true;
                    break;
                }
            }
            if (!found && val != NULL) changed = true;
        }
    }

    if (commit_state) {
        (void)lci_atomic_write_file(env_path, out_buf.data, out_buf.len);
    }
    lci_buf_free(&out_buf);
    free(prev);
    free((void *)vars);
    return changed;
}

/* =========================================================================
 * 5. Git CLI Parsing Helpers (Path A + Fallback)
 * ========================================================================= */

static void parse_git_status_porcelain(lci_arena_t *a, const lci_project_t *proj, lci_delta_t *out, change_vec_t *cv) {
    const char *args[3] = { "status", "--porcelain=v1", "-uall" };
    lci_buf_t raw;
    bool ok = run_git_argv_capture(proj->repo_root, args, 3u, &raw);
    if (!ok) {
        lci_buf_free(&raw);
        return;
    }

    const char *p = raw.data;
    const char *end = raw.data + raw.len;
    while (p < end) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        size_t llen = nl ? (size_t)(nl - p) : (size_t)(end - p);
        while (llen > 0 && p[llen - 1u] == '\r') llen--;
        if (llen >= 4u) {
            char x = p[0];
            char y = p[1];
            const char *rest = p + 3;
            size_t rlen = llen - 3u;
            char *path_buf = lci_arena_strndup(a, rest, rlen);

            if (x == '?' && y == '?') {
                add_change(a, cv, proj, out, path_buf, NULL, "untracked", "added", NULL);
            } else {
                if (x != ' ' && x != '?') {
                    if (x == 'R' || x == 'C') {
                        char *arrow = strstr(path_buf, " -> ");
                        if (arrow) {
                            *arrow = '\0';
                            add_change(a, cv, proj, out, arrow + 4, path_buf, "staged", "renamed", NULL);
                        } else {
                            add_change(a, cv, proj, out, path_buf, NULL, "staged", "modified", NULL);
                        }
                    } else if (x == 'A') {
                        add_change(a, cv, proj, out, path_buf, NULL, "staged", "added", NULL);
                    } else if (x == 'D') {
                        add_change(a, cv, proj, out, path_buf, NULL, "staged", "deleted", NULL);
                    } else {
                        add_change(a, cv, proj, out, path_buf, NULL, "staged", "modified", NULL);
                    }
                }
                if (y != ' ' && y != '?') {
                    const char *op = (y == 'D') ? "deleted" : ((y == 'A') ? "added" : "modified");
                    add_change(a, cv, proj, out, path_buf, NULL, "unstaged", op, NULL);
                }
            }
        }
        p = nl ? (nl + 1) : end;
    }
    lci_buf_free(&raw);
}

static bool parse_git_diff_index_cached(lci_arena_t *a, const lci_project_t *proj, lci_delta_t *out, change_vec_t *cv) {
    if (!out->head_sha[0]) return false;
    const char *args[5] = { "diff-index", "--cached", "--name-status", "-M", "HEAD" };
    lci_buf_t raw;
    bool ok = run_git_argv_capture(proj->repo_root, args, 5u, &raw);
    if (!ok) {
        lci_buf_free(&raw);
        return false;
    }

    const char *p = raw.data;
    const char *end = raw.data + raw.len;
    while (p < end) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        size_t llen = nl ? (size_t)(nl - p) : (size_t)(end - p);
        while (llen > 0 && p[llen - 1u] == '\r') llen--;
        if (llen >= 3u) {
            char *line = lci_arena_strndup(a, p, llen);
            char *t1 = strchr(line, '\t');
            if (t1) {
                *t1 = '\0';
                char status_ch = line[0];
                char *p1 = t1 + 1;
                if (status_ch == 'R' || status_ch == 'C') {
                    char *t2 = strchr(p1, '\t');
                    if (t2) {
                        *t2 = '\0';
                        add_change(a, cv, proj, out, t2 + 1, p1, "staged", "renamed", NULL);
                    }
                } else if (status_ch == 'A') {
                    add_change(a, cv, proj, out, p1, NULL, "staged", "added", NULL);
                } else if (status_ch == 'D') {
                    add_change(a, cv, proj, out, p1, NULL, "staged", "deleted", NULL);
                } else {
                    add_change(a, cv, proj, out, p1, NULL, "staged", "modified", NULL);
                }
            }
        }
        p = nl ? (nl + 1) : end;
    }
    lci_buf_free(&raw);
    return true;
}

static void parse_git_diff_range(lci_arena_t *a, const lci_project_t *proj, const char *diff_arg, lci_delta_t *out, change_vec_t *cv) {
    const char *args[4] = { "diff", "--name-status", "-M", diff_arg };
    lci_buf_t raw;
    bool ok = run_git_argv_capture(proj->repo_root, args, 4u, &raw);
    if (!ok) {
        lci_buf_free(&raw);
        return;
    }

    const char *p = raw.data;
    const char *end = raw.data + raw.len;
    while (p < end) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        size_t llen = nl ? (size_t)(nl - p) : (size_t)(end - p);
        while (llen > 0 && p[llen - 1u] == '\r') llen--;
        if (llen >= 3u) {
            char *line = lci_arena_strndup(a, p, llen);
            char *t1 = strchr(line, '\t');
            if (t1) {
                *t1 = '\0';
                char status_ch = line[0];
                char *p1 = t1 + 1;
                if (status_ch == 'R' || status_ch == 'C') {
                    char *t2 = strchr(p1, '\t');
                    if (t2) {
                        *t2 = '\0';
                        add_change(a, cv, proj, out, t2 + 1, p1, "commit_range", "renamed", NULL);
                    }
                } else if (status_ch == 'A') {
                    add_change(a, cv, proj, out, p1, NULL, "commit_range", "added", NULL);
                } else if (status_ch == 'D') {
                    add_change(a, cv, proj, out, p1, NULL, "commit_range", "deleted", NULL);
                } else {
                    add_change(a, cv, proj, out, p1, NULL, "commit_range", "modified", NULL);
                }
            }
        }
        p = nl ? (nl + 1) : end;
    }
    lci_buf_free(&raw);
}

/* =========================================================================
 * 6. Native .git/index (DIRC v2/v3) Fastpath + Workspace Walk
 * ========================================================================= */

static inline uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline uint16_t read_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

typedef struct {
    const char *path;
    const uint8_t *sha1;
    uint32_t mtime_s;
    uint32_t mtime_ns;
    uint32_t file_size;
} dirc_entry_t;

typedef struct {
    size_t *buckets;
    size_t bucket_cap;
    const dirc_entry_t *entries;
} dirc_lookup_t;

static int dirc_lookup_find(const dirc_lookup_t *lk, const char *rel_path) {
    if (!lk->buckets || lk->bucket_cap == 0) return -1;
    uint64_t mask = (uint64_t)(lk->bucket_cap - 1u);
    size_t slot = (size_t)(fnv1a_hash(rel_path) & mask);
    for (;;) {
        size_t idx = lk->buckets[slot];
        if (idx == SIZE_MAX) return -1;
        if (strcmp(lk->entries[idx].path, rel_path) == 0) return (int)idx;
        slot = (slot + 1u) & (size_t)mask;
    }
}

typedef struct {
    char **rules;
    size_t count;
    size_t cap;
} ignore_list_t;

static void load_gitignore_basic(const char *repo_root, ignore_list_t *ig) {
    memset(ig, 0, sizeof(*ig));
    char gi_path[600];
    cd_join_path(gi_path, sizeof(gi_path), repo_root, ".gitignore");
    FILE *fp = lci_fopen_utf8(gi_path, "rb");
    if (!fp) return;
    char line[256];
    while (fgets(line, (int)sizeof(line), fp)) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1u] == ' ' || line[len - 1u] == '\t')) line[--len] = '\0';
        if (len == 0 || line[0] == '#' || line[0] == '!') continue;
        if (ig->count >= ig->cap) {
            ig->cap = ig->cap > 0 ? ig->cap * 2u : 32u;
            char **nr = (char **)realloc(ig->rules, ig->cap * sizeof(char *));
            if (!nr) exit(3);
            ig->rules = nr;
        }
        char *r = (char *)malloc(len + 1u);
        if (!r) exit(3);
        memcpy(r, line, len + 1u);
        ig->rules[ig->count++] = r;
    }
    fclose(fp);
}

static void free_ignore_list(ignore_list_t *ig) {
    for (size_t i = 0; i < ig->count; i++) free(ig->rules[i]);
    free(ig->rules);
    memset(ig, 0, sizeof(*ig));
}

static bool is_ignored_rel(const ignore_list_t *ig, const char *rel_path, const char *name, bool is_dir) {
    if (strcmp(name, ".git") == 0 || strcmp(name, ".lci") == 0 ||
        strcmp(name, "bin") == 0 || strcmp(name, "build") == 0 ||
        strcmp(name, "target") == 0 || strcmp(name, "node_modules") == 0 ||
        strcmp(name, "__pycache__") == 0) {
        return true;
    }
    for (size_t i = 0; i < ig->count; i++) {
        const char *pat = ig->rules[i];
        size_t plen = strlen(pat);
        if (plen == 0) continue;
        if (pat[plen - 1u] == '/') {
            if (is_dir && strlen(name) == plen - 1u && strncmp(name, pat, plen - 1u) == 0) return true;
            if (strncmp(rel_path, pat, plen) == 0) return true;
            if (is_dir && strlen(rel_path) == plen - 1u && strncmp(rel_path, pat, plen - 1u) == 0) return true;
        } else if (pat[0] == '*' && pat[1] == '.') {
            if (!is_dir && ends_with(name, pat + 1)) return true;
        } else if (strcmp(name, pat) == 0 || strcmp(rel_path, pat) == 0) {
            return true;
        }
    }
    return false;
}

typedef struct {
    bool exists;
    uint64_t disk_sz;
    uint32_t disk_ms;
    uint32_t disk_mns;
    const char *base_sha1;
    const char *rec_sha256;
} dirc_disk_stat_t;

#ifdef _WIN32
typedef struct {
    char **items;
    size_t count;
    size_t cap;
} cd_str_vec_t;

static void cd_str_vec_push(cd_str_vec_t *v, const char *s) {
    if (v->count >= v->cap) {
        v->cap = v->cap > 0 ? v->cap * 2u : 32u;
        char **ni = (char **)realloc(v->items, v->cap * sizeof(char *));
        if (!ni) exit(3);
        v->items = ni;
    }
    size_t len = strlen(s);
    char *cp = (char *)malloc(len + 1u);
    if (!cp) exit(3);
    memcpy(cp, s, len + 1u);
    v->items[v->count++] = cp;
}

static void cd_str_vec_free(cd_str_vec_t *v) {
    for (size_t i = 0; i < v->count; i++) free(v->items[i]);
    free(v->items);
    memset(v, 0, sizeof(*v));
}

static inline void cd_record_win32_file(
    const WIN32_FIND_DATAW *ffd,
    const char *rel,
    const char *name,
    const dirc_lookup_t *lk,
    dirc_disk_stat_t *dstats,
    const ignore_list_t *ig,
    cd_str_vec_t *untracked,
    CRITICAL_SECTION *untracked_cs
) {
    int idx = dirc_lookup_find(lk, rel);
    if (idx >= 0) {
        dstats[idx].exists = true;
        dstats[idx].disk_sz = ((uint64_t)ffd->nFileSizeHigh << 32) | (uint64_t)ffd->nFileSizeLow;
        uint64_t ticks = ((uint64_t)ffd->ftLastWriteTime.dwHighDateTime << 32) |
                         (uint64_t)ffd->ftLastWriteTime.dwLowDateTime;
        if (ticks >= 116444736000000000ULL) {
            uint64_t u100 = ticks - 116444736000000000ULL;
            dstats[idx].disk_ms = (uint32_t)(u100 / 10000000ULL);
            dstats[idx].disk_mns = (uint32_t)((u100 % 10000000ULL) * 100ULL);
        }
    } else if (!is_ignored_rel(ig, rel, name, false)) {
        if (untracked_cs) EnterCriticalSection(untracked_cs);
        cd_str_vec_push(untracked, rel);
        if (untracked_cs) LeaveCriticalSection(untracked_cs);
    }
}

static void walk_win32_subtree(
    const dirc_lookup_t *lk,
    dirc_disk_stat_t *dstats,
    const ignore_list_t *ig,
    cd_str_vec_t *untracked,
    CRITICAL_SECTION *untracked_cs,
    const char *abs_dir,
    const char *rel_prefix
) {
    char pat[640];
    snprintf(pat, sizeof(pat), "%s/*", abs_dir);
    wchar_t wpat[640];
    if (MultiByteToWideChar(CP_UTF8, 0, pat, -1, wpat, 640) <= 0) return;
    WIN32_FIND_DATAW ffd;
    HANDLE hFind = FindFirstFileExW(
        wpat, FindExInfoBasic, &ffd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH
    );
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) continue;
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        char name[260];
        if (WideCharToMultiByte(CP_UTF8, 0, ffd.cFileName, -1, name, (int)sizeof(name), NULL, NULL) <= 0) continue;

        char rel[640];
        if (rel_prefix[0]) snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, name);
        else snprintf(rel, sizeof(rel), "%s", name);

        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (is_ignored_rel(ig, rel, name, true)) continue;
            char sub[640];
            cd_join_path(sub, sizeof(sub), abs_dir, name);
            walk_win32_subtree(lk, dstats, ig, untracked, untracked_cs, sub, rel);
        } else {
            cd_record_win32_file(&ffd, rel, name, lk, dstats, ig, untracked, untracked_cs);
        }
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
}

static void scan_win32_level_dirs(
    const dirc_lookup_t *lk,
    dirc_disk_stat_t *dstats,
    const ignore_list_t *ig,
    cd_str_vec_t *untracked,
    cd_str_vec_t *out_dirs,
    const char *abs_dir,
    const char *rel_prefix
) {
    char pat[640];
    snprintf(pat, sizeof(pat), "%s/*", abs_dir);
    wchar_t wpat[640];
    if (MultiByteToWideChar(CP_UTF8, 0, pat, -1, wpat, 640) <= 0) return;
    WIN32_FIND_DATAW ffd;
    HANDLE hFind = FindFirstFileExW(
        wpat, FindExInfoBasic, &ffd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH
    );
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) continue;
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        char name[260];
        if (WideCharToMultiByte(CP_UTF8, 0, ffd.cFileName, -1, name, (int)sizeof(name), NULL, NULL) <= 0) continue;

        char rel[640];
        if (rel_prefix[0]) snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, name);
        else snprintf(rel, sizeof(rel), "%s", name);

        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (!is_ignored_rel(ig, rel, name, true)) {
                cd_str_vec_push(out_dirs, rel);
            }
        } else {
            cd_record_win32_file(&ffd, rel, name, lk, dstats, ig, untracked, NULL);
        }
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
}

typedef struct {
    const char *repo_root;
    const dirc_lookup_t *lk;
    dirc_disk_stat_t *dstats;
    const ignore_list_t *ig;
    const cd_str_vec_t *work_dirs;
    cd_str_vec_t *untracked;
    CRITICAL_SECTION untracked_cs;
    volatile LONG next_idx;
} win32_walk_pool_t;

static DWORD WINAPI win32_walk_worker(LPVOID param) {
    win32_walk_pool_t *pool = (win32_walk_pool_t *)param;
    for (;;) {
        LONG k = InterlockedIncrement(&pool->next_idx) - 1;
        if (k < 0 || (size_t)k >= pool->work_dirs->count) break;
        const char *rel_dir = pool->work_dirs->items[(size_t)k];
        char abs_dir[640];
        cd_join_path(abs_dir, sizeof(abs_dir), pool->repo_root, rel_dir);
        walk_win32_subtree(pool->lk, pool->dstats, pool->ig, pool->untracked, &pool->untracked_cs, abs_dir, rel_dir);
    }
    return 0;
}
#endif

static void walk_workspace_and_stat(
    lci_arena_t *a,
    const lci_project_t *proj,
    lci_delta_t *out,
    change_vec_t *cv,
    const dirc_lookup_t *lk,
    dirc_disk_stat_t *dstats,
    const ignore_list_t *ig,
    uint32_t entry_count,
    const char *abs_dir,
    const char *rel_prefix
) {
#ifdef _WIN32
    cd_str_vec_t untracked = { NULL, 0, 0 };
    if (entry_count < 128u || rel_prefix[0] != '\0') {
        walk_win32_subtree(lk, dstats, ig, &untracked, NULL, abs_dir, rel_prefix);
    } else {
        cd_str_vec_t lvl1 = { NULL, 0, 0 };
        scan_win32_level_dirs(lk, dstats, ig, &untracked, &lvl1, abs_dir, "");
        cd_str_vec_t work = { NULL, 0, 0 };
        if (lvl1.count >= 12u) {
            work = lvl1;
            memset(&lvl1, 0, sizeof(lvl1));
        } else {
            for (size_t i = 0; i < lvl1.count; i++) {
                char sub[640];
                cd_join_path(sub, sizeof(sub), abs_dir, lvl1.items[i]);
                scan_win32_level_dirs(lk, dstats, ig, &untracked, &work, sub, lvl1.items[i]);
            }
            cd_str_vec_free(&lvl1);
        }

        if (work.count < 4u) {
            for (size_t i = 0; i < work.count; i++) {
                char sub[640];
                cd_join_path(sub, sizeof(sub), abs_dir, work.items[i]);
                walk_win32_subtree(lk, dstats, ig, &untracked, NULL, sub, work.items[i]);
            }
        } else {
            win32_walk_pool_t pool;
            memset(&pool, 0, sizeof(pool));
            pool.repo_root = abs_dir;
            pool.lk = lk;
            pool.dstats = dstats;
            pool.ig = ig;
            pool.work_dirs = &work;
            pool.untracked = &untracked;
            pool.next_idx = 0;
            InitializeCriticalSection(&pool.untracked_cs);

            size_t n_threads = work.count < 12u ? work.count : 12u;
            HANDLE threads[12];
            size_t spawned = 0;
            for (size_t t = 0; t < n_threads; t++) {
                HANDLE h = CreateThread(NULL, 0, win32_walk_worker, &pool, 0, NULL);
                if (h != NULL) {
                    threads[spawned++] = h;
                }
            }
            if (spawned == 0) {
                win32_walk_worker(&pool);
            } else {
                WaitForMultipleObjects((DWORD)spawned, threads, TRUE, INFINITE);
                for (size_t t = 0; t < spawned; t++) CloseHandle(threads[t]);
            }
            DeleteCriticalSection(&pool.untracked_cs);
        }
        cd_str_vec_free(&work);
    }
    for (size_t i = 0; i < untracked.count; i++) {
        add_change(a, cv, proj, out, untracked.items[i], NULL, "untracked", "added", NULL);
    }
    cd_str_vec_free(&untracked);
#else
    (void)entry_count;
    DIR *dp = opendir(abs_dir);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char rel[640];
        if (rel_prefix[0]) snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, de->d_name);
        else snprintf(rel, sizeof(rel), "%s", de->d_name);
        char sub[640];
        cd_join_path(sub, sizeof(sub), abs_dir, de->d_name);
        struct stat st;
        if (lstat(sub, &st) != 0) continue;
        bool is_dir = S_ISDIR(st.st_mode);
        if (is_dir) {
            if (is_ignored_rel(ig, rel, de->d_name, true)) continue;
            walk_workspace_and_stat(a, proj, out, cv, lk, dstats, ig, entry_count, sub, rel);
        } else if (S_ISREG(st.st_mode)) {
            int idx = dirc_lookup_find(lk, rel);
            if (idx >= 0) {
                dstats[idx].exists = true;
                dstats[idx].disk_sz = (uint64_t)st.st_size;
                dstats[idx].disk_ms = (uint32_t)st.st_mtime;
#ifdef __APPLE__
                dstats[idx].disk_mns = (uint32_t)st.st_mtimespec.tv_nsec;
#else
                dstats[idx].disk_mns = (uint32_t)st.st_mtim.tv_nsec;
#endif
            } else if (!is_ignored_rel(ig, rel, de->d_name, false)) {
                add_change(a, cv, proj, out, rel, NULL, "untracked", "added", NULL);
            }
        }
    }
    closedir(dp);
#endif
}

static bool scan_native_dirc(lci_arena_t *a, lci_arena_t *scratch, const lci_project_t *proj, lci_delta_t *out, change_vec_t *cv) {
    char idx_path[600];
    cd_join_path(idx_path, sizeof(idx_path), proj->git_dir, "index");

    size_t data_len = 0;
    const uint8_t *data = (const uint8_t *)lci_read_file_arena(scratch, idx_path, &data_len);
    if (!data || data_len < 32u) return false;

    uint32_t magic = read_be32(data);
    uint32_t version = read_be32(data + 4);
    uint32_t entry_count = read_be32(data + 8);
    if (magic != 0x44495243u || (version != 2u && version != 3u)) {
        return false;
    }

    dirc_entry_t *entries = (dirc_entry_t *)calloc(entry_count > 0 ? entry_count : 1u, sizeof(dirc_entry_t));
    if (!entries) exit(3);

    size_t pos = 12u;
    size_t limit = data_len - 20u;
    bool parse_ok = true;

    for (uint32_t i = 0; i < entry_count; i++) {
        size_t entry_start = pos;
        if (pos + 62u > limit) {
            parse_ok = false;
            break;
        }
        dirc_entry_t *e = &entries[i];
        e->mtime_s   = read_be32(data + pos + 8);
        e->mtime_ns  = read_be32(data + pos + 12);
        e->file_size = read_be32(data + pos + 36);
        e->sha1 = data + pos + 40;
        uint16_t flags = read_be16(data + pos + 60);
        uint16_t stage = (uint16_t)((flags >> 12) & 0x3u);
        if (stage != 0) {
            parse_ok = false;
            break;
        }
        pos += 62u;
        if (version >= 3u && (flags & 0x4000u)) {
            if (pos + 2u > limit) {
                parse_ok = false;
                break;
            }
            uint16_t ext_flags = read_be16(data + pos);
            if (ext_flags & 0x6000u) {
                parse_ok = false;
                break;
            }
            pos += 2u;
        }
        const uint8_t *nul = (const uint8_t *)memchr(data + pos, '\0', limit - pos);
        if (!nul) {
            parse_ok = false;
            break;
        }
        e->path = (const char *)(data + pos);
        size_t raw_len = (size_t)((nul - (data + entry_start)) + 1);
        size_t padded_len = (raw_len + 7u) & ~(size_t)7u;
        pos = entry_start + padded_len;
        if (pos > limit) {
            parse_ok = false;
            break;
        }
    }

    if (!parse_ok) {
        free(entries);
        return false;
    }

    /* Skip remaining index extensions */
    while (pos + 8u <= limit) {
        uint32_t ext_sz = read_be32(data + pos + 4);
        pos += 8u;
        if (pos + ext_sz > limit) break;
        pos += ext_sz;
    }

    char dcache_path[600];
    cd_join_path(dcache_path, sizeof(dcache_path), proj->state_local_dir, "index/digest_cache.tsv");
    digest_map_t dm;
    memset(&dm, 0, sizeof(dm));

    /* Peek 80-byte header only so we do not hold both lookup tables in RAM during parallel walk.
     * When no verified clean HEAD baseline exists yet, query staged delta directly against HEAD
     * via `git diff-index --cached HEAD` so staged changes can never be missed or conflated with HEAD. */
    bool has_clean_head_dcache = peek_digest_cache_matches_head(dcache_path, out->head_sha);
    bool staged_resolved_via_diff_index = false;
    if (!has_clean_head_dcache) {
        if (parse_git_diff_index_cached(a, proj, out, cv)) {
            staged_resolved_via_diff_index = true;
        } else {
            free(entries);
            return false;
        }
    }

    /* Build fast path hash table for index entries */
    size_t bcap = 16u;
    while (bcap < (size_t)entry_count * 2u + 8u) bcap *= 2u;
    size_t *buckets = (size_t *)malloc(bcap * sizeof(size_t));
    if (!buckets) exit(3);
    for (size_t i = 0; i < bcap; i++) buckets[i] = SIZE_MAX;

    uint64_t mask = (uint64_t)(bcap - 1u);
    for (uint32_t i = 0; i < entry_count; i++) {
        size_t slot = (size_t)(fnv1a_hash(entries[i].path) & mask);
        while (buckets[slot] != SIZE_MAX) {
            slot = (slot + 1u) & (size_t)mask;
        }
        buckets[slot] = i;
    }
    dirc_lookup_t lk = { buckets, bcap, entries };

    /* Parallel subtree workspace walk */
    dirc_disk_stat_t *dstats = (dirc_disk_stat_t *)calloc(entry_count > 0 ? entry_count : 1u, sizeof(dirc_disk_stat_t));
    if (!dstats) exit(3);
    ignore_list_t ig;
    load_gitignore_basic(proj->repo_root, &ig);
    walk_workspace_and_stat(a, proj, out, cv, &lk, dstats, &ig, entry_count, proj->repo_root, "");
    free_ignore_list(&ig);
    free(buckets);
    if (has_clean_head_dcache) {
        load_digest_cache(scratch, dcache_path, out->head_sha, &dm);
    }

    bool cache_dirty = (!dm.valid_for_head) || (dm.count != (size_t)entry_count);

    for (uint32_t i = 0; i < entry_count; i++) {
        dirc_entry_t *e = &entries[i];
        dirc_disk_stat_t *ds = &dstats[i];
        digest_entry_t *de = dm.valid_for_head ? digest_map_find(&dm, e->path) : NULL;
        char index_hex[41] = {0};
        ds->base_sha1 = NULL;
        ds->rec_sha256 = (de && de->sha256 && de->sha256[0]) ? de->sha256 : "-";

        if (dm.valid_for_head) {
            if (!de) {
                add_change(a, cv, proj, out, e->path, NULL, "staged", "added", NULL);
                cache_dirty = true;
            } else {
                de->seen_in_index = true;
                ds->base_sha1 = de->git_sha1;
                sha1_to_hex(e->sha1, index_hex);
                if (strcmp(de->git_sha1, index_hex) != 0) {
                    add_change(a, cv, proj, out, e->path, NULL, "staged", "modified", NULL);
                }
            }
        }

        if (!ds->exists) {
            add_change(a, cv, proj, out, e->path, NULL, "unstaged", "deleted", NULL);
            continue;
        }

        bool is_root_crit = (strcmp(e->path, "lci.json") == 0) || matches_global_invalidate(proj, e->path);
        bool is_meta_crit = is_always_hash_file(e->path) ||
                            is_declared_module_lockfile(proj, e->path) ||
                            is_declared_module_buildfile(proj, e->path);
        bool need_hash = is_root_crit || is_meta_crit ||
                         (ds->disk_sz != (uint64_t)e->file_size) ||
                         (ds->disk_ms != e->mtime_s) ||
                         (e->mtime_ns != 0 && ds->disk_mns != e->mtime_ns) ||
                         (e->mtime_s == 0);

        char cur_sha256[65] = {0};
        if (need_hash) {
            if (!index_hex[0]) sha1_to_hex(e->sha1, index_hex);
            char abs_p[640];
            cd_join_path(abs_p, sizeof(abs_p), proj->repo_root, e->path);
            uint8_t disk_sha1[20];
            char lf_sha1_pre[41] = {0};
            bool has_lf_pre = false;
            if (hash_file_git_sha1_and_sha256_ex(abs_p, ds->disk_sz, disk_sha1, lf_sha1_pre, &has_lf_pre, cur_sha256)) {
                bool matches_index_sha1 = (memcmp(disk_sha1, e->sha1, 20) == 0);
                bool matches_cache_sha256 = (de && strcmp(de->git_sha1, index_hex) == 0 &&
                                             de->sha256[0] && de->sha256[0] != '-' &&
                                             strcmp(de->sha256, cur_sha256) == 0);
                if (!matches_index_sha1 && !matches_cache_sha256) {
                    if (has_lf_pre) {
                        if (strcmp(lf_sha1_pre, index_hex) == 0) {
                            matches_index_sha1 = true;
                        }
                    } else if (ds->disk_sz > 4194304ULL) {
                        char lf_sha1_hex[41] = {0};
                        if (hash_file_git_lf_sha1_hex(abs_p, lf_sha1_hex) &&
                            strcmp(lf_sha1_hex, index_hex) == 0) {
                            matches_index_sha1 = true;
                        }
                    }
                }
                if (!matches_index_sha1 && !matches_cache_sha256) {
                    add_change(a, cv, proj, out, e->path, NULL, "unstaged", "modified", cur_sha256);
                } else {
                    if (!de || !de->sha256 || strcmp(de->sha256, cur_sha256) != 0) {
                        cache_dirty = true;
                    }
                    ds->rec_sha256 = lci_arena_strdup(scratch, cur_sha256);
                }
            } else {
                add_change(a, cv, proj, out, e->path, NULL, "unstaged", "modified", NULL);
            }
        }
    }

    if (dm.valid_for_head) {
        for (size_t i = 0; i < dm.count; i++) {
            if (!dm.entries[i].seen_in_index) {
                add_change(a, cv, proj, out, dm.entries[i].path, NULL, "staged", "deleted", NULL);
                cache_dirty = true;
            }
        }
    }

    (void)staged_resolved_via_diff_index;
    /* NEVER persist digest_cache.tsv while any staged delta exists, preserving the pure HEAD baseline */
    if (cache_dirty && out->staged_count == 0) {
        lci_buf_t new_cache;
        lci_buf_init(&new_cache, (size_t)entry_count * 96u + 128u);
        if (out->head_sha[0]) {
            lci_buf_append_fmt(&new_cache, "# head %s\n", out->head_sha);
        }
        for (uint32_t i = 0; i < entry_count; i++) {
            if (!dstats[i].exists) continue;
            char index_hex[41];
            if (!dstats[i].base_sha1) sha1_to_hex(entries[i].sha1, index_hex);
            lci_buf_append_fmt(&new_cache, "%s\t%u\t%s\t%s\n",
                               entries[i].path, entries[i].file_size,
                               dstats[i].base_sha1 ? dstats[i].base_sha1 : index_hex,
                               dstats[i].rec_sha256);
        }
        (void)lci_atomic_write_file_ex(dcache_path, new_cache.data, new_cache.len, false);
        lci_buf_free(&new_cache);
    }

    out->total_files_indexed = entry_count;
    out->used_native_index_fastpath = true;

    free(dstats);
    free_digest_map(&dm);
    free(entries);
    return true;
}

static bool try_native_dirc_fastpath(lci_arena_t *a, const lci_project_t *proj, lci_delta_t *out, change_vec_t *cv) {
    /* add_change copies the retained delta into a. Release the index and
       digest file before journal loading, including on the fallback path. */
    lci_arena_t scratch;
    lci_arena_init(&scratch, 65536u);
    bool ok = scan_native_dirc(a, &scratch, proj, out, cv);
    lci_arena_destroy(&scratch);
    return ok;
}

/* =========================================================================
 * 7. Non-Git Repository Fallback (mtime + SHA-256 against digest_cache.tsv)
 * ========================================================================= */

static void walk_nongit_files(
    lci_arena_t *a,
    const lci_project_t *proj,
    lci_delta_t *out,
    change_vec_t *cv,
    digest_map_t *dm,
    lci_buf_t *new_cache,
    const char *abs_dir,
    const char *rel_prefix
) {
#ifdef _WIN32
    char pat[640];
    snprintf(pat, sizeof(pat), "%s/*", abs_dir);
    wchar_t wpat[640];
    if (MultiByteToWideChar(CP_UTF8, 0, pat, -1, wpat, 640) <= 0) return;
    WIN32_FIND_DATAW ffd;
    HANDLE hFind = FindFirstFileW(wpat, &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) continue;
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        char name[260];
        if (WideCharToMultiByte(CP_UTF8, 0, ffd.cFileName, -1, name, (int)sizeof(name), NULL, NULL) <= 0) continue;
        if (strcmp(name, ".git") == 0 || strcmp(name, ".lci") == 0 ||
            strcmp(name, "bin") == 0 || strcmp(name, "build") == 0 ||
            strcmp(name, "target") == 0 || strcmp(name, "node_modules") == 0) {
            continue;
        }
        char rel[640];
        if (rel_prefix[0]) snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, name);
        else snprintf(rel, sizeof(rel), "%s", name);
        char sub[640];
        cd_join_path(sub, sizeof(sub), abs_dir, name);
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            walk_nongit_files(a, proj, out, cv, dm, new_cache, sub, rel);
        } else {
            out->total_files_indexed++;
            char hex[65];
            uint64_t fsz = 0;
            if (lci_sha256_file_hex(sub, hex, &fsz)) {
                digest_entry_t *de = digest_map_find(dm, rel);
                if (!de) {
                    if (dm->count > 0) add_change(a, cv, proj, out, rel, NULL, "untracked", "added", hex);
                } else {
                    de->seen_in_index = true;
                    if (strcmp(de->sha256, hex) != 0) {
                        add_change(a, cv, proj, out, rel, NULL, "unstaged", "modified", hex);
                    }
                }
                lci_buf_append_fmt(new_cache, "%s\t%llu\t-\t%s\n", rel, (unsigned long long)fsz, hex);
            }
        }
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
#else
    DIR *dp = opendir(abs_dir);
    if (!dp) return;
    struct dirent *de_dir;
    while ((de_dir = readdir(dp)) != NULL) {
        const char *name = de_dir->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
            strcmp(name, ".git") == 0 || strcmp(name, ".lci") == 0 ||
            strcmp(name, "bin") == 0 || strcmp(name, "build") == 0 ||
            strcmp(name, "target") == 0 || strcmp(name, "node_modules") == 0) {
            continue;
        }
        char rel[640];
        if (rel_prefix[0]) snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, name);
        else snprintf(rel, sizeof(rel), "%s", name);
        char sub[640];
        cd_join_path(sub, sizeof(sub), abs_dir, name);
        struct stat st;
        if (lstat(sub, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            walk_nongit_files(a, proj, out, cv, dm, new_cache, sub, rel);
        } else if (S_ISREG(st.st_mode)) {
            out->total_files_indexed++;
            char hex[65];
            uint64_t fsz = 0;
            if (lci_sha256_file_hex(sub, hex, &fsz)) {
                digest_entry_t *de = digest_map_find(dm, rel);
                if (!de) {
                    if (dm->count > 0) add_change(a, cv, proj, out, rel, NULL, "untracked", "added", hex);
                } else {
                    de->seen_in_index = true;
                    if (strcmp(de->sha256, hex) != 0) {
                        add_change(a, cv, proj, out, rel, NULL, "unstaged", "modified", hex);
                    }
                }
                lci_buf_append_fmt(new_cache, "%s\t%llu\t-\t%s\n", rel, (unsigned long long)fsz, hex);
            }
        }
    }
    closedir(dp);
#endif
}

/* =========================================================================
 * 8. Public API: lci_detect_changes & lci_compute_active_input_snapshot
 * ========================================================================= */

static bool cd_lookup_or_compute_merge_base(const lci_project_t *proj, const char *head_sha, const char *main_sha, char out_mb[65]) {
    out_mb[0] = '\0';
    const char *shared = proj->state_shared_dir[0] ? proj->state_shared_dir : proj->state_local_dir;
    char shallow_path[640];
    cd_join_path(shallow_path, sizeof(shallow_path), proj->git_common_dir[0] ? proj->git_common_dir : proj->git_dir, "shallow");
    bool is_shallow = lci_file_exists(shallow_path);

    char cache_path[640];
    cache_path[0] = '\0';
    if (shared[0] && !is_shallow) {
        cd_join_path(cache_path, sizeof(cache_path), shared, "index/merge_base_cache.tsv");
        FILE *fp = lci_fopen_utf8(cache_path, "rb");
        if (fp) {
            char line[256];
            while (fgets(line, (int)sizeof(line), fp)) {
                char *nl = strpbrk(line, "\r\n");
                if (nl) *nl = '\0';
                char *t1 = strchr(line, '\t');
                char *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
                if (t1 && t2) {
                    *t1 = '\0';
                    *t2 = '\0';
                    const char *ch = line;
                    const char *cm = t1 + 1;
                    const char *cmb = t2 + 1;
                    if (strcmp(ch, head_sha) == 0 && strcmp(cm, main_sha) == 0 && strlen(cmb) >= 40u) {
                        snprintf(out_mb, 65u, "%s", cmb);
                        fclose(fp);
                        return true;
                    }
                }
            }
            fclose(fp);
        }
    }

    const char *args[3] = { "merge-base", head_sha, main_sha };
    lci_buf_t mb;
    bool ok = run_git_argv_capture(proj->repo_root, args, 3u, &mb);
    if (ok && mb.len >= 40u) {
        size_t copy_n = mb.len < 64u ? mb.len : 64u;
        while (copy_n > 0 && (mb.data[copy_n - 1u] == '\n' || mb.data[copy_n - 1u] == '\r' || mb.data[copy_n - 1u] == ' ')) {
            copy_n--;
        }
        memcpy(out_mb, mb.data, copy_n);
        out_mb[copy_n] = '\0';
        lci_buf_free(&mb);

        if (cache_path[0] && strlen(out_mb) >= 40u) {
            lci_buf_t cb;
            lci_buf_init(&cb, 2048u);
            lci_buf_append_fmt(&cb, "%s\t%s\t%s\n", head_sha, main_sha, out_mb);
            FILE *fp = lci_fopen_utf8(cache_path, "rb");
            if (fp) {
                char line[256];
                int kept = 0;
                while (kept < 31 && fgets(line, (int)sizeof(line), fp)) {
                    size_t ll = strlen(line);
                    if (ll > 0) {
                        lci_buf_append_bytes(&cb, line, ll);
                        if (line[ll - 1u] != '\n') lci_buf_append_char(&cb, '\n');
                        kept++;
                    }
                }
                fclose(fp);
            }
            (void)lci_atomic_write_file_ex(cache_path, cb.data, cb.len, false);
            lci_buf_free(&cb);
        }
        return true;
    }
    lci_buf_free(&mb);
    return false;
}

bool lci_detect_changes(lci_arena_t *a, lci_project_t *proj, const char *base_ref, const char *range_ref, lci_delta_t *out) {
    if (!a || !proj || !out) return false;
    memset(out, 0, sizeof(*out));

    if (range_ref && range_ref[0]) {
        snprintf(out->base_ref, sizeof(out->base_ref), "%s", range_ref);
    } else if (base_ref && base_ref[0]) {
        snprintf(out->base_ref, sizeof(out->base_ref), "%s", base_ref);
    } else {
        snprintf(out->base_ref, sizeof(out->base_ref), "HEAD");
    }

    read_head_and_main_refs(proj, base_ref, out);

    if (proj->has_git && out->head_sha[0] && out->main_sha[0] && strcmp(out->head_sha, out->main_sha) != 0) {
        if (cd_lookup_or_compute_merge_base(proj, out->head_sha, out->main_sha, out->merge_base_sha)) {
            if (strcmp(out->merge_base_sha, out->main_sha) != 0) {
                out->merge_base_drift = true;
            }
        }
    }

    out->env_or_toolchain_changed = check_env_inputs_changed(proj, false);

    change_vec_t cv = { NULL, 0, 0 };

    if (proj->has_git) {
        bool has_explicit_ref = (range_ref && range_ref[0]) ||
                                (base_ref && base_ref[0] && strcmp(base_ref, "HEAD") != 0);
        if (has_explicit_ref) {
            const char *arg = (range_ref && range_ref[0]) ? range_ref : base_ref;
            parse_git_diff_range(a, proj, arg, out, &cv);
            if (!try_native_dirc_fastpath(a, proj, out, &cv)) {
                parse_git_status_porcelain(a, proj, out, &cv);
            }
        } else {
            if (!try_native_dirc_fastpath(a, proj, out, &cv)) {
                parse_git_status_porcelain(a, proj, out, &cv);
            }
        }
    } else {
        char dcache_path[600];
        cd_join_path(dcache_path, sizeof(dcache_path), proj->state_local_dir, "index/digest_cache.tsv");
        digest_map_t dm;
        load_digest_cache(a, dcache_path, "", &dm);
        lci_buf_t new_cache;
        lci_buf_init(&new_cache, 2048u);
        walk_nongit_files(a, proj, out, &cv, &dm, &new_cache, proj->repo_root, "");
        if (dm.count > 0) {
            for (size_t i = 0; i < dm.count; i++) {
                if (!dm.entries[i].seen_in_index) {
                    add_change(a, &cv, proj, out, dm.entries[i].path, NULL, "unstaged", "deleted", NULL);
                }
            }
        }
        /* Do NOT overwrite digest_cache.tsv on read-only inspect/plan/explain! */
        lci_buf_free(&new_cache);
        free_digest_map(&dm);
    }

    if (cv.count > 0) {
        out->changes = (lci_file_change_t *)lci_arena_alloc(a, cv.count * sizeof(lci_file_change_t));
        memcpy(out->changes, cv.items, cv.count * sizeof(lci_file_change_t));
        out->change_count = cv.count;
    }
    free(cv.items);

    lci_compute_active_input_snapshot(a, proj, out, NULL, out->pre_run_snapshot_sha256);
    return true;
}

void lci_commit_change_baseline(const lci_project_t *proj) {
    if (!proj) return;
    (void)check_env_inputs_changed(proj, true);
    if (!proj->has_git) {
        lci_arena_t ta;
        lci_arena_init(&ta, 32768u);
        char dcache_path[600];
        cd_join_path(dcache_path, sizeof(dcache_path), proj->state_local_dir, "index/digest_cache.tsv");
        digest_map_t dm;
        memset(&dm, 0, sizeof(dm));
        lci_delta_t dummy;
        memset(&dummy, 0, sizeof(dummy));
        change_vec_t cv = { NULL, 0, 0 };
        lci_buf_t new_cache;
        lci_buf_init(&new_cache, 2048u);
        walk_nongit_files(&ta, proj, &dummy, &cv, &dm, &new_cache, proj->repo_root, "");
        (void)lci_atomic_write_file(dcache_path, new_cache.data, new_cache.len);
        lci_buf_free(&new_cache);
        free(cv.items);
        lci_arena_destroy(&ta);
    }
}

static void hash_file_into_ctx(lci_sha256_ctx_t *ctx, const char *label, const char *abs_path) {
    lci_sha256_update(ctx, label, strlen(label) + 1u);
    char hex[65];
    if (lci_sha256_file_hex(abs_path, hex, NULL)) {
        lci_sha256_update(ctx, hex, 64u);
    } else {
        lci_sha256_update(ctx, "MISSING", 7u);
    }
}

void lci_compute_active_input_snapshot_ex(
    lci_arena_t *a,
    const lci_host_info_t *host,
    lci_project_t *proj,
    const lci_delta_t *delta,
    const bool *active_modules,
    bool force_disk_rehash,
    char out_sha256[65]
) {
    (void)a;
    if (!out_sha256) return;
    lci_sha256_ctx_t ctx;
    lci_sha256_init(&ctx);

    if (proj && proj->config_path[0]) {
        hash_file_into_ctx(&ctx, "lci.json", proj->config_path);
    }

    if (proj && delta) {
        for (size_t i = 0; i < delta->change_count; i++) {
            const lci_file_change_t *fc = &delta->changes[i];
            if (!fc->path) continue;
            if (active_modules == NULL && !force_disk_rehash) {
                /* Reuse content_sha256 just computed milliseconds earlier in add_change */
                lci_sha256_update(&ctx, fc->path, strlen(fc->path) + 1u);
                if (fc->content_sha256[0] != '\0') {
                    lci_sha256_update(&ctx, fc->content_sha256, 64u);
                } else {
                    lci_sha256_update(&ctx, "MISSING", 7u);
                }
            } else {
                char abs_p[1024];
                cd_join_path(abs_p, sizeof(abs_p), proj->repo_root, fc->path);
                hash_file_into_ctx(&ctx, fc->path, abs_p);
            }
        }
    }

    if (proj && active_modules && proj->module_count > 0) {
        /* Hash active modules' declared lockfiles and build_files:
         * - Skip files already located inside mod->path (already covered by full-byte tree_sha256!).
         * - Deduplicate shared root lockfiles/build_files across modules so each external file is opened at most once! */
        const char *seen_ext[256];
        size_t seen_cnt = 0;
        for (size_t m = 0; m < proj->module_count; m++) {
            if (!active_modules[m]) continue;
            const lci_module_t *mod = &proj->modules[m];
            size_t mlen = mod->path ? strlen(mod->path) : 0;
            while (mlen > 0 && (mod->path[mlen - 1] == '/' || mod->path[mlen - 1] == '\\')) mlen--;
            bool mod_is_root = (mlen == 0 || (mlen == 1 && mod->path[0] == '.'));

            for (int pass = 0; pass < 2; pass++) {
                const char **flist = (pass == 0) ? mod->lockfiles : mod->build_files;
                size_t fcnt = (pass == 0) ? mod->lockfile_count : mod->build_file_count;
                for (size_t k = 0; k < fcnt; k++) {
                    const char *rel = flist[k];
                    if (!rel || !rel[0]) continue;
                    /* Check if rel is inside mod->path (already hashed in tree_sha256) */
                    if (!mod_is_root && strncmp(rel, mod->path, mlen) == 0 &&
                        (rel[mlen] == '/' || rel[mlen] == '\\')) {
                        continue;
                    }
                    bool dup = false;
                    for (size_t s = 0; s < seen_cnt; s++) {
                        if (strcmp(seen_ext[s], rel) == 0) { dup = true; break; }
                    }
                    if (dup) continue;
                    if (seen_cnt < 256u) seen_ext[seen_cnt++] = rel;
                    char abs_f[1024];
                    cd_join_path(abs_f, sizeof(abs_f), proj->repo_root, rel);
                    hash_file_into_ctx(&ctx, rel, abs_f);
                }
            }
        }

        if (force_disk_rehash) {
            char (*fresh)[65] = (char (*)[65])malloc(proj->module_count * sizeof(*fresh));
            if (fresh) {
                lci_project_compute_module_hashes_fresh_parallel(host, proj, active_modules, fresh);
                for (size_t m = 0; m < proj->module_count; m++) {
                    if (!active_modules[m]) continue;
                    const lci_module_t *mod = &proj->modules[m];
                    lci_sha256_update(&ctx, mod->id, strlen(mod->id) + 1u);
                    lci_sha256_update(&ctx, fresh[m], 64u);
                }
                free(fresh);
            }
        } else {
            lci_project_compute_module_hashes_parallel(host, proj, active_modules);
            for (size_t m = 0; m < proj->module_count; m++) {
                if (!active_modules[m]) continue;
                const lci_module_t *mod = &proj->modules[m];
                lci_sha256_update(&ctx, mod->id, strlen(mod->id) + 1u);
                lci_sha256_update(&ctx, mod->tree_sha256, 64u);
            }
        }
    }

    uint8_t dig[32];
    lci_sha256_final(&ctx, dig);
    lci_sha256_to_hex(dig, out_sha256);
}

void lci_compute_active_input_snapshot(
    lci_arena_t *a,
    const lci_project_t *proj,
    const lci_delta_t *delta,
    const bool *active_modules,
    char out_sha256[65]
) {
    /* Legacy const wrapper: when active_modules != NULL, force fresh disk read */
    lci_compute_active_input_snapshot_ex(a, NULL, (lci_project_t *)proj, delta, active_modules, active_modules != NULL, out_sha256);
}
