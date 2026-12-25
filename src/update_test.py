"""Synthetic update layout, real libopus; not the author's 003–009 assets."""
from array import array
import ctypes as c
from pathlib import Path
import struct
import subprocess
import tempfile
from fixtures import create, mono

# IDs of host_test.c's deterministic test blocks, lengths 2052 through 2057.
keys = [0x4cdecf50dcd9325d, 0x8b803250ab10f749, 0xe36df9dc42f5f496,
        0x33762c77ac643d5c, 0x7745bab995349b1e, 0x98634f154525e11e]
row = struct.Struct('<QQIIHHBBBB')


def reference(payload):
    opus = c.CDLL('libopus.so.0')
    dec = c.create_string_buffer(opus.opus_decoder_get_size(1))
    assert not opus.opus_decoder_init(dec, 48000, 1)
    buf = c.create_string_buffer(960*2)
    pcm = array('h')
    pos = 0
    while pos < len(payload):
        n, = struct.unpack_from('<H', payload, pos)
        pos += 2
        if not n:
            break
        packet = bytes(payload[pos:pos+n])
        assert len(packet) == n and opus.opus_decode(dec, packet, n, buf, 960, 0) == 960
        pcm.frombytes(buf.raw)
        pos += n
    assert pos == len(payload) and len(pcm) >= 48000+312
    return [round(x*32767/32768) for x in pcm[312:312+48000]]


with tempfile.TemporaryDirectory(dir=Path.cwd()) as temp:
    root = Path(temp)
    create(root)
    game = root/'Game Files'/'mgv_voice'
    game.mkdir(parents=True)
    # Exercise the new pack numbering with a known two-stem test clip.
    index = (root/'voices.idx').read_bytes()
    rows = [(*r[:8], 3 if r[8] == 1 else r[8], 0) for r in row.iter_unpack(index[32:])]
    # Third PREV key for the host's 1032-byte block, pointing at the real pair.
    rows.append((0x5148024655d3a492, *next(r[1:] for r in rows if r[8] == 3)))
    (game/'voices.pak').symlink_to(root/'voices.pak')
    (game/'voices_patch_002.pak').symlink_to(root/'voices_patch_002.pak')
    (game/'voices_patch_003.pak').symlink_to(root/'voices_patch_001.pak')
    expected = {}
    for p, key in enumerate(keys, 4):
        data = mono(312, 48000*(p-4))
        if p % 2:
            data = data[:-2]  # both with and without a terminator
        off = 2**32+16 if p == 5 else 0
        with (game/f'voices_patch_{p:03}.pak').open('wb') as f:
            f.seek(off)
            f.write(data)
        rows.append((key, off, len(data), 48000, 48000, 312, 1, 0x80, p, 0))
        expected[p] = reference(data)
    out = struct.pack('<4sII20x', b'MGV1', 1, len(rows))+b''.join(row.pack(*r) for r in sorted(rows))
    (game/'voices.idx').write_bytes(out)
    run = subprocess.run(['./host_test', temp, 'update'], stdout=subprocess.PIPE, text=True)
    if run.returncode:
        print(run.stdout)
    run.check_returncode()
    assert 'ABI handoff: PCM matches' in run.stdout
    assert 'MGV continuity: prev_links=1 handoffs=5 ambiguous=2' in run.stdout, run.stdout
    for line in run.stdout.splitlines():
        if line.startswith('ABI handoff:') or 'prev_links=1' in line:
            print(line)
    assert 'unavailable=0 packs=9 detected=9 tv=0 unsupported=0' in run.stdout
    for p, ref in expected.items():
        assert f'pack={p} usable=1 file=voices_patch_{p:03}.pak\n' in run.stdout
        got = array('h', Path(f'mono80_{p}.s16').read_bytes())
        assert len(got) == len(ref) == 48000 and max(map(abs, ref)) > 100
        error = max(abs(x-y) for x, y in zip(got, ref))
        assert error <= 1, (p, error)
        print(f'ABI fixture {p:03}: mono 0x80, skip=312, 48000 samples, peak error {error} LSB')
    # Repeat handoff (including PREV x3 and the late donor) on the fast path.
    # Deliberately unsupported padding fills only a few prefix ranges.
    pcm = {p: p.read_bytes() for p in Path.cwd().glob('*.s16')}
    padding = [(i, 0, 0, 0, 0, 0, 0, 0, 3, 0) for i in range(65536)]
    large = sorted(rows+padding)
    (game/'voices.idx').write_bytes(struct.pack('<4sII20x', b'MGV1', 1, len(large))+
                                   b''.join(row.pack(*r) for r in large))
    log = subprocess.check_output(['./host_test', temp, 'update'], text=True)
    assert 'MGV continuity: prev_links=1 handoffs=5 ambiguous=2' in log
    assert 'unavailable=65536 packs=9 detected=9 tv=0 unsupported=65536' in log
    assert all(p.read_bytes() == data for p, data in pcm.items())
    print('Large sparse index: identical handoff, PREV and PCM')
