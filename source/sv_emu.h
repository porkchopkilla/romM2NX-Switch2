// SPDX-License-Identifier: GPL-3.0-or-later
// Author: porkchopkiller
// Where each emulator keeps a game's saves and save states, and how they travel to and from RomM.
#ifndef SV_EMU_H
#define SV_EMU_H
#include <time.h>
enum { SP_GENERIC, SP_RETROARCH, SP_SW2NES, SP_SW2SNES, SP_SW2PS2, SP_PPSSPP, SP_DOLPHIN, SP_MELONDS, SP_NSWITCH };
enum { SV_SAVE, SV_STATE };
#define SV_TMP    "sdmc:/switch/romm/tmp"
#define SV_BACKUP "sdmc:/switch/romm/backups"

typedef struct {
    // filled in by the app
    int  rom_id, is_ra;                  // is_ra: routed through RetroArch
    char emu_name[48], nro[256], slug[48];
    char rom[700];                       // the game on the SD card, "" if it isn't downloaded
    char fsname[256];                    // RomM's file name, used when it isn't
    char user_sav[256], user_sta[256], user_games[256];   // folders from Settings (extra places to look)
    // worked out by sv_setup()
    int  profile;
    char tag[48];                        // emulator name RomM files the save under
    char id[24];                         // disc / game id where the emulator needs one
    char stem[4][256]; int nstem;        // names the emulator may have derived from the ROM; [0] is the one it uses
    char root[300];                      // the emulator's own data folder
    char lib[48], core[40];              // RetroArch: core folder name and core id
    char dir[2][400];                    // where a save / a state goes when there isn't one yet
    char note[256];                      // anything the user should know, "" if all is well
} SvGame;

typedef struct {
    int  kind, current;                  // current: in the place the emulator reads now
    char path[700], thumb[720];
    char key[40];                        // PS2: one save folder, or "*" for all of this game's
    char label[80], where[200];
    char upname[256], slot[24], tag[48]; // how it is sent
    long size; long mtime; int files;
} SvLocal;

const char* sv_core_for_slug(const char*slug);                      // RetroArch core id, NULL if none ships
void sv_setup(SvGame*g);
int  sv_scan(SvGame*g,SvLocal*out,int max);
int  sv_export(SvGame*g,const SvLocal*l,char*out,int osz,char*err,int esz);      // -> a file ready to upload
// What a server file would become here. Returns 0 if it can't be used (why explains), 1 fine, 2 usable with a warning.
int  sv_target(SvGame*g,int kind,const char*name,const char*tag,char*dst,int dsz,char*why,int wsz);
int  sv_restore(SvGame*g,int kind,const char*name,const char*tag,const char*file,char*msg,int msz);  // backs up first
int  sv_backup_current(SvGame*g,int kind,const char*dst,char*err,int esz);
void sv_thumb_target(SvGame*g,const char*dst,char*out,int osz);     // where the emulator expects a state's picture
void sv_clean_tmp(void);
long sv_file_size(const char*path);
int  sv_copy_file(const char*src,const char*dst);
int  sv_hash_file(const char*path,char out[33]);                     // the value RomM reports as content_hash
#endif
