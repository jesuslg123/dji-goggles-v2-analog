#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# lines.py DUMP OUT.png: FM-demodulate the frozen part (0xFAD76780+24 KB) of a FAD40000 dump, measure the video
# line period from the per-line sync event and render the aligned lines as an image.

import sys,struct,math,cmath,zlib
b=open(sys.argv[1],'rb').read()[0x36780+24*1024:]
v=struct.unpack('<%dh'%(len(b)//2),b); z=[complex(v[2*k],v[2*k+1]) for k in range(len(v)//2)]
f=[cmath.phase(z[k]*z[k-1].conjugate()) for k in range(1,len(z))]
# smooth with 31-sample moving average (~1 us)
W=31; c=[0.0]
for x in f: c.append(c[-1]+x)
s=[(c[k+W]-c[k])/W for k in range(len(f)-W)]
# locate per-line maximum of smoothed signal (the strong positive event), window = 1952
P=1952; peaks=[]
k=0
first=max(range(0,P),key=lambda i:s[i])
pos=first
while pos+P//2 < len(s):
    lo=max(0,pos-150); hi=min(len(s),pos+150)
    m=max(range(lo,hi),key=lambda i:s[i]); peaks.append(m); pos=m+P
d=[peaks[i+1]-peaks[i] for i in range(len(peaks)-1)]
print('lines found', len(peaks), 'periods:', d)
good=[x for x in d if abs(x-1952)<60]
per=(peaks[-1]-peaks[0])/(len(peaks)-1)
print('mean period %.2f samples (median %d)'%(per, sorted(good)[len(good)//2]))
for name,us in (('NTSC 63.5556us',63.5556),('PAL 64.000us',64.0)):
    print('  %s -> fs = %.3f MHz'%(name, per/us))
# line image: rows = lines aligned on peaks, inst. freq mapped to gray
rows=[]; L=int(round(per))
lo_v=sorted(s)[len(s)//50]; hi_v=sorted(s)[-len(s)//50]
for p in peaks[:-1]:
    seg=s[p-200:p-200+L] if p>=200 else None
    if seg is None or len(seg)<L: continue
    rows.append(bytes(max(0,min(255,int(255*(x-lo_v)/(hi_v-lo_v)))) for x in seg))
H=len(rows); Wd=L
raw=b''.join(b'\x00'+r for r in rows for _ in range(4))
def chunk(t,dd): return struct.pack('>I',len(dd))+t+dd+struct.pack('>I',zlib.crc32(t+dd)&0xffffffff)
png=b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',Wd,H*4,8,0,0,0,0))+chunk(b'IDAT',zlib.compress(raw))+chunk(b'IEND',b'')
open(sys.argv[2],'wb').write(png); print('image', Wd,'x',H,'lines (each row x4)')
