#!/usr/bin/env python3
"""Build build/reports/preset-audition.wav: each preset old then new, 0.3 s gap."""
import importlib.util, os, subprocess, sys, tempfile, wave
import numpy as np
ROOT=os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec=importlib.util.spec_from_file_location('audit',os.path.join(ROOT,'tools','preset-audit.py')); A=importlib.util.module_from_spec(spec); spec.loader.exec_module(A)

def render(p,note,sec,tmp):
    stem=os.path.join(tmp,'r'); open(stem+'.tdaw','w').write(A.project(p,p['name'],note,sec))
    env=dict(os.environ,CLAP_PATH=os.path.join(tmp,'none'),TINYDAW_SCAN_TIMEOUT_MS='1000',SDL_VIDEODRIVER='dummy',SDL_AUDIODRIVER='dummy',TMPDIR=tmp)
    os.makedirs(env['CLAP_PATH'],exist_ok=True)
    r=subprocess.run([os.path.join(ROOT,'tinydaw'),stem+'.tdaw','--export',stem+'.wav','--bits','24'],cwd=ROOT,env=env,capture_output=True,text=True,timeout=90)
    if r.returncode: raise SystemExit(p['name']+': '+r.stderr.strip()[:200])
    w=wave.open(stem+'.wav'); n=w.getnframes(); raw=np.frombuffer(w.readframes(n),dtype=np.uint8).reshape(-1,3)
    x=(raw[:,0].astype(np.int32)|(raw[:,1].astype(np.int32)<<8)|(raw[:,2].astype(np.int32)<<16)); x=np.where(x>=1<<23,x-(1<<24),x).astype(np.int32)
    os.remove(stem+'.tdaw'); os.remove(stem+'.wav')
    return x

def main():
    tmp=tempfile.mkdtemp(prefix='tinydaw-audition-')
    oldp=os.path.join(tmp,'synth-old.c')
    open(oldp,'w').write(subprocess.run(['git','-C',ROOT,'show','771793e:src/synth.c'],capture_output=True,text=True,check=True).stdout)
    old={p['name']:p for p in A.parse_presets(oldp)}
    new=A.parse_presets()
    out=[]; lines=[]; t=0
    for p in new:
        if p['name'] not in old: continue
        for tag,q in (('old',old[p['name']]),('new',p)):
            x=render(q,q['note'],q['seconds'],tmp)
            if len(out)==0: out=x
            else:
                gap=np.zeros(2*int(0.3*A.SR),dtype=np.int32); out=np.concatenate([out,gap,x])
            lines.append('%7.2f  %-18s %s'%(t,p['name'],tag)); t=len(out)/(2*A.SR)
    w=wave.open(os.path.join(ROOT,'build/reports/preset-audition.wav'),'wb'); w.setnchannels(2); w.setsampwidth(3); w.setframerate(A.SR)
    b=np.empty((len(out),3),dtype=np.uint8); u=out.astype(np.int64)
    u=np.where(u<0,u+(1<<24),u)
    b[:,0]=(u&255).astype(np.uint8); b[:,1]=((u>>8)&255).astype(np.uint8); b[:,2]=((u>>16)&255).astype(np.uint8)
    w.writeframes(b.tobytes()); w.close()
    open(os.path.join(ROOT,'build/reports/preset-audition.txt'),'w').write('\n'.join(lines)+'\n')
    print('wrote',len(out)/(2*A.SR),'s',len(lines),'segments')
if __name__=='__main__': main()
