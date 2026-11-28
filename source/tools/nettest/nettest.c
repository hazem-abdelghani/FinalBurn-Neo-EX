/* nettest: runs the real netplay.c as host or guest over localhost. Usage: nettest h <pcs> | nettest g */
#include <windows.h>
#include <stdio.h>
#include "netplay.h"
#include <stdarg.h>
void gui_log(const char *f,...){va_list a;va_start(a,f);vprintf(f,a);printf("\n");va_end(a);fflush(stdout);}
void gui_utf8_trim(char *s){}
static int pre(char*e,int n){return 1;}
static void col(np_info*i){memset(i,0,sizeof(*i));}
static void nop(void){}
static unsigned long long hs(void){return 0;}
static const char*title(void){return "t";}
static void msg(const char*t,int l){printf("MSG %s\n",t);fflush(stdout);}
void netplay_test_drop(void);
int main(int argc,char**argv){
  np_host_t h={pre,col,nop,nop,hs,title,msg}; char err[200]; int host=argc>1&&argv[1][0]=='h'; int f=0,spins=0; int pcs=argc>2?atoi(argv[2]):2;
  netplay_init(&h);
  if(host){ if(!netplay_host(55499,"",1,pcs,err,200)){printf("hosterr %s\n",err);return 1;} }
  else { if(!netplay_join_start("127.0.0.1",55499,"",err,200)){printf("joinerr %s\n",err);return 1;} int r; while((r=netplay_join_poll(err,200))==0) Sleep(50); if(r<0){printf("jf %s\n",err);return 1;} }
  while(f<300 && spins<4000){
    netplay_poll();
    if(netplay_active() && netplay_frame_ready()){
      unsigned short p[4]; unsigned char xl[NP_XTRA],xo[4][NP_XTRA]; netplay_frame_begin();
      int me=netplay_node();
      p[0]=(unsigned short)((me+1)*0x1000+(f&15)); p[1]=(unsigned short)((me+1)*0x100+(f&15)); p[2]=p[3]=0;
      memset(xl,0,NP_XTRA); xl[0]=(unsigned char)((me+1)*0x10)+(f&15); xl[35]=(unsigned char)(f&15);
      netplay_apply_input(p,xl,xo); netplay_frame_end();
      if(f%50==5) printf("f%d %04x %04x %04x %04x x %02x %02x %02x %02x\n",f,p[0],p[1],p[2],p[3],xo[0][0],xo[1][0],xo[2][0],xo[3][0]);
      if(argc>3 && f==100 && host) { printf("DROP\n"); netplay_test_drop(); }
      f++; spins=0;
    } else { Sleep(2); spins++; }
  }
  printf("node %d frames %d\n",netplay_node(),f); fflush(stdout); netplay_shutdown(); return 0; }
