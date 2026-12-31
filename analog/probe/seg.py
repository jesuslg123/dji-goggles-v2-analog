#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# seg.py DUMP: envelope period and per-segment spectra of the 0xFAD76780 buffer inside a FAD40000 region dump.
import sys,struct,math,cmath
d=open(sys.argv[1],'rb').read()[0x36780:]
v=struct.unpack('<%dh'%(len(d)//2),d)
z=[complex(v[2*k],v[2*k+1]) for k in range(len(v)//2)]
n=len(z)
# period via autocorrelation of |z|^2 envelope
e=[abs(x)**2 for x in z]; m=sum(e)/n; e=[x-m for x in e]
best=None
for lag in range(3000,7000,4):
    r=sum(e[k]*e[k-lag] for k in range(lag,n,3))
    if best is None or r>best[1]: best=(lag,r)
print('envelope period ~', best[0], 'samples')
def fft(a):
    N=len(a)
    if N==1: return a
    E=fft(a[0::2]); O=fft(a[1::2]); t=[cmath.exp(-2j*math.pi*k/N)*O[k] for k in range(N//2)]
    return [E[k]+t[k] for k in range(N//2)]+[E[k]-t[k] for k in range(N//2)]
def psd(segs,N=256):
    acc=[0.0]*N; c=0; w=[0.5-0.5*math.cos(2*math.pi*k/N) for k in range(N)]
    for s in segs:
        for b in range(0,len(s)-N+1,N):
            X=fft([s[b+k]*w[k] for k in range(N)]); c+=1
            for k in range(N): acc[k]+=abs(X[k])**2
    p=[10*math.log10(acc[(k+N//2)%N]/c+1e-9) for k in range(N)]; mx=max(p); return [x-mx for x in p]
B=256
hi=[];lo=[]
for b in range(0,n-B+1,B):
    blk=z[b:b+B]; r=math.sqrt(sum(abs(x)**2 for x in blk)/B/2)
    m2=sum(abs(x)**2 for x in blk)/B; m4=sum(abs(x)**4 for x in blk)/B
    (hi if r>1200 else lo if 450<r<800 else []).append((blk,m4/m2**2))
for name,g in (('strong',hi),('weak',lo)):
    envs=[x[1] for x in g]
    p=psd([x[0] for x in g])
    print('%s blocks %d, env mean %.2f'%(name,len(g),sum(envs)/len(envs)))
    print('  PSD every 8th bin:', ' '.join('%.0f'%x for x in p[::8]))
    print('  bins within 6 dB: %d/256'%sum(1 for x in p if x>-6))
