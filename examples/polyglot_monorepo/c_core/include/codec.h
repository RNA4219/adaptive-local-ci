#ifndef LCI_CODEC_H
#define LCI_CODEC_H

#define CODEC_ABI_VERSION 1
#define CODEC_MAGIC 0x4C434931u

int codec_checksum(const char *s);
int codec_encode_frame(const char *tag, int value, char *out, int out_cap);

#endif
