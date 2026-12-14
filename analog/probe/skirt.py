#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# skirt.py DUMPDIR: list live 4 KB windows whose spectrum shows a channel filter (time-domain DFE output).
# Needs s0_/s1_ dumps from iq_probe.sh. Pure Python, slow (minutes for ~1.7 MB).
# Find live windows whose spectrum shows a channel filter: flat passband + deep stopband at the band edges.
import sys,struct,math,cmath,glob,re
def fft(a):
    N=len(a)
    if N==1: return a
    E=fft(a[0::2]); O=fft(a[1::2]); t=[cmath.exp(-2j*math.pi*k/N)*O[k] for k in range(N//2)]
    return [E[k]+t[k] for k in range(N//2)]+[E[k]-t[k] for k in range(N//2)]
N=128; W=[0.5-0.5*math.cos(2*math.pi*k/N) for k in range(N)]
def psd(z):
    acc=[0.0]*N; c=0
    for b in range(0,len(z)-N+1,N):
        X=fft([z[b+k]*W[k] for k in range(N)]); c+=1
        for k in range(N): acc[k]+=abs(X[k])**2
    p=[10*math.log10(acc[(k+N//2)%N]/c+1e-12) for k in range(N)]; return p
d=sys.argv[1]
for f0 in sorted(glob.glob(d+'/s0_dsp_mem_*.bin')):
    base=int(re.search(r'dsp_mem_([0-9A-F]+)_',f0).group(1),16)
    a=open(f0,'rb').read(); b=open(f0.replace('/s0_','/s1_'),'rb').read()
    win=4096
    for off in range(0,len(a)-win+1,win):
        if a[off:off+win]==b[off:off+win]: continue
        live=sum(1 for k in range(0,win,4) if a[off+k:off+k+4]!=b[off+k:off+k+4])/(win/4)
        if live<0.9: continue
        v=struct.unpack('<%dh'%(win//2),a[off:off+win]); z=[complex(v[2*k],v[2*k+1]) for k in range(win//4)]
        r=math.sqrt(sum(abs(x)**2 for x in z)/len(z)/2)
        if r<5 or r>12000: continue
        p=psd(z); mid=sorted(p[N//4:3*N//4])[N//4]; edge=sum(p[:6]+p[-6:])/12
        if mid-edge>25:
            print('0x%08x live %3.0f%% rms %7.1f passband-edge %5.1f dB  pass(6dB) %.2f'%(base+off,100*live,r,mid-edge,sum(1 for x in p if x>mid-6)/N))
