#!/usr/bin/env python3
"""Decode a panel-worker MDSS snapshot. Does not authorize compressed scanout."""
import argparse
import json
from pathlib import Path


def decode(words):
    if (len(words)!=64 or words[55]!=0x55425701 or words[56:60]!=words[60:64]
            or not words[56] or 0xffffffff in words[56:]):
        raise ValueError('no stable MDSS snapshot')
    version, static, ctrl, prediction = words[56:60]
    expected = {0x4000:2, 0x4003:3}.get(version>>16)
    return dict(decoder=hex(version), static=hex(static), ctrl2=ctrl, prediction=prediction,
                matches_marble_stock=(expected is not None and static==0x103e and
                                      ctrl==expected and prediction==1),
                stock_ctrl2=expected, compressed_scanout_verified=False)


def run(path):
    boot = json.loads((path/'boot.json').read_text())
    verified = json.loads((path/'verified.json').read_text())
    if boot['boot_command']!='completed' or boot['image_sha256']!=verified['image_sha256']:
        raise ValueError('image mismatch')
    seen = []
    for line in (path/'system-sample.jsonl').read_bytes().splitlines(keepends=True):
        if not line.endswith(b'\n'):
            continue
        row = json.loads(line)
        if row.get('marble_panel_state')!=[2] or row.get('marble_panel_error')!=[0]:
            continue
        seen.append(decode(row['marble_panel_registers']))
    if len(seen)<2 or any(sample!=seen[0] for sample in seen):
        raise ValueError('insufficient or inconsistent observations')
    return dict(image_sha256=verified['image_sha256'], observations=len(seen), **seen[0])


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run', type=Path)
    print(json.dumps(run(parser.parse_args().run), indent=2))
