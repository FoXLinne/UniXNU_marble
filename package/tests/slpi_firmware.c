/* Validate a local stock image using the exact placement helpers used by the driver. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "QcomMdt.h"
static int readbytes(void *ctx, uint64_t pos, void *to, size_t len) {
    FILE *file = ctx;
    return fseek(file, (long)pos, SEEK_SET) || fread(to, 1, len, file) != len;
}
int main(int argc, char **argv) {
    assert(argc == 3);
    FILE *file = fopen(argv[1], "rb"), *metadata = fopen(argv[2], "rb");
    assert(file && metadata && !fseek(file, 0, SEEK_END));
    long length = ftell(file);
    QcomMdtImage m = {0};
    assert(length > 0 && qcom_mdt_parse(&m, length, readbytes, file)==0);
    assert(m.relocatable && m.min_address == 0x88000000 && m.max_address == 0x89900000);
    assert(qcom_mdt_span(&m)==0x1900000);
    uint64_t n = qcom_mdt_metadata_size(&m);
    assert(n && n < 65536);
    uint8_t *buf = malloc(n), *stock = malloc(n);
    assert(buf && stock && !qcom_mdt_metadata(&m, readbytes, file, buf, n));
    assert(fread(stock,1,n,metadata)==n && fgetc(metadata)==EOF && !memcmp(buf,stock,n));
    free(buf); free(stock);
    unsigned placed=0;
    for (unsigned i=0; i<m.count; ++i) {
        if (!m.segment[i].load) continue;
        uint64_t at;
        assert(!qcom_mdt_place(&m, i, 0x88000000, 0x1900000, &at));
        assert(at+0x88000000 == m.segment[i].address);
        assert(qcom_mdt_place(&m, i, 0x88000000, at+m.segment[i].memory_size-1, &at)==QcomMdtOutside);
        placed++;
    }
    assert(placed);
    printf("PASS SLPI stock metadata comparison, %u segment placements and end bounds\n", placed);
    fclose(metadata); fclose(file); return 0;
}
