#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# iqan.py FILE HEXOFFSET LENGTH: stats, autocorrelation and averaged spectrum of an int16 IQ block (pure Python).
import sys, struct, cmath, math
f, off, length = sys.argv[1], int(sys.argv[2],16), int(sys.argv[3])
d = open(f,'rb').read()[off:off+length]
v = struct.unpack('<%dh' % (len(d)//2), d)
z = [complex(v[2*k], v[2*k+1]) for k in range(len(v)//2)]
n = len(z)
print('complex samples', n)
# rms profile per 4 KB
prof=[]
for b in range(0, n, 1024):
    blk=z[b:b+1024]; prof.append(math.sqrt(sum(abs(x)**2 for x in blk)/len(blk)/2))
print('rms per 4KB block (first 40):', ' '.join('%.0f'%p for p in prof[:40]))
print('rms min/max', min(prof), max(prof))
# autocorrelation normalized
r0 = sum(abs(x)**2 for x in z)
for lag in (1,2,3,4,8):
    r = sum(z[k]*z[k-lag].conjugate() for k in range(lag,n))
    print('lag %d |r|/r0 = %.3f  phase %+.3f rad' % (lag, abs(r)/r0, cmath.phase(r)))
# real-valued checks: I vs Q of next sample, I(k) vs I(k+1)
def corr(a,b):
    ma=sum(a)/len(a); mb=sum(b)/len(b)
    sa=math.sqrt(sum((x-ma)**2 for x in a)); sb=math.sqrt(sum((x-mb)**2 for x in b))
    return sum((x-ma)*(y-mb) for x,y in zip(a,b))/(sa*sb)
ri=[x.real for x in z]; rq=[x.imag for x in z]
print('corr I[k],I[k+1] %.3f  I[k],Q[k] %.3f  even/odd sample rms %.1f %.1f' % (corr(ri[:-1],ri[1:]), corr(ri,rq),
      math.sqrt(sum(abs(x)**2 for x in z[0::2])/len(z[0::2])/2), math.sqrt(sum(abs(x)**2 for x in z[1::2])/len(z[1::2])/2)))
# averaged PSD with radix-2 FFT
def fft(a):
    N=len(a)
    if N==1: return a
    e=fft(a[0::2]); o=fft(a[1::2])
    t=[cmath.exp(-2j*math.pi*k/N)*o[k] for k in range(N//2)]
    return [e[k]+t[k] for k in range(N//2)]+[e[k]-t[k] for k in range(N//2)]
N=256; acc=[0.0]*N; cnt=0
w=[0.5-0.5*math.cos(2*math.pi*k/N) for k in range(N)]
for b in range(0, n-N, N*2):
    X=fft([z[b+k]*w[k] for k in range(N)])
    for k in range(N): acc[k]+=abs(X[k])**2
    cnt+=1
psd=[10*math.log10(acc[(k+N//2)%N]/cnt+1e-9) for k in range(N)]
mx=max(psd)
print('PSD (dB rel max), 256 bins over -fs/2..fs/2, every 8th bin:')
print(' '.join('%.0f'%(p-mx) for p in psd[::8]))
above=[k for k in range(N) if psd[k]-mx>-6]
print('bins within 6 dB of max: %d of %d (%.2f of fs)' % (len(above), N, len(above)/N))
