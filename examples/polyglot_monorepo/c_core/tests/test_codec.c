#include "codec.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    char buf[256];
    int n = codec_encode_frame("build", 42, buf, (int)sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "\"abi\":1") != NULL);
    assert(strstr(buf, "\"tag\":\"build\"") != NULL);
    assert(strstr(buf, "\"value\":42") != NULL);
    assert(codec_checksum("abc") == codec_checksum("abc"));
    assert(codec_checksum("abc") != codec_checksum("abd"));
    printf("PASS: c_core codec tests\n");
    return 0;
}
