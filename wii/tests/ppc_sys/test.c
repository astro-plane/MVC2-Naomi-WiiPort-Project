#include <stdint.h>
#include <stddef.h>
#include "coro.h"
/* stubs */
static char heap[1<<16] __attribute__((aligned(16))); static unsigned hp;
void* calloc(size_t n,size_t s){void*p=heap+hp;hp+=(n*s+15)&~15u;for(size_t i=0;i<n*s;i++)((char*)p)[i]=0;return p;}
void* memalign(size_t a,size_t s){void*p=heap+hp;hp+=(s+15)&~15u;return p;}
void free(void*p){} void abort(void){for(;;);}
void* memset(void*d,int c,size_t n){char*p=d;while(n--)*p++=c;return d;}
int fprintf(void*f,const char*s,...){return 0;} void* stderr; char _impure_ptr[256];
volatile int log_[16]; volatile int li; volatile double fl;
coro *A,*B,*M;
void fa(void*arg){ int x=(int)(intptr_t)arg; double d=1.5; for(int i=0;i<3;i++){ x+=10; d*=2; log_[li++]=x; coro_switch(M); log_[li++]=(int)d; } coro_switch(M); }
int run(void){
  M=coro_self(); A=coro_create(fa,(void*)100,4096);
  int keep1=0x1111,keep2=0x2222; double kd=3.25;
  for(int i=0;i<3;i++){ coro_switch(A); keep1+=i; kd+=0.5; }
  coro_switch(A);
  return keep1+keep2+(int)(kd*4) + (int)(((uintptr_t)A)&0);
}
int dv(int a,int b){return a/b;} unsigned dvu(unsigned a,unsigned b){return a/b;}
void _start(void){ __asm__ volatile("lis 1,0x8\n"); }
