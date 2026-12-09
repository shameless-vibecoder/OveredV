#!/usr/bin/env python3
"""guest_profile.py <perf.data> <module.so> <symbol-prefix> [top]

Aggregate `perf record -e cpu-clock:u` samples that fall in lifted code by guest block
(the loc_XXXXXXXX label that encloses the sample), per symbol prefix such as jq_pm or
spu_0001. Needs a game module built with line tables (-gline-tables-only added to the
builder flags for a bench build) and llvm-addr2line.
"""
import sys,subprocess,collections,re,os,bisect
data,so,prefix=sys.argv[1],sys.argv[2],sys.argv[3]; top=int(sys.argv[4]) if len(sys.argv)>4 else 40
# exec segment mapping
seg=[l.split() for l in subprocess.run(['readelf','-lW',so],capture_output=True,text=True).stdout.split('\n') if l.strip().startswith('LOAD') and ' E ' in l+' ']
off,vaddr=int(seg[0][1],16),int(seg[0][2],16)
base=None; pgoff=None
samples=[]
p=subprocess.Popen(['perf','script','-i',data,'-F','tid,ip,sym,dso','--show-mmap-events'],stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True)
bn=os.path.basename(so); tot=collections.Counter()
for l in p.stdout:
    if 'PERF_RECORD_MMAP2' in l:
        if bn in l and 'r-xp' in l:
            m=re.search(r'\[0x([0-9a-f]+)\(0x[0-9a-f]+\) @ 0x([0-9a-f]+)',l); base=int(m.group(1),16); pgoff=int(m.group(2),16)
        continue
    f=l.split()
    if len(f)<4: continue
    tot[f[0]]+=1
    if bn in f[-1] and f[2].startswith(prefix): samples.append((f[0],int(f[1],16),f[2]))
addrs=sorted({ip for _,ip,_ in samples})
va=[a-base+pgoff-off+vaddr for a in addrs]
raw=subprocess.run(['llvm-addr2line','-i','-a','-e',so],input='\n'.join(hex(v) for v in va),capture_output=True,text=True).stdout.split('\n')
blocks=[]
for t in raw:
    if t.startswith('0x'): blocks.append([])
    elif t.strip() and blocks: blocks[-1].append(t)
def pick(b):
    for t in reversed(b):
        if 'spu_recomp.c' in t or 'ppu_recomp' in t: return t
    return b[-1] if b else '?'
loc=dict(zip(addrs,[pick(b) for b in blocks]))
labels={}
def label(fl):
    if ':' not in fl: return '?'
    fn,ln=fl.rsplit(':',1)
    try: ln=int(ln.split()[0])
    except: return '?'
    if fn not in labels:
        L=[];N=[]
        try:
            for i,t in enumerate(open(fn,errors='replace'),1):
                m=re.match(r'(loc_[0-9A-Fa-f]+):',t)
                if m: L.append(i);N.append(m.group(1))
        except OSError: pass
        labels[fn]=(L,N)
    L,N=labels[fn]; k=bisect.bisect_right(L,ln)-1
    return (os.path.basename(os.path.dirname(fn))[:14]+':'+N[k]) if k>=0 else os.path.basename(fn)+':'+str(ln)
C=collections.Counter(); T=collections.Counter()
for tid,ip,sym in samples: C[label(loc[ip])]+=1; T[tid]+=1
n=len(samples); print(f'{n} samples in {prefix}*; threads: '+', '.join(f'{t}:{k} ({100*k/tot[t]:.1f}% of thread)' for t,k in T.most_common(5)))
for k,v in C.most_common(top): print(f'  {100*v/n:5.1f}%  {k}')
