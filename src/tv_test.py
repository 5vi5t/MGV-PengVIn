"""Independent MGVT test container, NOT a recording from the game TV.
Payload: the first real 4-channel clip in the supplied second speech patch.
"""
import ctypes as c
from pathlib import Path
import struct
import subprocess
import tempfile
from fixtures import create

key = 0x51137a521007282c  # 225 frames, 1280x720, 2 tracks, offsets 0x158 and 0x2034

def make_tv(d):
    payload = Path('fixture/voices_patch_002.pak').read_bytes()[:117731]
    packets = []
    pos = 0
    while pos < len(payload):
        n, = struct.unpack_from('<H', payload, pos)
        if not n:
            break
        packets.append((pos, payload[pos+2:pos+2+n]))
        pos += 2+n
    assert len(packets) == 375
    table = [off for off, _ in packets[::50]]
    header = struct.pack('<4sII20x', b'MGVT', 1, 1)
    off = 32+44+4*len(table)
    row = struct.pack('<QQIIIIHH8x', key, off, len(payload), 359168, 0, 76, len(table), 312)
    index = header+row+struct.pack('<8I', *table)
    # Invalid headers/ranges must not register the TV hook.
    for i, bad in enumerate([b'MGV1'+index[4:]+payload, header+row[:24], index+payload[:-1],
                             header+row[:28]+b'\xff'*4+row[32:]+index[76:]+payload], 1):
        (d/f'tv_patch_{i:03}.pak').write_bytes(bad)
    (d/'valid').write_bytes(index+payload)
    (d/'broken').write_bytes(index+b'\xff\xff'+payload[2:])
    # The second real clip tests a stand-alone pack in the game directory.
    game = d/'game'/'mgv_voice'
    game.mkdir(parents=True)
    other = Path('fixture/voices_patch_002.pak').read_bytes()[117744:117744+245277]
    no_table = struct.pack('<QQIIIIHH8x', key, 76, len(other), 657568, 0, 0, 0, 312)
    (game/'tv_patch_001.pak').write_bytes(header+no_table+other)
    # Decode a fresh checkpoint reference independently. Frame 62 @30 fps
    # starts 1600 samples after second 2. No pre-skip at that checkpoint.
    opus = c.CDLL('libopus.so.0')
    size = opus.opus_multistream_decoder_get_size(2, 2)
    decoder = c.create_string_buffer(size)
    assert not opus.opus_multistream_decoder_init(decoder,48000,4,2,2,bytes(range(4)))
    pcm = c.create_string_buffer(960*8)
    ref = bytearray()
    for _, packet in packets[100:104]:
        assert opus.opus_multistream_decode(decoder,packet,len(packet),pcm,960,0) == 960
        ref += pcm.raw
    (d/'seek.s16').write_bytes(ref[1600*8:])

with tempfile.TemporaryDirectory(dir=Path.cwd()) as temp:
    root = Path(temp)
    create(root)
    make_tv(root)
    subprocess.run(['./tv_test', temp], check=True)

    # Repeat the dialogue replay with valid MGVT and only renamed voice
    # packs in the game folder, including the zero pool header regression.
    game = root/'Game Files'/'mgv_voice'
    game.mkdir(parents=True)
    for src, dst in [('voices.idx','voices.idx'), ('voices.pak','База.PaK'),
                     ('voices_patch_001.pak','z-дубляж.pack'),
                     ('voices_patch_002.pak','a radio.PACK'), ('valid','tv_patch_001.pak')]:
        (game/dst).symlink_to(root/src)
    outputs = [Path(name+'.s16') for name in ('mixed1','mixed2','mono')]
    reference = [p.read_bytes() for p in outputs]
    run = subprocess.run(['./host_test',temp], capture_output=True, text=True)
    print(run.stdout, run.stderr, sep='', end='')
    run.check_returncode()
    assert 'unavailable=0 packs=3 detected=4 tv=1' in run.stdout
    assert 'TV: Bink staged; MGVT packs=1 rows=1' in run.stdout
    assert 'vt27=active' in run.stdout and 'lookups=1 matches=1 mixed_blocks=128 stream_errors=0' in run.stdout
    assert [p.read_bytes() for p in outputs] == reference
    print('Combined ABI: Bink staged with renamed dialogue packs; identical dialogue PCM')
