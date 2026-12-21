#!/usr/bin/env python3
"""Host-only checks for the marble SSC wire layer. No device access or flashing."""
from pathlib import Path
import subprocess, tempfile

ROOT = Path(__file__).resolve().parents[2]
PKG = ROOT / "package"

HARNESS = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "MarbleSsc.h"
int main(void) {
  unsigned char q[512];
  int n = marble_ssc_encode_suid_lookup("accelerometer", 7, q, sizeof q);
  assert(n > 7 && q[0] == 0 && q[1] == 7 && q[3] == 0x20);
  MarbleSscQmi m; assert(!marble_ssc_parse_qmi(q, (size_t)n, &m)); assert(m.message == 0x20 && m.transaction == 7);
  uint16_t tl = 0; const unsigned char *v = marble_ssc_qmi_tlv(&m, 1, &tl); assert(v && tl > 20);
  MarbleSscSuid s = { 0x1122334455667788ULL, 0x8877665544332211ULL };
  n = marble_ssc_encode_attr_request(s, 8, q, sizeof q); assert(n > 7); assert(!marble_ssc_parse_qmi(q, (size_t)n, &m));
  unsigned char ev[] = { 0x0a, 0x08, 'a','c','c','e','l','e','r','o', 0x12, 0x12, 0x09, 0x88,0x77,0x66,0x55,0x44,0x33,0x22,0x11, 0x11,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88 };
  MarbleSscSuidEvent se; assert(!marble_ssc_decode_suid_event(ev, sizeof ev, &se)); assert(se.count == 1 && se.suids[0].low == 0x1122334455667788ULL);
  unsigned char prox[] = { 0x08, 0x01, 0x10, 0x2a, 0x18, 0x03 }; MarbleSscProxEvent pe; assert(!marble_ssc_decode_prox_event(prox,sizeof prox,&pe)); assert(pe.has_near && pe.near == 1 && pe.distance == 42);
  puts("PASS marble SSC protocol encode/decode"); return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="marble_ssc_") as td:
    src = Path(td) / "test.c"
    exe = Path(td) / "test"
    src.write_text(HARNESS)
    subprocess.run(["xcrun", "clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(PKG), str(src), str(PKG / "MarbleSsc.c"), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
