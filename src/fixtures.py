"""Build a private ABI test directory, never edit the uploaded index or packs.
No title audio blocks were supplied. Use fixed test IDs, real patch data, and a
mono packet stream re-encoded from the real speech stem to test the base path.
"""
from pathlib import Path
import ctypes as c
import struct,sys,tempfile

def mono(skip=1920, start=0):
    opus=c.CDLL('libopus.so.0')
    opus.opus_encoder_create.restype=c.c_void_p
    err=c.c_int()
    enc=c.c_void_p(opus.opus_encoder_create(48000,1,2049,c.byref(err)))
    assert enc and not err.value
    src=memoryview(Path('pair.s16').read_bytes()).cast('h')[1::2][start:start+48000]
    assert len(src)==48000
    data=bytes((skip-312)*2)+src.tobytes()+bytes(1920)
    out=c.create_string_buffer(1500)
    buf=bytearray()
    for pos in range(0,len(data)-1919,1920):
        n=opus.opus_encode(enc,c.c_char_p(data[pos:pos+1920]),960,out,1500)
        assert 0<n<=1500
        buf+=struct.pack('<H',n)+out.raw[:n]
    opus.opus_encoder_destroy(enc)
    return buf+b'\0\0'

def create(d):
    pack=mono()
    with (d/'voices.pak').open('wb') as f:
        f.write(b'\xff\xff\x01\x02')
        f.seek(2**32+80); f.write(pack)
    spec=struct.Struct('<QQIIHHBBBB')
    rows=[(0xc486e7512e685e7b,2**32+80,len(pack),48000,32000,1920,1,0,0,0),
          (0xc7a8cc3db9787178,0,4,256,48000,0,1,0,0,0)]
    idx=Path('fixture/voices.idx').read_bytes()
    for p,k in [(1,0xb6df34c905d2edc2),(2,0xb20d4c8b218b7bff)]:
        file=f'voices_patch_{p:03}.pak'
        (d/file).symlink_to(Path('fixture',file).resolve(strict=True))
        row=next(r for r in spec.iter_unpack(memoryview(idx)[32:]) if r[8]==p and not r[1])
        rows.append((k,*row[1:]))
    index=struct.pack('<4sII',b'MGV1',1,len(rows))+idx[12:32]+b''.join(spec.pack(*r) for r in sorted(rows))
    (d/'voices.idx').write_bytes(index)
    bad=d/'bad';bad.mkdir();(bad/'voices.idx').write_bytes(index[:-2]);(bad/'voices.pak').symlink_to(d/'voices.pak')

if __name__=='__main__':
    import subprocess
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as temp:
        root=Path(temp)
        create(root)
        (root/'Mods').mkdir()
        (root/'Mods'/'voices.idx').symlink_to(root/'voices.idx')
        (root/'Mods'/'incomplete.pak').symlink_to(root/'voices_patch_002.pak')
        game=root/'Game Files'/'mgv_voice'
        game.mkdir(parents=True)
        names=['voices.pak','voices_patch_001.pak','voices_patch_002.pak']
        (game/'voices.idx').symlink_to(root/'voices.idx')
        # File-discovery fixture, NOT actual TV content. Give it a real voice
        # prefix to catch any attempt to map the TV namespace into voices.idx.
        tv=game/'tv_patch_001.pak'
        with tv.open('wb') as out:
            out.write((root/names[1]).read_bytes())
            out.truncate(round(247.4*1024**2))
        # Compare actual .so outputs for classic and arbitrary names, including
        # a non-contiguous pack ID. ID 1 has no gain override, unlike ID 2.
        original=(root/'voices.idx').read_bytes()
        renamed=['База.PaK','z-дубляж.pack','a radio.PACK']
        previous=[]
        for variant,aliases in enumerate([names,[names[0],*renamed[1:]],renamed,renamed]):
            # First rename patches alone, then the base too, without changing
            # any index bytes. Only the last run exercises the alternate ID.
            for name in previous:
                (game/name).unlink()
            previous=aliases
            remap=variant==3
            if remap:
                index=bytearray(original)
                for i in range(32+30,len(index),32):
                    if index[i]==1:
                        index[i]=17
                (root/'voices.idx').write_bytes(index)
                (game/'voices_patch_001.pak').write_bytes(bytes(300000))
                (game/'wrong.pak.sample').symlink_to(root/names[2])
                (game/'not a file.pak').mkdir()
            for name,alias in zip(names,aliases):
                (game/alias).symlink_to(root/name)
            result=subprocess.run([*sys.argv[1:],temp],stdout=subprocess.PIPE,text=True)
            print(result.stdout,end='')
            result.check_returncode()
            assert 'WavePlayer vt[27] patch refused' in result.stdout
            assert 'pack=0 missing or unmatched; skipping directory' in result.stdout
            assert 'MGV 0.3.3:' in result.stdout
            assert 'lookups=1 matches=1 mixed_blocks=128 stream_errors=0' in result.stdout
            assert 'TV: missing/invalid' in result.stdout
            assert f'unavailable=0 packs=3 detected={4+remap} tv=1' in result.stdout
            assert f'TV/Bink detected bytes={tv.stat().st_size} file={tv.name}\n' in result.stdout
            if remap:
                assert 'no MGV1 match bytes=300000 file=voices_patch_001.pak' in result.stdout
            for pid,n,alias in zip((0,17 if remap else 1,2),(2,1,1),aliases):
                assert f'pack={pid} usable={n} file={alias}\n' in result.stdout
            pcm=[Path(f+'.s16').read_bytes() for f in ('mixed1','mixed2','mono')]
            if not variant:
                reference=pcm
            else:
                assert pcm==reference
                print(f'ABI host: {aliases}, ID {17 if remap else 1} produced identical PCM')
