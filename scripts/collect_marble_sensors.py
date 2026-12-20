#!/usr/bin/env python3
"""Read the minimal SLPI/SSC sensor telemetry from a running marble boot.

Default mode reads only the dedicated resident sensor snapshot. It does
not require SpringBoard, CoreMotion, or a fully initialized iOS userspace.
Use --kernel only for a legacy retained-kernel diagnostic session.
"""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import struct
import sys
import time

from capture_ios27 import symbols_for
from capture_ios27 import RetainedKernel27
from root_control import RootUsb

SENSORS = ('accel', 'gyro', 'ambient_light', 'proximity')
SAMPLE_WORDS = 7


def read_words(memory, symbol, count):
    return struct.unpack('<' + 'I' * count, memory.read(symbol, count * 4))


def read_samples(memory, symbol):
    """Take a seqlock-consistent copy of the four latest sample records."""
    for _ in range(5):
        raw = memory.read(symbol, len(SENSORS) * SAMPLE_WORDS * 4)
        words = struct.unpack('<' + 'I' * (len(SENSORS) * SAMPLE_WORDS), raw)
        rows = []
        retry = False
        for index, name in enumerate(SENSORS):
            slot = words[index * SAMPLE_WORDS:(index + 1) * SAMPLE_WORDS]
            sequence = slot[0]
            if sequence & 1:
                retry = True
                break
            message_id = slot[3] >> 8
            value_count = slot[3] & 0xff
            ticks = slot[1] | slot[2] << 32
            values = [struct.unpack('<i', struct.pack('<I', value))[0] for value in slot[4:7]]
            rows.append(dict(sensor=name, sequence=sequence, ticks=ticks,
                             message_id=message_id, value_count=value_count,
                             values_milli=values[:min(value_count, 3)]))
        if retry:
            continue
        check = struct.unpack('<' + 'I' * (len(SENSORS) * SAMPLE_WORDS),
                              memory.read(symbol, len(SENSORS) * SAMPLE_WORDS * 4))
        if all(check[index * SAMPLE_WORDS] == rows[index]['sequence'] and
               not (check[index * SAMPLE_WORDS] & 1)
               for index in range(len(SENSORS))):
            return rows
    raise RuntimeError('sensor sample seqlock did not quiesce')


def collect(kernel, output, duration, interval, once):
    tools = Path(__file__).resolve().parents[1] / 'ios27/sources/XnuPrelink'
    _, symbols = symbols_for(kernel, tools)
    required = ('_native_slpi_stats', '_native_ssc_stats', '_native_ssc_samples')
    missing = [name for name in required if name not in symbols]
    if missing:
        raise ValueError('kernel has no minimal sensor symbols: ' + ', '.join(missing))
    output.parent.mkdir(parents=True, exist_ok=True)
    channel = RootUsb(timeout_ms=10000)
    try:
        memory = RetainedKernel27(channel)
        began = time.monotonic()
        count = 0
        with output.open('w', encoding='utf-8') as stream:
            while once or time.monotonic() - began < duration:
                slpi = list(read_words(memory, symbols['_native_slpi_stats'], 16))
                ssc = list(read_words(memory, symbols['_native_ssc_stats'], 16))
                samples = read_samples(memory, symbols['_native_ssc_samples'])
                row = {
                    'captured_at': datetime.now(timezone.utc).isoformat(),
                    'slpi_stats': slpi,
                    'ssc_stats': ssc,
                    'samples': samples,
                }
                stream.write(json.dumps(row, ensure_ascii=False) + '\n')
                stream.flush()
                count += 1
                if once:
                    break
                time.sleep(interval)
        return dict(output=str(output), records=count, sensors=list(SENSORS),
                    kernel=str(kernel.resolve()))
    finally:
        channel.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernel', type=Path,
                        help='running fileset kernel used to resolve native symbols')
    parser.add_argument('--output', required=True, type=Path,
                        help='JSONL destination')
    parser.add_argument('--duration', type=float, default=60,
                        help='collection duration in seconds')
    parser.add_argument('--interval', type=float, default=.05,
                        help='seconds between records')
    parser.add_argument('--once', action='store_true', help='capture one record and exit')
    args = parser.parse_args()
    if args.duration <= 0 or args.interval <= 0:
        parser.error('duration and interval must be positive')
    if args.kernel:
        result = collect(args.kernel, args.output, args.duration, args.interval, args.once)
    else:
        from marble_sensor_usb import collect as read_usb
        result = read_usb(args.output, args.duration, args.interval, args.once)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0 if result.get('status','all-four') == 'all-four' else 2


if __name__ == '__main__':
    sys.exit(main())
