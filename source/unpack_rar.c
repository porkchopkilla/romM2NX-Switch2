// SPDX-License-Identifier: GPL-3.0-or-later
// Author: porkchopkiller
// .rar (old and RAR5), with Sven Hesse's dmc_unrar (unrar/, GPL 2 or later).
#include "unpack.h"
#define DMC_UNRAR_DISABLE_WIN32 1
#define DMC_UNRAR_DISABLE_BE32TOH_BE64TOH 1
#define DMC_UNRAR_MAX_FILE_SIZE ((uint64_t)128*1024u*1024u*1024u)       // discs go up to 100 GB; the free space is checked before
#define DMC_UNRAR_MAX_COMPRESSION_RATIO (200000u)                      // disc images can be mostly empty
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "unrar/dmc_unrar.c"
#pragma GCC diagnostic pop
static const char* reason(dmc_unrar_return r){ switch(r){
    case DMC_UNRAR_ARCHIVE_UNSUPPORTED_ENCRYPTED: case DMC_UNRAR_FILE_UNSUPPORTED_ENCRYPTED: return "It is protected with a password";
    case DMC_UNRAR_ARCHIVE_UNSUPPORTED_VOLUMES: case DMC_UNRAR_FILE_UNSUPPORTED_SPLIT: return "It is one part of a split archive";
    case DMC_UNRAR_ALLOC_FAIL: return "The console doesn't have enough free memory for this one";
    case DMC_UNRAR_FILE_CRC32_FAIL: return "It is damaged: the game inside doesn't match its checksum";
    case DMC_UNRAR_FILE_UNSUPPORTED_VERSION: case DMC_UNRAR_FILE_UNSUPPORTED_METHOD: case DMC_UNRAR_FILE_UNSUPPORTED_LARGE: case DMC_UNRAR_FILE_UNSUPPORTED_LINK: case DMC_UNRAR_30_DISABLED_FEATURE_PPMD: case DMC_UNRAR_30_DISABLED_FEATURE_FILTERS: case DMC_UNRAR_ARCHIVE_UNSUPPORTED_ANCIENT: return "It uses a kind of compression romM2NX can't read";
    default: return "It is damaged or incomplete"; } }
int unp_rar_look(const char*path,UnpList*l){
    dmc_unrar_archive a; dmc_unrar_return r=dmc_unrar_archive_init(&a); if(r==DMC_UNRAR_OK) r=dmc_unrar_archive_open_path(&a,path); if(r!=DMC_UNRAR_OK){ snprintf(l->u->why,sizeof l->u->why,"%s",reason(r)); return 0; }
    dmc_unrar_size_t n=dmc_unrar_get_file_count(&a); for(dmc_unrar_size_t i=0;i<n;i++){ if(dmc_unrar_file_is_directory(&a,i)) continue; char nm[2048]; dmc_unrar_size_t k=dmc_unrar_get_filename(&a,i,nm,sizeof nm); if(!k) snprintf(nm,sizeof nm,"?"); nm[sizeof nm-1]=0; dmc_unrar_unicode_make_valid_utf8(nm);
        const dmc_unrar_file*f=dmc_unrar_get_file_stat(&a,i); dmc_unrar_return s=dmc_unrar_file_is_supported(&a,i); unp_entry(l,(int)i,nm,f?(long long)f->uncompressed_size:0,f&&f->has_crc,f?f->crc:0,s==DMC_UNRAR_OK?NULL:reason(s)); }
    dmc_unrar_archive_close(&a); return 1; }
static bool put(void*o,void**b,dmc_unrar_size_t*bs,dmc_unrar_size_t n,dmc_unrar_return*e){ (void)bs; if(unp_put(o,*b,(size_t)n)) return true; *e=DMC_UNRAR_USER_CANCEL; return false; }
static bool go_on(void*o){ return !*((UnpOut*)o)->stop; }
int unp_rar_run(const char*path,const UnpInfo*u,UnpOut*o,char*why,int wn){
    dmc_unrar_archive a; dmc_unrar_return r=dmc_unrar_archive_init(&a); if(r==DMC_UNRAR_OK){ a.cancel.func=go_on; a.cancel.opaque=o; r=dmc_unrar_archive_open_path(&a,path); }
    if(r==DMC_UNRAR_OK){ dmc_unrar_size_t got=0; r=dmc_unrar_extract_file_with_callback(&a,(dmc_unrar_size_t)u->index,NULL,1<<18,&got,true,o,put); dmc_unrar_archive_close(&a); }
    if(r!=DMC_UNRAR_OK) snprintf(why,wn,"%s",reason(r)); return r==DMC_UNRAR_OK; }
