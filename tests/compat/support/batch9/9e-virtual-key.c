#define _GNU_SOURCE
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include <sys/mman.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <stdio.h>
#include "virtual-keyboard.h"
static struct wl_seat*seat;static struct zwp_virtual_keyboard_manager_v1*m;
static void global(void*d,struct wl_registry*r,uint32_t name,const char*i,uint32_t v){if(!strcmp(i,"wl_seat"))seat=wl_registry_bind(r,name,&wl_seat_interface,1);if(!strcmp(i,"zwp_virtual_keyboard_manager_v1"))m=wl_registry_bind(r,name,&zwp_virtual_keyboard_manager_v1_interface,1);}
static void gone(void*d,struct wl_registry*r,uint32_t n){}
int main(int argc,char**argv){struct wl_display*d=wl_display_connect(0);if(!d)return 2;struct wl_registry*r=wl_display_get_registry(d);struct wl_registry_listener l={global,gone};wl_registry_add_listener(r,&l,0);wl_display_roundtrip(d);if(!m||!seat)return 3;struct xkb_context*c=xkb_context_new(0);struct xkb_rule_names names={.layout="us"};struct xkb_keymap*k=xkb_keymap_new_from_names(c,&names,0);char*t=xkb_keymap_get_as_string(k,XKB_KEYMAP_FORMAT_TEXT_V1);int fd=memfd_create("9e-private-keymap",0);size_t n=strlen(t)+1;ftruncate(fd,n);write(fd,t,n);struct zwp_virtual_keyboard_v1*v=zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(m,seat);zwp_virtual_keyboard_v1_keymap(v,1,fd,n);wl_display_roundtrip(d);usleep(150000);int stream=argc==2&&!strcmp(argv[1],"-");for(int i=1;stream||i<(argc>1?argc:2);i++){char buf[128];if(stream){if(!fgets(buf,sizeof(buf),stdin))break;}else{strncpy(buf,argc>1?argv[i]:"30",127);buf[127]=0;}int keys[12],count=0;for(char*part=strtok(buf,"+");part&&count<12;part=strtok(0,"+"))keys[count++]=atoi(part);uint32_t mods=0;for(int j=0;j<count;j++){int key=keys[j];zwp_virtual_keyboard_v1_key(v,100,key,1);if(key==29||key==97)mods|=4;if(key==42||key==54)mods|=1;if(key==56||key==100)mods|=8;zwp_virtual_keyboard_v1_modifiers(v,mods,0,0,0);wl_display_roundtrip(d);usleep(40000);}usleep(100000);for(int j=count-1;j>=0;j--){int key=keys[j];zwp_virtual_keyboard_v1_key(v,200,key,0);if(key==29||key==97)mods&=~4;if(key==42||key==54)mods&=~1;if(key==56||key==100)mods&=~8;zwp_virtual_keyboard_v1_modifiers(v,mods,0,0,0);wl_display_roundtrip(d);usleep(40000);}usleep(300000);}zwp_virtual_keyboard_v1_destroy(v);wl_display_roundtrip(d);close(fd);free(t);xkb_keymap_unref(k);xkb_context_unref(c);wl_display_disconnect(d);return 0;}
