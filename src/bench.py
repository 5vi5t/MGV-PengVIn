"""Interleaved ABI replay; real Opus, synthetic IDs and distinct pack offsets."""
from pathlib import Path
import argparse
import os
import struct
import subprocess
import tempfile
import statistics
import re


def key(data):
    mask = (1 << 64) - 1
    a, b = 0xbf58476d1ce4e5b9, 0x94d049bb133111eb
    h = 0x9e3779b97f4a7c15 ^ len(data)
    end = len(data) // 8 * 8
    for w, in struct.iter_unpack('<Q', data[:end]):
        w = w * a & mask
        h ^= (w ^ (w >> 27)) * b & mask
        h = (((h << 27) | (h >> 37)) * 5 + 0x52dce729) & mask
    for c in data[end:]:
        h = (h ^ c) * a & mask
    h = (h ^ (h >> 30)) * a & mask
    h = (h ^ (h >> 27)) * b & mask
    return (h ^ (h >> 31)) or 1


def fixture(d, voices):
    row = struct.Struct('<QQIIHHBBBB')
    idx = Path('fixture/voices.idx').read_bytes()
    r = next(r for r in row.iter_unpack(memoryview(idx)[32:]) if r[8] == 1 and not r[1])
    clip = Path('fixture/voices_patch_001.pak').read_bytes()[:r[2]]
    data = bytes((37*i+5) % 256 for i in range(16391))
    rows = [(key(data[:3077+i]), i*len(clip), *r[2:]) for i in range(voices)]
    with (d/'voices_patch_001.pak').open('wb') as f:
        for _ in rows:
            f.write(clip)
    (d/'voices.idx').write_bytes(idx[:8] + struct.pack('<I', len(rows)) + idx[12:32] +
                                 b''.join(row.pack(*r) for r in sorted(rows)))


def replay(d, so, n, voices, ticks, profile):
    raw = d/'out.raw'
    log = subprocess.check_output(['./host_test', d, so.resolve(), str(n), str(voices), str(ticks), raw],
                                  env=dict(os.environ, MGV_PROFILE=str(int(profile))), text=True)
    assert f'lookups={n} matches={voices} mixed_blocks={voices*ticks} stream_errors=0' in log, log
    assert 'busy=0 read_errors=0 write_errors=0' in log
    times = list(map(int, log.split('ticks_ns:')[1].split()))
    assert len(times) == ticks and raw.stat().st_size == 1024*n*ticks
    return log, times, raw.read_bytes()


def check(log, pcm, d, n, voices, ticks):
    # Compare every output slot (including untouched misses) to one warm voice.
    plain, _, single = replay(d, Path('mgv_voice.so'), 1, 1, ticks, False)
    assert 'MGV profile:' not in plain
    for i in range(ticks):
        expected = single[i*1024:(i+1)*1024] * voices + struct.pack('<f', .125) * 256 * (n-voices)
        assert pcm[i*n*1024:(i+1)*n*1024] == expected, (n, voices, i)
    counters = {k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', log)}
    assert counters['duplicates'] == n*ticks
    assert counters['source_bytes'] == sum(range(3077, 3077+n))
    assert counters['evictions'] == 0
    assert counters['steals'] <= max(0, voices-256)*ticks
    assert counters['restarts'] == counters['bindings'] == min(256, voices)+counters['steals']
    assert counters['pack_bytes'] == 4096*counters['bindings']
    stages = {name: int(count) for name, count in re.findall(r'MGV profile: (\w+) count=(\d+)', log)}
    assert stages['get'] == 2*n*ticks and stages['hash'] == n
    assert stages['prepare'] == stages['mix'] == voices*ticks
    assert stages['pread'] == counters['bindings'] and stages['opus'] >= voices


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--base', type=Path)
    cli.add_argument('--repeat', type=int, default=1)
    cli.add_argument('--ticks', type=int, default=48)
    cli.add_argument('--profile', action='store_true')
    cli.add_argument('--check', action='store_true', help='48-tick regression suite with profiling')
    cli.add_argument('--loads', nargs='+', default=['256:65', '128','129','192','256'])
    args = cli.parse_args()
    assert args.repeat > 0 and 2 <= args.ticks <= 3000
    if args.check:
        assert args.ticks == 48
        args.profile = True
    for load in args.loads:
        n, _, v = load.partition(':')
        n, voices = int(n), int(v or n)
        assert 0 < voices <= n <= 2048
        with tempfile.TemporaryDirectory(dir=Path.cwd()) as temp:
            d = Path(temp)
            fixture(d, voices)
            builds = [('new', Path('mgv_voice.so'))]
            if args.base:
                builds.insert(0, ('base', args.base))
            results = {label: [] for label, _ in builds}
            ref = None
            for i in range(args.repeat):
                for label, so in (reversed(builds) if i % 2 else builds):
                    log, times, pcm = replay(d, so, n, voices, args.ticks, args.profile)
                    if args.check and label == 'new':
                        check(log, pcm, d, n, voices, args.ticks)
                    results[label].append(times)
                    if not i:
                        print(load, label, *[l.split(']: ')[-1] for l in log.splitlines()
                                             if 'MGV cache:' in l or 'MGV profile:' in l], sep='\n')
                    if ref is None:
                        ref = pcm
                    elif pcm != ref:
                        pos = next(i for i, (x, y) in enumerate(zip(ref, pcm)) if x != y)
                        raise AssertionError(f'{load} PCM first difference at tick {pos//(1024*n)+1}, byte {pos}')
            assert ref is not None
            for label, runs in results.items():
                totals = [sum(t) for t in runs]
                p95 = statistics.quantiles([t for run in runs for t in run], n=100, method='inclusive')[94]
                print(f'{load} {label}: median_ms={statistics.median(totals)/1e6:.3f} p95_tick_ms={p95/1e6:.3f} bytes={len(ref)} totals_ns={totals}')


if __name__ == '__main__':
    main()
