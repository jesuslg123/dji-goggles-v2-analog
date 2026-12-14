#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# finepsd.py REF_DUMP DUMP...: 1024-point spectrum of the 0xFAD76780 buffer, strongest bins in excess of a reference dump.

import sys,struct,math,cmath
def load(f):
    d=open(f,'rb').read()[0x36780:]; v=struct.unpack('<%dh'%(len(d)//2),d)
    return [complex(v[2*k],v[2*k+1]) for k in range(len(v)//2)]
def fft(a):
    N=len(a)
    if N==1: return a
    E=fft(a[0::2]); O=fft(a[1::2]); t=[cmath.exp(-2j*math.pi*k/N)*O[k] for k in range(N//2)]
    return [E[k]+t[k] for k in range(N//2)]+[E[k]-t[k] for k in range(N//2)]
N=1024; W=[0.5-0.5*math.cos(2*math.pi*k/N) for k in range(N)]
def psd(z):
    acc=[0.0]*N;c=0
    for b in range(0,len(z)-N+1,N):
        X=fft([z[b+k]*W[k] for k in range(N)]);c+=1
        for k in range(N): acc[k]+=abs(X[k])**2
    return [10*math.log10(acc[(k+N//2)%N]/c) for k in range(N)]
ref=psd(load(sys.argv[1]))
for f in sys.argv[2:]:
    p=psd(load(f)); d=[a-b for a,b in zip(p,ref)]
    band=range(N//2-300,N//2+300)
    top=sorted(band,key=lambda k:-d[k])[:6]
    print(f.split('/')[-1][:2],'top excess bins vs ref:',' '.join('%d(%+.4ffs):%.1fdB'%(k,(k-N/2)/N,d[k]) for k in top))
