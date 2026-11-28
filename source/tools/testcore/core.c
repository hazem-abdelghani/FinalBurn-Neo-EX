#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include "libretro.h"
#define EX __declspec(dllexport)
static retro_environment_t env; static retro_video_refresh_t vid; static retro_audio_sample_batch_t aud;
static uint32_t fb[320*240];
static unsigned char wram[1024];          /* a little work RAM for trying the RAM search: a lives counter at 0x20 (Start takes one off), a frame counter at 0x40 */
EX void retro_set_environment(retro_environment_t e){env=e;}
EX void retro_set_video_refresh(retro_video_refresh_t v){vid=v;}
EX void retro_set_audio_sample(retro_audio_sample_t a){}
EX void retro_set_audio_sample_batch(retro_audio_sample_batch_t a){aud=a;}
EX void retro_set_input_poll(retro_input_poll_t p){}
static retro_input_state_t ist;
EX void retro_set_input_state(retro_input_state_t s){ist=s;}
EX void retro_init(void){}
EX void retro_deinit(void){}
EX unsigned retro_api_version(void){return 1;}
EX void retro_get_system_info(struct retro_system_info*i){memset(i,0,sizeof*i);i->library_name="fake";i->library_version="0";i->valid_extensions="zip";i->need_fullpath=true;}
EX void retro_get_system_av_info(struct retro_system_av_info*i){memset(i,0,sizeof*i);i->geometry.base_width=320;i->geometry.base_height=240;i->geometry.max_width=320;i->geometry.max_height=240;i->geometry.aspect_ratio=4.0f/3;i->timing.fps=60;i->timing.sample_rate=48000;}
static unsigned dev0;
EX void retro_set_controller_port_device(unsigned p,unsigned d){ if(p==0) dev0=d; }
EX void retro_reset(void){}
static const char*lives="3";
EX void retro_run(void){
  struct retro_variable v={"fbneo-dipswitch-fake-Lives",NULL}; int i;
  bool up=false; env(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE,&up);
  if(env(RETRO_ENVIRONMENT_GET_VARIABLE,&v)&&v.value) lives=v.value;
  { struct retro_variable c={"fbneo-cheat-0-fake-Infinite_Lives",NULL}; static int ch; if(env(RETRO_ENVIRONMENT_GET_VARIABLE,&c)&&c.value) ch=(c.value[0]=='1'); if(ch){for(i=0;i<320*240;i++) fb[i]=0x00FFFF00; vid(fb,320,240,320*4); return;} }
  for(i=0;i<320*240;i++) fb[i]= (lives[0]=='5')?0x00FF0000:(lives[0]=='2'?0x0000FF00:0x000000FF);
  if(ist&&ist(0,RETRO_DEVICE_JOYPAD,0,RETRO_DEVICE_ID_JOYPAD_R3)) for(i=0;i<320*240;i++) fb[i]=0x00FFFFFF;
  if(dev0==RETRO_DEVICE_LIGHTGUN&&ist){
    int x=ist(0,RETRO_DEVICE_LIGHTGUN,0,RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X), y=ist(0,RETRO_DEVICE_LIGHTGUN,0,RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y);
    int off=ist(0,RETRO_DEVICE_LIGHTGUN,0,RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN), trg=ist(0,RETRO_DEVICE_LIGHTGUN,0,RETRO_DEVICE_ID_LIGHTGUN_TRIGGER);
    int px=(x+0x7fff)*320/0xFFFF, py=(y+0x7fff)*240/0xFFFF, a,b;
    for(i=0;i<320*240;i++) fb[i]=0;
    if(!off) for(a=-3;a<=3;a++) for(b=-3;b<=3;b++){int xx=px+a,yy=py+b; if(xx>=0&&xx<320&&yy>=0&&yy<240) fb[yy*320+xx]=trg?0x0000FF00:0x00FFFFFF;}
  }
  if((dev0&0xff)==RETRO_DEVICE_MOUSE&&ist){
    static int mx=160,my=120; int a,b;
    mx+=ist(0,RETRO_DEVICE_MOUSE,0,RETRO_DEVICE_ID_MOUSE_X); my+=ist(0,RETRO_DEVICE_MOUSE,0,RETRO_DEVICE_ID_MOUSE_Y);
    for(i=0;i<320*240;i++) fb[i]=0;
    for(a=-3;a<=3;a++) for(b=-3;b<=3;b++){int xx=mx+a,yy=my+b; if(xx>=0&&xx<320&&yy>=0&&yy<240) fb[yy*320+xx]=0x00FFFFFF;}
  }
  { static int was; int st=ist&&ist(0,RETRO_DEVICE_JOYPAD,0,RETRO_DEVICE_ID_JOYPAD_START); if(st&&!was&&wram[0x20]>0) wram[0x20]--; was=st; }
  { unsigned fc=wram[0x40]|(wram[0x41]<<8); fc++; wram[0x40]=(unsigned char)fc; wram[0x41]=(unsigned char)(fc>>8); }
  { unsigned char L=wram[0x20]; uint32_t col=L==3?0x000000FF:L==2?0x0000FF00:L==9?0x00FF0000:0x00FFFFFF; if(!(dev0==RETRO_DEVICE_LIGHTGUN||(dev0&0xff)==RETRO_DEVICE_MOUSE)) for(i=0;i<320*240;i++) fb[i]=col; }
  vid(fb,320,240,320*4);
  { static int16_t s[800*2]; aud(s,800); }
}
EX size_t retro_serialize_size(void){return 64;}
EX bool retro_serialize(void*d,size_t n){memset(d,0,n);return true;}
EX bool retro_unserialize(const void*d,size_t n){return true;}
EX bool retro_load_game(const struct retro_game_info*g){
  static struct retro_variable vars[]={{"fbneo-dipswitch-fake-Lives","Lives; 3|2|5"},{"fbneo-dipswitch-fake-Difficulty","Difficulty; Normal|Easy|Hard|Hardest"},{"fbneo-frameskip","Frameskip; 0|1|2"},{"fbneo-cheat-0-fake-Infinite_Lives","[Cheat][fake] Infinite Lives; 0 - Off|1 - On"},{"fbneo-cheat-1-fake-Max_Power","[Cheat][fake] Max Power; 0 - Off|1 - On|2 - Double"},{NULL,NULL}};
  enum retro_pixel_format f=RETRO_PIXEL_FORMAT_XRGB8888; env(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT,&f);
  static struct retro_input_descriptor d[]={{0,RETRO_DEVICE_JOYPAD,0,RETRO_DEVICE_ID_JOYPAD_R3,"Service 1"},{0,RETRO_DEVICE_JOYPAD,0,RETRO_DEVICE_ID_JOYPAD_START,"1P Start"},{0,0,0,0,NULL}};
  env(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,d);
  env(RETRO_ENVIRONMENT_SET_VARIABLES,vars);
  memset(wram,0,sizeof wram); wram[0x20]=3; wram[0x30]=7; wram[0x50]=3;
  { static struct retro_memory_descriptor md; static struct retro_memory_map mm; memset(&md,0,sizeof md); md.ptr=wram; md.start=0xFF0000; md.len=sizeof wram; md.flags=RETRO_MEMDESC_SYSTEM_RAM; md.addrspace="fake RAM"; mm.descriptors=&md; mm.num_descriptors=1; env(RETRO_ENVIRONMENT_SET_MEMORY_MAPS,&mm); }
  { struct retro_variable r={"fbneo-cheat-0-fake-Infinite_Lives","0 - Off"}; env(RETRO_ENVIRONMENT_SET_VARIABLE,&r); }
  return true;}
EX void retro_unload_game(void){}
EX void*retro_get_memory_data(unsigned i){return 0;}
EX size_t retro_get_memory_size(unsigned i){return 0;}
EX unsigned retro_get_region(void){return 0;}
