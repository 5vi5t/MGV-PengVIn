"""Full DSO replay: change unvoiced IDs or revisit a cursor near capacity."""
import argparse
import bisect
import os
from pathlib import Path
import re
import statistics as stats
import struct
import subprocess
import tempfile

import bench


def expand(d, index):
    # Keep every original key. Remap the original base rows to an absent
    # pack in the test copy only: we don't have the original 2.01 base.
    body = bytearray(index.read_bytes())
    packs = body[62::32]
    assert 255 not in packs
    body[62::32] = packs.replace(b'\x00', b'\xff')
    count, = struct.unpack_from('<I', body, 8)
    assert 32*(count+1) == len(body) and count >= 65536
    row = bytearray((d/'voices.idx').read_bytes()[32:])
    assert len(row) == 32 and row[30] == 1
    row[30] = 0
    key, = struct.unpack_from('<Q', row)
    at = bisect.bisect_left(range(count), key,
                            key=lambda i: struct.unpack_from('<Q', body, 32*(1+i))[0])
    pos = 32*(1+at)
    assert body[pos:pos+8] != row[:8]
    with (d/'voices.idx').open('wb') as f:
        f.write(body[:8]+struct.pack('<I', count+1))
        f.write(memoryview(body)[12:pos])
        f.write(row)
        f.write(memoryview(body)[pos:])
    (d/'voices_patch_001.pak').rename(d/'voices.pak')


def run(so, d, mode, n, ticks, profile):
    out = d/'out.raw'
    log = subprocess.check_output(['./host_test', d, so.resolve(), str(n), '1', str(ticks), out],
                                  env=dict(os.environ, MGV_REPLAY=mode, MGV_PROFILE=str(int(profile))), text=True)
    t = list(map(int, log.split('ticks_ns:')[1].split()))
    init = int(log.split('init_ns: ')[1].split()[0])
    assert len(t) == ticks and out.stat().st_size == 1024*n*ticks
    assert 'busy=0 read_errors=0 write_errors=0' in log and 'stream_errors=0' in log
    repeat_write = mode == 'fixed' and n > 2048
    churn = mode in ('short', 'fallback', 'prev')
    mixed = ticks if churn or repeat_write or mode == 'moving' else 1
    lookups = 1+(n-1)*ticks if churn else n*mixed if mode != 'reverse' else n+1
    assert f'lookups={lookups} matches={1 if churn else mixed} mixed_blocks={mixed} stream_errors=0' in log, log
    pcm = out.read_bytes()
    dry = struct.pack('<f', .125)*256
    for i in range(ticks):
        slot = i*n*1024
        assert (pcm[slot:slot+1024] != dry) == (not i or mixed > 1)
        assert pcm[slot+1024:slot+n*1024] == dry*(n-1)
    if repeat_write:
        assert pcm[:1024] == pcm[n*1024:n*1024+1024]
    counts = [re.sub(r' host_reads=\d+', '', s) for s in log.splitlines()
              if 'MGV1:' in s or 'MGV cache:' in s or
              'MGV continuity:' in s or 'source_bytes=' in s or 'MGV skips:' in s]
    reads = [int(m.group(1)) for m in [re.search(r'host_reads=(\d+)', log)] if m]
    if profile:
        assert 'duplicates=' in log and reads
    return pcm, counts, reads[0] if reads else 0, t, init


def measure(d, builds, mode, n, ticks, repeat):
    data = {label: [] for label, _ in builds}
    ref = counters = None
    host_reads = {}
    for i in range(repeat+1):
        for label, so in (reversed(builds) if i % 2 else builds):
            pcm, counts, reads, times, init = run(so, d, mode, n, ticks, i == repeat)
            if ref is None:
                ref = pcm
            assert pcm == ref, (mode, n, label)
            if i == repeat:
                if counters is None:
                    counters = counts
                assert counters == counts, (counters, counts)
                host_reads[label] = reads
            else:
                data[label].append((times, init))
    if 'base' in host_reads and 'new' in host_reads:
        assert host_reads['new'] <= host_reads['base'], (mode, n, host_reads)
    for label, runs in data.items():
        totals = [sum(t) for t, _ in runs]
        init = [v for _, v in runs]
        q = stats.quantiles([v for t, _ in runs for v in t], n=100, method='inclusive')
        print(f'{mode} {n}x{ticks} {label}: median_ms={stats.median(totals)/1e6:.3f} '
              f'p95={q[94]/1e6:.3f} p99={q[98]/1e6:.3f} init_ms={stats.median(init)/1e6:.3f} '
              f'host_reads={host_reads[label]} totals_ns={totals} init_ns={init}', flush=True)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--index', type=Path, help='optional large original MGV1 index')
    cli.add_argument('--base', type=Path)
    cli.add_argument('--repeat', type=int, default=1)
    args = cli.parse_args()
    assert args.repeat > 0
    builds = [('new', Path('mgv_voice.so'))]
    if args.base:
        builds.insert(0, ('base', args.base))
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as temp:
        d = Path(temp)
        bench.fixture(d, 1)
        for mode, n in [('fixed', 2048), ('fixed', 2049), ('reverse', 2049)]:
            measure(d, builds, mode, n, 2, 1)
        if args.index:
            expand(d, args.index)
        for mode in ('short', 'fallback', 'prev'):
            measure(d, builds, mode, 256, 384 if args.index else 8, args.repeat)
        measure(d, builds, 'moving', 2049, 32 if args.index else 3, args.repeat)


if __name__ == '__main__':
    main()
