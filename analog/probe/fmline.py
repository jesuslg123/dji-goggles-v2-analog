#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# fmline.py DUMP: FM-demodulate the 0xFAD76780 buffer of a FAD40000 region dump and look for the video line period.

import sys,struct,math,cmath
d=open(sys.argv[1],'rb').read()[0x36780:]
v=struct.unpack('<%dh'%(len(d)//2),d)
z=[complex(v[2*k],v[2*k+1]) for k in range(len(v)//2)]
n=len(z); B=512
prof=[math.sqrt(sum(abs(x)**2 for x in z[b:b+B])/B/2) for b in range(0,n-B+1,B)]
print('rms per 512:', ' '.join('%d'%p for p in prof))
# envelope stat over strong part
strong=[x for b in range(0,n-B+1,B) if prof[b//B]>2*min(prof) for x in z[b:b+B]]
if strong:
    m2=sum(abs(x)**2 for x in strong)/len(strong); m4=sum(abs(x)**4 for x in strong)/len(strong)
    print('strong samples %d env %.2f'%(len(strong), m4/m2**2))
# FM discriminator over whole buffer
f=[cmath.phase(z[k]*z[k-1].conjugate()) for k in range(1,n)]
mf=sum(f)/len(f); f=[x-mf for x in f]
print('mean phase step %.4f rad/sample (=%.4f fs)'%(mf, mf/2/math.pi))
r0=sum(x*x for x in f)
best=[]
for lag in range(1500,2600):
    r=sum(f[k]*f[k-lag] for k in range(lag,len(f),2))*2/r0
    best.append((r,lag))
best.sort(reverse=True)
print('top autocorr lags of FM output (1500-2600):', ' '.join('%d:%.3f'%(l,r) for r,l in best[:6]))
for r,l in best[:1]:
    print(' if PAL line (64.000 us): fs = %.3f MHz ; if NTSC (63.556 us): fs = %.3f MHz'%(l/64.0, l/63.5556))
