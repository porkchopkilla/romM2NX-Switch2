// SPDX-License-Identifier: GPL-3.0-or-later
// Author: porkchopkiller
// The platform icons, linked straight into the .nro (see assets/ATTRIBUTION.md). The path is relative to build/,
// where the Makefile runs the compiler.
#include "icons.h"
#include <string.h>
#include <strings.h>
#include <stdint.h>
#ifndef ICON_PAK
#define ICON_PAK "../assets/icons.pak"
#endif
__asm__(
    ".section .rodata.icons,\"a\"\n"
    ".balign 16\n"
    ".global icons_pak\n.hidden icons_pak\nicons_pak:\n"
    ".incbin \"" ICON_PAK "\"\n"
    ".global icons_pak_end\n.hidden icons_pak_end\nicons_pak_end:\n"
    ".byte 0\n"
    ".previous\n");
extern const unsigned char icons_pak[] __attribute__((visibility("hidden"))), icons_pak_end[] __attribute__((visibility("hidden")));
static uint32_t le(const unsigned char*p){ return p[0]|(p[1]<<8)|(p[2]<<16)|((uint32_t)p[3]<<24); }
const unsigned char* icon_png(const char*slug,int*len){
    if(memcmp(icons_pak,"RMI1",4)) return NULL;
    int lo=0,hi=(int)le(icons_pak+4)-1;
    while(lo<=hi){ int m=(lo+hi)/2; const unsigned char*e=icons_pak+8+m*48; int c=strcasecmp(slug,(const char*)e);
        if(!c){ uint32_t o=le(e+40),n=le(e+44); if(icons_pak+o+n>icons_pak_end) return NULL; *len=(int)n; return icons_pak+o; }
        if(c<0) hi=m-1; else lo=m+1; }
    return NULL;
}
