#!/usr/bin/env python3
"""Render and measure every Generator preset through tinydaw.

usage: python3 -I tools/preset-audit.py [--out build/reports/preset-audit.csv] [--only NAME]

numpy only.  It parses SYNTH_PRESETS from src/synth.c (direct and nested LFO/mod-env
initializers), writes a one-note project, exports 24-bit WAVs through ./tinydaw, then reports
peak/RMS, tail, DC, centroid, >8 kHz share and steady non-harmonic lines.
"""
import argparse, csv, math, os, re, subprocess, sys, tempfile, wave
import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SR = 48000
SW = dict(SW_SAW=0, SW_SQUARE=1, SW_TRI=2, SW_SINE=3)
SF = dict(SF_NONE=0, SF_LOW=1, SF_HIGH=2, SF_BAND=3)
TARGET = dict(OFF=0, PITCH=1, CUTOFF=2, PW=3, VOLUME=4, PAN=5, FM=6)
SHAPE = dict(SINE=0, TRI=1, SAW=2, SQUARE=3, SH=4)
INT_FIELDS = {"wave", "noosc", "wave2", "voices", "bursts", "filter", "vowel", "vowel2",
              "lfo1_target", "lfo1_shape", "lfo1_sync", "lfo1_div", "lfo1_retrig",
              "lfo2_target", "lfo2_shape", "lfo2_sync", "lfo2_div", "lfo2_retrig",
              "mod_target", "mod_bipolar"}

def value(v):
    v = v.strip()
    for d, table in (("SW_", SW), ("SF_", SF), ("LFO_TARGET_", TARGET), ("LFO_SHAPE_", SHAPE)):
        if v.startswith(d):
            return table.get(v, table.get(v[len(d):], 0))
    try:
        return float(v.rstrip("fF"))
    except ValueError:
        return 0.0

def braces(s, pos):
    """s[pos] == '{'; return (body, next_pos)."""
    depth = 0
    for i in range(pos, len(s)):
        if s[i] == '{': depth += 1
        elif s[i] == '}':
            depth -= 1
            if depth == 0: return s[pos + 1:i], i + 1
    return s[pos + 1:], len(s)

def parse_fields(body):
    """Flatten nested .lfo/.modenv initializers into trackpatch names."""
    out = {}
    # remove .lfo = {...} and .modenv = {...}, parse each first
    def take(key, regex):
        nonlocal body
        m = re.search(regex, body)
        if not m: return
        payload, end = braces(body, body.index('{', m.start()))
        body = body[:m.start()] + body[end:]
        if key == 'lfo':
            # {{...},{...}} or {...}
            groups = []
            i = 0
            while i < len(payload):
                if payload[i] == '{':
                    g, i = braces(payload, i)
                    groups.append(g)
                else:
                    i += 1
            if not groups: groups = [payload]
            for n, g in enumerate(groups[:2], 1):
                for k, v in re.findall(r'\.(\w+)\s*=\s*([-\w.+]+)', g):
                    out['lfo%d_%s' % (n, k)] = value(v)
        else:
            for k, v in re.findall(r'\.(\w+)\s*=\s*([-\w.+]+)', payload):
                out['mod_' + k] = value(v)
    take('lfo', r'\.lfo\s*=')
    take('mod', r'\.modenv\s*=')
    # flat .lfo[0].target = ...
    for n in (1, 2):
        for k, v in re.findall(r'\.lfo\[%d\]\.(\w+)\s*=\s*([-\w.+]+)' % (n - 1), body):
            out['lfo%d_%s' % (n, k)] = value(v)
    body = re.sub(r'\.lfo\[\d+\]\.\w+\s*=\s*[-\w.+]+', '', body)
    for k, v in re.findall(r'\.(\w+)\s*=\s*([-\w.+]+)', body):
        out[k] = value(v)
    return out

def parse_presets(path=None):
    src = open(path or os.path.join(ROOT, 'src', 'synth.c')).read()
    start = src.index('const SynthPreset SYNTH_PRESETS[]')
    start = src.index('{', start)
    depth = 0
    end = start
    for i in range(start, len(src)):
        if src[i] == '{': depth += 1
        elif src[i] == '}':
            depth -= 1
            if depth == 0: end = i; break
    body = src[start + 1:end]
    out = []
    # split top-level PRESET(...) calls
    i = 0
    while True:
        m = re.search(r'PRESET\s*\(', body[i:])
        if not m: break
        p = i + m.end() - 1
        depth = 0; j = p; instr = False; esc = False
        while j < len(body):
            c = body[j]
            if instr:
                if esc: esc = False
                elif c == '\\': esc = True
                elif c == '"': instr = False
            else:
                if c == '"': instr = True
                elif c == '(': depth += 1
                elif c == ')':
                    depth -= 1
                    if depth == 0: break
            j += 1
        call = body[p + 1:j]
        # split the first six comma-separated args at depth 0 / outside strings
        args=[]; last=0; depth=0; instr=False; esc=False
        for k, c in enumerate(call):
            if instr:
                if esc: esc=False
                elif c=='\\': esc=True
                elif c=='"': instr=False
            else:
                if c=='"': instr=True
                elif c=='{': depth+=1
                elif c=='}': depth-=1
                elif c==',' and depth==0:
                    args.append(call[last:k]); last=k+1
        args.append(call[last:])
        if len(args) < 6: i=j+1; continue
        def sarg(a):
            q=re.search(r'"((?:[^"\\]|\\.)*)"',a); return q.group(1) if q else ''
        name=sarg(args[0]); genre=sarg(args[1]); kind=sarg(args[2]); about=sarg(args[3])
        try: note=int(args[4].strip()); sec=float(args[5].strip())
        except: i=j+1; continue
        patch=parse_fields(','.join(args[6:]))
        out.append(dict(name=name,genre=genre,kind=kind,about=about,note=note,seconds=sec,patch=patch))
        i=j+1
    return out

def patch_text(fields):
    out=[]
    for k in sorted(fields):
        v=fields[k]
        if v==0 or v is None: continue
        if k in INT_FIELDS: out.append(' %s=%d' % (k,int(v)))
        else: out.append(' %s=%.9g' % (k,v))
    return ''.join(out)

def project(p,name,note,sec):
    frames=int(sec*SR); tail=8*SR if 'Pad' in name or 'pad' in name else 3*SR
    length=frames+tail
    lines=['tinydaw-project 1','rate %d'%SR,'bpm 120','master 1.1','track 1.0 0 0 Audit',
           'tracksynth %d %.9g 1.0 440 0.5 0.5 0.5 0.5 0.5'%(note,sec),
           'trackpatch'+patch_text(p['patch']),'trackfx -1 0 1200 0.2 0 0 0 0 0 0 0',
           'sample synth %d Audit'%length,'synth %d %.9g 1.0 440 0.5 0.5 0.5 0.5 0.5'%(note,sec),
           'patch'+patch_text(p['patch']),'end',
           'clip 0 0 0 0 %d 0 0 0 1 %d'%(length,note),
           'note 1 %d 0 %d 0.8 0 0'%(note,frames)]
    return '\n'.join(lines)+'\n'

def read24(path):
    w=wave.open(path); n=w.getnframes(); ch=w.getnchannels(); sw=w.getsampwidth()
    raw=np.frombuffer(w.readframes(n),dtype=np.uint8)
    if sw==2: x=raw.view('<i2').astype(float)/32768.0
    elif sw==3:
        b=raw.reshape(-1,3); x=(b[:,0].astype(np.int32)|(b[:,1].astype(np.int32)<<8)|(b[:,2].astype(np.int32)<<16))
        x=np.where(x>=1<<23,x-(1<<24),x).astype(float)/(1<<23)
    elif sw==4: x=raw.view('<i4').astype(float)/(1<<31)
    else: raise SystemExit('unsupported wav width')
    if ch>1: x=x.reshape(n,ch)
    return x

def db(v): return 20*math.log10(max(v,1e-12))

def measure(x,note,sec,pitched):
    peak=float(np.max(np.abs(x))) if len(x) else 0
    rms=float(np.sqrt(np.mean(x*x))) if len(x) else 0
    dc=abs(float(np.mean(x))) if len(x) else 0
    x=x.mean(axis=1) if getattr(x,'ndim',1)>1 else x
    # note end; find the last sample above -60 dBFS
    end=int(min(len(x),sec*SR))
    last=np.where(np.abs(x)>1e-3)[0]
    tail=(max(0,(int(last[-1])-end))/SR) if len(last) else 0
    win=np.hanning(len(x)) if len(x) else np.ones(0)
    spec=np.abs(np.fft.rfft(x*win)) if len(x) else np.zeros(1)
    freqs=np.fft.rfftfreq(len(x),1/SR) if len(x) else np.zeros(1)
    e=spec*spec; tot=max(float(e.sum()),1e-30)
    centroid=float((freqs*e).sum()/tot); above=float(e[freqs>8000].sum()/tot)
    lines=[]
    # peaks at least 30 dB over a local median floor, not within 3 cents of a harmonic
    if len(spec)>20:
        med=np.array([np.median(spec[max(0,i-12):i+13]) for i in range(0,len(spec),4)])
        floor=np.interp(np.arange(len(spec)),np.arange(0,len(spec),4),med)
        f0=440.0*2**((note-69)/12)
        for i in range(2,len(spec)-2):
            if spec[i]>spec[i-1] and spec[i]>=spec[i+1] and spec[i]>floor[i]*31.6:
                f=freqs[i]
                if f<20: continue
                h=f/f0
                if abs(h-round(h))<0.005: continue
                if abs(f/187.5-round(f/187.5))<0.03 and abs(f/f0-round(f/f0))>0.01:
                    lines.append((f,'block',20*math.log10(max(spec[i]/max(floor[i],1e-30),1e-30)))); continue
                lines.append((f,'line',20*math.log10(max(spec[i]/max(floor[i],1e-30),1e-30))))
    lines=sorted(lines,key=lambda z:-z[2])[:8]
    return peak,rms,tail,dc,centroid,above,lines

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--out',default='build/reports/preset-audit.csv')
    ap.add_argument('--only',default=None)
    ap.add_argument('--keep',default=None)
    ap.add_argument('--block',type=int,default=0,help='TINYDAW_MIX_BLOCK: DSP block size (default 256; try 512/1024)')
    a=ap.parse_args()
    presets=parse_presets()
    if a.only: presets=[p for p in presets if p['name']==a.only]
    tmp=a.keep or tempfile.mkdtemp(prefix='tinydaw-audit-')
    os.makedirs(tmp,exist_ok=True)
    env=dict(os.environ,CLAP_PATH=os.path.join(tmp,'no-plugins'),TINYDAW_SCAN_TIMEOUT_MS='1000',
             SDL_VIDEODRIVER='dummy',SDL_AUDIODRIVER='dummy',TMPDIR=tmp)
    if a.block: env['TINYDAW_MIX_BLOCK']=str(a.block)
    os.makedirs(env['CLAP_PATH'],exist_ok=True)
    rows=[]
    for n,p in enumerate(presets):
        pitches=[p['note']]
        if p['kind'] not in ('Drums','FX'):
            pitches += [p['note']-12,p['note']+12]
        for note in pitches:
            stem=os.path.join(tmp,'%02d-%s-%d'%(n,re.sub(r'[^A-Za-z0-9]+','_',p['name']),note))
            open(stem+'.tdaw','w').write(project(p,p['name'],note,p['seconds']))
            r=subprocess.run([os.path.join(ROOT,'tinydaw'),stem+'.tdaw','--export',stem+'.wav','--bits','24'],
                             cwd=ROOT,env=env,capture_output=True,text=True,timeout=60)
            if r.returncode or not os.path.exists(stem+'.wav'):
                print('RENDER FAILED',p['name'],note,r.stderr.strip()[:200],file=sys.stderr); continue
            x=read24(stem+'.wav')
            peak,rms,tail,dc,cent,above,lines=measure(x,note,p['seconds'],p['kind'] not in ('Drums','FX'))
            rows.append(dict(name=p['name'],genre=p['genre'],kind=p['kind'],note=note,
                             peak_db=round(db(peak),2),rms_db=round(db(rms),2),length=round(len(x)/SR,3),
                             tail=round(tail,3),dc_db=round(db(dc),2),centroid=round(cent,1),
                             above8k=round(above,4),lines=';'.join('%s@%.1f:%.0fdB'%(t,f,l) for f,t,l in lines)))
            print('%-2d %-18s %3d  peak %6.2f  rms %6.2f  tail %5.2f  dc %6.1f  cent %6.0f  8k %.3f  %s' %
                  (n,p['name'],note,db(peak),db(rms),tail,db(dc),cent,above,
                   ','.join('%.0f%s:%.0fdB'%(f,t,l) for f,t,l in lines)))
            os.remove(stem+'.tdaw'); os.remove(stem+'.wav')
    os.makedirs(os.path.dirname(os.path.join(ROOT,a.out)),exist_ok=True)
    with open(os.path.join(ROOT,a.out),'w',newline='') as f:
        w=csv.DictWriter(f,fieldnames=list(rows[0].keys()) if rows else ['name']); w.writeheader(); w.writerows(rows)
    print('wrote',a.out,'rows',len(rows))

if __name__=='__main__': main()
