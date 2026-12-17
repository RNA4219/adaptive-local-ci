#include "codec.h"
#include <stdio.h>

int codec_checksum(const char *s) {
    unsigned int h = 2166136261u;
    if (!s) return 0;
    while (*s) {
        h ^= (unsigned char)(*s++);
        h *= 16777619u;
    }
    return (int)(h & 0x7fffffffu);
}

int codec_encode_frame(const char *tag, int value, char *out, int out_cap) {
    if (!tag || !out || out_cap <= 0) return -1;
    int crc = codec_checksum(tag) ^ value;
    int n = snprintf(out, (size_t)out_cap,
                     "{\"abi\":%d,\"tag\":\"%s\",\"value\":%d,\"crc\":%d}",
                     CODEC_ABI_VERSION, tag, value, crc);
    if (n < 0 || n >= out_cap) return -1;
    return n;
}
