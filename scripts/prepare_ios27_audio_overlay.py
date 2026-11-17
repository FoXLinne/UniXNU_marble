#!/usr/bin/env python3
"""Apply the board HAL directory literal to the retained v84 kernel input."""
import argparse
import hashlib
import hmac
import json
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernel', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    data = args.kernel.read_bytes()
    expected = '1395bcf54996f49b83b5decc84a0342517d652748798ffc28eea1f1b3d2d1c9a'
    old = b'/private/var/ngpu/haptics-hal\0'
    new = b'/private/var/ngpu/marble-hal\0'
    if hashlib.sha256(data).hexdigest() != expected or data.count(old) != 1:
        raise ValueError('Expected the retained v84 kernel and its unique board HAL directory literal')
    if args.output.resolve() == args.kernel.resolve() or args.output.exists():
        raise ValueError('Select a new kernel output path')
    at = data.index(old)
    output = data[:at] + new.ljust(len(old), b'\0') + data[at + len(old):]
    source = Path(__file__).resolve().parents[1] / 'package/MarbleMetal.c'
    if new[:-1].decode() not in source.read_text():
        raise ValueError('Board source HAL directory differs from the retained-kernel literal')
    args.output.write_bytes(output)
    record = dict(input=str(args.kernel.resolve()), input_sha256=expected,
                  output=str(args.output.resolve()), output_sha256=hashlib.sha256(output).hexdigest(),
                  offset=at, before=old[:-1].decode(), after=new[:-1].decode(),
                  source=str(source), source_sha256=hashlib.sha256(source.read_bytes()).hexdigest())
    args.output.with_suffix('.audio-overlay.json').write_text(json.dumps(record, indent=2) + '\n')
    debug = json.loads(args.kernel.with_suffix('.debug.json').read_text())
    if debug['debug_sha256'] != expected:
        raise ValueError('Retained debug metadata differs from the kernel input')
    debug.update(debug_kernel=str(args.output.resolve()), debug_sha256=record['output_sha256'],
                 audio_overlay=record, device_result='pending')
    args.output.with_suffix('.debug.json').write_text(json.dumps(debug, indent=2) + '\n')
    seal = json.loads(args.kernel.with_suffix(args.kernel.suffix + '.crypto-hmac.json').read_text())
    code, field = int(seal['code_file_offset'], 0), int(seal['hmac_file_offset'], 0)
    if output[field:field + 32] != hmac.digest(b'\0', output[code:code + seal['code_bytes']], 'sha256'):
        raise ValueError('Audio directory literal changes the sealed crypto code range')
    seal['kernel_sha256'] = record['output_sha256']
    args.output.with_suffix(args.output.suffix + '.crypto-hmac.json').write_text(json.dumps(seal, indent=2) + '\n')
    print(json.dumps(record, indent=2))


if __name__ == '__main__':
    main()
