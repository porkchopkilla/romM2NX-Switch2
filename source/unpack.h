// SPDX-License-Identifier: GPL-3.0-or-later
// Author: porkchopkiller
// Unpacks a game out of a .zip, .7z or .rar. Only archives with exactly one game file inside are touched.
#pragma once
#include <stddef.h>
#include <stdint.h>
enum { UNP_NONE, UNP_ZIP, UNP_7Z, UNP_RAR };
typedef struct { int type, index, files; long long size; uint32_t crc; char inner[256], ext[16], head[32]; char why[200]; } UnpInfo;     // why: for people, if it can't be unpacked
int unp_type(const char*path);                    // by its first bytes AND its extension, so nothing else is ever opened. UNP_NONE: not an archive
int unp_look(const char*path,UnpInfo*u);          // 1: one game inside, u says which and how big. 0: see u->why
// Writes the game to fd and compares its checksum with the archive's. Slow, for a thread. 1 = all there and correct.
int unp_run(const char*path,const UnpInfo*u,int fd,volatile long long*done,volatile int*stop,char*why,int wn);
// --- between the unpack_*.c files
typedef struct { int n, idx, odd; UnpInfo*u; int docs; } UnpList;
void unp_entry(UnpList*l,int index,const char*name,long long size,int has_crc,uint32_t crc,const char*problem);   // problem: why this one can't be read, or NULL
typedef struct { int fd; uint8_t*buf; size_t n; uint32_t crc; long long total, limit; volatile long long*done; volatile int*stop; int err; } UnpOut;
int  unp_put(UnpOut*o,const void*p,size_t n);     // 0 = give up
int  unp_7z_look(const char*path,UnpList*l);   int unp_7z_run(const char*path,const UnpInfo*u,UnpOut*o,char*why,int wn);
int  unp_rar_look(const char*path,UnpList*l);  int unp_rar_run(const char*path,const UnpInfo*u,UnpOut*o,char*why,int wn);
