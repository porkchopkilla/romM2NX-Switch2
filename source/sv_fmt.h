// SPDX-License-Identifier: GPL-3.0-or-later
// Author: porkchopkiller
// File formats the save engine needs: zip, RetroArch's RZIP, md5, disc ids and PS2 memory cards.
// Plain C + zlib, no console APIs, so all of it can be tested on a PC.
#ifndef SV_FMT_H
#define SV_FMT_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

typedef struct { unsigned char *d; size_t n, cap; } Buf;
void buf_free(Buf *b);
int  buf_add(Buf *b, const void *p, size_t n);                  // 1 ok, 0 out of memory

// ---- files (all return 1 on success, 0 on failure) ----
int  sv_exists(const char *path);
int  sv_isdir(const char *path);
long sv_size(const char *path);                                 // -1 if missing
int  sv_mkdirs(const char *path);                               // creates every missing level
int  sv_read(const char *path, Buf *out, size_t max);
int  sv_write_safe(const char *path, const void *d, size_t n);  // temp file, read back, then swap in
int  sv_copy(const char *src, const char *dst);

// ---- zip ----
typedef struct { char name[320]; Buf data; } ZEnt;
typedef struct { ZEnt *e; int n, cap; } ZList;
void zl_free(ZList *z);
int  zl_add(ZList *z, const char *name, const void *d, size_t n);
int  zip_write(const char *path, const ZList *z);
int  zip_read(const char *path, ZList *z, size_t max_total);    // refuses unsafe names and bad checksums
int  zip_first_name(const char *path, const char *exts, char *out, int osz);  // first entry with one of ".a.b.c"
int  is_zip(const char *path);

// ---- hashing: the same value RomM reports as content_hash ----
void md5_hex(const void *d, size_t n, char out[33]);
int  sv_content_hash(const char *path, char out[33]);

// ---- RZIP (RetroArch's compressed states / saves) ----
int  rzip_kind(const unsigned char *d, size_t n);               // 0 plain, 1 deflate, 2 zstd
int  rzip_unpack(const Buf *in, Buf *out);

// ---- ids read from the game itself ----
int  psp_disc_id(const char *rom, char *out, int n);            // ULUS10041
int  ps2_disc_id(const char *rom, char *out, int n);            // SLUS-20552
int  gcwii_disc_id(const char *rom, char *out, int n);          // GALE01 / RSBE01
int  id_from_name(const char *name, int dash, char *out, int n);// a [SLUS-20552] style tag in the file name

// ---- PS2 memory cards ----
typedef struct {
    unsigned char *pg;                 // logical pages, no spare area
    unsigned char *raw;                // the file as it was read (kept so untouched pages stay byte-identical)
    unsigned char *dirty;              // one flag per page
    uint32_t npages, page, ppc, ppb, clusters, alloc_off, alloc_end, root, ifc[32];
    int ecc;
    char err[120];
} Ps2Card;
typedef struct { char name[36]; char title[80]; long bytes; int files; } Ps2Save;
int  ps2_open(Ps2Card *c, const char *path);
int  ps2_format(Ps2Card *c);                                    // blank 8 MB card with ECC
void ps2_close(Ps2Card *c);
int  ps2_store(Ps2Card *c, const char *path);                   // sv_write_safe of the whole image
int  ps2_list(Ps2Card *c, Ps2Save *out, int max);
int  ps2_has(Ps2Card *c, const char *folder);
int  ps2_remove(Ps2Card *c, const char *folder);
int  ps2_copy(Ps2Card *dst, Ps2Card *src, const char *folder);  // replaces the folder in dst
int  ps2_put(Ps2Card *dst, const char *folder, const ZList *files);
int  ps2_folder_hash(Ps2Card *c, const char *folder, char out[33]);
int  ps2_check(Ps2Card *c);                                     // walks every chain; 1 = consistent
long ps2_free_bytes(Ps2Card *c);
int  ps2_from_psu(Ps2Card *dst, const Buf *psu, char *folder, int fsz);
#endif
