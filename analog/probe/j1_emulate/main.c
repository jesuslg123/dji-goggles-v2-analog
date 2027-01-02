/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Calls the H.264 encoder driver inside DJI's cp_RTOSa.bin and prints the registers it sets for each picture.
 * Its logging, memory, locks and the wait for the hardware are replaced; the registers are plain memory.
 * Started by run.sh. What came out is in include/j1_words.h.
 */
#include <stdint.h>
typedef uint32_t u;
static void w0(const char*s){register int r0 asm("r0")=4;register const char*r1 asm("r1")=s;asm volatile("svc 0x123456":"+r"(r0):"r"(r1):"memory","lr");}
static void hx(u v){char b[10];for(int i=0;i<8;i++){int d=(v>>(28-4*i))&15;b[i]=d<10?'0'+d:'a'+d-10;}b[8]=' ';b[9]=0;w0(b);}
void quit(void){register int r0 asm("r0")=0x18;register int r1 asm("r1")=0x20026;asm volatile("svc 0x123456"::"r"(r0),"r"(r1));for(;;);}
void fault(u pc,u a){w0("FAULT pc ");hx(pc);hx(a);w0("\n");quit();}
void*memset(void*d,int c,__SIZE_TYPE__ n){char*p=d;while(n--)*p++=c;return d;}
static u heap=0x12000000, ddr=0;           /* DDR: seen by the CPU at 0x48000000, "physical" 0xD0000000 */
static void *my_malloc(u n){u p=heap;heap+=(n+31)&~31u;memset((void*)p,0,n);return(void*)p;}
static int zero(void){return 0;}
static int mylog(const char*s){w0("  log: ");w0(s);return 0;}
static int vmem(u pool,u size,u*o){(void)pool;ddr=(ddr+4095)&~4095u;o[0]=size;o[1]=0x48000000+ddr;o[2]=0xD0000000+ddr;w0("  alloc ");hx(size);hx(o[2]);w0("\n");ddr+=size;return 0;}
#define R ((volatile u*)0xFD208000)
static int nfr;
static int mywait(void*a,int b,u*n,u*st){(void)a;(void)b;w0("FRAME ");hx(nfr);w0("\n");
 for(int i=0;i<0x640;i+=4){ if(R[i/4]){w0("REG ");hx(i);hx(R[i/4]);w0("\n");}}
 if(n)*n=1;*st=1;R[0x94/4]=20000;nfr++;return 0;}
static void hook(u a,void*f){((u*)a)[0]=0xe51ff004;((u*)a)[1]=(u)f;asm volatile("dsb;mcr p15,0,%0,c7,c5,0;isb"::"r"(0));}
int main(void){
 hook(0x101817d8,my_malloc);hook(0x101817f0,zero);hook(0x10022920,mylog);hook(0x100227d8,zero);hook(0x1015635c,zero);
 hook(0x1011e694,zero);hook(0x1011e6f0,zero);hook(0x1011e740,zero);hook(0x1011e778,zero);hook(0x1011e75c,zero);
 hook(0x10143bb4,vmem);hook(0x1011e0ac,mywait);
 static u c[27],f[54],h; 
 c[0]=1;c[1]=W;c[2]=H;c[3]=STRIDE;c[4]=0;c[5]=YOFF;c[6]=CW;c[7]=CH;c[8]=0;c[12]=1;c[15]=1;c[16]=FPS;c[17]=1;c[18]=1;c[20]=14;c[21]=42;c[22]=27;c[23]=SLICES;
 w0("create ");hx(((int(*)(u*,u*))0x101428c8)(c,&h));w0("\n");
 u out=0xD8000000,ov=0x12800000;
 memset(f,0,sizeof f);f[0]=1;f[42]=f[43]=ov;f[44]=f[45]=out;f[46]=f[47]=720*480;
 w0("start ");hx(((int(*)(u,u*))0x10142d5c)(h,f));w0("len ");hx(f[48]);w0("\nHEAD ");
 for(u i=0;i<f[48];i+=4){u v=*(u*)(ov+i);hx(__builtin_bswap32(v));}w0("\n");
 for(int k=0;k<FRAMES;k++){memset(f,0,sizeof f);f[0]=k%FPS==0;f[1]=f[2]=BITS;f[3]=0;f[4]=1;f[5]=0;f[6]=~0u;
  f[40]=0xC1000000+k*0x100000;f[41]=0xC1080000+k*0x100000;f[42]=f[43]=ov;f[44]=f[45]=out+k*0x100000;f[46]=f[47]=720*480;
  w0("encode ");hx(((int(*)(u,u*))0x101430b0)(h,f));w0("len ");hx(f[48]);hx(f[37]);hx(f[38]);w0("\n");}
 return 0;}
