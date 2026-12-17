#include "codec.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    const char *tag = (argc > 1) ? argv[1] : "default";
    int value = (argc > 2) ? atoi(argv[2]) : 0;
    char buf[256];
    if (codec_encode_frame(tag, value, buf, (int)sizeof(buf)) < 0) {
        fprintf(stderr, "encode error\n");
        return 1;
    }
    printf("%s\n", buf);
    return 0;
}
