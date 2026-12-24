from pathlib import Path
import numpy as np
import wave, sys
from faster_whisper import WhisperModel
model=WhisperModel(sys.argv[1],device='cpu',compute_type='int8',cpu_threads=2,local_files_only=True)
for name,channels in [('pair',2),('quad',4),('mixed1',1),('mixed2',2)]:
    path=Path(name+'.s16')
    if not path.exists(): continue
    x=np.fromfile(path,dtype='<i2').reshape(-1,channels).astype(np.float32)/32768
    for i,track in enumerate(np.split(x,1 if name.startswith('mixed') else 2,axis=1)):
        mono=track.mean(axis=1)
        speech=mono[:len(mono)//3*3].reshape(-1,3).mean(axis=1)
        segs,info=model.transcribe(speech,language='ru',beam_size=3,condition_on_previous_text=False)
        print(name,i,round(float(np.sqrt(np.mean(mono**2))),4),[(s.text,round(s.no_speech_prob,4)) for s in segs],flush=True)
        if name.startswith('mixed'):
            with wave.open(name+'.wav','wb') as f:
                f.setparams((channels,2,48000,0,'NONE','NONE'));f.writeframes(path.read_bytes())
