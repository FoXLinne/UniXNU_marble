#!/usr/bin/env python3
"""Interleave the actual ADSP and SLPI readers, verify every copied byte."""
import subprocess
import sys
import tempfile
from pathlib import Path

pkg = Path(__file__).resolve().parents[2] / 'package'
with tempfile.TemporaryDirectory(prefix='marble-mdt-') as tmp:
    tmp = Path(tmp)
    source = tmp / 'readers.cpp'
    source.write_text(r'''
#include "MarbleDspImage.h"
#include <cassert>
#include <fstream>
#include <vector>
using Bytes = std::vector<uint8_t>;
Bytes load(const char *path) {
    std::ifstream f(path, std::ios::binary);
    assert(f);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}
void verify(MarbleDspImage &image, const Bytes &bytes) {
    auto &mdt = image.mdt;
    Bytes meta(qcom_mdt_metadata_size(&mdt));
    assert(!image.metadata(meta.data(), meta.size()));
    const auto &hash = mdt.segment[mdt.hash];
    assert(meta.size() == mdt.header_size + hash.file_size);
    assert(!memcmp(meta.data(), bytes.data(), mdt.header_size));
    assert(!memcmp(meta.data() + mdt.header_size, bytes.data() + hash.file_offset, hash.file_size));
    uint8_t chunk[8192];
    unsigned loads = 0;
    for (unsigned i = 0; i < mdt.count; ++i) {
        const auto &s = mdt.segment[i];
        if (!s.load) continue;
        ++loads;
        for (size_t at = 0; at < s.file_size; at += sizeof chunk) {
            size_t n = std::min<size_t>(sizeof chunk, s.file_size - at);
            assert(!image.segment(s, at, chunk, n));
            assert(!memcmp(chunk, bytes.data()+s.file_offset+at, n));
        }
        assert(image.segment(s, s.file_size, chunk, 1));
    }
    assert(loads && image.read(&image, UINT64_MAX, chunk, 1));
    printf("PASS metadata, %u load segments, bounds (%zu bytes)\n", loads, bytes.size());
}
int main(int argc, char **argv) {
    assert(argc == 3);
    Bytes adsp = load(argv[1]), slpi = load(argv[2]);
    assert(adsp != slpi);
    MarbleDspImage a = {}, s = {};
    assert(!a.open(adsp.data(), adsp.size()) && !s.open(slpi.data(), slpi.size()));
    verify(s, slpi);
    verify(a, adsp);
}
''')
    flags = ['-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', pkg]
    subprocess.run(['xcrun', 'clang', *flags, '-c', pkg/'QcomMdt.c', '-o', tmp/'mdt.o'], check=True)
    subprocess.run(['xcrun', 'clang++', '-std=c++17', *flags, source, tmp/'mdt.o', '-o', tmp/'readers'], check=True)
    subprocess.run([tmp/'readers', *sys.argv[1:]], check=True)
