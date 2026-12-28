from array import array
import math, pathlib, tomllib

def pcm(name):
    return array('h',pathlib.Path(name+'.s16').read_bytes())

def check(ch,frames,boost):
    stems=pcm('pair' if ch==1 else 'quad');mix=pcm('mixed'+str(ch))
    assert len(mix)==frames*ch and len(stems)==2*len(mix)
    error=0
    for i,got in enumerate(mix):
        pos=i//ch*(2*ch)+i%ch
        target=(stems[pos]+boost*stems[pos+ch])/32768
        error=max(error,abs(got-round(32767*max(-1,min(1,target)))))
    assert error<=1,error
    print('Mixer vs decoded stems:',ch,'output channel(s),',frames,'frames, peak error',error,'LSB')

check(1,773760,1.5)
check(2,359168,1.5*1.15)
mono=pcm('mono');speech=pcm('pair')[1::2]
assert len(mono)==51200
ref=[speech[round(i*2/3)] for i in range(len(mono))]
cor=sum(x*y for x,y in zip(mono,ref))/math.sqrt(sum(x*x for x in mono)*sum(y*y for y in ref))
print('Re-encoded 32 kHz source timeline, correlation with speech:',cor)
assert cor>.85
m=tomllib.loads(pathlib.Path('mod.toml').read_text())
assert m['library']=='mgv_voice.so' and m['abi']=='1.6' and m['version']=='0.3.3'
