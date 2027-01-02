// SPDX-License-Identifier: GPL-3.0-or-later
// Author: porkchopkiller
// romM2NX — a native RomM client for the jailbroken Switch 2 (kaiHEN / Ounce).
// GLES UI with selectable looks. Backend: config, auth, browse, parallel chunked ROM download,
// save / save-state sync (formats in sv_fmt.c, emulators in sv_emu.c) and launching.
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <math.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <dirent.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <switch.h>
#include <zlib.h>
#include "dupes.h"
#include "unpack.h"
#include "net.h"
#include <curl/curl.h>     // for the GitHub self-updater only, the RomM server goes through net.c
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include "cJSON.h"
#include "icons.h"
#include "sv_emu.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_SIMD
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#include "stb_image.h"

#define BASE_DIR    "sdmc:/switch/romm"
#define DL_DIR      "sdmc:/switch/romm/downloads"
#define LOG_PATH    "sdmc:/switch/romm/log.txt"
#define CONFIG_PATH "sdmc:/switch/romm/config.ini"
#define INST_PATH   "sdmc:/switch/romm/installed.idx"   // rom id -> exact on-disk path of its downloaded file
#define CONNECT_TIMEOUT_MS 5000
#define RECV_TIMEOUT_SEC   10
#define FAR_TIMEOUT_SEC    15      // over the internet
#define PAGE_LIMIT  50      // first page of a list, so it shows quickly
#define PAGE_BIG    100     // the rest, in the background
#define ROMS_SLIM   "&with_provider_metadata=false&with_char_index=false&with_filter_values=false&with_files=false"   // newer servers leave out what isn't used here, older ones ignore it
#define MAX_TEX     256     // covers kept in graphics memory; the ones seen longest ago make room
#define GRID_COLS   6

#define ROMM_VER "2.2.0"

// ------------------------------------------------------------------ backend
static NetAddr g_srv;                       // the server's address, http or https
static Mutex g_srvm;                        // every thread reads it
static char g_user[64] = "", g_pass[64] = "";
static int have_server(void){ return g_srv.host[0]!=0; }
static char g_resp[524288];

#define SLUG_SZ 96      // folders RomM doesn't recognise are systems with a long name: "Sony PlayStation 2 (USA) (20131025) [Redump]"
typedef struct { int id; char name[128]; char platform[96]; char slug[SLUG_SZ]; char path[256];
                 char fsname[160];                                     // RomM fs_name: the exact on-disk filename it downloads as
                 char cover[256], coverl[256]; GLuint tex; int texw, texh; int cover_state; int installed;     // cover_state: 0 not loaded, 1 loaded, 2 none, 3 failed (again after retry)
                 char*desc; int desc_state; long size; float tint[3];                                       // desc_state: 0 untried, 1 loaded (desc is ours to free), 2 none
                 long seen; double retry; uint8_t tries, cached, hidden, owned; DupInfo dup; } Game;                // cached: the cover is on the SD card. hidden: another version is listed instead. owned: another version is on this console
static Game*g_games = NULL;
static int  g_gcap = 0, g_listgen = 0;   // room in g_games/g_vidx; changes whenever another list is loaded
static int  g_ngames = 0;
static int  g_total = 0;      // total games the server reports for this platform
static int  g_offset = 0;     // next offset to request (lazy paging)
static int  g_cur_pid = 0;    // current platform id
static int  g_texcount = 0;   // loaded cover textures (capped by MAX_TEX)
// ---- library view: search / sort / filter over g_games -----------------------
// g_vidx maps on-screen positions -> indices into g_games; the library list and
// its selection index (gsel) work in this view space, rebuilt by rebuild_view().
static char g_search[64]  = "";  // current search term ("" = none); drives the server-side search query
static char g_searchq[192]= "";  // the "&search_term=..." URL fragment built from g_search
static int  g_sort   = 0;        // 0 = name A-Z, 1 = name Z-A, 2 = installed first
static int  g_look = 0, g_accent = -1;   // the style, and an accent colour (-1 = the look's own)
static int  g_pview = 0;                 // systems screen: 0 cards, 1 list
static int  g_filter = 0;        // 0 = all, 1 = installed only, 2 = not installed
static int*g_vidx = NULL;
static int  g_nview  = 0, g_ndup = 0;   // g_ndup: duplicates left out of the view
static const char* SORT_NAMES[3]   = {"A-Z","Z-A","Installed first"};
static const char* FILTER_NAMES[3] = {"All","Installed","Not installed"};
static void rebuild_view(void);   // defined below; called after each load

#define NTHEMES 20
// the order is saved in config.ini, so only ever add to the end
static const float THEMES[NTHEMES][3] = {
    {0.47f,0.40f,0.92f},{0.20f,0.55f,0.95f},{0.90f,0.33f,0.42f},{0.24f,0.74f,0.55f},{0.95f,0.60f,0.20f},
    {0.10f,0.66f,0.66f},{0.93f,0.42f,0.71f},{0.96f,0.82f,0.25f},{0.30f,0.80f,0.95f},{0.33f,0.30f,0.75f},
    {0.62f,0.85f,0.25f},{0.75f,0.12f,0.24f},{0.85f,0.65f,0.13f},{0.45f,0.52f,0.60f},{0.92f,0.92f,0.95f},
    {0.98f,0.45f,0.36f},{0.45f,0.95f,0.72f},{0.72f,0.58f,0.98f},{0.98f,0.20f,0.60f},{0.60f,0.40f,0.28f} };
static const char* THEME_NAMES[NTHEMES] = {"Purple","Blue","Red","Green","Orange",
    "Teal","Pink","Yellow","Cyan","Indigo","Lime","Crimson","Gold","Slate","White","Coral","Mint","Lavender","Magenta","Cocoa"};
static float g_acc[3] = {0.47f,0.40f,0.92f};
static float g_on[3]  = {1.0f,1.0f,1.0f};   // text color that stays legible on top of the accent
static int   g_theme = 0;
static int   g_beta  = 0;             // update channel: 0 = stable releases only, 1 = include pre-releases
static char  g_conn_result[260] = ""; // last "Test server connection" outcome
static char  g_dl_base[256] = DL_DIR;
static char  g_ra_dir[256]  = "sdmc:/retroarch/playlists";  // where RetroArch keeps its .lpl playlists
static char  g_sav_dir[256] = "sdmc:/retroarch/saves";      // where RetroArch writes .srm battery saves
static char  g_sta_dir[256] = "sdmc:/retroarch/states";     // where RetroArch writes .state snapshots
static char  g_ranro[256]   = "";                           // RetroArch .nro to chain-load (auto-detected if blank)
// RetroArch per-console save/state extension overrides, "slug|saveext|stateext;" entries.
#define RA_EXTS_MAX 1024
static char  g_ra_exts[RA_EXTS_MAX] = "";
// Which platform slugs each emulator handles (comma-separated). Games not listed
// under any custom emulator default to RetroArch.
#define CONSOLE_CSV 1100
static char  g_ra_consoles[CONSOLE_CSV]  = "";
static char  g_unzip[CONSOLE_CSV]  = "";      // systems whose games are unzipped after the download
static int   g_ra_dupes=0;                   // hide duplicate titles, and which region to keep (a dup_option)
static char  g_ra_covers[256] = "";          // RetroArch's thumbnails folder, for downloaded cover arts ("" = not set)
// User-defined emulators. RetroArch is emulator 0 (uses the g_ra_* / g_sav_dir / g_sta_dir
// globals above); emulator index e>=1 is g_cust[e-1]. A fresh install has none of these -
// the user adds them from Settings > Emulator settings > Add a new emulator.
#define MAX_CUST 16
typedef struct { int dupes; char name[32], nro[256], games[256], sav[256], sta[256], covers[256];
                 char consoles[CONSOLE_CSV], saveext[16], stateext[16];
                 int idmode; int menu; } CustEmu;   // idmode: 0=name saves by filename,1=by disc/game id. menu: 1=launch to emulator menu, 0=boot the game
static CustEmu g_cust[MAX_CUST];
static int     g_ncust = 0;
static int     g_cur_emu = 1;        // which custom emulator the config sub-screen is editing
static int   g_tab = 0;   // 0 Library, 1 Downloads, 2 Settings
static int   g_launch = 0;                                  // set when a game should launch via RetroArch on exit
// --- self-update (from the GitHub release) ---
#define GH_LATEST "https://api.github.com/repos/porkchopkilla/romM2NX-Switch2/releases/latest"
#define GH_LIST   "https://api.github.com/repos/porkchopkilla/romM2NX-Switch2/releases?per_page=10"  // beta: includes pre-releases
static char  g_self_nro[512] = "";    // path this .nro was launched from (argv[0]); the self-update target
static char  g_upd_tag[32]   = "";    // newest release tag (e.g. v1.1)
static char  g_upd_url[512]  = "";    // download URL of that release's .nro asset
static char  g_upd_tmp[600]  = "";    // temp path the new .nro downloads to, before the swap
static double g_upd_now=0, g_upd_total=0;   // bytes for the download progress window
static int   g_upd_state     = 0;     // 0 idle, 1 up-to-date, 2 available, 3 error, 4 downloading, 5 done, 6 downloaded-ready-to-restart
enum { SUB_MAIN, SUB_EMU, SUB_RA, SUB_CUST, SUB_SERVER, SUB_MISS, SUB_MISSG };   // Settings sub-screens (SUB_MISS/SUB_MISSG = missing downloads)
static int   g_subscreen = SUB_MAIN;
// Touchscreen. A quick press+release (no drag) is a tap; a drag scrolls. Last-frame
// scroll offsets are shared with the draw code so taps hit what's actually on screen.
static int   g_tap=0, g_was_touch=0, g_touch_dragged=0; static float g_tapx=0, g_tapy=0;
static float g_touch_sx=0, g_touch_sy=0, g_touch_lasty=0, g_drag_accum=0;
static int   g_grid_scroll=0, g_plat_scroll=0, g_dl_scroll=0, g_fb_scroll=0, g_cp_scroll=0, g_ra_scroll=0;
static char  g_seenver[16]="";                 // last app version whose changelog was shown
static int   g_changelog=0, g_cl_scroll=0, g_cl_first=0;  // changelog overlay (g_cl_first = auto first-launch show)
static float g_grid_px=0;                       // smooth (eased) pixel scroll offset for the game grid
static int   g_view=0;                           // library view: 0 = cover grid, 1 = text list
static double g_detail_open_t=0;                 // when the current detail screen was opened (for desc auto-scroll)
static int   hit(float x,float y,float w,float h){ return g_tap && g_tapx>=x && g_tapx<x+w && g_tapy>=y && g_tapy<y+h; }
// Convert accumulated drag into whole-row steps (positive = dragged down = earlier items).
static int   consume_drag(float rowh){ if(rowh<1) return 0; int s=(int)(g_drag_accum/rowh); if(s) g_drag_accum-=s*rowh; return s; }

// Transient status banner (toast). Shown over the Library for a few seconds.
static char   g_toast[192] = "";
static double g_toast_until = 0;
static double now_sec(void);                 // defined later; used by the UI for animation/toasts

typedef struct { int active, sock, state, id; FILE*f; long done, total; char name[128]; char slug[SLUG_SZ], folder[SLUG_SZ]; char fname[256];
                 long rate_last_bytes; double rate_last_t; float rate; } DL; // id=RomM rom id; name=display, fname=on-disk file; state: 1 active,2 done,3 fail
static DL g_dl = { .sock=-1 };
#define MAX_QUEUE 4096
typedef struct { int id; char name[128]; char slug[SLUG_SZ]; } QItem;
static QItem g_queue[MAX_QUEUE]; static int g_qhead=0, g_qcount=0; static double g_qwait=0;   // g_qwait: not before this time

typedef enum { MODE_MENU, MODE_PLATFORMS, MODE_LIST, MODE_DETAIL, MODE_SAVES, MODE_RESULT } Mode;
static char g_result[256] = "";

#define MAX_PLATFORMS 128
typedef struct { int id; char name[96]; char slug[SLUG_SZ]; int count; } Platform;
static Platform g_platforms[MAX_PLATFORMS];
static int g_nplat = 0;
static char g_cur_platform[64] = "";

static Mutex g_loglock;   // zero-initialized = unlocked; download threads log concurrently
static void logline(const char *fmt, ...) {
    char msg[2048];
    va_list ap; va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    mutexLock(&g_loglock);
    FILE *f = fopen(LOG_PATH, "a");
    if (f) { fprintf(f, "%s\n", msg); fclose(f); }
    mutexUnlock(&g_loglock);
}

static void copy_field(char *dst, int n, const char *src) {
    if (!src) src = "";
    if (dst == src || n <= 0) return;
    size_t l = strnlen(src, (size_t)n - 1); memmove(dst, src, l); dst[l] = 0;
}
static void toast(const char *msg) { copy_field(g_toast, sizeof(g_toast), msg); g_toast_until = now_sec() + 4.5; }

// Comma-separated-slug-set helpers (case-insensitive).
static int csv_has(const char*csv,const char*item){
    if(!item||!item[0]||!csv[0]) return 0; size_t L=strlen(item);
    for(const char*p=csv;*p;){ const char*e=strchr(p,','); size_t n=e?(size_t)(e-p):strlen(p);
        if(n==L && strncasecmp(p,item,L)==0) return 1; if(!e) break; p=e+1; }
    return 0;
}
static void csv_add(char*csv,int sz,const char*item){
    if(!item[0] || csv_has(csv,item)) return; size_t cl=strlen(csv);
    if(cl+strlen(item)+2>(size_t)sz) return;                 // full: better nothing than half a name
    if(cl) snprintf(csv+cl,sz-(int)cl,",%s",item); else snprintf(csv,sz,"%s",item);
}
static void csv_remove(char*csv,int sz,const char*item){
    char out[CONSOLE_CSV]; int o=0; size_t L=strlen(item);
    for(const char*p=csv;*p;){ const char*e=strchr(p,','); size_t n=e?(size_t)(e-p):strlen(p);
        if(!(n==L && strncasecmp(p,item,L)==0)){
            if(o && o<(int)sizeof(out)-1) out[o++]=',';
            for(size_t i=0;i<n && o<(int)sizeof(out)-1;i++) out[o++]=p[i]; }
        if(!e) break; p=e+1; }
    out[o]=0; copy_field(csv,sz,out);
}
static int csv_count(const char*csv){ if(!csv[0]) return 0; int n=1; for(const char*p=csv;*p;p++) if(*p==',') n++; return n; }
// Emulators: index 0 = RetroArch (default); 1..g_ncust = user-defined (g_cust[e-1]).
static int         nemu(void){ return 1+g_ncust; }       // RetroArch + custom emulators
static char*       emu_consoles(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].consoles : g_ra_consoles; }
static const char* emu_name(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].name : "RetroArch"; }
static const char* emu_nro(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].nro : g_ranro; }
static const char* emu_sav(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].sav : g_sav_dir; }
static const char* emu_sta(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].sta : g_sta_dir; }
static int emu_menu(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].menu : 0; }        // 0 = boot into the game
static const char* emu_games(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].games : ""; }
static int* emu_dupes(int e){ return (e>=1&&e<=g_ncust)?&g_cust[e-1].dupes : &g_ra_dupes; }
static const char* emu_covers(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].covers : g_ra_covers; }   // "" = not set
// Which emulator handles a game, by its platform slug.
static int emu_for_slug(const char*slug){
    for(int e=1;e<=g_ncust;e++) if(csv_has(g_cust[e-1].consoles,slug)) return e;
    return 0;   // 0 = RetroArch (the default for anything not claimed by a custom emulator)
}
static int emu_for_game(const Game*g){ return emu_for_slug(g->slug); }
static const char *ci_find(const char *hay, const char *needle) {
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) if (strncasecmp(p, needle, nl) == 0) return p;
    return NULL;
}
static int hexv(char c){ if(c>='0'&&c<='9')return c-'0'; if(c>='a'&&c<='f')return c-'a'+10; if(c>='A'&&c<='F')return c-'A'+10; return -1; }
static void url_decode(char *s){ char *r=s,*w=s; while(*r){ if(*r=='%'){int hi=hexv(r[1]),lo=hexv(r[2]); if(hi>=0&&lo>=0){*w++=(char)((hi<<4)|lo); r+=3; continue;}} *w++=*r++; } *w=0; }
static void url_encode(const char *in, char *out, int outsize){
    static const char *hex="0123456789ABCDEF"; int o=0;
    for(int i=0; in[i]&&o<outsize-4; i++){ unsigned char c=in[i];
        if((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~') out[o++]=c;
        else { out[o++]='%'; out[o++]=hex[c>>4]; out[o++]=hex[c&15]; } }
    out[o]=0;
}

static void apply_theme(void);   // with the looks, below
static int g_autosave=0;         // Settings: send a game's save to RomM after playing it
static void save_config(void){ FILE*f=fopen(CONFIG_PATH,"w"); if(!f)return;
    fprintf(f,"host=%s\nport=%s\nhttps=%d\npin=%s\nuser=%s\npass=%s\ndlbase=%s\nraplaylists=%s\nsavesdir=%s\nstatesdir=%s\nranro=%s\n"
              "raconsoles=%s\nraexts=%s\nseenver=%s\ntheme=%d\nbeta=%d\nncust=%d\n"
              "look=%d\naccent=%d\ngview=%d\npview=%d\nautosave=%d\nracovers=%s\nradupes=%s\nunzip=%s\n",
            g_srv.host,g_srv.port,g_srv.tls,g_srv.pin,g_user,g_pass,g_dl_base,g_ra_dir,g_sav_dir,g_sta_dir,g_ranro,
            g_ra_consoles,g_ra_exts,g_seenver,g_accent>=0&&g_accent<15?g_accent:g_theme,g_beta,g_ncust,
            g_look,g_accent,g_view,g_pview,g_autosave,g_ra_covers,dup_code(g_ra_dupes),g_unzip);
    for(int i=0;i<g_ncust;i++){ CustEmu*c=&g_cust[i];
        fprintf(f,"cust%d_name=%s\ncust%d_nro=%s\ncust%d_games=%s\ncust%d_sav=%s\ncust%d_sta=%s\n"
                  "cust%d_consoles=%s\ncust%d_saveext=%s\ncust%d_stateext=%s\ncust%d_idmode=%d\ncust%d_menu=%d\ncust%d_covers=%s\ncust%d_dupes=%s\n",
            i,c->name, i,c->nro, i,c->games, i,c->sav, i,c->sta, i,c->consoles, i,c->saveext, i,c->stateext, i,c->idmode, i,c->menu, i,c->covers, i,dup_code(c->dupes)); }
    fclose(f); }
static void load_config(void){
    FILE*f=fopen(CONFIG_PATH,"r"); if(!f){apply_theme();return;} static char line[1400]; int seen_theme=0,seen_accent=0;
    CustEmu mps2, mpsp; memset(&mps2,0,sizeof(mps2)); memset(&mpsp,0,sizeof(mpsp));
    int seen_ps2=0, seen_psp=0, newfmt=0;              // old ps2/psp keys migrate into custom emulators
    while(fgets(line,sizeof(line),f)){ char*nl=strpbrk(line,"\r\n"); if(nl)*nl=0; char*eq=strchr(line,'='); if(!eq)continue; *eq=0;
        const char*k=line,*v=eq+1;
        if(!strcmp(k,"host"))copy_field(g_srv.host,sizeof g_srv.host,v);
        else if(!strcmp(k,"port")){ copy_field(g_srv.port,sizeof g_srv.port,v); if(!strcmp(v,"443")) g_srv.tls=1; }       // versions before 2.2.0 had no https to save
        else if(!strcmp(k,"https"))g_srv.tls=atoi(v)?1:0;
        else if(!strcmp(k,"pin"))copy_field(g_srv.pin,sizeof g_srv.pin,v);
        else if(!strcmp(k,"user"))copy_field(g_user,sizeof(g_user),v);
        else if(!strcmp(k,"pass"))copy_field(g_pass,sizeof(g_pass),v);
        else if(!strcmp(k,"dlbase")){ if(v[0])copy_field(g_dl_base,sizeof(g_dl_base),v); }
        else if(!strcmp(k,"raplaylists")){ if(v[0])copy_field(g_ra_dir,sizeof(g_ra_dir),v); }
        else if(!strcmp(k,"savesdir")){ if(v[0])copy_field(g_sav_dir,sizeof(g_sav_dir),v); }
        else if(!strcmp(k,"statesdir")){ if(v[0])copy_field(g_sta_dir,sizeof(g_sta_dir),v); }
        else if(!strcmp(k,"ranro")){ if(v[0])copy_field(g_ranro,sizeof(g_ranro),v); }
        else if(!strcmp(k,"raconsoles")){ copy_field(g_ra_consoles,sizeof(g_ra_consoles),v); }
        else if(!strcmp(k,"radupes")) g_ra_dupes=dup_option(v);
        else if(!strcmp(k,"unzip")) copy_field(g_unzip,sizeof(g_unzip),v);
        else if(!strcmp(k,"racovers")){ copy_field(g_ra_covers,sizeof(g_ra_covers),v); }
        else if(!strcmp(k,"raexts")){ copy_field(g_ra_exts,sizeof(g_ra_exts),v); }
        else if(!strcmp(k,"seenver")){ copy_field(g_seenver,sizeof(g_seenver),v); }
        else if(!strcmp(k,"theme")){ g_theme=atoi(v); seen_theme=1; }
        else if(!strcmp(k,"look"))g_look=atoi(v);
        else if(!strcmp(k,"accent")){ g_accent=atoi(v); seen_accent=1; }
        else if(!strcmp(k,"gview"))g_view=atoi(v)?1:0;
        else if(!strcmp(k,"pview"))g_pview=atoi(v)?1:0;
        else if(!strcmp(k,"autosave"))g_autosave=atoi(v)?1:0;
        else if(!strcmp(k,"beta"))g_beta=atoi(v)?1:0;
        else if(!strcmp(k,"ncust")){ int n=atoi(v); if(n>g_ncust && n<=MAX_CUST)g_ncust=n; newfmt=1; }
        else if(!strncmp(k,"cust",4) && k[4]>='0' && k[4]<='9'){     // cust<N>_<field>=value
            int idx=atoi(k+4); const char*us=strchr(k+4,'_');
            if(us && idx>=0 && idx<MAX_CUST){ const char*fld=us+1; CustEmu*c=&g_cust[idx]; newfmt=1;
                if(idx+1>g_ncust) g_ncust=idx+1;
                if(!strcmp(fld,"name"))copy_field(c->name,sizeof(c->name),v);
                else if(!strcmp(fld,"nro"))copy_field(c->nro,sizeof(c->nro),v);
                else if(!strcmp(fld,"games"))copy_field(c->games,sizeof(c->games),v);
                else if(!strcmp(fld,"dupes")) c->dupes=dup_option(v);
                else if(!strcmp(fld,"covers"))copy_field(c->covers,sizeof(c->covers),v);
                else if(!strcmp(fld,"sav"))copy_field(c->sav,sizeof(c->sav),v);
                else if(!strcmp(fld,"sta"))copy_field(c->sta,sizeof(c->sta),v);
                else if(!strcmp(fld,"consoles"))copy_field(c->consoles,sizeof(c->consoles),v);
                else if(!strcmp(fld,"saveext"))copy_field(c->saveext,sizeof(c->saveext),v);
                else if(!strcmp(fld,"stateext"))copy_field(c->stateext,sizeof(c->stateext),v);
                else if(!strcmp(fld,"idmode"))c->idmode=atoi(v)?1:0;
                else if(!strcmp(fld,"menu"))c->menu=atoi(v)?1:0;
            }
        }
        // legacy keys (pre-0.10): fold SW2PS2/PPSSPP into custom emulators on first load
        else if(!strcmp(k,"ps2nro")){ copy_field(mps2.nro,sizeof(mps2.nro),v); seen_ps2=1; }
        else if(!strcmp(k,"ps2saves")){ copy_field(mps2.sav,sizeof(mps2.sav),v); seen_ps2=1; }
        else if(!strcmp(k,"ps2states")){ copy_field(mps2.sta,sizeof(mps2.sta),v); seen_ps2=1; }
        else if(!strcmp(k,"ps2consoles")){ copy_field(mps2.consoles,sizeof(mps2.consoles),v); seen_ps2=1; }
        else if(!strcmp(k,"ps2saveext")){ copy_field(mps2.saveext,sizeof(mps2.saveext),v); seen_ps2=1; }
        else if(!strcmp(k,"ps2stateext")){ copy_field(mps2.stateext,sizeof(mps2.stateext),v); seen_ps2=1; }
        else if(!strcmp(k,"ps2games")){ copy_field(mps2.games,sizeof(mps2.games),v); seen_ps2=1; }
        else if(!strcmp(k,"ps2playlists")){ seen_ps2=1; }
        else if(!strcmp(k,"pspnro")){ copy_field(mpsp.nro,sizeof(mpsp.nro),v); seen_psp=1; }
        else if(!strcmp(k,"pspsaves")){ copy_field(mpsp.sav,sizeof(mpsp.sav),v); seen_psp=1; }
        else if(!strcmp(k,"pspstates")){ copy_field(mpsp.sta,sizeof(mpsp.sta),v); seen_psp=1; }
        else if(!strcmp(k,"pspconsoles")){ copy_field(mpsp.consoles,sizeof(mpsp.consoles),v); seen_psp=1; }
        else if(!strcmp(k,"pspsaveext")){ copy_field(mpsp.saveext,sizeof(mpsp.saveext),v); seen_psp=1; }
        else if(!strcmp(k,"pspstateext")){ copy_field(mpsp.stateext,sizeof(mpsp.stateext),v); seen_psp=1; }
        else if(!strcmp(k,"pspgames")){ copy_field(mpsp.games,sizeof(mpsp.games),v); seen_psp=1; }
        else if(!strcmp(k,"pspplaylists")){ seen_psp=1; }
    } fclose(f);
    if(!strcasecmp(g_srv.host,"https")||!strcasecmp(g_srv.host,"http")) memset(&g_srv,0,sizeof g_srv);      // an https:// address typed into an older version came out as this
    if(seen_theme&&!seen_accent&&g_theme>0) g_accent=g_theme;   // coming from 1.x: keep a colour they picked (0 was the default)
    if(!newfmt){   // migrate: an existing SW2PS2/PPSSPP setup becomes the first two custom emulators
        if(seen_ps2 && g_ncust<MAX_CUST){ copy_field(mps2.name,sizeof(mps2.name),"SW2PS2"); mps2.idmode=0; g_cust[g_ncust++]=mps2; }   // SW2PS2 names by filename
        if(seen_psp && g_ncust<MAX_CUST){ copy_field(mpsp.name,sizeof(mpsp.name),"PPSSPP"); mpsp.idmode=1; g_cust[g_ncust++]=mpsp; }   // PPSSPP names by disc id
    }
    apply_theme();
}

static const char B64[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static void base64_encode(const char*in,char*out,int outsize){ int len=(int)strlen(in),o=0;
    for(int i=0;i<len;i+=3){ unsigned int n=(unsigned char)in[i]<<16; if(i+1<len)n|=(unsigned char)in[i+1]<<8; if(i+2<len)n|=(unsigned char)in[i+2];
        if(o+4>=outsize)break; out[o++]=B64[(n>>18)&63]; out[o++]=B64[(n>>12)&63]; out[o++]=(i+1<len)?B64[(n>>6)&63]:'='; out[o++]=(i+2<len)?B64[n&63]:'='; } out[o]=0; }

static double now_sec(void);
static int resp_code(const char*r){ const char*p=!strncmp(r,"HTTP/",5)?strchr(r,' '):NULL; return p?atoi(p+1):0; }
static void srv_get(NetAddr*o){ mutexLock(&g_srvm); *o=g_srv; mutexUnlock(&g_srvm); }
static void srv_set(const NetAddr*a){ mutexLock(&g_srvm); g_srv=*a; mutexUnlock(&g_srvm); }
static int srv_far(void){ NetAddr a; srv_get(&a); return !net_private(a.host); }
static int net_all(int s,const char*b,long len){ long off=0; while(off<len){ ssize_t k=net_send(s,b+off,(size_t)(len-off)); if(k<=0) return -1; off+=k; } return 0; }
static void srv_error(const NetErr*e){                        // one line for the screens
    snprintf(g_conn_result,sizeof g_conn_result,"Can't connect: %s",e->text); }
// Connects to the server. hh gets the "Host: ..." header line. Any thread. The log never says the address: people post their logs.
static int srv_open(int wait_sec,char*hh,int hsz,NetErr*err){
    NetErr e; NetAddr a; srv_get(&a); int s=net_open(&a,CONNECT_TIMEOUT_MS,wait_sec,&e);
    if(s>=0){ char h[160]; net_hosthdr(&a,h,sizeof h); snprintf(hh,hsz,"Host: %s\r\n",h); return s; }
    if(e.code!=NE_QUIT) logline("connect (%s): %s",a.tls?"https":"http",e.text); if(err) *err=e; return -1; }
static NetErr g_lasterr;                                      // of the main thread's last http_get()
static int http_open_ex(const char*path,const char*auth,const char*extra,NetErr*e){
    // Not static: the download workers all come through here at once. With one shared
    // buffer a worker could send the request another had just written over its own, and
    // save that other part of the file in its place (2.0.0 and earlier).
    char hh[180],req[3000]; int sock=srv_open(srv_far()?FAR_TIMEOUT_SEC:RECV_TIMEOUT_SEC,hh,sizeof hh,e); if(sock<0) return -1; int rl=snprintf(req,sizeof(req),
        "GET %s HTTP/1.1\r\n%sUser-Agent: romM2NX/" ROMM_VER "\r\nAccept: */*\r\n%s%sConnection: close\r\n\r\n",
        path,hh, auth?auth:"", extra?extra:"");
    if(net_all(sock,req,rl)<0){logline("send failed"); net_close(sock); return -1;} return sock;
}
// The whole answer with its headers. A body in pieces (proxies like to send those) is put together.
static int http_get1(const char*path,const char*auth,char*buf,int bufsize){
    memset(&g_lasterr,0,sizeof g_lasterr); buf[0]=0; int sock=http_open_ex(path,auth,NULL,&g_lasterr); if(sock<0)return -1;
    double t0=now_sec(); int total=0,n; long hdr=-1,len=-1; int chunked=0; while(total<bufsize-1){ n=(int)net_recv(sock,buf+total,bufsize-1-total); if(n<0){ if(errno==EAGAIN||errno==EWOULDBLOCK) logline("%s after %.1fs: %.40s",total?"the answer stopped":"no answer",now_sec()-t0,path); else logline("connection lost after %.1fs: %s",now_sec()-t0,strerror(errno)); break; } if(n==0) break; total+=n; buf[total]=0;
        if(hdr<0){ char*e=strstr(buf,"\r\n\r\n"); if(e){ hdr=(long)(e-buf)+4; char c=*e; *e=0; const char*cl=ci_find(buf,"\r\ncontent-length:"),*te=ci_find(buf,"\r\ntransfer-encoding:"); if(cl) len=strtol(cl+17,NULL,10); chunked=te&&ci_find(te,"chunked"); *e=c; } }
        if(hdr>=0&&!chunked&&len>=0&&total-hdr>=len) break; }
    buf[total]=0; net_close(sock);
    if(chunked){ char*p=buf+hdr,*w=p,*end=buf+total; for(;;){ char*e; long c=strtol(p,&e,16); if(e==p||c<=0||!(p=strstr(e,"\r\n"))) break; p+=2; if(c>end-p) c=end-p; memmove(w,p,(size_t)c); w+=c; p+=c+2; if(p>=end) break; } *w=0; total=(int)(w-buf); }
    return total;
}
// Over the internet a request can get lost on the way. A new connection often gets through when waiting longer doesn't.
static int http_get(const char*path,const char*auth,char*buf,int bufsize){
    int n=http_get1(path,auth,buf,bufsize); if(n==0&&srv_far()) n=http_get1(path,auth,buf,bufsize); return n; }
// Why an answer isn't the one asked for. Away from home there is often something in front of RomM that has its own say.
static void http_why(const char*r,char*o,int n){
    int c=resp_code(r); const char*loc=ci_find(r,"\r\nlocation:"), *b=strstr(r,"\r\n\r\n"), *cf=ci_find(r,"\r\ncf-mitigated:"); int json=b&&(b[4]=='{'||b[4]=='['); if(loc&&b&&loc>b) loc=NULL;
    if(!c) snprintf(o,n,"The server's answer can't be read");
    else if(cf&&(!b||cf<b)) snprintf(o,n,"Cloudflare wants a browser check first. Make an exception for romM2NX there");
    else if(c>=300&&c<400&&loc){ loc+=11; while(*loc==' ') loc++; NetAddr l; char u[300]; int i=0; while(loc[i]&&loc[i]!='\r'&&i<299){ u[i]=loc[i]; i++; } u[i]=0; if(net_parse(u,&l)&&strstr(u,"://")) snprintf(o,n,"It sends you on to %s. If that is a login page, romM2NX can't get past it",l.host); else snprintf(o,n,"It sends you to another page (HTTP %d)",c); }
    else if(c==401&&json) snprintf(o,n,"Wrong username or password");
    else if(c==401) snprintf(o,n,"Something in front of RomM wants its own login (HTTP 401)");
    else if(c==403) snprintf(o,n,json?"Your RomM login isn't allowed to do this (HTTP 403)":"Something in front of RomM blocks romM2NX (HTTP 403)");
    else if(c==400&&ci_find(r,"https")) snprintf(o,n,"That port wants https:// in the address");
    else if(c==502||c==503||c==504||(c>=520&&c<=530)) snprintf(o,n,"The proxy answers, but RomM behind it doesn't (HTTP %d)",c);
    else snprintf(o,n,"The server answered with an error (HTTP %d)",c); }
// "Use https instead", to the same name: take that as the address from now on.
static int srv_upgrade(const char*r){
    int c=resp_code(r); if(c<301||c>308) return 0; const char*loc=ci_find(r,"\r\nlocation:"); if(!loc) return 0; loc+=11; while(*loc==' ') loc++; if(strncasecmp(loc,"https://",8)) return 0;
    char u[300]; int i=0; while(loc[i]&&loc[i]!='\r'&&i<299){ u[i]=loc[i]; i++; } u[i]=0; NetAddr a,o; srv_get(&o); if(o.tls||!net_parse(u,&a)||strcasecmp(a.host,o.host)) return 0;
    srv_set(&a); logline("server: it asks for https, using that from now on"); return 1; }

static void make_auth(char*auth,int size);
typedef int (*XferCb)(double done,double total);      // return 0 to cancel
static void header_safe(const char*in,char*out,int osz){      // a file name inside a quoted multipart header
    int o=0; for(;*in&&o<osz-4;in++){ unsigned char c=*in; if(c=='"'){ memcpy(out+o,"%22",3); o+=3; } else if(c>=32) out[o++]=c; } out[o]=0;
}
// Streams one file (and optionally a second, the state's picture) as multipart/form-data straight
// from the SD card, so size isn't limited by memory. Returns the HTTP status, -1 on a connection
// problem, -2 if cancelled, -3 if the file can't be read. The reply body ends up in g_resp.
static int http_post_files(const char*path,const char*field,const char*name,const char*file,const char*field2,const char*name2,const char*file2,XferCb cb){
    static const char*bnd="----romM2NXb7Qx91ZkP4uTn2Wd"; const char*F[2]={field,file2?field2:NULL},*N[2]={name,name2},*P[2]={file,file2}; char pre[2][900]; int pl[2]={0,0}; long sz[2]={0,0},len=0; g_resp[0]=0;
    for(int i=0;i<2;i++){ if(!F[i]) continue; struct stat st; if(stat(P[i],&st)!=0){ if(i==0) return -3; F[1]=NULL; continue; } sz[i]=(long)st.st_size; char nm[600]; header_safe(N[i],nm,sizeof nm);
        pl[i]=snprintf(pre[i],sizeof(pre[i]),"%s--%s\r\nContent-Disposition: form-data; name=\"%s\"; filename=\"%s\"\r\nContent-Type: application/octet-stream\r\n\r\n",i?"\r\n":"",bnd,F[i],nm); len+=pl[i]+sz[i]; }
    char epi[64]; int el=snprintf(epi,sizeof epi,"\r\n--%s--\r\n",bnd); len+=el;
    char auth[320]; make_auth(auth,sizeof auth); char hh[180]; int sock=srv_open(60,hh,sizeof hh,NULL); if(sock<0) return -1; static char h[3000]; int hl=snprintf(h,sizeof h,"POST %s HTTP/1.1\r\n%sUser-Agent: romM2NX/" ROMM_VER "\r\nAccept: application/json\r\n%sContent-Type: multipart/form-data; boundary=%s\r\nContent-Length: %ld\r\nConnection: close\r\n\r\n",path,hh,auth,bnd,len);
    int rc=0; long done=0; static char buf[131072];
    if(net_all(sock,h,hl)<0) rc=-1;
    for(int i=0;i<2&&!rc;i++){ if(!F[i]) continue; if(net_all(sock,pre[i],pl[i])<0){ rc=-1; break; } FILE*f=fopen(P[i],"rb"); if(!f){ rc=-3; break; } long left=sz[i];
        while(left>0&&!rc){ size_t n=fread(buf,1,left<(long)sizeof buf?(size_t)left:sizeof buf,f); if(!n){ rc=-3; break; } if(net_all(sock,buf,(long)n)<0){ rc=-1; break; } left-=(long)n; done+=(long)n; if(cb&&!cb((double)done,(double)(sz[0]+sz[1]))) rc=-2; } fclose(f); }
    if(!rc&&net_all(sock,epi,el)<0) rc=-1;
    if(rc==-2||rc==-3){ net_close(sock); return rc; }
    int tot=0,n; while(tot<(int)sizeof(g_resp)-1&&(n=(int)net_recv(sock,g_resp+tot,sizeof(g_resp)-1-tot))>0) tot+=n; g_resp[tot]=0; net_close(sock);    // also after a send error: the server may have said why
    const char*sp=!strncmp(g_resp,"HTTP/",5)?strchr(g_resp,' '):NULL; int code=sp?atoi(sp+1):-1; logline("POST %s -> %d (%ld bytes)",path,code,len); if(code>=400){ const char*b=strstr(g_resp,"\r\n\r\n"); logline("  %.300s",b?b+4:""); } return code;
}
// GETs a path into a file. Understands Content-Length and chunked replies and fails on a short one.
// Returns the byte count, -1 on failure, -2 if cancelled, or -status for an HTTP error (e.g. -404).
static int g_get_wait=60;                    // seconds without a byte before http_get_file() gives up
static long http_get_file(const char*path,const char*out,long expect,XferCb cb){
    char auth[320]; make_auth(auth,sizeof auth); char hh[180]; int sock=srv_open(g_get_wait,hh,sizeof hh,NULL); if(sock<0) return -1; static char h[3000]; int hl=snprintf(h,sizeof h,"GET %s HTTP/1.1\r\n%sUser-Agent: romM2NX/" ROMM_VER "\r\nAccept: */*\r\n%sConnection: close\r\n\r\n",path,hh,auth);
    if(net_all(sock,h,hl)<0){ net_close(sock); return -1; }
    static char buf[131072]; int have=0,n; char*body=NULL; while(have<16384&&(n=(int)net_recv(sock,buf+have,sizeof(buf)-1-have))>0){ have+=n; buf[have]=0; if((body=strstr(buf,"\r\n\r\n"))) break; }
    if(!body){ net_close(sock); return -1; } *body=0; body+=4; have-=(int)(body-buf); const char*sp=strchr(buf,' '); int code=sp?atoi(sp+1):0; if(code!=200){ logline("GET %s -> %d",path,code); net_close(sock); return code>2?-code:-1; }
    const char*cl=ci_find(buf,"\r\ncontent-length:"); long len=cl?strtol(cl+17,NULL,10):-1; const char*te=ci_find(buf,"\r\ntransfer-encoding:"); int chunked=te&&ci_find(te,"chunked")&&ci_find(te,"chunked")<te+60;
    FILE*f=fopen(out,"wb"); if(!f){ net_close(sock); return -1; } long got=0,left=0; int st=0,ok=1,end=0; char num[20]; int nn=0; memmove(buf,body,have);     // st: 0 chunk size, 1 data, 2 CRLF after data
    for(;;){ int i=0; if(!chunked){ if(have){ if(fwrite(buf,1,have,f)!=(size_t)have) ok=0; got+=have; } }
        else while(i<have&&!end&&ok){ if(st==0){ char c=buf[i++]; if(c=='\n'){ num[nn]=0; left=strtol(num,NULL,16); nn=0; if(left==0) end=1; else st=1; } else if(c!='\r'&&nn<18) num[nn++]=c; }
            else if(st==1){ long k=have-i<left?have-i:left; if(fwrite(buf+i,1,k,f)!=(size_t)k) ok=0; got+=k; left-=k; i+=(int)k; if(!left) st=2; } else { if(buf[i++]=='\n') st=0; } }
        if(!ok||end||(len>=0&&got>=len)) break; if(cb&&!cb((double)got,(double)(len>0?len:expect))){ fclose(f); net_close(sock); remove(out); return -2; }
        n=(int)net_recv(sock,buf,sizeof buf); if(n<=0) break; have=n; }
    if(fclose(f)!=0) ok=0; net_close(sock); if(!ok||(chunked&&!end)||(len>=0&&got!=len)||(expect>0&&got!=expect)){ logline("GET %s: incomplete (%ld of %ld)",path,got,len>=0?len:expect); remove(out); return -1; }
    return got;
}

static void fat_safe_name(char*s);   // defined below

static int ask(const char*guide,int password,char*out,int outsize){
    SwkbdConfig kbd; swkbdCreate(&kbd,0); swkbdConfigMakePresetDefault(&kbd); swkbdConfigSetGuideText(&kbd,guide);
    if(out[0])swkbdConfigSetInitialText(&kbd,out); if(password)swkbdConfigSetPasswordFlag(&kbd,1);
    swkbdConfigSetStringLenMax(&kbd,outsize-1); Result rc=swkbdShow(&kbd,out,outsize); swkbdClose(&kbd); return R_SUCCEEDED(rc);
}
static void copy_slug(char*d,int n,const char*s){ copy_field(d,n,s); for(;*d;d++) if(*d==',') *d='_'; }      // the settings keep systems as a,b,c
static int status_is_200(const char*resp){ char fl[160]; int i=0; while(resp[i]&&resp[i]!='\r'&&resp[i]!='\n'&&i<159){fl[i]=resp[i];i++;} fl[i]=0; logline("Status: %s",fl); return strstr(fl," 200")!=NULL; }

static void reset_games(void){
    for(int i=0;i<g_ngames;i++){ if(g_games[i].tex) glDeleteTextures(1,&g_games[i].tex); if(g_games[i].desc_state==1) free(g_games[i].desc); }
    g_ngames=0; g_nview=0; g_ndup=0; g_total=0; g_offset=0; g_texcount=0; g_listgen++;
}
// One page of games out of the server's answer. Safe on any thread. Returns the number, or -1 if it can't be read.
static void fold_ascii(char*dst,size_t n,const char*src);   // defined below; accent-folds display names
static void set_desc(Game*g,const char*txt){ char t[1024]; fold_ascii(t,sizeof t,txt); char*d=strdup(t); if(d){ g->desc=d; g->desc_state=1; } }
static int parse_games(const char*body,Game**out,int*count,int*total){
    cJSON*root=cJSON_Parse(body); if(!root)return -1;
    cJSON*items=cJSON_GetObjectItemCaseSensitive(root,"items"); if(!cJSON_IsArray(items)){cJSON_Delete(root);return -1;}
    cJSON*jtot=cJSON_GetObjectItem(root,"total"); if(cJSON_IsNumber(jtot))*total=jtot->valueint;
    int n=cJSON_GetArraySize(items), added=0; Game*list=calloc((size_t)n+1,sizeof*list); if(!list){cJSON_Delete(root);return -1;} cJSON*it;
    cJSON_ArrayForEach(it,items){
        cJSON*jid=cJSON_GetObjectItem(it,"id"),*jname=cJSON_GetObjectItem(it,"name"),*jfs=cJSON_GetObjectItem(it,"fs_name"),
             *jplat=cJSON_GetObjectItem(it,"platform_display_name"),*jpath=cJSON_GetObjectItem(it,"full_path");
        Game*g=&list[added]; g->id=cJSON_IsNumber(jid)?jid->valueint:0;
        const char*nm=(cJSON_IsString(jname)&&jname->valuestring[0])?jname->valuestring:(cJSON_IsString(jfs)?jfs->valuestring:"(unknown)");
        fold_ascii(g->name,sizeof(g->name),nm);   // é -> e etc. so names render and match cleanly
        copy_field(g->platform,sizeof(g->platform),cJSON_IsString(jplat)?jplat->valuestring:"?");
        cJSON*jslug=cJSON_GetObjectItem(it,"platform_slug");
        copy_slug(g->slug,sizeof(g->slug),cJSON_IsString(jslug)?jslug->valuestring:"");
        copy_field(g->path,sizeof(g->path),cJSON_IsString(jpath)?jpath->valuestring:"");
        copy_field(g->fsname,sizeof(g->fsname),cJSON_IsString(jfs)?jfs->valuestring:"");   // exact download filename, for install detection
        cJSON*jsz=cJSON_GetObjectItem(it,"fs_size_bytes"); g->size=cJSON_IsNumber(jsz)?(long)jsz->valuedouble:0;
        cJSON*jcov=cJSON_GetObjectItem(it,"path_cover_small");
        copy_field(g->cover,sizeof(g->cover),cJSON_IsString(jcov)?jcov->valuestring:"");
        char*qm=strchr(g->cover,'?'); if(qm)*qm=0;   // drop ?ts= cache-buster
        cJSON*jcvl=cJSON_GetObjectItem(it,"path_cover_large");      // the full-size picture, for "Download cover arts"
        copy_field(g->coverl,sizeof(g->coverl),cJSON_IsString(jcvl)?jcvl->valuestring:"");
        qm=strchr(g->coverl,'?'); if(qm)*qm=0;
        // The list carries the description. If it has the field but no text, there is none to ask for.
        g->desc=(char*)""; cJSON*jsum=cJSON_GetObjectItem(it,"summary"); g->desc_state=jsum?2:0;
        if(cJSON_IsString(jsum)&&jsum->valuestring[0]) set_desc(g,jsum->valuestring);
        // what it takes to recognise versions of the same game
        const char*names[24]; int nn=1; names[0]=nm; cJSON*alt=cJSON_GetObjectItem(it,"alternative_names"),*a; int objs=0; if(!alt){ alt=cJSON_GetObjectItem(cJSON_GetObjectItem(it,"igdb_metadata"),"alternative_names"); objs=1; }
        if(cJSON_IsArray(alt)) cJSON_ArrayForEach(a,alt){ cJSON*v=objs&&cJSON_IsObject(a)?cJSON_GetObjectItem(a,"name"):a; if(cJSON_IsString(v)&&nn<24) names[nn++]=v->valuestring; }
        const char*regs[12]; int nr=0; cJSON*jr=cJSON_GetObjectItem(it,"regions"); if(cJSON_IsArray(jr)) cJSON_ArrayForEach(a,jr) if(cJSON_IsString(a)&&nr<12) regs[nr++]=a->valuestring;
        cJSON*jm=cJSON_GetObjectItem(it,"igdb_id"),*jcrc=cJSON_GetObjectItem(it,"crc_hash"); dup_parse(&g->dup,g->slug,g->fsname[0]?g->fsname:nm,names,nn,regs,nr,cJSON_IsNumber(jm)?jm->valueint:0,cJSON_IsString(jcrc)?jcrc->valuestring:NULL);
        added++; }
    cJSON_Delete(root); *out=list; *count=added; return added;
}
// Accent-fold a UTF-8 display name to ASCII (é->e, ñ->n, ...) so it renders in the bitmap
// font and matches cleanly. Keeps the original if nothing was foldable.
static void fold_ascii(char*dst,size_t n,const char*src){
    size_t o=0; const unsigned char*p=(const unsigned char*)src;
    while(*p&&o+1<n){
        unsigned c; int len=1;
        if(p[0]<0x80){ c=p[0]; len=1; }
        else if((p[0]&0xE0)==0xC0&&p[1]){ c=((p[0]&0x1F)<<6)|(p[1]&0x3F); len=2; }
        else if((p[0]&0xF0)==0xE0&&p[1]&&p[2]){ c=((p[0]&0x0F)<<12)|((p[1]&0x3F)<<6)|(p[2]&0x3F); len=3; }
        else if((p[0]&0xF8)==0xF0&&p[1]&&p[2]&&p[3]){ c=((p[0]&0x07)<<18)|((p[1]&0x3F)<<12)|((p[2]&0x3F)<<6)|(p[3]&0x3F); len=4; }
        else { p++; continue; }
        p+=len;
        char r=0;
        if(c<0x80) r=(char)c;
        else if(c>=0xC0&&c<=0xC5) r='A'; else if(c==0xC7) r='C';
        else if(c>=0xC8&&c<=0xCB) r='E'; else if(c>=0xCC&&c<=0xCF) r='I';
        else if(c==0xD0) r='D'; else if(c==0xD1) r='N';
        else if(c>=0xD2&&c<=0xD6) r='O'; else if(c==0xD8) r='O';
        else if(c>=0xD9&&c<=0xDC) r='U'; else if(c==0xDD) r='Y';
        else if(c>=0xE0&&c<=0xE5) r='a'; else if(c==0xE7) r='c';
        else if(c>=0xE8&&c<=0xEB) r='e'; else if(c>=0xEC&&c<=0xEF) r='i';
        else if(c==0xF0) r='d'; else if(c==0xF1) r='n';
        else if(c>=0xF2&&c<=0xF6) r='o'; else if(c==0xF8) r='o';
        else if(c>=0xF9&&c<=0xFC) r='u'; else if(c==0xFD||c==0xFF) r='y';
        else if(c==0x100||c==0x101) r='a'; else if(c==0x112||c==0x113) r='e';
        else if(c==0x118||c==0x119) r='i'; else if(c==0x14C||c==0x14D) r='o';
        else if(c==0x150||c==0x151) r='o'; else if(c==0x154||c==0x155) r='r';
        else if(c==0x16A||c==0x16B) r='u'; else if(c==0x170||c==0x171) r='u';
        if(r&&o+1<n) dst[o++]=r;
    }
    dst[o]=0;
    if(!o){ copy_field(dst,n,src); }        // nothing foldable - keep the original
}
// Build the "&search_term=..." URL fragment from g_search (minimal percent-encoding).
static void build_searchq(void){
    char enc[128]; size_t o=0;
    for(const char*q=g_search; *q && o<sizeof(enc)-6; q++){
        unsigned char c=(unsigned char)*q;
        if(c=='%'){enc[o++]='%';enc[o++]='2';enc[o++]='5';}
        else if(c==' '){enc[o++]='%';enc[o++]='2';enc[o++]='0';}
        else if(c=='&'){enc[o++]='%';enc[o++]='2';enc[o++]='6';}
        else if(c=='#'){enc[o++]='%';enc[o++]='2';enc[o++]='3';}
        else if(c=='?'){enc[o++]='%';enc[o++]='3';enc[o++]='F';}
        else enc[o++]=c;
    }
    enc[o]=0;
    if(enc[0]) snprintf(g_searchq,sizeof(g_searchq),"&search_term=%s",enc);
    else g_searchq[0]=0;
}
static void make_auth(char*auth,int size){ char c[132]; snprintf(c,sizeof(c),"%s:%s",g_user,g_pass); char b[256]; base64_encode(c,b,sizeof(b)); snprintf(auth,size,"Authorization: Basic %s\r\n",b); }
static int confirm(const char*title,const char*const*lines,int n,const char*warn,const char*yes);
// A certificate nobody vouches for can still be the user's own. Shows its fingerprint and asks. 1 = trusted now.
static int ask_trust(const NetErr*e){
    if(e->code!=NE_CERT||e->clock||strlen(e->fp)!=64) return 0; NetAddr a; srv_get(&a); char l[5][200]; snprintf(l[4],200,"%.120s",a.host); snprintf(l[0],200,"%c%.150s.",toupper((unsigned char)e->text[0]),e->text+1); snprintf(l[1],200,"Certificate of: %.90s",e->name[0]?e->name:"(no name)");
    for(int k=0;k<2;k++){ int o=snprintf(l[2+k],200,"%s",k?"":"Fingerprint: "); for(int i=0;i<16&&o<190;i++) o+=snprintf(l[2+k]+o,200-o,"%.2s%s",e->fp+k*32+i*2,i<15?":":""); }
    const char*L[]={l[4],l[0],l[1],l[2],l[3]}; if(!confirm("Trust this certificate?",L,5,"Only do this for your own server. If you didn't set this certificate up yourself, someone on this network could be reading along.","Trust it")) return 0;
    copy_field(a.pin,sizeof a.pin,e->fp); srv_set(&a); save_config(); logline("server: certificate trusted by hand"); return 1; }
// Is the server there, and does it take the login? 1 = fine. Fills g_conn_result with a human-readable outcome either way.
static int test_connection(void){
    if(!have_server()){ copy_field(g_conn_result,sizeof(g_conn_result),"Set a server address first"); return 0; }
    char o[200]="no answer"; int ok=0;
    for(int t=0;t<4;t++){ int got=http_get("/api/heartbeat",NULL,g_resp,sizeof(g_resp)); if(got<=0){ NetErr e=g_lasterr; if(got<0&&e.code!=NE_OK){ snprintf(o,sizeof o,"%s",e.text); if(ask_trust(&e)) continue; } break; }
        if(!status_is_200(g_resp)){ if(srv_upgrade(g_resp)){ save_config(); continue; } http_why(g_resp,o,sizeof o); break; }
        ok=1; if(!g_user[0]){ snprintf(o,sizeof o,"Connected"); break; }
        char auth[320]; make_auth(auth,sizeof(auth)); got=http_get("/api/users/me",auth,g_resp,sizeof(g_resp)); int c=got>0?resp_code(g_resp):0; if(c==401||c==403||(c>=300&&c<400)){ http_why(g_resp,o,sizeof o); logline("login: HTTP %d",c); ok=0; break; }
        if(!c){ snprintf(o,sizeof o,"it connects, but stopped answering while your login was checked. Try again"); ok=0; break; }
        snprintf(o,sizeof o,c==200?"Connected, login OK":"Connected"); break; }
    snprintf(g_conn_result,sizeof g_conn_result,"%s%s",ok?"":"Not working: ",o); logline("test: %s",strstr(o,"sends you")?"it sends us to another site":g_conn_result); return ok;
}
static int load_platforms(void){
    if(!have_server()){logline("Set server first"); return -1;}
    if(g_user[0]==0){ if(!ask("RomM username",0,g_user,sizeof(g_user)))return -1; if(!ask("RomM password",1,g_pass,sizeof(g_pass))){g_user[0]=0;return -1;} }
    char auth[320]; make_auth(auth,sizeof(auth));
    for(int t=0;;t++){ int got=http_get("/api/platforms",auth,g_resp,sizeof(g_resp)); if(got<=0){ logline("no reply (platforms)"); if(g_lasterr.code==NE_CERT||g_lasterr.code==NE_TLS){ srv_error(&g_lasterr); toast("The secure connection failed. See Settings > Server setup > Test"); } else toast("Can't reach your server. See Settings > Server setup > Test"); return -1; }
        if(status_is_200(g_resp)) break; if(t<2&&srv_upgrade(g_resp)) continue;
        // Only RomM itself saying the login is wrong makes the app forget it. A proxy's error page or redirect doesn't.
        http_why(g_resp,g_conn_result,sizeof g_conn_result); logline("platforms: %s",resp_code(g_resp)/100==3?"it sends us to another site":g_conn_result); toast(g_conn_result); if(!strcmp(g_conn_result,"Wrong username or password")){ g_user[0]=0; g_pass[0]=0; } return -1; }
    char*body=strstr(g_resp,"\r\n\r\n"); body=body?body+4:g_resp;
    cJSON*root=cJSON_Parse(body); if(!root||!cJSON_IsArray(root)){ if(root)cJSON_Delete(root); logline("platforms parse failed"); return -1; }
    g_nplat=0; int n=cJSON_GetArraySize(root);
    for(int i=0;i<n&&g_nplat<MAX_PLATFORMS;i++){ cJSON*it=cJSON_GetArrayItem(root,i);
        cJSON*jid=cJSON_GetObjectItem(it,"id"),*jname=cJSON_GetObjectItem(it,"name"),*jc=cJSON_GetObjectItem(it,"custom_name"),*jn=cJSON_GetObjectItem(it,"rom_count");
        int cnt=cJSON_IsNumber(jn)?jn->valueint:0;
        if(cnt<=0) continue;                       // hide empty libraries (zero games)
        Platform*p=&g_platforms[g_nplat]; p->id=cJSON_IsNumber(jid)?jid->valueint:0;
        const char*nm=(cJSON_IsString(jc)&&jc->valuestring[0])?jc->valuestring:(cJSON_IsString(jname)?jname->valuestring:"?");
        copy_field(p->name,sizeof(p->name),nm); p->count=cnt;
        cJSON*jsl=cJSON_GetObjectItem(it,"slug"); copy_slug(p->slug,sizeof(p->slug),cJSON_IsString(jsl)?jsl->valuestring:"");
        g_nplat++; }
    cJSON_Delete(root); save_config(); logline("Parsed %d platforms",g_nplat); return g_nplat;
}

static int load_more(void);
static int load_games_for_platform(int pid, const char*pname){           // the first page; list_pump() gets the rest
    reset_games(); g_cur_pid=pid; copy_field(g_cur_platform,sizeof(g_cur_platform),pname?pname:""); g_total=-1;
    logline("Loading platform %d (%s)",pid,pname?pname:"");
    int r=load_more(); if(g_total<0) g_total=0; if(r<0){ logline("no reply"); return -1; }
    logline("Loaded %d of %d games",g_ngames,g_total); return g_ngames;
}
// Search the whole library (all platforms) via the server-side search term.
static int load_search_all(void){
    reset_games(); g_cur_pid=0; copy_field(g_cur_platform,sizeof(g_cur_platform),"Search"); g_total=-1; logline("Search all: %s",g_search);
    int r=load_more(); if(g_total<0) g_total=0; if(r<0){ logline("no reply (search)"); return -1; }
    logline("Search: %d of %d games",g_ngames,g_total); return g_ngames;
}
static int vcmp(const void*a,const void*b){     // comparator over g_games indices
    const Game*ga=&g_games[*(const int*)a], *gb=&g_games[*(const int*)b];
    if(g_sort==2 && ga->installed!=gb->installed) return gb->installed - ga->installed;   // installed first
    int c=strcasecmp(ga->name,gb->name); return g_sort==1 ? -c : c;
}
// Case-insensitive substring test (ASCII), avoiding a ctype.h dependency.
// Rebuild g_vidx from g_games applying the installed filter, then sort.
// (Search is done server-side via g_searchq, so g_games already holds only matching games.)
static void mark_hidden(void){                             // "Hide duplicate titles", set per emulator
    g_ndup=0; int any=g_ra_dupes; for(int e=0;e<g_ncust;e++) any|=g_cust[e].dupes; for(int i=0;i<g_ngames;i++) g_games[i].hidden=g_games[i].owned=0; if(!any||g_ngames<2||g_cur_pid<0) return;
    const DupInfo**it=malloc((size_t)g_ngames*sizeof*it); uint8_t*pf=malloc((size_t)g_ngames*2); int*sh=malloc((size_t)g_ngames*sizeof*sh); if(!it||!pf||!sh){ free(it); free(pf); free(sh); return; } uint8_t*hd=pf+g_ngames; const char*ls=NULL; int lo=0;
    for(int i=0;i<g_ngames;i++){ Game*g=&g_games[i]; if(!ls||strcmp(ls,g->slug)){ ls=g->slug; lo=*emu_dupes(emu_for_slug(ls)); } it[i]=&g->dup; pf[i]=(uint8_t)lo; }
    dup_mark(it,pf,g_ngames,hd,sh);
    for(int i=0;i<g_ngames;i++) if(hd[i]){ if(g_games[i].installed) g_games[sh[i]].owned=1; else { g_games[i].hidden=1; g_ndup++; } }      // never hide what is on this console
    free(it); free(pf); free(sh); }
static void rebuild_view(void){
    g_nview=0; mark_hidden();
    for(int i=0;i<g_ngames;i++){
        if(g_games[i].hidden) continue;
        if(g_filter==1 && !g_games[i].installed) continue;
        if(g_filter==2 &&  g_games[i].installed) continue;
        g_vidx[g_nview++]=i;
    }
    if(g_nview>1) qsort(g_vidx,g_nview,sizeof(int),vcmp);
}

static void human_size(long b,char*out,int osz);
// ------------------------------------------------------------------ looks (themes)
// A "look" is the whole style: backdrop, panels, corners, outlines and how the selected item
// is shown. The accent colour is separate, so any look can be combined with any accent.
enum { BG_FLAT, BG_LINES, BG_GRID, BG_DOTS };        // backdrop effect
enum { SEL_FILL, SEL_GLASS, SEL_BLOCK };             // selected item: accent fill, frosted glass, hard block
typedef struct {
    const char*name,*about;
    float bg0[3],bg1[3];                             // backdrop gradient, top-left to bottom-right
    float panel[4],bar[4],line[4];                   // cards, top/bottom bars, outlines (rgba)
    float txt[3],dim[3],acc[3];
    float rad,lw,shadow;                             // corner radius, outline width, hard shadow offset
    int fx,sel,cover;                                // cover: 1 = take the colours from the selected cover
} Look;
static const Look LOOKS[]={
    {"RomM","The familiar dark look, tidied up",{0.075f,0.082f,0.102f},{0.055f,0.058f,0.078f},{0.12f,0.13f,0.16f,1},{0.10f,0.108f,0.135f,1},{1,1,1,0.05f},{0.92f,0.93f,0.96f},{0.55f,0.58f,0.66f},{0.47f,0.40f,0.92f},10,1,0,BG_FLAT,SEL_FILL,0},
    {"Cover Colors","The whole app takes its colors from the selected game",{0.10f,0.10f,0.13f},{0.03f,0.03f,0.05f},{1,1,1,0.08f},{0,0,0,0.30f},{1,1,1,0.10f},{0.97f,0.97f,0.98f},{0.72f,0.73f,0.77f},{0.60f,0.62f,0.70f},14,1,0,BG_FLAT,SEL_FILL,1},
    {"Acrylic","Frosted panels over deep blue",{0.05f,0.09f,0.22f},{0.16f,0.09f,0.33f},{1,1,1,0.09f},{0.04f,0.06f,0.16f,0.45f},{1,1,1,0.16f},{0.97f,0.98f,1},{0.68f,0.74f,0.88f},{0.45f,0.82f,1},16,1,0,BG_FLAT,SEL_GLASS,0},
    {"Brutal","Thick outlines, hard shadows, no apologies",{0.98f,0.83f,0.26f},{0.98f,0.83f,0.26f},{1,0.98f,0.92f,1},{1,0.98f,0.92f,1},{0.05f,0.05f,0.05f,1},{0.05f,0.05f,0.05f},{0.30f,0.28f,0.24f},{1,0.38f,0.32f},0,3,5,BG_DOTS,SEL_BLOCK,0},
    {"Midnight","True black for the screen's best contrast",{0,0,0},{0,0,0},{0.065f,0.065f,0.075f,1},{0,0,0,1},{1,1,1,0.09f},{0.95f,0.95f,0.97f},{0.52f,0.53f,0.58f},{0.36f,0.60f,1},12,1,0,BG_FLAT,SEL_FILL,0},
    {"Daylight","Light and airy",{0.955f,0.96f,0.975f},{0.90f,0.915f,0.945f},{1,1,1,1},{1,1,1,0.92f},{0.10f,0.13f,0.22f,0.13f},{0.11f,0.13f,0.19f},{0.40f,0.43f,0.52f},{0.27f,0.36f,0.90f},12,1,0,BG_FLAT,SEL_FILL,0},
    {"Synthwave","Neon over a sunset grid",{0.09f,0.03f,0.20f},{0.33f,0.06f,0.32f},{0.12f,0.04f,0.24f,0.80f},{0.07f,0.02f,0.16f,0.88f},{0.98f,0.30f,0.78f,0.45f},{0.98f,0.94f,1},{0.72f,0.58f,0.85f},{1,0.33f,0.74f},6,1.5f,0,BG_GRID,SEL_FILL,0},
    {"Terminal","Green phosphor and scanlines",{0.01f,0.05f,0.03f},{0,0.02f,0.012f},{0.02f,0.10f,0.055f,0.85f},{0.01f,0.06f,0.032f,1},{0.25f,0.95f,0.50f,0.30f},{0.56f,1,0.70f},{0.28f,0.66f,0.40f},{0.32f,0.98f,0.54f},2,1,0,BG_LINES,SEL_FILL,0},
    {"Pocket","Four shades of a certain grey handheld",{0.61f,0.68f,0.27f},{0.55f,0.62f,0.22f},{0.68f,0.75f,0.34f,1},{0.50f,0.57f,0.19f,1},{0.09f,0.20f,0.09f,1},{0.06f,0.16f,0.06f},{0.17f,0.32f,0.13f},{0.10f,0.24f,0.10f},3,2,0,BG_DOTS,SEL_FILL,0},
};
#define NLOOKS ((int)(sizeof(LOOKS)/sizeof(LOOKS[0])))
static struct { float bg0[3],bg1[3],acc[3]; } g_pal;    // what is on screen now (eases, so colours glide)
static float g_tint[3]; static int g_have_tint=0;       // colour of the focused cover or system icon
static const Look* look(void){ return &LOOKS[(g_look>=0&&g_look<NLOOKS)?g_look:0]; }
#define BG_R g_pal.bg1[0]
#define BG_G g_pal.bg1[1]
#define BG_B g_pal.bg1[2]
#define PANEL_R look()->panel[0]
#define PANEL_G look()->panel[1]
#define PANEL_B look()->panel[2]
#define TXT_R look()->txt[0]
#define TXT_G look()->txt[1]
#define TXT_B look()->txt[2]
#define DIM_R look()->dim[0]
#define DIM_G look()->dim[1]
#define DIM_B look()->dim[2]
#define TXT TXT_R,TXT_G,TXT_B,1.0f
#define DIM DIM_R,DIM_G,DIM_B,1.0f
#define ACC g_acc[0],g_acc[1],g_acc[2],1.0f
#define ONC g_on[0],g_on[1],g_on[2],1.0f
#define GOOD 0.16f,0.70f,0.42f,1.0f
#define WARN 0.95f,0.62f,0.16f,1.0f
#define BAD  0.86f,0.24f,0.26f,1.0f
static float lum(const float*c){ return 0.299f*c[0]+0.587f*c[1]+0.114f*c[2]; }
static void apply_theme(void){
    const Look*L=look(); if(g_theme<0||g_theme>=NTHEMES) g_theme=0; if(g_accent>=NTHEMES) g_accent=-1;
    const float*a=g_accent>=0?THEMES[g_accent]:L->acc;
    for(int i=0;i<3;i++){ g_pal.bg0[i]=L->bg0[i]; g_pal.bg1[i]=L->bg1[i]; g_pal.acc[i]=g_acc[i]=a[i]; }
}
// Moves the palette toward its target every frame and picks a text colour that reads on the accent.
static void palette_step(void){
    const Look*L=look(); float t0[3],t1[3],a[3];
    for(int i=0;i<3;i++){ t0[i]=L->bg0[i]; t1[i]=L->bg1[i]; a[i]=g_accent>=0?THEMES[g_accent][i]:L->acc[i]; }
    if(L->cover&&g_have_tint){ float m=fmaxf(g_tint[0],fmaxf(g_tint[1],g_tint[2])); if(m<0.05f) m=0.05f;
        for(int i=0;i<3;i++){ float v=g_tint[i]/m; t0[i]=v*0.34f+0.02f; t1[i]=v*0.09f+0.01f; if(g_accent<0) a[i]=fminf(1,v*0.80f+0.14f); } }
    for(int i=0;i<3;i++){ g_pal.bg0[i]+=(t0[i]-g_pal.bg0[i])*0.10f; g_pal.bg1[i]+=(t1[i]-g_pal.bg1[i])*0.10f; g_pal.acc[i]+=(a[i]-g_pal.acc[i])*0.14f; g_acc[i]=g_pal.acc[i]; }
    if(L->sel==SEL_GLASS){ for(int i=0;i<3;i++) g_on[i]=L->txt[i]; }
    else if(L->sel==SEL_BLOCK) g_on[0]=g_on[1]=g_on[2]=0.05f;
    else if(lum(g_acc)>0.56f){ g_on[0]=0.05f; g_on[1]=0.06f; g_on[2]=0.08f; } else g_on[0]=g_on[1]=g_on[2]=1.0f;
}
static void focus_tint(const float*c){ if(c&&(c[0]+c[1]+c[2])>0.02f){ memcpy(g_tint,c,sizeof g_tint); g_have_tint=1; } }

// ------------------------------------------------------------------ GLES
// Everything is laid out on a 1280x720 page and drawn at the screen's real 1920x1080.
#define ATLAS 1024
typedef struct { GLuint tex; stbtt_bakedchar cd[96]; float px; } Font;
static Font g_font, g_big, g_small, g_mid;
static EGLDisplay g_dpy; static EGLSurface g_surf; static EGLContext g_ctx;
static int g_w = 1280, g_h = 720, g_rw = 1280, g_rh = 720; static float g_sc = 1.0f;
static GLuint g_prog, g_vao, g_vbo;
static GLint u_screen, u_color, u_tex, u_mode, u_box, u_rad, u_line, u_lw, u_c2, u_t, u_px;

static const char *VS =
    "#version 300 es\nprecision highp float;layout(location=0) in vec2 aPos;layout(location=1) in vec2 aUV;"
    "uniform vec2 uScreen;out vec2 vUV;out vec2 vP;void main(){vec2 p=aPos/uScreen*2.0-1.0;p.y=-p.y;"
    "gl_Position=vec4(p,0.0,1.0);vUV=aUV;vP=aPos;}";
static const char *FS =
    "#version 300 es\nprecision highp float;in vec2 vUV;in vec2 vP;uniform sampler2D uTex;uniform vec4 uColor;uniform int uMode;"
    "uniform vec4 uBox;uniform float uRad;uniform vec4 uLine;uniform float uLw;uniform vec3 uC2;uniform float uT;uniform float uPx;out vec4 frag;"
    "float sd(vec2 p){vec2 h=uBox.zw*0.5;vec2 q=abs(p-uBox.xy-h)-h+uRad;return min(max(q.x,q.y),0.0)+length(max(q,0.0))-uRad;}"
    "void main(){"
    "if(uMode==1){frag=vec4(uColor.rgb,uColor.a*texture(uTex,vUV).r);}"
    "else if(uMode==2){vec4 c;if(uLw>0.0){c=vec4(0.0);vec2 o=vec2(exp2(uLw))/vec2(textureSize(uTex,0))*0.75;for(int i=-2;i<=2;i++)for(int j=-2;j<=2;j++){float k=(3.0-abs(float(i)))*(3.0-abs(float(j)));c+=k*textureLod(uTex,vUV+o*vec2(float(i),float(j)),uLw);}c/=81.0;}else c=texture(uTex,vUV);frag=vec4(c.rgb,c.a*uColor.a*clamp(0.5-sd(vP)*uPx,0.0,1.0));}"
    "else if(uMode==3){float d=sd(vP);float m=clamp(0.5-d*uPx,0.0,1.0);vec4 c=uColor;"
      "if(uLw>0.0){float e=clamp(0.5+(d+uLw)*uPx,0.0,1.0)*uLine.a;float a=e+c.a*(1.0-e);c=vec4(a>0.0?(uLine.rgb*e+c.rgb*c.a*(1.0-e))/a:c.rgb,a);}"
      "frag=vec4(c.rgb,c.a*m);}"
    "else if(uMode==4){vec2 n=vP/vec2(1280.0,720.0);vec3 c=mix(uColor.rgb,uC2,clamp(n.x*0.35+n.y*0.75,0.0,1.0));"
      "if(uRad==1.0){c*=0.90+0.10*sin(vP.y*3.14159);c*=1.0-0.35*dot(n-0.5,n-0.5)*2.0;}"
      "else if(uRad==2.0){float h=0.62;if(n.y>h){float z=1.0/(n.y-h+0.02);float gx=abs(fract((n.x-0.5)*z*1.6)-0.5);float gy=abs(fract(z*0.55+uT*0.12)-0.5);"
        "float wx=fwidth((n.x-0.5)*z*1.6);float wy=fwidth(z*0.55);float g=max(1.0-smoothstep(0.0,wx*1.6,0.5-gx),1.0-smoothstep(0.0,wy*1.6,0.5-gy));c+=vec3(0.75,0.12,0.60)*g*smoothstep(h,1.0,n.y)*0.55;}"
        "else{float d=distance(vP,vec2(640.0,446.0));if(d<150.0&&(fract(vP.y/22.0)>0.28||vP.y<360.0))c=mix(c,mix(vec3(1.0,0.75,0.30),vec3(0.95,0.20,0.55),clamp((vP.y-296.0)/150.0,0.0,1.0)),0.28);}}"
      "else if(uRad==3.0){vec2 g=fract(vP/22.0)-0.5;c*=1.0-0.09*(1.0-smoothstep(0.07,0.11,length(g)));}"
      "c+=(fract(sin(dot(floor(vP*1.5),vec2(12.9898,78.233)))*43758.5453)-0.5)/255.0;frag=vec4(c,1.0);}"
    "else if(uMode==5){float d=sd(vP);frag=vec4(uColor.rgb,uColor.a*pow(clamp(1.0-(d+uLw)/(uLw*2.0),0.0,1.0),2.0));}"
    "else{frag=uColor;}}";

static GLuint compile(GLenum t, const char*src){ GLuint s=glCreateShader(t); glShaderSource(s,1,&src,NULL); glCompileShader(s);
    GLint ok; glGetShaderiv(s,GL_COMPILE_STATUS,&ok); if(!ok){char l[512]; glGetShaderInfoLog(s,512,NULL,l); logline("shader: %s",l);} return s; }

static int gl_init(void){
    g_dpy=eglGetDisplay(EGL_DEFAULT_DISPLAY); if(!eglInitialize(g_dpy,NULL,NULL)){logline("eglInitialize fail");return -1;}
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint cfga[]={EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
    EGLConfig cfg; EGLint ncfg; if(!eglChooseConfig(g_dpy,cfga,&cfg,1,&ncfg)||ncfg==0){logline("eglChooseConfig fail");return -1;}
    if(R_FAILED(nwindowSetDimensions(nwindowGetDefault(),1920,1080))) logline("1080p not available, staying at 720p");
    g_surf=eglCreateWindowSurface(g_dpy,cfg,nwindowGetDefault(),NULL);
    if(g_surf==EGL_NO_SURFACE){ logline("1080p surface failed, trying 720p"); nwindowSetDimensions(nwindowGetDefault(),1280,720); g_surf=eglCreateWindowSurface(g_dpy,cfg,nwindowGetDefault(),NULL); }
    if(g_surf==EGL_NO_SURFACE){logline("surface fail");return -1;}
    EGLint ctxa[]={EGL_CONTEXT_MAJOR_VERSION,3,EGL_NONE}; g_ctx=eglCreateContext(g_dpy,cfg,EGL_NO_CONTEXT,ctxa);
    if(g_ctx==EGL_NO_CONTEXT){logline("context fail");return -1;}
    eglMakeCurrent(g_dpy,g_surf,g_surf,g_ctx);
    EGLint w=1280,h=720; eglQuerySurface(g_dpy,g_surf,EGL_WIDTH,&w); eglQuerySurface(g_dpy,g_surf,EGL_HEIGHT,&h); if(w<640||h<360){ w=1280; h=720; }
    g_rw=w; g_rh=h; g_sc=(float)h/720.0f; logline("screen: %dx%d",w,h);

    GLuint vs=compile(GL_VERTEX_SHADER,VS), fs=compile(GL_FRAGMENT_SHADER,FS);
    g_prog=glCreateProgram(); glAttachShader(g_prog,vs); glAttachShader(g_prog,fs); glLinkProgram(g_prog);
    GLint ok=0; glGetProgramiv(g_prog,GL_LINK_STATUS,&ok); if(!ok){ char l[512]; glGetProgramInfoLog(g_prog,512,NULL,l); logline("link: %s",l); }
    #define U(v,n) v=glGetUniformLocation(g_prog,n)
    U(u_screen,"uScreen"); U(u_color,"uColor"); U(u_tex,"uTex"); U(u_mode,"uMode"); U(u_box,"uBox"); U(u_rad,"uRad"); U(u_line,"uLine"); U(u_lw,"uLw"); U(u_c2,"uC2"); U(u_t,"uT"); U(u_px,"uPx");
    #undef U
    glGenVertexArrays(1,&g_vao); glBindVertexArray(g_vao);
    glGenBuffers(1,&g_vbo); glBindBuffer(GL_ARRAY_BUFFER,g_vbo);
    glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,4*sizeof(float),(void*)0);
    glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,4*sizeof(float),(void*)(2*sizeof(float)));
    glEnableVertexAttribArray(0); glEnableVertexAttribArray(1);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    return 0;
}
static void bake_font(Font*f,const unsigned char*ttf,float px){          // px is the size on the 720p page
    f->px=px; unsigned char*bmp=malloc(ATLAS*ATLAS); if(!bmp) return;
    stbtt_BakeFontBitmap(ttf,0,px*g_sc,bmp,ATLAS,ATLAS,32,96,f->cd);
    glGenTextures(1,&f->tex); glBindTexture(GL_TEXTURE_2D,f->tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glTexImage2D(GL_TEXTURE_2D,0,GL_R8,ATLAS,ATLAS,0,GL_RED,GL_UNSIGNED_BYTE,bmp);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    free(bmp);
}
static void clip(float x,float y,float w,float h){ int X=(int)(x*g_sc),Y=(int)(g_rh-(y+h)*g_sc),W=(int)(w*g_sc),H=(int)(h*g_sc); if(X<0){W+=X;X=0;} if(Y<0){H+=Y;Y=0;} if(W<0)W=0; if(H<0)H=0;
    glEnable(GL_SCISSOR_TEST); glScissor(X,Y,W,H); }
static void unclip(void){ glDisable(GL_SCISSOR_TEST); }
static void quad(float x0,float y0,float x1,float y1,float u0,float v0,float u1,float v1){
    float v[]={x0,y0,u0,v0, x1,y0,u1,v0, x1,y1,u1,v1, x0,y0,u0,v0, x1,y1,u1,v1, x0,y1,u0,v1};
    glBufferData(GL_ARRAY_BUFFER,sizeof(v),v,GL_DYNAMIC_DRAW); glDrawArrays(GL_TRIANGLES,0,6);
}
static void rect(float x,float y,float w,float h,float r,float g,float b,float a){
    glUniform1i(u_mode,0); glUniform4f(u_color,r,g,b,a); quad(x,y,x+w,y+h,0,0,1,1);
}
static void set_box(float x,float y,float w,float h,float rad){ float m=fminf(w,h)*0.5f; if(rad>m) rad=m; glUniform4f(u_box,x,y,w,h); glUniform1f(u_rad,rad); }
// Rounded box with an optional outline (lw 0 = none), antialiased.
static void rbox(float x,float y,float w,float h,float rad,float r,float g,float b,float a,const float*line,float lw){
    glUniform1i(u_mode,3); glUniform4f(u_color,r,g,b,a); set_box(x,y,w,h,rad); glUniform1f(u_lw,line?lw:0); if(line) glUniform4f(u_line,line[0],line[1],line[2],line[3]); quad(x-1,y-1,x+w+1,y+h+1,0,0,1,1);
}
static void glow(float x,float y,float w,float h,float rad,float size,float r,float g,float b,float a){
    glUniform1i(u_mode,5); glUniform4f(u_color,r,g,b,a); set_box(x,y,w,h,rad); glUniform1f(u_lw,size); quad(x-size,y-size,x+w+size,y+h+size,0,0,1,1);
}
static float text_w(Font*f,const char*s){ float w=0; for(;*s;s++){ unsigned char c=*s; if(c>=32&&c<128)w+=f->cd[c-32].xadvance; } return w/g_sc; }
static void text_raw(Font*f,float x,float y,const char*s,int n,float r,float g,float b,float a){
    static float v[256*24]; int k=0; float px=floorf(x*g_sc+0.5f),py=floorf(y*g_sc+0.5f);
    for(;*s&&n>0&&k<256;s++,n--){ unsigned char c=*s; if(c<32||c>=128) continue; stbtt_aligned_quad q; stbtt_GetBakedQuad(f->cd,ATLAS,ATLAS,c-32,&px,&py,&q,1);
        float X0=q.x0/g_sc,Y0=q.y0/g_sc,X1=q.x1/g_sc,Y1=q.y1/g_sc; float t[24]={X0,Y0,q.s0,q.t0,X1,Y0,q.s1,q.t0,X1,Y1,q.s1,q.t1,X0,Y0,q.s0,q.t0,X1,Y1,q.s1,q.t1,X0,Y1,q.s0,q.t1}; memcpy(v+k*24,t,sizeof t); k++; }
    if(!k) return; glUniform1i(u_mode,1); glUniform4f(u_color,r,g,b,a); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,f->tex);
    glBufferData(GL_ARRAY_BUFFER,k*24*sizeof(float),v,GL_DYNAMIC_DRAW); glDrawArrays(GL_TRIANGLES,0,k*6);
}
// maxw 0 = no limit. Text that doesn't fit ends in "...".
static void text(Font*f,float x,float y,const char*s,float maxw,float r,float g,float b,float a){
    if(maxw<=0||text_w(f,s)<=maxw){ text_raw(f,x,y,s,1000,r,g,b,a); return; }
    float dots=text_w(f,"..."),w=0; int n=0; for(const char*p=s;*p;p++){ unsigned char c=*p; float cw=(c>=32&&c<128)?f->cd[c-32].xadvance/g_sc:0; if(w+cw+dots>maxw) break; w+=cw; n++; }
    while(n>0&&s[n-1]==' '){ n--; w-=f->cd[0].xadvance/g_sc; }
    text_raw(f,x,y,s,n,r,g,b,a); text_raw(f,x+w,y,"...",3,r,g,b,a);
}
static void text_r(Font*f,float xr,float y,const char*s,float r,float g,float b,float a){ text(f,xr-text_w(f,s),y,s,0,r,g,b,a); }
static float g_blur=0;                       // mip level used while drawing soft backdrops
static void draw_image_ex(float x,float y,float w,float h,float rad,float a,GLuint tex,float u0,float v0,float u1,float v1){
    glUniform1i(u_mode,2); glUniform4f(u_color,1,1,1,a); glUniform1f(u_lw,g_blur); set_box(x,y,w,h,rad); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,tex); quad(x,y,x+w,y+h,u0,v0,u1,v1);
}
// Fills a box with a picture, cropping whichever side is too long.
static void draw_fill(float x,float y,float w,float h,float rad,GLuint tex,float iw,float ih){
    if(iw<1) iw=1; if(ih<1) ih=1; float s=fmaxf(w/iw,h/ih),cu=(1-w/(iw*s))*0.5f,cv=(1-h/(ih*s))*0.5f; draw_image_ex(x,y,w,h,rad,1,tex,cu,cv,1-cu,1-cv);
}
static void thick_line(float ax,float ay,float bx,float by,float wdt,float r,float g,float b,float a){
    float dx=bx-ax,dy=by-ay,len=sqrtf(dx*dx+dy*dy); if(len<0.001f) return;
    float nx=-dy/len*wdt*0.5f, ny=dx/len*wdt*0.5f;
    float v[]={ax+nx,ay+ny,0,0, bx+nx,by+ny,0,0, bx-nx,by-ny,0,0, ax+nx,ay+ny,0,0, bx-nx,by-ny,0,0, ax-nx,ay-ny,0,0};
    glUniform1i(u_mode,0); glUniform4f(u_color,r,g,b,a);
    glBufferData(GL_ARRAY_BUFFER,sizeof(v),v,GL_DYNAMIC_DRAW); glDrawArrays(GL_TRIANGLES,0,6);
}

// ------------------------------------------------------------------ building blocks every screen shares
static void panel(float x,float y,float w,float h){           // a card
    const Look*L=look(); if(L->shadow>0) rbox(x+L->shadow,y+L->shadow,w,h,L->rad,L->line[0],L->line[1],L->line[2],1,NULL,0);
    rbox(x,y,w,h,L->rad,L->panel[0],L->panel[1],L->panel[2],L->panel[3],L->line,L->lw);
}
static void sel_box(float x,float y,float w,float h){         // the selected item; text on it uses ONC
    const Look*L=look(); float rad=fminf(L->rad,h*0.5f);
    if(L->sel==SEL_GLASS){ float ln[4]={1,1,1,0.95f}; glow(x,y,w,h,rad,14,g_acc[0],g_acc[1],g_acc[2],0.35f); rbox(x,y,w,h,rad,1,1,1,0.17f,ln,2); }
    else if(L->sel==SEL_BLOCK){ rbox(x+3,y+3,w,h,rad,0.05f,0.05f,0.05f,1,NULL,0); rbox(x,y,w,h,rad,g_acc[0],g_acc[1],g_acc[2],1,L->line,L->lw); }
    else rbox(x,y,w,h,rad,g_acc[0],g_acc[1],g_acc[2],0.95f,NULL,0);
}
static void ring(float x,float y,float w,float h,float rad){  // outline around a picture
    const Look*L=look(); float ln[4]={g_acc[0],g_acc[1],g_acc[2],1};
    if(L->sel==SEL_GLASS){ ln[0]=ln[1]=ln[2]=1; } else if(L->sel==SEL_BLOCK){ rbox(x-1,y-1,w+10,h+10,rad,0.05f,0.05f,0.05f,1,NULL,0); }
    if(L->sel!=SEL_BLOCK) glow(x-4,y-4,w+8,h+8,rad+4,18,g_acc[0],g_acc[1],g_acc[2],0.45f);
    rbox(x-5,y-5,w+10,h+10,rad+5,0,0,0,0,ln,4);
}
static void well(float x,float y,float w,float h){ float k=lum(look()->bg0)>0.5f?0.06f:0.30f; rbox(x,y,w,h,fminf(look()->rad,8),0,0,0,k,look()->line,look()->lw>1.6f?look()->lw:0); }   // sunken area
static void pill(float x,float y,float w,float h,float r,float g,float b,float a){ rbox(x,y,w,h,look()->rad>4?h*0.5f:look()->rad,r,g,b,a,NULL,0); }
static float chip(float x,float y,const char*s,float r,float g,float b,float a){ float w=text_w(&g_small,s)+22; pill(x,y,w,28,r,g,b,a); float c[3]={r,g,b}; int dark=a>0.6f&&lum(c)>0.56f; if(a<=0.6f) text(&g_small,x+11,y+20,s,0,TXT); else text(&g_small,x+11,y+20,s,0,dark?0.05f:1,dark?0.05f:1,dark?0.05f:1,1); return w; }
static void check_badge(float cx,float cy,float d){ pill(cx-d*0.5f,cy-d*0.5f,d,d,GOOD); float k=d/28; thick_line(cx-7*k,cy+1*k,cx-2*k,cy+6*k,3.2f*k,1,1,1,1); thick_line(cx-2.6f*k,cy+6*k,cx+7.5f*k,cy-6*k,3.2f*k,1,1,1,1); }
static void bar_progress(float x,float y,float w,float h,double frac){ if(frac<0)frac=0; if(frac>1)frac=1; well(x,y,w,h); if(frac>0.002) rbox(x,y,(float)fmax(w*frac,h),h,look()->rad>4?h*0.5f:0,ACC,NULL,0); }

// ---- platform icons (RomM's own, from assets/icons.pak) ----
#define MAX_ICONS 96
typedef struct { char slug[SLUG_SZ]; GLuint tex; int w,h,dark; float tint[3]; } Icon;
static Icon g_icons[MAX_ICONS]; static int g_nicons=0;
// The most prominent vivid colour of a picture; greys only win when there's nothing else.
static void image_tint(const unsigned char*px,int w,int h,float*out){
    float bin[13][4]; memset(bin,0,sizeof bin); int st=(w*h)/4000+1;
    for(int i=0;i<w*h;i+=st){ const unsigned char*p=px+i*4; if(p[3]<128) continue; float r=p[0]/255.0f,g=p[1]/255.0f,b=p[2]/255.0f,mx=fmaxf(r,fmaxf(g,b)),mn=fminf(r,fminf(g,b)),d=mx-mn; int k=12; float wt=0.02f*(0.3f+mx);
        if(d>0.12f&&mx>0.18f){ float hh=mx==r?(g-b)/d:mx==g?2+(b-r)/d:4+(r-g)/d; if(hh<0) hh+=6; k=(int)(hh*2)%12; wt=d*mx; } bin[k][0]+=r*wt; bin[k][1]+=g*wt; bin[k][2]+=b*wt; bin[k][3]+=wt; }
    int best=0; for(int i=1;i<13;i++) if(bin[i][3]>bin[best][3]) best=i; float t=bin[best][3]; for(int i=0;i<3;i++) out[i]=t>0?bin[best][i]/t:0;
}
static GLuint make_tex(const unsigned char*px,int w,int h,int mip){
    GLuint t; glGenTextures(1,&t); glBindTexture(GL_TEXTURE_2D,t); glPixelStorei(GL_UNPACK_ALIGNMENT,4); glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,px); if(mip) glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,mip?GL_LINEAR_MIPMAP_LINEAR:GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE); return t;
}
static Icon* get_icon(const char*slug){
    for(int i=0;i<g_nicons;i++) if(!strcasecmp(g_icons[i].slug,slug)) return &g_icons[i];
    if(g_nicons>=MAX_ICONS) return g_nicons?&g_icons[0]:NULL;
    int n=0; const unsigned char*d=icon_png(slug,&n); if(!d) d=icon_png("default",&n); if(!d) return NULL;
    int w,h,ch; unsigned char*px=stbi_load_from_memory(d,n,&w,&h,&ch,4); if(!px) return NULL;
    Icon*c=&g_icons[g_nicons++]; copy_field(c->slug,sizeof(c->slug),slug); c->w=w; c->h=h; image_tint(px,w,h,c->tint); double L=0,A=1; for(int i=0;i<w*h;i++){ const unsigned char*p=px+i*4; double a=p[3]/255.0; A+=a; L+=a*(0.3*p[0]+0.59*p[1]+0.11*p[2])/255; } c->dark=L/A<0.27; c->tex=make_tex(px,w,h,1); stbi_image_free(px); return c;
}
static void draw_icon(const char*slug,float x,float y,float box,float a){   // fitted and centred in a square
    Icon*c=get_icon(slug); if(!c) return; float s=fminf(box/c->w,box/c->h),w=c->w*s,h=c->h*s; if(c->dark&&lum(g_pal.bg0)<0.35f) glow(x+(box-w)*0.5f+w*0.12f,y+(box-h)*0.5f+h*0.12f,w*0.76f,h*0.76f,fminf(w,h)*0.35f,box*0.30f,1,1,1,0.42f*a);     // dark controllers get a soft light behind them on dark looks
    draw_image_ex(x+(box-w)*0.5f,y+(box-h)*0.5f,w,h,0,a,c->tex,0,0,1,1);
}

// ------------------------------------------------------------------ background work
// The rest of a long list and all covers arrive on their own threads, so the screen never waits
// for the server. Threads only touch their own job; the main thread takes finished jobs over.
static Mutex g_bgm; static int g_bgrun=0; static volatile int g_bgquit=0;
#define CV_THREADS 3
#define CV_JOBS    72
static Thread g_bgth[CV_THREADS+1]; static int g_nbgth=0; static volatile int g_bgsock[CV_THREADS+1];

// GET into memory of whatever size is needed. Returns the length and *out (free it), -1 when the
// connection failed or broke off, or -(HTTP status).
static long http_get_mem(const char*path,int slot,char**out){
    *out=NULL; char auth[320]; make_auth(auth,sizeof auth); int sock=http_open_ex(path,auth,NULL,NULL); if(sock<0) return -1; if(slot>=0){ mutexLock(&g_bgm); g_bgsock[slot]=sock; mutexUnlock(&g_bgm); }
    size_t cap=1<<18,n=0; char*b=malloc(cap); long clen=-1,hdr=-1; int code=0,chunked=0; long r=-1;
    while(b&&!g_bgquit){ if(cap-n<65536){ if(cap>=(96u<<20)) break; char*q=realloc(b,cap*2); if(!q) break; b=q; cap*=2; }
        ssize_t k=net_recv(sock,b+n,cap-n-1); if(k<0) break; n+=(size_t)k; b[n]=0;
        if(hdr<0){ char*e=strstr(b,"\r\n\r\n"); if(e){ hdr=(long)(e-b)+4; code=atoi(b+9); for(char*h=strstr(b,"\r\n");h&&h<e;h=strstr(h+2,"\r\n")){ if(!strncasecmp(h+2,"content-length:",15)) clen=atol(h+17); else if(!strncasecmp(h+2,"transfer-encoding:",18)&&strstr(h,"chunked")&&strstr(h,"chunked")<e) chunked=1; } } }
        if(hdr>=0&&clen>=0&&(long)n-hdr>=clen){ r=clen; break; }
        if(k==0){ if(hdr>=0&&clen<0) r=(long)n-hdr; break; } }
    if(slot>=0){ mutexLock(&g_bgm); g_bgsock[slot]=-1; mutexUnlock(&g_bgm); } net_close(sock); if(!b) return -1; if(r<0){ free(b); return -1; } if(code!=200){ free(b); return code>1?-(long)code:-1; }
    memmove(b,b+hdr,(size_t)r); b[r]=0;
    if(chunked){ char*w=b,*p=b; for(;;){ char*e; long c=strtol(p,&e,16); if(e==p||c<0){ free(b); return -1; } p=strstr(e,"\r\n"); if(!p){ free(b); return -1; } p+=2; if(c==0) break; if(p+c>b+r){ free(b); return -1; } memmove(w,p,(size_t)c); w+=c; p+=c+2; } r=(long)(w-b); *w=0; }
    *out=b; return r; }

// ---- pages of a list
typedef struct { int st, gen, off, lim, slot; char base[260]; Game*v; int n, total, res; } PageJob;      // st: 0 idle, 1 asked, 2 done. res: 1 ok, -1 no answer, -2 unreadable
static PageJob g_pj; static double g_pjnext=0; static int g_pjfail=0, g_pjlim=PAGE_BIG;
static void page_fetch(PageJob*j){
    char path[460]; snprintf(path,sizeof path,"/api/roms?%slimit=%d&offset=%d" ROMS_SLIM,j->base,j->lim,j->off); char*b; j->v=NULL; j->n=0; j->total=-1;
    long n=http_get_mem(path,j->slot,&b); if(n==-1){ j->res=-1; return; } if(n<0){ if(!g_bgquit) logline("list: HTTP %ld at %d",-n,j->off); j->res=n<=-500?-2:-1; return; }
    j->res=parse_games(b,&j->v,&j->n,&j->total)<0?-2:1; if(j->res<0) logline("list: page at %d (%ld KB) can't be read",j->off,n/1024); free(b); }
static void page_base(char*o,int n){ if(g_cur_pid>0) snprintf(o,n,"platform_ids=%d%s&",g_cur_pid,g_searchq); else snprintf(o,n,"%s%s",g_searchq[0]?g_searchq+1:"",g_searchq[0]?"&":""); }
static int games_add(Game*v,int n){                         // takes over what the entries point to
    if(g_ngames+n>g_gcap){ int c=g_gcap?g_gcap:256; while(c<g_ngames+n) c*=2; Game*a=realloc(g_games,(size_t)c*sizeof*a); if(!a) return -1; g_games=a; int*x=realloc(g_vidx,(size_t)c*sizeof*x); if(!x) return -1; g_vidx=x; g_gcap=c; }
    memcpy(g_games+g_ngames,v,(size_t)n*sizeof*v); g_ngames+=n; return n; }
static void games_free(Game*v,int n){ for(int i=0;i<n;i++) if(v[i].desc_state==1) free(v[i].desc); free(v); }
// Next page, waiting for it: for the first page and for scans. Returns # added, 0 at the end, -1 on trouble.
static int load_more(void){
    int lim=g_ngames?PAGE_BIG:PAGE_LIMIT, tries=0; while(g_total<0||g_offset<g_total){
        PageJob j; memset(&j,0,sizeof j); j.slot=-1; j.off=g_offset; j.lim=lim; page_base(j.base,sizeof j.base); page_fetch(&j);
        if(j.res==1){ if(j.total>=0) g_total=j.total; if(j.n==0){ g_total=g_ngames; games_free(j.v,0); return 0; } if(games_add(j.v,j.n)<0){ games_free(j.v,j.n); return -1; } free(j.v); g_offset+=j.n; rebuild_view(); return j.n; }
        if(j.res==-1){ if(++tries>=2) return -1; continue; }
        if(lim>1) lim=lim>10?lim/5:1; else { logline("list: skipping entry %d",g_offset); g_offset++; lim=PAGE_BIG; if(g_total<0) return -1; } }     // one bad entry must not hide the rest
    return 0; }
static int list_loading(void){ return g_cur_pid>=0&&g_ngames>0&&g_offset<g_total; }

// ---- covers
typedef struct { int st, id, pre; long prio; char url[2][256]; unsigned char*px; int w,h,res; float tint[3]; } CvJob;   // st: 0 free, 1 waiting, 2 busy, 3 done. res: 1 ok, 0 there is none, -1 try later
static CvJob g_cv[CV_JOBS]; static long g_frame=0; static int g_cvlog=0;
static const char* pic_kind(const unsigned char*b,long n){
    if(n<12) return NULL; if(!memcmp(b,"\x89PNG\r\n\x1a\n",8)) return ".png"; if(b[0]==0xFF&&b[1]==0xD8&&b[2]==0xFF) return ".jpg"; if(!memcmp(b,"RIFF",4)&&!memcmp(b+8,"WEBP",4)) return ".webp"; if(!memcmp(b,"GIF8",4)) return ".gif"; return NULL; }
static void cover_job(CvJob*j,int slot){
    char cache[320],tmp[340]; snprintf(cache,sizeof cache,"%s/covers/%d",BASE_DIR,j->id); snprintf(tmp,sizeof tmp,"%s.new",cache); int w=0,h=0,ch; unsigned char*px=NULL; struct stat st; j->res=0;
    if(j->pre&&stat(cache,&st)==0&&st.st_size>64){ j->res=1; return; }                   // looking ahead only has to put it on the SD card
    if(!j->pre) px=stbi_load(cache,&w,&h,&ch,4);
    for(int u=0;u<2&&!px&&!g_bgquit;u++){ if(!j->url[u][0]) continue; char*b; long n=http_get_mem(j->url[u],slot,&b); if(n==-1||n<=-500||n==-429){ j->res=-1; continue; } if(n<0) continue;
        const char*k=pic_kind((unsigned char*)b,n); int good=k&&strcmp(k,".webp"); if(good&&!j->pre){ px=stbi_load_from_memory((unsigned char*)b,(int)n,&w,&h,&ch,4); good=px!=NULL; }
        if(good){ FILE*f=fopen(tmp,"wb"); if(f){ int ok=fwrite(b,1,(size_t)n,f)==(size_t)n; if(fclose(f)!=0) ok=0; if(ok&&rename(tmp,cache)!=0){ remove(cache); ok=rename(tmp,cache)==0; } if(!ok) remove(tmp); } }
        else if(g_cvlog<40){ g_cvlog++; logline("cover: %s is %s",j->url[u],k?k:"not a picture"); }
        free(b); if(good){ j->res=1; if(j->pre) return; } }
    if(!px) return;
    while(w>520&&w>1&&h>1){ int nw=w/2,nh=h/2; for(int y=0;y<nh;y++) for(int x=0;x<nw;x++) for(int c=0;c<4;c++){ const unsigned char*s=px+((size_t)y*2*w+x*2)*4+c; px[((size_t)y*nw+x)*4+c]=(unsigned char)((s[0]+s[4]+s[(size_t)w*4]+s[(size_t)w*4+4]+2)>>2); } w=nw; h=nh; }   // full-size art: no need for more than it is shown at
    image_tint(px,w,h,j->tint); j->px=px; j->w=w; j->h=h; j->res=1; }
// Shows a cover if it is loaded, otherwise asks for it. pre: not on screen yet, only fetch it to the SD card.
static void cover_want(Game*g,int pre){
    if(g->cover_state==1){ g->seen=g_frame; return; } if(g->cover_state==2||(pre&&g->cached)) return; if(g->cover_state==3){ if(now_sec()<g->retry) return; g->cover_state=0; }
    if(pre&&!g->cover[0]&&!g->coverl[0]) return;
    static long seq=0; static long last=-1; if(last!=g_frame){ last=g_frame; seq=0; } long pr=(pre?0:1L<<50)+(g_frame<<10)+(1023-(seq<1023?seq:1023)); seq++;
    mutexLock(&g_bgm); CvJob*fr=NULL,*low=NULL; for(int i=0;i<CV_JOBS;i++){ CvJob*j=&g_cv[i]; if(j->st&&j->id==g->id){ if(j->st==1){ j->prio=pr; if(!pre) j->pre=0; } mutexUnlock(&g_bgm); return; } if(!j->st) fr=j; else if(j->st==1&&(!low||j->prio<low->prio)) low=j; }
    if(!fr&&low&&low->prio<pr) fr=low;
    if(fr){ memset(fr,0,sizeof*fr); fr->id=g->id; fr->pre=pre; fr->prio=pr; copy_field(fr->url[0],sizeof fr->url[0],g->cover); copy_field(fr->url[1],sizeof fr->url[1],g->coverl); fr->st=1; }
    mutexUnlock(&g_bgm); }
static void cover_drop(Game*g){ if(g->tex){ glDeleteTextures(1,&g->tex); g->tex=0; g_texcount--; } if(g->cover_state==1) g->cover_state=0; }
static void covers_pump(void){                              // once a frame: finished covers become textures
    g_frame++; int up=0; for(int i=0;i<CV_JOBS&&up<3;i++){ CvJob j; mutexLock(&g_bgm); j=g_cv[i]; if(j.st==3||(j.st==1&&(j.prio>>10&0xFFFFFFFFFFL)<g_frame-(j.pre?600:30))) g_cv[i].st=0; mutexUnlock(&g_bgm); if(j.st!=3) continue;     // also forget what scrolled past
        Game*g=NULL; for(int k=0;k<g_ngames;k++) if(g_games[k].id==j.id){ g=&g_games[k]; break; } if(!g||g->cover_state==1){ free(j.px); continue; }
        if(j.pre){ if(j.res==1) g->cached=1; else if(j.res==0) g->cover_state=2; else { g->cover_state=3; g->retry=now_sec()+5; } continue; }
        if(j.res==1&&j.px){ if(g_texcount>=MAX_TEX){ Game*o=NULL; for(int k=0;k<g_ngames;k++) if(g_games[k].tex&&(!o||g_games[k].seen<o->seen)) o=&g_games[k]; if(o) cover_drop(o); }     // make room: the one not seen for longest
            g->tex=make_tex(j.px,j.w,j.h,1); g->texw=j.w; g->texh=j.h; memcpy(g->tint,j.tint,sizeof g->tint); g->cover_state=1; g->cached=1; g->tries=0; g->seen=g_frame; g_texcount++; up++; }
        else if(j.res==0) g->cover_state=2; else { g->cover_state=3; g->retry=now_sec()+(2<<(g->tries<5?g->tries++:5)); }
        free(j.px); } }

static void bg_thread(void*arg){
    int slot=(int)(intptr_t)arg;
    while(!g_bgquit){ int did=0;
        if(slot==CV_THREADS){ mutexLock(&g_bgm); PageJob j=g_pj; mutexUnlock(&g_bgm); if(j.st==1){ j.slot=slot; page_fetch(&j); mutexLock(&g_bgm); g_pj=j; g_pj.st=2; mutexUnlock(&g_bgm); did=1; } }
        else { CvJob j; int k=-1; mutexLock(&g_bgm); for(int i=0;i<CV_JOBS;i++) if(g_cv[i].st==1&&(k<0||g_cv[i].prio>g_cv[k].prio)) k=i; if(k>=0){ g_cv[k].st=2; j=g_cv[k]; } mutexUnlock(&g_bgm);
            if(k>=0){ cover_job(&j,slot); j.st=3; mutexLock(&g_bgm); g_cv[k]=j; mutexUnlock(&g_bgm); did=1; } }
        if(!did) svcSleepThread(8000000LL); } }
static void bg_start(void){
    mutexInit(&g_bgm); char d[300]; snprintf(d,sizeof d,"%s/covers",BASE_DIR); mkdir(d,0777); g_bgrun=1; for(int i=0;i<=CV_THREADS;i++) g_bgsock[i]=-1;
    for(int i=0;i<=CV_THREADS;i++){ int core=1+i%2; if(R_FAILED(threadCreate(&g_bgth[i],bg_thread,(void*)(intptr_t)i,NULL,0x40000,0x2D,core))&&R_FAILED(threadCreate(&g_bgth[i],bg_thread,(void*)(intptr_t)i,NULL,0x40000,0x2D,-2))){ logline("background thread %d failed",i); break; } threadStart(&g_bgth[i]); g_nbgth++; } }
static void bg_stop(void){                                  // before leaving or starting a game: nothing may still be writing
    if(!g_bgrun) return; g_bgquit=1; net_quit=1; mutexLock(&g_bgm); for(int i=0;i<=CV_THREADS;i++) if(g_bgsock[i]>=0) shutdown(g_bgsock[i],SHUT_RDWR); mutexUnlock(&g_bgm);
    for(int i=0;i<g_nbgth;i++){ threadWaitForExit(&g_bgth[i]); threadClose(&g_bgth[i]); } g_bgrun=0; }

static int g_hold=0;                         // a dialog is drawing the screen beneath it: don't present yet
static void frame_begin(void){
    palette_step(); unclip();
    glViewport(0,0,g_rw,g_rh); glClearColor(BG_R,BG_G,BG_B,1.0f); glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(g_prog); glUniform2f(u_screen,(float)g_w,(float)g_h); glUniform1i(u_tex,0); glUniform1f(u_px,g_sc); glUniform1f(u_t,(float)fmod(now_sec(),1000.0)); glBindVertexArray(g_vao); glBindBuffer(GL_ARRAY_BUFFER,g_vbo);
    glUniform1i(u_mode,4); glUniform4f(u_color,g_pal.bg0[0],g_pal.bg0[1],g_pal.bg0[2],1); glUniform3f(u_c2,g_pal.bg1[0],g_pal.bg1[1],g_pal.bg1[2]); glUniform1f(u_rad,(float)look()->fx); quad(0,0,g_w,g_h,0,0,1,1);
}
static void frame_end(void){ unclip(); if(!g_hold) eglSwapBuffers(g_dpy,g_surf); }

// Draw s horizontally centered on cx, dropping to the smaller font if it wouldn't fit.
static void text_fit_center(Font*f,Font*fallback,float cx,float baseline,float boxw,const char*s,float r,float g,float b,float a){
    Font*use=f; if(text_w(use,s)>boxw && fallback) use=fallback;
    float w=text_w(use,s); if(w>boxw)w=boxw;
    text(use,cx-w*0.5f,baseline,s,boxw,r,g,b,a);
}
// Horizontal marquee: text that doesn't fit scrolls in a seamless loop, clipped to its cell.
static void text_scroll(Font*f,float x,float baseline,float boxw,float ytop,float boxh,
                        const char*s,float r,float g,float b,float a,double t){
    float tw=text_w(f,s);
    if(tw<=boxw){ text(f,x,baseline,s,0,r,g,b,a); return; }
    float gap=48.0f, period=tw+gap, speed=55.0f, off=(float)fmod(t*speed,(double)period);
    clip(x,ytop,boxw,boxh); text(f,x-off,baseline,s,0,r,g,b,a); text(f,x-off+period,baseline,s,0,r,g,b,a); unclip();
}
// Transient banner near the bottom of the screen. Auto-expires via g_toast_until.
static void draw_toast(void){
    if(g_toast[0]==0 || now_sec()>=g_toast_until) return;
    float tw=text_w(&g_mid,g_toast), pad=24, bh=48, bw=tw+2*pad; if(bw>g_w-40)bw=g_w-40;
    float bx=(g_w-bw)*0.5f, by=g_h-48-bh-14; const Look*L=look(); float bg[3]={0.08f,0.09f,0.12f}; if(L->sel==SEL_BLOCK) bg[0]=bg[1]=bg[2]=0.05f; float ln[4]={g_acc[0],g_acc[1],g_acc[2],1};
    rbox(bx,by,bw,bh,L->rad>4?bh*0.5f:L->rad,bg[0],bg[1],bg[2],0.96f,ln,2);
    text(&g_mid,bx+pad,by+bh*0.5f+g_mid.px*0.34f,g_toast,bw-2*pad+2,1,1,1,1);
}
// A controller button drawn as a small key. Returns its width.
static float key_glyph(float x,float cy,const char*b){
    float w=text_w(&g_small,b)+12; if(w<24) w=24; int dark=lum(look()->bg0)>0.5f; float ln[4]={DIM_R,DIM_G,DIM_B,0.9f};
    rbox(x,cy-12,w,24,look()->rad>4?12:look()->rad,dark?0:1,dark?0:1,dark?0:1,0.07f,ln,1.3f); text(&g_small,x+(w-text_w(&g_small,b))*0.5f,cy+6.5f,b,0,TXT); return w;
}
static float g_hintx;                        // where the last footer's hints ended
// Hints are "A Open|B Back|L/R Tabs": the button, a space, then what it does.
static void draw_hints(const char*h,float x,float maxx){
    float cy=g_h-24; while(*h){ const char*e=strchr(h,'|'); int n=e?(int)(e-h):(int)strlen(h); char it[96]; if(n>95)n=95; memcpy(it,h,n); it[n]=0; char*s=strchr(it,' '); if(s) *s++=0; else s=it+strlen(it);
        float w=fmaxf(24,text_w(&g_small,it)+12)+8+text_w(&g_small,s); if(x+w>maxx) break; x+=key_glyph(x,cy,it)+8; text(&g_small,x,cy+6.5f,s,0,DIM); x+=text_w(&g_small,s)+22; if(!e) break; h=e+1; } g_hintx=x;
}
// ---- unzipping: one game at a time, in the background. The functions are below, by the downloads.
static struct { int st, id, by_hand, last; char slug[SLUG_SZ], name[128], src[700], dst[700], tmp[720], why[200]; UnpInfo u; volatile long long done; volatile int stop, fin; int ok, fd; double t0; Thread th; } g_uz;      // st: 0 idle, 1 working. last: one just ended, so the page looks at the file again
static struct { int on, id; char slug[SLUG_SZ], name[128], path[700]; } g_ud;      // a finished download that still has to be unzipped and put away
static struct { int id, ok, arc; char path[700], note[40]; UnpInfo u; double t; } g_uc;      // can the game on screen be unzipped? arc: it is an archive by name; note: if it can't be, why, in a few words
static int uz_on(int id){ return (g_uz.st&&g_uz.id==id)||(g_ud.on&&g_ud.id==id); }
static int uz_pct(void){ return g_uz.st&&g_uz.u.size>0?(int)(100.0*(double)g_uz.done/(double)g_uz.u.size):0; }
static int uz_can(const Game*g,const char*path);
static int uz_btn(const Game*g){ return uz_on(g->id)||(g->installed&&g_uc.id==g->id&&g_uc.arc); }      // the game's page offers it, or it is happening
static void bar_box(float y,float h){ const Look*L=look(); rect(0,y,g_w,h,L->bar[0],L->bar[1],L->bar[2],L->bar[3]); float t=L->lw; rect(0,y>1?y:y+h-t,g_w,t,L->line[0],L->line[1],L->line[2],L->line[3]); }
static const char* TABS[3]={"Library","Downloads","Settings"};
static char g_topicon[48]="";                // slug shown beside the title, set by the screens that have one
static float tab_x(int i,float*w){ float tw[3],tot=0; for(int k=0;k<3;k++){ tw[k]=text_w(&g_mid,TABS[k])+32; tot+=tw[k]+6; } float x=g_w-tot-52; for(int k=0;k<i;k++) x+=tw[k]+6; *w=tw[i]; return x; }
static void topbar(const char*subtitle){
    bar_box(0,74); float x=36,w;
    if(g_topicon[0]){ draw_icon(g_topicon,x,13,48,1); x+=60; }
    else { text(&g_big,x,51,"rom",0,TXT); x+=text_w(&g_big,"rom"); text(&g_big,x,51,"M2",0,ACC); x+=text_w(&g_big,"M2"); text(&g_big,x,51,"NX",0,TXT); x+=text_w(&g_big,"NX")+26; }
    float left=tab_x(0,&w); key_glyph(left-34,37,"L");
    for(int i=0;i<3;i++){ float tx=tab_x(i,&w); if(i==g_tab){ sel_box(tx,18,w,38); text(&g_mid,tx+16,44.5f,TABS[i],0,ONC); } else text(&g_mid,tx+16,44.5f,TABS[i],0,DIM);
        if(i==1&&(g_dl.active||g_qcount>0||g_uz.st)&&g_tab!=1) pill(tx+w-12,20,9,9,ACC);           // something is downloading
        if(i==2){ key_glyph(tx+w+10,37,"R"); } }
    if(subtitle&&subtitle[0]) text(&g_font,x,46,subtitle,left-x-60,TXT);
    g_topicon[0]=0;
}
static void footer(const char*hints){ bar_box(g_h-48,48); draw_hints(hints,36,g_w-36); }
// SD free-space string, cached and refreshed at most every few seconds (statvfs isn't free).
static void sd_free(char*out,int osz);        // defined later
static char g_sdfree_str[64]="";
static double g_sdfree_next=0;
static void sdfree_refresh(void){ if(now_sec()>=g_sdfree_next){ sd_free(g_sdfree_str,sizeof(g_sdfree_str)); g_sdfree_next=now_sec()+5.0; } }
// Footer that also shows SD free space on the right, with room reserved so the two never overlap.
static void footer_sd(const char*hints){
    bar_box(g_h-48,48); sdfree_refresh(); float fw=g_sdfree_str[0]?text_w(&g_small,g_sdfree_str):0;
    if(fw>0) text(&g_small,g_w-36-fw,g_h-17.5f,g_sdfree_str,0,ACC); draw_hints(hints,36,g_w-36-(fw>0?fw+20:0));
}
// Footer for the library: a running download takes the right-hand side.
static void footer_lib(const char*hints){
    if(!g_dl.active&&!g_uz.st){ footer_sd(hints); return; } bar_box(g_h-48,48); int pct=g_dl.total>0?(int)(100.0*(double)g_dl.done/g_dl.total):0; char s[96]; if(!g_dl.active) snprintf(s,sizeof s,"Unzipping  %d%%",pct=uz_pct()); else snprintf(s,sizeof s,g_qcount?"%d%%  (+%d queued)":"%d%%",pct,g_qcount);
    float w=text_w(&g_small,s)+170; text_r(&g_small,g_w-36,g_h-17.5f,s,ACC); bar_progress(g_w-36-w,g_h-29,150,10,pct/100.0); draw_hints(hints,36,g_w-w-60);
}
static void wrap_text(Font*f,const char*d,float maxw,char lines[][200],int max,int*nl){       // greedy word wrap
    char cur[200]=""; *nl=0;
    for(const char*p=d;*p&&*nl<max;){ while(*p==' ')p++; if(*p=='\r'){p++;continue;} if(*p=='\n'){ copy_field(lines[(*nl)++],200,cur); cur[0]=0; p++; continue; }
        const char*we=p; while(*we&&*we!=' '&&*we!='\n')we++; int wl=(int)(we-p); if(wl<=0) break; if(wl>150)wl=150; char t[400]; snprintf(t,sizeof t,"%s%s%.*s",cur,cur[0]?" ":"",wl,p);
        if(!cur[0]||(text_w(f,t)<=maxw&&strlen(t)<199)) copy_field(cur,sizeof cur,t); else { copy_field(lines[(*nl)++],200,cur); snprintf(cur,sizeof cur,"%.*s",wl,p); } p=we; }
    if(cur[0]&&*nl<max) copy_field(lines[(*nl)++],200,cur);
}

// ------------------------------------------------------------------ library
static void lib_subtitle(char*buf,int n){
    int o=snprintf(buf,n,"%s",g_cur_platform);
    if(g_search[0]&&o<n) o+=snprintf(buf+o,n-o,"   \"%s\"",g_search);
    if(list_loading()){ if(o<n) o+=snprintf(buf+o,n-o,"   loading %d of %d",g_offset,g_total); }
    else { if(o<n) o+=snprintf(buf+o,n-o,"   %d",g_nview); if(g_nview!=g_total-g_ndup&&o<n) o+=snprintf(buf+o,n-o," of %d",g_total-g_ndup); if(g_ndup&&!g_filter&&o<n) o+=snprintf(buf+o,n-o,"   %d duplicate%s hidden",g_ndup,g_ndup==1?"":"s"); }
    if(g_filter&&o<n) o+=snprintf(buf+o,n-o,"   %s",FILTER_NAMES[g_filter]); if(g_sort&&o<n) snprintf(buf+o,n-o,"   %s",SORT_NAMES[g_sort]);
}
static const char* lib_hints(void){ return g_cur_pid==-1?"A Open|RS Play|Y View|ZR Sort":"A Open|RS Play|X Search|Y View|ZL Filter|ZR Sort|B Systems"; }
static void draw_empty_library(void){
    const char*m = g_search[0] ? "No games match your search." : (g_filter==1?"No installed games here yet.":(g_filter==2?"Everything here is already installed.":"No games."));
    draw_icon("default",g_w*0.5f-60,g_h*0.45f-150,120,0.5f);
    text(&g_font, g_w*0.5f-text_w(&g_font,m)*0.5f, g_h*0.45f+10, m, 0, DIM);
    const char*m2 = g_filter?"Press ZL to change the filter":"Press X to search again";
    if(g_filter||g_search[0]) text(&g_small, g_w*0.5f-text_w(&g_small,m2)*0.5f, g_h*0.45f+44, m2, 0, DIM);
}
static void set_top_icon(void){ if(g_cur_pid>0) for(int i=0;i<g_nplat;i++) if(g_platforms[i].id==g_cur_pid){ copy_field(g_topicon,sizeof g_topicon,g_platforms[i].slug); return; } }
static void draw_cover(Game*g,float x,float y,float w,float h,float rad){
    if(g->cover_state==1&&g->tex){ float ar=(float)g->texw/(g->texh?g->texh:1),br=w/h; if(ar>br*0.80f&&ar<br*1.25f) draw_fill(x,y,w,h,rad,g->tex,g->texw,g->texh);     // close to the box's shape: fill it
        else { g_blur=w>150?4:3; draw_fill(x,y,w,h,rad,g->tex,g->texw,g->texh); g_blur=0; rbox(x,y,w,h,rad,0,0,0,0.38f,NULL,0); float s=fminf(w/g->texw,h/g->texh),dw=g->texw*s,dh=g->texh*s; draw_image_ex(x+(w-dw)*0.5f,y+(h-dh)*0.5f,dw,dh,fminf(rad,6),1,g->tex,0,0,1,1); } return; }
    const Look*L=look(); rbox(x,y,w,h,rad,L->panel[0],L->panel[1],L->panel[2],fmaxf(L->panel[3],0.10f),L->line,L->lw); float ib=fminf(w*0.62f,h*0.5f); draw_icon(g->slug,x+(w-ib)*0.5f,y+h*0.16f,ib,0.85f);
    if(w>90){ char ln[3][200]; int n; wrap_text(&g_small,g->name,w-20,ln,3,&n); for(int i=0;i<n;i++) text(&g_small,x+(w-fminf(text_w(&g_small,ln[i]),w-16))*0.5f,y+h*0.70f+i*22,ln[i],w-16,DIM); }
}
static float grid_rowh(void){ return ((g_w-80)/(float)GRID_COLS-24)*1.35f+44; }
static void draw_list(int sel){
    int cols=GRID_COLS; float marginx=40, top=96;
    float availw=g_w-2*marginx, cellw=availw/cols, coverw=cellw-24, coverh=coverw*1.35f, cellh=coverh+44;
    int visrows=(int)((g_h-48-top)/cellh); if(visrows<1)visrows=1;
    int selrow=sel/cols, scrollrow=g_grid_scroll;
    if(selrow<scrollrow)scrollrow=selrow; if(selrow>=scrollrow+visrows)scrollrow=selrow-visrows+1; if(scrollrow<0)scrollrow=0;
    g_grid_scroll=scrollrow;
    float target=scrollrow*cellh; g_grid_px += (target-g_grid_px)*0.30f; if(fabsf(target-g_grid_px)<0.5f) g_grid_px=target;   // ease toward the target row
    if(sel>=0&&sel<g_nview) focus_tint(g_games[g_vidx[sel]].tint);
    char sub[160]; lib_subtitle(sub,sizeof(sub));
    frame_begin();
    if(g_nview==0){ draw_empty_library(); set_top_icon(); topbar(sub); footer_lib(lib_hints()); draw_toast(); frame_end(); return; }
    float viewbot=g_h-48, rad=fminf(look()->rad,10);
    int v0=((int)(g_grid_px/cellh)-1)*cols, v1=v0+(visrows+4)*cols; if(v0<0) v0=0; if(v1>g_nview) v1=g_nview;
    for(int pass=0;pass<2;pass++) for(int v=v0;v<v1;v++){ if((v==sel)!=pass) continue;      // the selected cover goes on top
        int r=v/cols,c=v%cols; float cx=marginx+c*cellw+12, cy=top+r*cellh-g_grid_px; Game*g=&g_games[g_vidx[v]];
        if(cy+cellh<74 || cy>viewbot) continue;
        clip(0,74,g_w,viewbot-74);
        float w=coverw,h=coverh,x=cx,y=cy; if(v==sel){ w*=1.045f; h*=1.045f; x-=(w-coverw)*0.5f; y-=(h-coverh)*0.5f; ring(x,y,w,h,rad); }
        else if(look()->shadow>0) rbox(x+4,y+4,w,h,rad,0.05f,0.05f,0.05f,1,NULL,0);
        draw_cover(g,x,y,w,h,rad); if(look()->lw>1.6f) rbox(x,y,w,h,rad,0,0,0,0,look()->line,look()->lw);
        if(g->installed) check_badge(x+w-20,y+20,28);
        float tb=cy+coverh+27;
        if(v==sel) text_scroll(&g_small,cx,tb,coverw,cy+coverh+8,28,g->name,TXT,now_sec()); else text(&g_small,cx,tb,g->name,coverw,DIM);
    }
    unclip(); set_top_icon(); topbar(sub); footer_lib(lib_hints()); draw_toast(); frame_end();
    // what is on screen first, then the rows you are about to reach
    for(int v=scrollrow*cols;v<(scrollrow+visrows+1)*cols&&v<g_nview;v++) cover_want(&g_games[g_vidx[v]],0);
    for(int v=(scrollrow+visrows+1)*cols;v<(scrollrow+visrows+7)*cols&&v<g_nview;v++) cover_want(&g_games[g_vidx[v]],1);
    for(int v=scrollrow*cols-1;v>=(scrollrow-2)*cols&&v>=0;v--) cover_want(&g_games[g_vidx[v]],1);
}

// Alternate library view: plain titles on the left, the selected game's cover and details on the right.
#define LV_ROWH 48.0f
#define LV_TOP  92.0f
#define LV_W    770.0f
static void fetch_desc(Game*g);
static void draw_cover_bg(Game*g);   // forward decl (defined below)
static void draw_list_text(int sel){
    int vis=(int)((g_h-48-LV_TOP)/LV_ROWH); if(vis<1)vis=1;
    int scroll=g_grid_scroll; if(sel<scroll)scroll=sel; if(sel>=scroll+vis)scroll=sel-vis+1; if(scroll<0)scroll=0; g_grid_scroll=scroll;
    Game*sg=(sel>=0&&sel<g_nview)?&g_games[g_vidx[sel]]:NULL; if(sg) focus_tint(sg->tint);
    static int last=-1; static double since=0; if(sg&&sg->id!=last){ last=sg->id; since=now_sec(); }
    char sub[160]; lib_subtitle(sub,sizeof(sub));
    frame_begin(); if(sg&&look()->sel!=SEL_BLOCK) draw_cover_bg(sg);
    if(!sg){ draw_empty_library(); set_top_icon(); topbar(sub); footer_lib(lib_hints()); draw_toast(); frame_end(); return; }
    for(int v=scroll;v<g_nview && v<scroll+vis;v++){ Game*g=&g_games[g_vidx[v]]; float ry=LV_TOP+(v-scroll)*LV_ROWH; int on=v==sel;
        if(on) sel_box(28,ry,LV_W-28,LV_ROWH-4); float tx=44,base=ry+(LV_ROWH-4)*0.5f+g_mid.px*0.35f;
        if(g_cur_pid<=0){ draw_icon(g->slug,tx,ry+6,32,1); tx+=44; }                    // mixed systems: say which one
        char sz[24]; human_size(g->size>0?g->size:-1,sz,sizeof sz); float rx=LV_W-16; if(g->installed){ check_badge(rx-10,ry+22,22); } rx-=34; if(sz[0]){ if(on) text_r(&g_small,rx,base-1,sz,ONC); else text_r(&g_small,rx,base-1,sz,DIM); } rx-=86;
        if(on) text_scroll(&g_mid,tx,base,rx-tx,ry,LV_ROWH-4,g->name,ONC,now_sec()); else text(&g_mid,tx,base,g->name,rx-tx,TXT);
    }
    if(g_nview>vis){ float th=vis*LV_ROWH,bh=fmaxf(30,th*vis/g_nview),y=LV_TOP+(th-bh)*scroll/(g_nview-vis); pill(LV_W+8,LV_TOP,4,th,DIM_R,DIM_G,DIM_B,0.18f); pill(LV_W+8,y,4,bh,DIM_R,DIM_G,DIM_B,0.8f); }
    float px=LV_W+30,pw=g_w-px-28,py=LV_TOP,ph=g_h-48-LV_TOP-12; panel(px,py,pw,ph); float cw=196,chh=cw*1.35f; draw_cover(sg,px+(pw-cw)*0.5f,py+18,cw,chh,fminf(look()->rad,10));
    float ty=py+18+chh+34; char ln[8][200]; int n; wrap_text(&g_mid,sg->name,pw-40,ln,2,&n); for(int i=0;i<n;i++,ty+=28) text(&g_mid,px+20,ty,ln[i],pw-40,TXT); ty+=2;
    text(&g_small,px+20,ty,sg->platform[0]?sg->platform:g_cur_platform,pw-40,ACC); ty+=30;
    const char*d=sg->desc_state==1?sg->desc:""; if(d[0]){ wrap_text(&g_small,d,pw-40,ln,8,&n); for(int i=0;i<n&&ty<py+ph-14;i++,ty+=23) text(&g_small,px+20,ty,ln[i],pw-40,DIM); }
    set_top_icon(); topbar(sub); footer_lib(lib_hints()); draw_toast(); frame_end();
    cover_want(sg,0); for(int d=1;d<14;d++){ if(sel+d<g_nview) cover_want(&g_games[g_vidx[sel+d]],1); if(d<5&&sel-d>=0) cover_want(&g_games[g_vidx[sel-d]],1); }
    if(sg->desc_state==0&&now_sec()-since>0.45) fetch_desc(sg);     // only once you stop on a game
}
static int list_text_hit(void){
    if(!g_tap||g_tapy<LV_TOP||g_tapy>g_h-48||g_tapx>LV_W) return -1;
    int v=g_grid_scroll+(int)((g_tapy-LV_TOP)/LV_ROWH); return (v<0||v>=g_nview)?-1:v;
}
// Soft wash of the cover behind the detail and list screens; the veil keeps text readable.
static void draw_cover_bg(Game*g){
    if(g->cover_state!=1 || !g->tex) return;
    g_blur=4; draw_fill(0,74,g_w,g_h-48-74,0,g->tex,g->texw,g->texh); g_blur=0;
    int light=lum(look()->bg0)>0.5f; rect(0,74,g_w,g_h-48-74,g_pal.bg1[0],g_pal.bg1[1],g_pal.bg1[2],light?0.80f:0.72f);
}
// One navigable UI button. kind: 0 normal, 1 dangerous (red when focused).
static void draw_button_ex(float x,float y,float w,float h,Font*base,int focused,int enabled,const char*label,const char*sub,int kind){
    const Look*L=look(); float tr,tg,tb;
    if(focused&&enabled&&kind==1){ if(L->shadow>0) rbox(x+3,y+3,w,h,L->rad,0.05f,0.05f,0.05f,1,NULL,0); rbox(x,y,w,h,L->rad,BAD,L->line,L->lw>1.6f?L->lw:0); tr=tg=tb=1; }
    else if(focused&&enabled){ sel_box(x,y,w,h); tr=g_on[0]; tg=g_on[1]; tb=g_on[2]; }
    else { if(focused){ float ln[4]={g_acc[0],g_acc[1],g_acc[2],0.9f}; rbox(x,y,w,h,L->rad,L->panel[0],L->panel[1],L->panel[2],L->panel[3],ln,3); } else panel(x,y,w,h);
        tr=enabled?TXT_R:DIM_R; tg=enabled?TXT_G:DIM_G; tb=enabled?TXT_B:DIM_B; if(kind==1&&enabled&&!focused){ tr=0.90f; tg=0.36f; tb=0.38f; if(lum(L->bg0)>0.5f){ tr=0.72f; tg=0.12f; tb=0.14f; } } }
    float a=enabled?1.0f:0.75f, cy=y+h*0.5f+base->px*0.34f; if(sub&&sub[0]){ cy-=11; text_fit_center(&g_small,NULL,x+w*0.5f,cy+25,w-24,sub,tr,tg,tb,a*0.80f); }
    text_fit_center(base,&g_small,x+w*0.5f,cy,w-24,label,tr,tg,tb,a);
}
static int game_local_path(const Game*g,char*out,int osz);    // defined with the download helpers below

// The detail screen's action buttons, top to bottom.
enum { D_DOWNLOAD, D_PLAY, D_SAVES, D_DELETE, D_NBTN };
#define DB_X 400.0f
#define DB_W 400.0f
#define DB_G 14.0f
static void detail_btn(int b,float*x,float*y,float*w,float*h){ float half=(DB_W-DB_G)/2; switch(b){
    case D_DOWNLOAD: *x=DB_X+half+DB_G; *y=286; *w=half; *h=78; break; case D_PLAY: *x=DB_X; *y=286; *w=half; *h=78; break;
    case D_SAVES: *x=DB_X; *y=378; *w=DB_W; *h=78; break; default: *x=DB_X; *y=470; *w=DB_W; *h=56; } }

// Pull the full rom record once to get its IGDB summary, when the games list didn't include one.
static void fetch_desc(Game*g){
    g->desc_state=2;                                       // assume none unless we parse one
    if(!have_server()||g_cur_pid==-1) return;
    char auth[320]; make_auth(auth,sizeof(auth));
    char path[64]; snprintf(path,sizeof(path),"/api/roms/%d",g->id);
    int got=http_get(path,auth,g_resp,sizeof(g_resp)); if(got<=0) return;
    if(!status_is_200(g_resp)) return;
    char*body=strstr(g_resp,"\r\n\r\n"); body=body?body+4:g_resp;
    cJSON*root=cJSON_Parse(body); if(!root) return;
    cJSON*js=cJSON_GetObjectItem(root,"summary");
    if(cJSON_IsString(js)&&js->valuestring[0]){ set_desc(g,js->valuestring); }
    cJSON_Delete(root);
}
// A description panel that gently auto-scrolls (vertical ping-pong) if the text overflows its box.
static void draw_desc(Game*g,float x,float y,float w,float h,double open_t){
    panel(x,y,w,h); text(&g_small,x+18,y+30,"About",w,ACC);
    const char*d = (g->desc_state==1&&g->desc[0]) ? g->desc : (g->desc_state==2 ? "No description available." : "Loading description...");
    static char lines[60][200]; int nl=0; wrap_text(&g_small,d,w-36,lines,60,&nl);
    float lh=26, y0=y+42, boxh=h-56, contentH=nl*lh+6, off=0;
    if(contentH>boxh){ float range=contentH-boxh, sp=22.0f, hold=2.5f, period=range/sp, full=2*(period+hold);
        double tt=now_sec()-open_t-2; if(tt<0)tt=0; float ph=(float)fmod(tt,full);
        if(ph<hold) off=0; else if(ph<hold+period) off=(ph-hold)*sp; else if(ph<2*hold+period) off=range; else off=range-(ph-2*hold-period)*sp;
        if(off<0)off=0; if(off>range)off=range; }
    clip(x,y0,w,boxh); for(int i=0;i<nl;i++){ float ly=y0+(i+1)*lh-6-off; if(ly<y0-lh||ly>y0+boxh+lh) continue; text(&g_small,x+18,ly,lines[i],0,TXT); } unclip();
}
static void saves_summary(const Game*g,char*out,int osz);      // "2 saves, 3 states on this console"
static void draw_detail(int sel,int bsel){
    Game*g=&g_games[sel];
    cover_want(g,0);
    if(g->desc_state==0) fetch_desc(g);                    // and its description (once)
    focus_tint(g->tint); frame_begin(); if(look()->sel!=SEL_BLOCK) draw_cover_bg(g);
    float cvx=56, cvy=104, mw=300, mh=430, rad=fminf(look()->rad,12);
    if(g->cover_state==1&&g->tex){ float s=fminf(mw/g->texw,mh/g->texh),dw=g->texw*s,dh=g->texh*s; if(look()->shadow>0) rbox(cvx+6,cvy+6,dw,dh,rad,0.05f,0.05f,0.05f,1,NULL,0); draw_image_ex(cvx,cvy,dw,dh,rad,1,g->tex,0,0,1,1); if(look()->lw>1.6f) rbox(cvx,cvy,dw,dh,rad,0,0,0,0,look()->line,look()->lw); }
    else draw_cover(g,cvx,cvy,mw,mw*1.35f,rad);
    char ln[2][200]; int n; float iw=g_w-DB_X-40; Font*tf=text_w(&g_big,g->name)<=iw?&g_big:&g_font; wrap_text(tf,g->name,iw,ln,2,&n); float ty=tf==&g_big?142:128; for(int i=0;i<n;i++,ty+=34) text(tf,DB_X,ty,ln[i],iw,TXT);
    static char rompath[700]; static int have=0, hid=-1, hinst=-1; static double hnext=0; if(g_uz.last){ g_uz.last=0; hnext=0; }       // reading the folder every frame is slow when it is full
    if(hid!=g->id||hinst!=g->installed||now_sec()>hnext){ hid=g->id; hinst=g->installed; hnext=now_sec()+1.0; have=game_local_path(g,rompath,sizeof(rompath)); }
    float cx=DB_X,cy=188; draw_icon(g->slug,cx,cy-6,40,1); cx+=50; text(&g_mid,cx,cy+22,g->platform[0]?g->platform:g_cur_platform,300,TXT); cx+=fminf(300,text_w(&g_mid,g->platform[0]?g->platform:g_cur_platform))+20;
    char sz[24]; human_size(g->size>0?g->size:-1,sz,sizeof sz); if(sz[0]) cx+=chip(cx,cy,sz,DIM_R,DIM_G,DIM_B,0.22f)+10; if(have) chip(cx,cy,"On this console",GOOD);
    text(&g_small,DB_X,cy+58,have?rompath+(strncmp(rompath,"sdmc:",5)?0:5):(g->fsname[0]?g->fsname:g->path),iw,DIM);
    int uz=uz_on(g->id), can=have&&!uz&&uz_can(g,rompath), stay=have&&!uz&&!can&&g_uc.arc;      // stay: an archive that can't be unzipped, and the button says why
    float x,y,w,h; detail_btn(D_PLAY,&x,&y,&w,&h); draw_button_ex(x,y,w,h,&g_font,bsel==D_PLAY,have&&!uz,"Play",uz?"when it's unzipped":have?emu_name(emu_for_game(g)):"Download it first",0);
    detail_btn(D_DOWNLOAD,&x,&y,&w,&h); int q=g_dl.active&&g_dl.id==g->id; char ds[40]=""; if(q) snprintf(ds,sizeof ds,"%d%%",g_dl.total>0?(int)(100.0*g_dl.done/g_dl.total):0); else if(sz[0]) snprintf(ds,sizeof ds,"%s",sz);
    if(uz){ if(g_uz.st&&g_uz.id==g->id) snprintf(ds,sizeof ds,"%d%%",uz_pct()); else snprintf(ds,sizeof ds,"in a moment"); } else if(can){ char a[24]; human_size((long)g_uc.u.size,a,sizeof a); snprintf(ds,sizeof ds,"%s unzipped",a); } else if(stay) snprintf(ds,sizeof ds,"%s",g_uc.note);
    draw_button_ex(x,y,w,h,&g_font,bsel==D_DOWNLOAD,!have||uz||can||stay,uz?"Unzipping":q?"Downloading":can?"Unzip":stay?"Stays zipped":have?"Downloaded":"Download",have&&!uz&&!can&&!stay?"":ds,0);
    char ss[96]; saves_summary(g,ss,sizeof ss); detail_btn(D_SAVES,&x,&y,&w,&h); draw_button_ex(x,y,w,h,&g_font,bsel==D_SAVES,1,"Saves & states",ss,0);
    detail_btn(D_DELETE,&x,&y,&w,&h); draw_button_ex(x,y,w,h,&g_mid,bsel==D_DELETE,have&&!uz,"Delete download","",1);
    float dx=DB_X+DB_W+24; draw_desc(g,dx,286,g_w-dx-40,g_h-48-286-22,g_detail_open_t);
    copy_field(g_topicon,sizeof g_topicon,g->slug); topbar(g->platform[0]?g->platform:g_cur_platform); footer_sd("A Select|RS Play|B Back"); draw_toast(); frame_end();
}

// ------------------------------------------------------------------ systems
#define PG_COLS 5
#define PG_TOP  92.0f
#define PG_CW   240.0f
#define PG_CH   188.0f
#define PL_ROWH 62.0f
static int installed_in(const char*slug);
static int plat_rows(void){ return (g_nplat+PG_COLS-1)/PG_COLS; }
static float g_plat_px=0;
static void draw_platforms(int sel){
    char sub[64]; snprintf(sub,sizeof(sub),"%d systems",g_nplat);
    if(sel>=0&&sel<g_nplat){ Icon*ic=get_icon(g_platforms[sel].slug); if(ic) focus_tint(ic->tint); }
    frame_begin(); const Look*L=look();
    if(g_pview==0){                                          // cards with the system's controller
        int vis=(int)((g_h-48-PG_TOP)/PG_CH); if(vis<1)vis=1; int row=sel/PG_COLS,sc=g_plat_scroll; if(row<sc)sc=row; if(row>=sc+vis)sc=row-vis+1; if(sc>plat_rows()-1)sc=plat_rows()-1; if(sc<0)sc=0; g_plat_scroll=sc;
        float target=sc*PG_CH; g_plat_px+=(target-g_plat_px)*0.30f; if(fabsf(target-g_plat_px)<0.5f) g_plat_px=target;
        for(int i=0;i<g_nplat;i++){ float x=40+(i%PG_COLS)*PG_CW+8,y=PG_TOP+(i/PG_COLS)*PG_CH-g_plat_px,w=PG_CW-16,h=PG_CH-16; if(y+h<60||y>g_h-48) continue; clip(0,74,g_w,g_h-48-74); int on=i==sel; Platform*p=&g_platforms[i];
            if(on) sel_box(x-3,y-3,w+6,h+6); else panel(x,y,w,h); float ib=on?104:96; draw_icon(p->slug,x+(w-ib)*0.5f,y+58-ib*0.5f+(text_w(&g_small,p->name)>w-20?-4:4),ib,1);
            float nw=w-20; if(text_w(&g_small,p->name)<=nw){ if(on) text_fit_center(&g_mid,&g_small,x+w*0.5f,y+h-36,nw,p->name,ONC); else text_fit_center(&g_mid,&g_small,x+w*0.5f,y+h-36,nw,p->name,TXT); }
            else { char ln[2][200]; int n; wrap_text(&g_small,p->name,nw,ln,2,&n); for(int q=0;q<n;q++){ if(on) text_fit_center(&g_small,NULL,x+w*0.5f,y+h-(n==2?51:36)+q*20,nw,ln[q],ONC); else text_fit_center(&g_small,NULL,x+w*0.5f,y+h-(n==2?51:36)+q*20,nw,ln[q],TXT); } }
            char c[48]; int in=installed_in(p->slug); if(in) snprintf(c,sizeof c,"%d game%s, %d here",p->count,p->count==1?"":"s",in); else snprintf(c,sizeof c,"%d game%s",p->count,p->count==1?"":"s"); if(on) text_fit_center(&g_small,NULL,x+w*0.5f,y+h-13,w-20,c,g_on[0],g_on[1],g_on[2],0.85f); else text_fit_center(&g_small,NULL,x+w*0.5f,y+h-13,w-20,c,DIM); }
    } else {                                                 // one line per system
        int vis=(int)((g_h-48-PG_TOP)/PL_ROWH); int sc=g_plat_scroll; if(sel<sc)sc=sel; if(sel>=sc+vis)sc=sel-vis+1; if(sc>g_nplat-1)sc=g_nplat-1; if(sc<0)sc=0; g_plat_scroll=sc;
        for(int i=sc;i<g_nplat&&i<sc+vis;i++){ float y=PG_TOP+(i-sc)*PL_ROWH; int on=i==sel; Platform*p=&g_platforms[i]; if(on) sel_box(28,y,g_w-56,PL_ROWH-4); else if(L->lw>1.6f) panel(28,y,g_w-56,PL_ROWH-8);
            draw_icon(p->slug,46,y+6,46,1); float base=y+(PL_ROWH-4)*0.5f+g_font.px*0.34f; if(on) text(&g_font,114,base,p->name,700,ONC); else text(&g_font,114,base,p->name,700,TXT);
            char c[48]; int in=installed_in(p->slug); snprintf(c,sizeof c,"%d",p->count); if(on) text_r(&g_font,g_w-52,base,c,ONC); else text_r(&g_font,g_w-52,base,c,DIM); if(in){ snprintf(c,sizeof c,"%d on this console",in); if(on) text_r(&g_small,g_w-150,base-1,c,ONC); else text_r(&g_small,g_w-150,base-1,c,DIM); } }
    }
    unclip(); topbar(sub); footer_lib("A Open|X Search everything|Y View|+ Exit"); draw_toast(); frame_end();
}
static int plat_hit(void){
    if(!g_tap||g_tapy<PG_TOP||g_tapy>g_h-48) return -1; int i;
    if(g_pview==0){ if(g_tapx<40||g_tapx>=40+PG_COLS*PG_CW) return -1; i=(g_plat_scroll+(int)((g_tapy-PG_TOP)/PG_CH))*PG_COLS+(int)((g_tapx-40)/PG_CW); } else i=g_plat_scroll+(int)((g_tapy-PG_TOP)/PL_ROWH);
    return i>=0&&i<g_nplat?i:-1;
}

// ------------------------------------------------------------------ dialogs
// Draws `under` first (without presenting it), dims it, then a centred box. Returns the box's top-left.
static void (*g_under)(void)=NULL;
static void dialog_begin(float w,float h,const char*title,float*bx,float*by){
    if(g_under){ g_hold=1; g_under(); g_hold=0; } else { frame_begin(); topbar(""); }
    rect(0,0,g_w,g_h,0,0,0,0.55f); *bx=(g_w-w)*0.5f; *by=(g_h-h)*0.5f; const Look*L=look(); float c[3]; for(int i=0;i<3;i++) c[i]=L->panel[3]<0.99f?g_pal.bg0[i]*0.8f+0.05f:L->panel[i];
    if(L->shadow>0) rbox(*bx+8,*by+8,w,h,L->rad,0.05f,0.05f,0.05f,1,NULL,0); float ln[4]={L->line[0],L->line[1],L->line[2],fmaxf(L->line[3],0.14f)}; rbox(*bx,*by,w,h,L->rad+4,c[0],c[1],c[2],1,ln,fmaxf(L->lw,1)); text(&g_font,*bx+30,*by+48,title,w-60,TXT);
}

#define COVERS_DIR "covers"                  // <downloads>/covers/<system>/<title>.png
static int is_covers_dir(const char*name){ return !strcasecmp(name,COVERS_DIR); }
#define MAX_DLF 512
static char g_dlf[MAX_DLF][320]; static long g_dlfsz[MAX_DLF]; static int g_ndlf=0;
static void scan_downloads(void){
    g_ndlf=0; DIR*d=opendir(g_dl_base); if(!d)return; struct dirent*e;
    while((e=readdir(d))){ if(e->d_name[0]=='.'||is_covers_dir(e->d_name))continue;
        char sub[384]; snprintf(sub,sizeof(sub),"%s/%s",g_dl_base,e->d_name);
        DIR*d2=opendir(sub);
        if(d2){ struct dirent*e2; while((e2=readdir(d2))){ if(e2->d_name[0]=='.')continue;
                 if(g_ndlf<MAX_DLF){ snprintf(g_dlf[g_ndlf],sizeof(g_dlf[0]),"%s/%s",e->d_name,e2->d_name);
                     char full[600]; snprintf(full,sizeof(full),"%s/%s",sub,e2->d_name);
                     struct stat st; g_dlfsz[g_ndlf]=(stat(full,&st)==0 && S_ISREG(st.st_mode))?(long)st.st_size:-1;
                     g_ndlf++; } }
                 closedir(d2); }
        else if(g_ndlf<MAX_DLF){ snprintf(g_dlf[g_ndlf],sizeof(g_dlf[0]),"%s",e->d_name);
            struct stat st; g_dlfsz[g_ndlf]=(stat(sub,&st)==0 && S_ISREG(st.st_mode))?(long)st.st_size:-1;
            g_ndlf++; }
    }
    closedir(d);
}
// Human-readable file size, e.g. "1.2 GB" / "340 MB" / "48 KB".
static void human_size(long b,char*out,int osz){
    if(b<0){ copy_field(out,osz,""); return; }
    double v=(double)b;
    if(v>=1073741824.0) snprintf(out,osz,"%.1f GB",v/1073741824.0);
    else if(v>=1048576.0) snprintf(out,osz,"%.0f MB",v/1048576.0);
    else if(v>=1024.0) snprintf(out,osz,"%.0f KB",v/1024.0);
    else snprintf(out,osz,"%ld B",b);
}

// ---- RetroArch playlist (.lpl) generation --------------------------------
// Map a RomM platform slug to RetroArch's canonical system/database name so
// thumbnails and cores line up. Unknown slugs fall back to the slug itself.
static const char* ra_system_name(const char*slug){
    static const struct { const char*slug; const char*name; } M[] = {
        {"nes","Nintendo - Nintendo Entertainment System"},
        {"snes","Nintendo - Super Nintendo Entertainment System"},
        {"gb","Nintendo - Game Boy"}, {"gbc","Nintendo - Game Boy Color"},
        {"gba","Nintendo - Game Boy Advance"}, {"n64","Nintendo - Nintendo 64"},
        {"nds","Nintendo - Nintendo DS"}, {"gc","Nintendo - GameCube"},
        {"ngc","Nintendo - GameCube"}, {"wii","Nintendo - Wii"},
        {"virtualboy","Nintendo - Virtual Boy"}, {"vb","Nintendo - Virtual Boy"},
        {"psx","Sony - PlayStation"}, {"ps","Sony - PlayStation"},
        {"ps2","Sony - PlayStation 2"}, {"psp","Sony - PlayStation Portable"},
        {"genesis","Sega - Mega Drive - Genesis"}, {"megadrive","Sega - Mega Drive - Genesis"},
        {"md","Sega - Mega Drive - Genesis"}, {"gamegear","Sega - Game Gear"},
        {"gg","Sega - Game Gear"}, {"sms","Sega - Master System - Mark III"},
        {"mastersystem","Sega - Master System - Mark III"}, {"saturn","Sega - Saturn"},
        {"dc","Sega - Dreamcast"}, {"dreamcast","Sega - Dreamcast"},
        {"segacd","Sega - Mega-CD - Sega CD"},
        {"tg16","NEC - PC Engine - TurboGrafx 16"}, {"pcengine","NEC - PC Engine - TurboGrafx 16"},
        {"atari2600","Atari - 2600"}, {"atari7800","Atari - 7800"}, {"lynx","Atari - Lynx"},
        {"arcade","FBNeo - Arcade Games"}, {"neogeo","SNK - Neo Geo"},
        {"ngp","SNK - Neo Geo Pocket"}, {"wonderswan","Bandai - WonderSwan"},
        {"c64","Commodore - 64"}, {"dos","DOS"},
    };
    for(size_t i=0;i<sizeof(M)/sizeof(M[0]);i++) if(!strcasecmp(slug,M[i].slug)) return M[i].name;
    return NULL;
}
// Convert an "sdmc:/..." path to the form RetroArch uses (SD card root = "/").
static void ra_path(const char*in,char*out,int outsize){
    const char*p=in; if(!strncmp(p,"sdmc:",5))p+=5;
    if(p[0]!='/') snprintf(out,outsize,"/%s",p); else snprintf(out,outsize,"%s",p);
}
static void json_str(FILE*f,const char*s){
    fputc('"',f);
    for(;*s;s++){ unsigned char c=*s;
        if(c=='"'||c=='\\'){ fputc('\\',f); fputc(c,f); }
        else if(c=='\n'){ fputs("\\n",f); }
        else if(c<0x20){ fprintf(f,"\\u%04x",(unsigned)c); }
        else fputc(c,f); }
    fputc('"',f);
}
static int is_part(const char*n){ const char*x=strrchr(n,'.'); return x&&!strcasecmp(x,".part"); }      // still being written
// Rebuild the .lpl playlist for one system folder by scanning it. Returns item count.
static int write_playlist(const char*slug){
    if(!slug||!slug[0]) return -1;
    const char*sysname=ra_system_name(slug);
    char lplname[128]; snprintf(lplname,sizeof(lplname),"%s",sysname?sysname:slug);
    char srcdir[320]; snprintf(srcdir,sizeof(srcdir),"%s/%s",g_dl_base,slug);
    DIR*d=opendir(srcdir); if(!d){ logline("playlist: no folder %s",srcdir); return -1; }
    mkdir(g_ra_dir,0777);
    char lplpath[460]; snprintf(lplpath,sizeof(lplpath),"%s/%s.lpl",g_ra_dir,lplname);
    FILE*f=fopen(lplpath,"w"); if(!f){ closedir(d); logline("playlist: cannot write %s",lplpath); return -1; }
    char dbname[160]; snprintf(dbname,sizeof(dbname),"%s.lpl",lplname);
    fprintf(f,"{\n  \"version\": \"1.5\",\n  \"default_core_path\": \"\",\n  \"default_core_name\": \"\",\n");
    fprintf(f,"  \"label_display_mode\": 0,\n  \"right_thumbnail_mode\": 0,\n  \"left_thumbnail_mode\": 0,\n  \"sort_mode\": 0,\n");
    fprintf(f,"  \"items\": [\n");
    struct dirent*e; int count=0;
    while((e=readdir(d))){ if(e->d_name[0]=='.'||is_part(e->d_name))continue;
        char full[400]; snprintf(full,sizeof(full),"%s/%s",srcdir,e->d_name);
        struct stat st; if(stat(full,&st)==0 && S_ISDIR(st.st_mode)) continue;   // files only
        char rpath[460]; ra_path(full,rpath,sizeof(rpath));
        char label[256]; copy_field(label,sizeof(label),e->d_name);
        char*dot=strrchr(label,'.'); if(dot&&dot!=label)*dot=0;                  // strip extension for the label
        if(count) fprintf(f,",\n");
        fprintf(f,"    {\n      \"path\": "); json_str(f,rpath);
        fprintf(f,",\n      \"label\": "); json_str(f,label);
        fprintf(f,",\n      \"core_path\": \"DETECT\",\n      \"core_name\": \"DETECT\",\n      \"crc32\": \"DETECT\",\n      \"db_name\": "); json_str(f,dbname);
        fprintf(f,"\n    }");
        count++;
    }
    fprintf(f,"\n  ]\n}\n");
    fclose(f); closedir(d);
    logline("playlist: wrote %s (%d items)",lplpath,count);
    return count;
}
// Rebuild playlists for every system folder currently under the downloads dir.
static int rebuild_all_playlists(void){
    DIR*d=opendir(g_dl_base); if(!d){ logline("rebuild: no downloads dir %s",g_dl_base); return 0; }
    struct dirent*e; int systems=0;
    while((e=readdir(d))){ if(e->d_name[0]=='.'||is_covers_dir(e->d_name))continue;
        char sub[400]; snprintf(sub,sizeof(sub),"%s/%s",g_dl_base,e->d_name);
        struct stat st; if(stat(sub,&st)==0 && S_ISDIR(st.st_mode)){ if(write_playlist(e->d_name)>=0) systems++; } }
    closedir(d); logline("rebuild: %d system playlists written",systems); return systems;
}

static int dl_panel(void){ return g_dl.active||g_uz.st||g_dl.state==2||g_dl.state==3; }      // is there something at the top of the Downloads tab?
static void draw_downloads(int sel){
    frame_begin();
    char sub[64]; snprintf(sub,sizeof(sub),"%d file%s",g_ndlf,g_ndlf==1?"":"s");
    topbar(sub);
    float top=90;
    if(dl_panel()){
        panel(28,86,g_w-56,102);
        if(g_dl.active){
            char ln[220]; if(g_qcount>0) snprintf(ln,sizeof(ln),"%s   (+%d queued)",g_dl.name,g_qcount); else snprintf(ln,sizeof(ln),"%s",g_dl.name);
            draw_icon(g_dl.slug,46,98,64,1); text(&g_mid,128,118,ln,g_w-190,TXT);
            double frac=g_dl.total>0?(double)g_dl.done/g_dl.total:0; if(frac>1)frac=1; char nums[128]; double mb=g_dl.done/1048576.0, sp=g_dl.rate/1048576.0; long left=g_dl.rate>1000&&g_dl.total>0?(long)((g_dl.total-g_dl.done)/g_dl.rate):-1;
            if(g_dl.total>0) snprintf(nums,sizeof(nums),"%.1f of %.1f MB   %d%%   %.1f MB/s",mb,g_dl.total/1048576.0,(int)(frac*100),sp); else snprintf(nums,sizeof(nums),"%.1f MB   %.1f MB/s",mb,sp);
            text(&g_small,128,146,nums,g_w-400,DIM); if(left>=0){ char tl[48]; if(left>=60) snprintf(tl,sizeof tl,"about %ld min left",(left+30)/60); else snprintf(tl,sizeof tl,"%ld sec left",left); text_r(&g_small,g_w-52,146,tl,DIM); }
            bar_progress(128,160,g_w-180,12,frac);
        } else if(g_uz.st){
            char ln[220],a[24],b[24],nums[128]; if(g_qcount>0) snprintf(ln,sizeof ln,"Unzipping %s   (+%d queued)",g_uz.name,g_qcount); else snprintf(ln,sizeof ln,"Unzipping %s",g_uz.name);
            draw_icon(g_uz.slug,46,98,64,1); text(&g_mid,128,118,ln,g_w-190,TXT); human_size((long)g_uz.done,a,sizeof a); human_size((long)g_uz.u.size,b,sizeof b); double el=now_sec()-g_uz.t0, sp=el>1?(double)g_uz.done/el:0;
            snprintf(nums,sizeof nums,"%s of %s   %d%%",a,b,uz_pct()); text(&g_small,128,146,nums,g_w-400,DIM); if(sp>1000&&el>3){ long left=(long)((double)(g_uz.u.size-g_uz.done)/sp); char tl[48]; if(left>=60) snprintf(tl,sizeof tl,"about %ld min left",(left+30)/60); else snprintf(tl,sizeof tl,"%ld sec left",left); text_r(&g_small,g_w-52,146,tl,DIM); }
            bar_progress(128,160,g_w-180,12,g_uz.u.size>0?(double)g_uz.done/(double)g_uz.u.size:0);
        } else if(g_dl.state==3){
            char ln[240]; snprintf(ln,sizeof(ln),"Download of %s didn't finish. Queue it again from the Library.",g_dl.name);
            text(&g_mid,52,145,ln,g_w-104,0.95f,0.42f,0.42f,1.0f);
        } else {
            char ln[200]; snprintf(ln,sizeof(ln),"Finished: %s",g_dl.name);
            text(&g_mid,52,145,ln,g_w-104,ACC);
        }
        top=200;
    }
    int rh=42; int vis=(int)((g_h-48-top)/rh); if(vis<1)vis=1;
    int scroll=g_dl_scroll; if(sel<scroll)scroll=sel; if(sel>=scroll+vis)scroll=sel-vis+1; if(scroll<0)scroll=0;
    g_dl_scroll=scroll;
    if(g_ndlf==0) text(&g_font,60,top+40,"No downloads yet. Grab a game from the Library tab.",g_w-120,DIM_R,DIM_G,DIM_B,1.0f);
    for(int i=scroll;i<g_ndlf&&i<scroll+vis;i++){ float ry=top+(i-scroll)*rh;
        if(i==sel) sel_box(28,ry,g_w-56,rh-4);
        float base=ry+rh*0.5f+g_mid.px*0.34f;
        { char sl[SLUG_SZ]; snprintf(sl,sizeof sl,"%.*s",(int)strcspn(g_dlf[i],"/"),g_dlf[i]); draw_icon(strchr(g_dlf[i],'/')?sl:"default",44,ry+3,32,1); }
        char sz[24]; human_size(g_dlfsz[i],sz,sizeof(sz));
        float szw = sz[0]? text_w(&g_small,sz)+28 : 0;        // reserve room so the name never overlaps the size
        text(&g_mid,84,base,(strchr(g_dlf[i],'/')?strchr(g_dlf[i],'/')+1:g_dlf[i]),g_w-140-szw,(i==sel)?g_on[0]:TXT_R,(i==sel)?g_on[1]:TXT_G,(i==sel)?g_on[2]:TXT_B,1.0f);
        if(sz[0]) text(&g_small,g_w-48-text_w(&g_small,sz),base,sz,0,(i==sel)?g_on[0]:DIM_R,(i==sel)?g_on[1]:DIM_G,(i==sel)?g_on[2]:DIM_B,1.0f);
    }
    footer_sd(g_ndlf>0 ? "A Open|- Delete file|Y Clear queue|L/R Tabs|+ Exit"
                       : "L/R Tabs|+ Exit");
    draw_toast();   // so the + quit and Minus delete confirmation prompts show on this screen too
    frame_end();
}

// folder/file browser targets (NRO targets pick a file; the rest pick a folder)
enum { FB_DLDIR, FB_RA_PLAYLIST, FB_RA_SAVES, FB_RA_STATES, FB_RA_NRO,
       FB_RA_COVERS, FB_CUST_NRO, FB_CUST_GAMES, FB_CUST_SAVES, FB_CUST_STATES, FB_CUST_COVERS };   // custom-emulator targets use g_fb.emu
// Main Settings screen (server/login/downloads moved into the Server setup submenu below).
#define SET_RH 71.0f
enum { S_SERVERSETUP, S_MISSING, S_LOOK, S_THEME, S_EMU, S_AUTOSAVE, S_UPDATE, S_CHANGELOG, NSET };
// Missing-downloads scan state: per-system missing counts, and the game list for the drill-in screen.
static int  g_nmiss=0, g_miss_total=0, g_miss_scanned=0;
static struct { int pid, missing, total; long bytes; } g_miss[MAX_PLATFORMS];
static int g_nmg=0;
typedef struct { int id, pid; char name[128]; char slug[SLUG_SZ]; long size; } MissItem;
static MissItem*g_mg=NULL;
// Server setup submenu rows.
enum { SV_SERVER, SV_USER, SV_PASS, SV_TEST, SV_DLDIR, SV_BETA, SV_CLEAR, NSVSET };
enum { R_NRO, R_PLAYLIST,
       R_SAVES, R_STATES,
       R_CONSOLES, R_UNZIP, R_REBUILD, R_COVERS, R_GETCOV, R_DUPES, NRSET }; // RetroArch fixed rows (dynamic per-console rows follow)
enum { P_NRO, P_GAMES,
       P_SAVES, P_STATES,
       P_CONSOLES, P_UNZIP,
       P_MENU, P_COVERS, P_GETCOV, P_DUPES, P_DELETE, NPSET };

static float g_tip_row=0;                    // top of the focused settings row, so its tooltip stays off it
// Draw one label/value settings row with the shared look. Returns the row's top y.
static float settings_row(int i,int sel,float y,float rh,const char*label,const char*val){
    float ry=y+i*rh; int on=i==sel; if(on) g_tip_row=ry; if(ry+rh<74||ry>g_h-48) return ry;
    if(on) sel_box(28,ry,g_w-56,rh-6); else if(look()->lw>1.6f||look()->panel[3]>0.99f||look()->sel==SEL_GLASS) panel(28,ry,g_w-56,rh-6);
    if(on){ text(&g_mid,48,ry+rh*0.42f,label,g_w-440,ONC); text(&g_small,48,ry+rh*0.42f+22,val,g_w-110,g_on[0],g_on[1],g_on[2],0.82f); }
    else  { text(&g_mid,48,ry+rh*0.42f,label,g_w-440,TXT); text(&g_small,48,ry+rh*0.42f+22,val,g_w-110,DIM); }
    return ry;
}
// --- hover tooltip: after the focused row sits still for ~3s, show a description panel ---
static int    g_tip_key=-99999;
static double g_tip_since=0;
static void draw_tip_box(const char*desc){
    float bx=56, bw=g_w-112, pad=18, maxw=bw-2*pad;
    char lines[4][192]; int nl=0; char cur[192]; cur[0]=0;         // greedy word-wrap
    for(const char*p=desc; *p && nl<4; ){
        while(*p==' ')p++; const char*we=p; while(*we && *we!=' ')we++;
        int wl=(int)(we-p); if(wl<=0)break; if(wl>95)wl=95;
        char word[96]; memcpy(word,p,wl); word[wl]=0; p=we;
        char trial[192]; snprintf(trial,sizeof(trial),"%s%s%s",cur,cur[0]?" ":"",word);
        if(!cur[0] || text_w(&g_font,trial)<=maxw) copy_field(cur,sizeof(cur),trial);
        else { copy_field(lines[nl++],sizeof(lines[0]),cur); copy_field(cur,sizeof(cur),word); }
    }
    if(cur[0] && nl<4) copy_field(lines[nl++],sizeof(lines[0]),cur);
    float lh=32, bh=pad*2+nl*lh; float by=g_h-56-bh; if(g_tip_row+66>by) by=g_tip_row-bh-8;
    float tl[4]={g_acc[0],g_acc[1],g_acc[2],1}; rbox(bx,by,bw,bh,look()->rad,0.06f,0.065f,0.085f,0.97f,tl,2);
    for(int i=0;i<nl;i++) text(&g_font,bx+pad,by+pad+22+i*lh,lines[i],maxw,1,1,1,1);
}
// Call every frame from a settings screen with a unique key for the focused row + its description.
static void hover_tip(int key,const char*desc){
    if(key!=g_tip_key){ g_tip_key=key; g_tip_since=now_sec(); return; }   // selection moved: restart timer
    if(desc && desc[0] && now_sec()-g_tip_since>=3.0) draw_tip_box(desc);
}
static const char* CHANGELOG =
"romM2NX  -  what's new\n"
"\n"
"2.2.0\n"
"- UNZIP GAMES: a .zip, .7z or .rar with one game inside can be turned into the game\n"
"  itself. Press Unzip on the game's page, or have it done after every download:\n"
"  tick the systems you want under Unzip after download in an emulator's settings.\n"
"- The archive is deleted only once the unzipped game is complete and checked. Until\n"
"  then the SD card needs room for both. If there isn't enough, nothing changes.\n"
"- Arcade games, disc sets with several files and everything that isn't an archive\n"
"  are left alone.\n"
"- PLAY AWAY FROM HOME: the server address takes https:// now. Enter http:// for the\n"
"  address on your home network, or https:// if your server has one for outside.\n"
"- The server's certificate is checked before your login is sent. If it is one you\n"
"  made yourself, Test server connection shows it and asks if you trust it.\n"
"- Open a file in the Downloads tab with A or a tap to get to that game's page.\n"
"- Test server connection also checks your login, and says what is wrong.\n"
"- Away from home, a request that gets no answer is sent again.\n"
"- An error page or redirect from a proxy no longer makes romM2NX forget your login.\n"
"- Systems with a very long name can be assigned to an emulator now.\n"
"~~~\n"
"2.1.0\n"
"- COVER ARTS for your emulators: set a cover arts folder in an emulator's settings,\n"
"  then press Download cover arts. It gets the covers of the games that are on this\n"
"  console, only for the systems that emulator runs, named after the game's title.\n"
"- Covers are moved to the emulator's folder, like games are, so each one is on the\n"
"  SD card once. For RetroArch they get the names its playlists look for.\n"
"- Delete an emulator you no longer use from its settings. It asks first, and your\n"
"  games, saves and the emulator itself stay on the SD card.\n"
"- Unticked consoles are really unassigned now. Systems you or RomM renamed or\n"
"  removed show up at the top of the list so you can untick them, one by one or all\n"
"  at once with X.\n"
"- BIG LIBRARIES load completely, however many games there are. They stopped at 1000,\n"
"  or earlier when the server's answer was large, and then the list lagged. The rest\n"
"  of a list now loads in the background while you scroll.\n"
"- COVERS load in the background too. After 256 covers the rest stayed blank. Covers\n"
"  that fail are tried again, and the next rows are saved to the SD card ahead of time.\n"
"- HIDE DUPLICATE TITLES, in each emulator's settings: pick a region with left and\n"
"  right to list each game once. Games only sold in another region stay, and so does\n"
"  everything already on this console. Nothing is deleted.\n"
"  Translated titles count too: Ab durch die Hecke is Over the Hedge. romM2NX knows\n"
"  over 6,000 such games on 24 consoles.\n"
"- Missing downloads now counts every game. It only looked at the first 50 of each\n"
"  system. Downloading a whole system or everything asks first, and shows the size.\n"
"- The queue holds 4096 games, skips what doesn't fit on the SD card, and waits when\n"
"  the server stops answering instead of dropping the games in it.\n"
"~~~\n"
"2.0.2\n"
"- Faster downloads, small and medium games most of all: a connection that goes quiet\n"
"  is opened again after a second and goes on where it was. It used to sit there for\n"
"  5 to 20 seconds while the rest of the game was long done.\n"
"- Games under 128 MB now use all four connections too.\n"
"- If Wi-Fi drops out for up to a minute and a half, the download goes on by itself.\n"
"~~~\n"
"2.0.1\n"
"- IMPORTANT fix: a download could finish with one 32 MB part of the file in the\n"
"  wrong place, and still say it was complete. Files over 32 MB were at risk, in\n"
"  every version with parallel downloads. If a game does not load, or its zip is\n"
"  damaged, delete it and download it again with this version.\n"
"- Every part is now checked to be the part that was asked for.\n"
"~~~\n"
"2.0.0\n"
"- SAVES & STATES: every game now has a Saves & states screen. It shows what's on\n"
"  this console next to what's on your RomM server, and copies either way.\n"
"- It finds saves by itself, the way each emulator really stores them: RetroArch,\n"
"  SW2NES, SW2SNES, SW2PS2 memory cards, PPSSPP, Dolphin and melonDS.\n"
"- Nothing is lost: whatever a download replaces is backed up first and can be put\n"
"  back from the Backups list. Uploaded saves are kept as versions on the server.\n"
"- Settings > Save backup can send a game's save to RomM after you've played it.\n"
"- NEW LOOK, in full 1080p: nine styles under Settings > Look (Cover Colors,\n"
"  Acrylic, Brutal, Midnight, Daylight, Synthwave, Terminal, Pocket) and 20 accents.\n"
"- Your systems now show RomM's own controller icons, as cards or a list (Y).\n"
"- A cleaner game list with the cover and description beside it (Y in a system).\n"
"- RetroArch starts the right core for many more systems, including PlayStation,\n"
"  Master System, Game Gear, Dreamcast and TurboGrafx-16.\n"
"- Games you already have are added to the offline library by themselves, so they\n"
"  no longer need downloading again.\n"
"- New version numbers: 2.0.0, 2.0.1, 2.1.0... The updater now compares them\n"
"  properly and never offers an older build.\n"
"~~~\n"
"1.06\n"
"- OFFLINE LAUNCHER: if the RomM server can't be reached, romM2NX now opens\n"
"  straight to your downloaded games so you can browse and launch them with no\n"
"  connection. It still tries the server first and reconnects automatically.\n"
"- IMPORTANT: re-download each game once on 1.06 so it's registered for offline\n"
"  use. Games downloaded on earlier versions show online, but won't launch\n"
"  offline until you re-download them on this build.\n"
"- Offline cover art: covers already cached from browsing online are shown in the\n"
"  offline library instead of a placeholder.\n"
"~~~\n"
"1.05\n"
"- PSP/PPSSPP games now show as installed after the ISO is moved to the Games\n"
"  folder, so they launch with RS / Open in emulator. Install detection now also\n"
"  matches the server's exact filename, not just the display name.\n"
"- The quit (+) and delete (Minus) confirmation prompts now show on the Downloads\n"
"  screen, where those buttons live - they were only drawing on the library before.\n"
"~~~\n"
"1.04\n"
"- IMPORTANT fix: deleting a download from the Downloads tab (Minus) now asks for\n"
"  a second press to confirm, so a stray press can't wipe a game off your SD card.\n"
"  The game-screen Delete already worked this way.\n"
"- SD card free space now shows on the library, systems and Downloads screens,\n"
"  not just Missing downloads.\n"
"~~~\n"
"1.03\n"
"- Boot straight into a game: press RS in the library, or Open in emulator. RetroArch\n"
"  chain-loads the right core; SW2PS2 boots via its launch.json; per-emulator\n"
"  'Launch into' can switch to the emulator's own menu instead.\n"
"- Missing downloads (Settings): scan every system for games not yet on your SD card,\n"
"  then queue one, a whole system, or the lot. Shows counts, sizes and free space.\n"
"- Downloads are written as .part and renamed only when complete, so an interrupted\n"
"  download is never mistaken for an installed game. The queue skips duplicates and\n"
"  games you already have. Press + asks before quitting and stops cleanly.\n"
"- On the Downloads tab: Minus deletes a file, Y clears the queue.\n"
"- Search runs on the server now - per system, or 'Search all systems' from the\n"
"  systems list - plus filter (ZL) and sort (ZR). Accented titles fold for matching.\n"
"- Fix for downloads whose names use special characters (e.g. the en-dash in HITMAN).\n"
"- Thanks to bijouflames, whose pull requests these fixes came from.\n"
"~~~\n"
"1.02\n"
"- New Server setup menu gathers the server address, login, download folder,\n"
"  a Test server connection button, and the update channel in one place.\n"
"- Beta channel: opt in under Server setup to receive pre-release builds. The\n"
"  Check for updates row shows when you're on beta.\n"
"- First-run setup: on first launch romM2NX asks for your server (and checks it\n"
"  is reachable), then your username and password. Clear saved login brings it back.\n"
"1.01\n"
"- Updates now show a download progress window, then prompt you to restart\n"
"  straight into the new version - no more manual file copying.\n"
"- Roomier Settings layout: each item's subtext no longer crowds its label.\n"
"1.0\n"
"- First stable release.\n"
"- Built-in updater: Settings > Check for updates pulls the latest GitHub\n"
"  release and installs it in place; restart to apply.\n"
"- Add-your-own emulators, PSP/ISO auto-move, list view, descriptions, hold-to-\n"
"  repeat, per-version changelog - everything from the 0.x line, stabilised.\n"
"0.11\n"
"- A custom emulator's Games folder now receives any downloaded file type\n"
"  (.iso/.cso, .nup, .rvz, ...), not just .iso/.cso.\n"
"- Fixed a move failure when re-downloading a game already in the games folder.\n"
"0.10\n"
"- Add your own emulators: Settings > Emulator settings > Add a new emulator,\n"
"  type a name, and it gets the same settings as the others.\n"
"- A fresh setup shows only RetroArch; added emulators appear above the button.\n"
"- Existing SW2PS2 / PPSSPP setups carry over automatically.\n"
"0.9\n"
"- PSP ISO auto-move now works (it was looking under the wrong filename).\n"
"- Cover-art backdrop behind the library list view, changing as you scroll.\n"
"- Hold a d-pad or stick direction to repeat it, for faster list navigation.\n"
"0.8\n"
"- New text list view in the library (cover thumbnail + title); press Y to\n"
"  switch between it and the cover grid.\n"
"- Smoother scrolling through long game lists.\n"
"- Game descriptions from RomM now show on the detail screen, to the right of\n"
"  the buttons, and auto-scroll if they're long.\n"
"- First-launch changelog shows only the newest version; Settings > Change logs\n"
"  shows the full history.\n"
"- Settings sub-menus (and this changelog) can be left with L/R or by tapping a\n"
"  tab at the top.\n"
"0.7\n"
"- PSP downloads: the .iso/.cso is now moved automatically into your\n"
"  PPSSPP Games/ISO folder (set it in Emulator settings > PPSSPP).\n"
"- Removed the save/state file-extension options from the RetroArch,\n"
"  SW2PS2 and PPSSPP menus for now (backend kept).\n"
"- Changelog shows on the first launch of a new version; view it any time\n"
"  from Settings > Change logs. Current version shown bottom-left of Settings.\n"
"\n"
"0.6\n"
"- Per-emulator menus moved under one 'Emulator settings' entry.\n"
"- Hover a setting for ~3s to see a description tooltip.\n"
"- Removed the Playlist row from SW2PS2 and PPSSPP.\n"
"- Removed the save/state upload/download buttons from the game screen.\n"
"- L/R and tab taps now work inside the settings sub-menus.\n"
"\n"
"0.5\n"
"- Games/ISO folder setting for PPSSPP and SW2PS2.\n"
"- Emulator-aware save/state matching (experimental; later shelved).\n"
"\n"
"0.4 and earlier\n"
"- Installed checkmarks, touch scrolling, versioned builds, RetroArch\n"
"  launch, big red delete button, themes, cover-art caching and more.\n";
// Full-screen scrollable changelog overlay. full=1 shows the whole history;
// full=0 (first launch of a new version) shows only the newest entry, up to the "~~~" marker.
static void draw_changelog(int scroll,int full){
    static char lines[260][160]; int total=0;            // up to "~~~" for the newest version only; the marker itself is never shown
    for(const char*p=CHANGELOG+strlen("romM2NX  -  what's new\n\n"); *p && total<260; ){
        const char*nl=strchr(p,'\n'); int len=nl?(int)(nl-p):(int)strlen(p); char buf[160]; snprintf(buf,sizeof buf,"%.*s",len,p);
        if(!strcmp(buf,"~~~")){ if(!full) break; copy_field(lines[total++],160,""); } else { if(full&&isdigit((unsigned char)buf[0])&&total&&lines[total-1][0]) copy_field(lines[total++],160,""); copy_field(lines[total++],160,buf); }
        if(!nl) break; p=nl+1; }
    float lh=27,top=92,h=g_h-48-top-14; int vis=(int)((h-24)/lh); if(scroll>total-vis) scroll=total-vis; if(scroll<0) scroll=0; g_cl_scroll=scroll;
    frame_begin(); panel(28,top,g_w-56,h);
    for(int i=scroll;i<total&&i<scroll+vis;i++){ const char*l=lines[i]; float y=top+34+(i-scroll)*lh;
        if(isdigit((unsigned char)l[0])) text(&g_font,56,y+2,l,0,ACC); else if(l[0]=='-'){ pill(60,y-10,6,6,ACC); text(&g_mid,80,y,l+2,g_w-150,TXT); } else text(&g_mid,80,y,l+strspn(l," "),g_w-150,TXT); }
    if(total>vis){ float th=h-24,bh=fmaxf(30,th*vis/total); pill(g_w-44,top+12,4,th,DIM_R,DIM_G,DIM_B,0.18f); pill(g_w-44,top+12+(th-bh)*scroll/(total-vis),4,bh,DIM_R,DIM_G,DIM_B,0.8f); }
    topbar(full?"What's new":"What's new in this version"); footer(total>vis?"^/v Scroll|B Close|L/R Tabs":"B Close|L/R Tabs"); frame_end();
}
// Close the changelog overlay; on the auto first-launch show, remember this version so it won't reappear.
static void changelog_dismiss(void){
    if(!g_changelog) return;
    g_changelog=0;
    if(g_cl_first){ copy_field(g_seenver,sizeof(g_seenver),ROMM_VER); save_config(); g_cl_first=0; }
}
static void draw_settings(int sel){
    frame_begin(); topbar(g_result[0]?g_result:"Settings");
    const char* labels[NSET]={"Server setup","Missing downloads","Look","Accent color","Emulator settings","Save backup","Check for updates","What's new"};
    char vals[NSET][256];
    snprintf(vals[S_SERVERSETUP],256,"server, login, downloads, update channel");
    snprintf(vals[S_MISSING],256, g_miss_scanned ? "%d missing across %d system(s)"
                                                  : "scan the library for games not yet downloaded",
             g_miss_total, g_nmiss);
    snprintf(vals[S_LOOK],256,"%s  -  %s",look()->name,look()->about);
    snprintf(vals[S_THEME],256,"%s",g_accent<0?"Match the look":THEME_NAMES[g_accent]);
    snprintf(vals[S_AUTOSAVE],256,"%s",g_autosave?"After playing  -  uploads that game's save the next time romM2NX opens":"By hand  -  from each game's Saves & states screen");
    { char el[256]; int o=snprintf(el,sizeof(el),"RetroArch");
      for(int i=0;i<g_ncust && o<200;i++) o+=snprintf(el+o,sizeof(el)-o,", %s",g_cust[i].name);
      snprintf(vals[S_EMU],256,"%s",el); }
    { const char*st = g_upd_state==2 ? "update available"
                    : g_upd_state==4 ? "downloading..."
                    : g_upd_state==6 ? "downloaded"
                    : g_upd_state==5 ? "updated - restart romM2NX"
                    : "current: v" ROMM_VER "";
      if(g_beta) snprintf(vals[S_UPDATE],256,"BETA channel  -  %s",st);
      else       snprintf(vals[S_UPDATE],256,"%s",st); }
    snprintf(vals[S_CHANGELOG],256,"what's new this version");
    static const char* descs[NSET]={
        "Server address, login, download folder, connection test, and update channel.",
        "Scan every system for games on the server that aren't on your SD card yet, then queue them.",
        "The whole style of the app. Press Left/Right to try them; it changes right away.",
        "The highlight color. 'Match the look' uses the color each look was designed with.",
        "Per-emulator setup: launch paths, folders, and which systems each one runs.",
        "After playing: when you come back from a game started here, its save is sent to RomM if it changed. Nothing on the server is overwritten.",
        "Check GitHub for a newer release and install it in place, then restart.",
        "See what changed in this and past versions of romM2NX."};
    static const char* descs_beta = "You're on the BETA channel - updates include pre-release builds. Change it in Server setup.";
    float y=88, rh=SET_RH;
    for(int i=0;i<NSET;i++){
        float ry=settings_row(i,sel,y,rh,labels[i],vals[i]);
        if(i==S_LOOK||i==S_THEME){ int on=i==sel; float cx=g_w-60; if(on){ cx-=key_glyph(cx-24,ry+rh*0.5f-3,">"); cx-=6; }
            if(i==S_LOOK){ for(int t=NLOOKS-1;t>=0;t--){ cx-=40; const Look*L=&LOOKS[t]; float ln[4]={L->acc[0],L->acc[1],L->acc[2],1}; if(t==g_look) rbox(cx-3,ry+12,38,34,fminf(L->rad,8)+2,on?g_on[0]:TXT_R,on?g_on[1]:TXT_G,on?g_on[2]:TXT_B,1,NULL,0); rbox(cx,ry+15,32,28,fminf(L->rad,8),L->bg0[0],L->bg0[1],L->bg0[2],1,ln,4); } }
            else { for(int t=NTHEMES-1;t>=-1;t--){ cx-=24; const float*c=t<0?look()->acc:THEMES[t]; if(t==g_accent) pill(cx-3,ry+16,24,24,on?g_on[0]:TXT_R,on?g_on[1]:TXT_G,on?g_on[2]:TXT_B,1); pill(cx,ry+19,18,18,c[0],c[1],c[2],1); } }
            if(on) key_glyph(cx-32,ry+rh*0.5f-3,"<"); }
    }
    hover_tip(sel, sel==S_UPDATE&&g_beta ? descs_beta : (sel>=0&&sel<NSET)?descs[sel]:"");
    footer("A Select|</> Change|L/R Tabs|+ Exit"); text_r(&g_small,g_w-36,g_h-17.5f,g_beta?"v" ROMM_VER " (beta channel)":"v" ROMM_VER,DIM); draw_toast();
    frame_end();
}
// Settings > Server setup: server address, login, connection test, downloads, update channel.
static void draw_server_settings(int sel){
    frame_begin(); topbar(g_result[0]?g_result:"Server setup");
    const char* labels[NSVSET]={"Server address","Username","Password","Test server connection",
        "Download folder","Beta updates","Clear saved login"};
    char vals[NSVSET][256];
    net_text(&g_srv,vals[SV_SERVER],256);
    snprintf(vals[SV_USER],256,"%s",g_user[0]?g_user:"(not set)");
    snprintf(vals[SV_PASS],256,"%s",g_pass[0]?"(set)":"(none)");
    snprintf(vals[SV_TEST],256,"%s",g_conn_result[0]?g_conn_result:"press A to check your server");
    snprintf(vals[SV_DLDIR],256,"%s",g_dl_base);
    snprintf(vals[SV_BETA],256,"%s",g_beta?"On  -  includes pre-release builds":"Off  -  stable releases only");
    snprintf(vals[SV_CLEAR],256,"press A  (login splash returns on next launch)");
    static const char* descs[NSVSET]={
        "http://192.168.1.50:9024 on your home network, or https://romm.example.com from anywhere.",
        "The username you sign into RomM with.",
        "Password for your RomM account. Stored locally on the SD card.",
        "Checks that the server can be reached and accepts your login.",
        "Folder on the SD card where downloaded games are saved, sorted by system.",
        "Beta updates receive pre-release builds from GitHub. Leave off for stable only.",
        "Forget the saved login. The first-time setup screen returns on the next launch."};
    float y=96, rh=64;
    for(int i=0;i<NSVSET;i++) settings_row(i,sel,y,rh,labels[i],vals[i]);
    hover_tip(500+sel, (sel>=0&&sel<NSVSET)?descs[sel]:"");
    footer("A Change|B Back|L/R Tabs");
    frame_end();
}
// Systems given to an emulator that the server's library doesn't have (any more): it was renamed,
// removed or emptied. Unknown while no library is loaded.
static int plat_known(const char*slug){ for(int i=0;i<g_nplat;i++) if(!strcasecmp(g_platforms[i].slug,slug)) return 1; return 0; }
static int csv_nth(const char*csv,int n,char*out,int osz){ out[0]=0; for(const char*p=csv;*p;){ const char*e=strchr(p,','); int L=e?(int)(e-p):(int)strlen(p); if(n--==0){ snprintf(out,osz,"%.*s",L,p); return 1; } if(!e) break; p=e+1; } return 0; }
static int csv_gone(const char*csv){ if(!g_nplat) return 0; int g=0; char s[SLUG_SZ]; for(int i=0;csv_nth(csv,i,s,sizeof s);i++) if(!plat_known(s)) g++; return g; }
static void assigned_text(int e,char*out,int osz){ const char*c=emu_consoles(e); int g=csv_gone(c),n=csv_count(c)-g;
    if(g) snprintf(out,osz,"%d assigned, and %d that your library no longer has",n,g); else snprintf(out,osz,"%d assigned",n); }
#define EMU_VIS 9
static int g_emu_scroll=0;
static int emu_list_scroll(int sel){ int rows=nemu()+1; if(sel<g_emu_scroll) g_emu_scroll=sel; if(sel>=g_emu_scroll+EMU_VIS) g_emu_scroll=sel-EMU_VIS+1; if(g_emu_scroll>rows-EMU_VIS) g_emu_scroll=rows-EMU_VIS; if(g_emu_scroll<0) g_emu_scroll=0; return g_emu_scroll; }
// Settings > Emulator settings: RetroArch, then each custom emulator, then "Add a new emulator".
static void draw_emu_list(int sel){
    frame_begin(); topbar(g_result[0]?g_result:"Emulator settings");
    int n=nemu(); float rh=64, y=96-emu_list_scroll(sel)*rh;
    for(int e=0;e<n;e++){ char v[256]; int ns=csv_count(emu_consoles(e))-csv_gone(emu_consoles(e)); if(e==0) copy_field(v,sizeof(v),"every system you haven't given to another emulator"); else snprintf(v,sizeof(v),"%d system%s assigned",ns,ns==1?"":"s");
        if(y+e*rh>90) settings_row(e,sel,y,rh,emu_name(e),v); }
    settings_row(n,sel,y,rh,"Add a new emulator", g_ncust<MAX_CUST?"type a name":"(limit reached)");
    char tip[160];
    if(sel==0) copy_field(tip,sizeof(tip),"RetroArch: multi-system. Launch path, folders, and assigned systems.");
    else if(sel==n) copy_field(tip,sizeof(tip),"Create a new emulator; it gets the same settings as the others (launch path, folders, consoles).");
    else if(sel>0&&sel<n) snprintf(tip,sizeof(tip),"%s: its launch path, folders, and which systems route to it.",emu_name(sel));
    else tip[0]=0;
    hover_tip(400+sel,tip);
    footer("A Open|B Back|L/R Tabs"); draw_toast();
    frame_end();
}
static int ra_row_count(void){ return NRSET; }
#define DUPES_TIP "Lists each game once, in the region you prefer. Games only sold in another region stay, and so does everything already on this console. Nothing is deleted."
static void dupes_text(int e,char*out,int osz){ int d=*emu_dupes(e); if(d) snprintf(out,osz,"<  %s  >   shown first, other versions of the same game are hidden",dup_label(d)); else copy_field(out,osz,"<  Off  >   every version is listed"); }
static void dupes_step(int e,int by){ int*d=emu_dupes(e); *d=(*d+by+dup_options())%dup_options(); save_config(); rebuild_view(); }
// What "Download cover arts" would do for this emulator, or what it is still missing.
static void covers_text(int e,char*out,int osz){ const char*c=emu_consoles(e);
    if(!c[0]) copy_field(out,osz,"tick its consoles under Associated consoles first");
    else if(!emu_covers(e)[0]) copy_field(out,osz,"set the cover arts folder first");
    else { int n=csv_count(c)-csv_gone(c); if(!n) copy_field(out,osz,"none of its consoles are in your library now"); else snprintf(out,osz,"only for games on this console, %d system%s",n,n==1?"":"s"); } }
// "Unzip after download". Arcade games are sets of chips: the emulator wants the archive itself, so those systems are never offered.
static int uz_arcade(const char*slug){
    static const char*const A[]={"arcade","mame","fbneo","fba","finalburn","cps","naomi","atomiswave","hikaru","triforce","chihiro","daphne","laserdisc","zinc","model2","model-2","model3","model-3"}; for(size_t i=0;i<sizeof A/sizeof*A;i++) if(ci_find(slug,A[i])) return 1;
    const char*n=ci_find(slug,"neogeo"); n=n?n+6:ci_find(slug,"neo-geo"); if(n&&!strncmp(n,"neo-geo",7)) n+=7; if(n&&!ci_find(n,"cd")&&!ci_find(n,"pocket")) return 1; return !strcasecmp(slug,"dos")||!strcasecmp(slug,"stv")||!strcasecmp(slug,"pgm"); }
static const char* arc_ext(const char*path);
#define UNZIP_TIP "Which systems get their games unzipped after the download, for a .zip, .7z or .rar with one game inside. The archive is deleted once the game is checked. Until then the SD card needs room for both. Arcade systems aren't listed: their games have to stay zipped."
static void unzip_text(int e,char*out,int osz){ int n=0; char s[SLUG_SZ],f[64]=""; for(int i=0;csv_nth(g_unzip,i,s,sizeof s);i++) if(emu_for_slug(s)==e&&!uz_arcade(s)){ if(!n++) for(int k=0;k<g_nplat;k++) if(!strcasecmp(g_platforms[k].slug,s)) snprintf(f,sizeof f,"%.60s",g_platforms[k].name); }
    if(!n) copy_field(out,osz,"Off  -  press A to pick the systems"); else if(n==1&&f[0]) snprintf(out,osz,"On for %s",f); else snprintf(out,osz,"On for %d system%s",n,n==1?"":"s"); }
#define RA_VIS 9
// Fill label/val for RetroArch row r (r>=NRSET is a per-console extension row).
static void ra_row_text(int r,char*label,int ll,char*val,int vl){
    if(r<NRSET){
        static const char* fx[NRSET]={"RetroArch .nro path","Playlist folder",
            "Extra saves folder","Extra states folder",
            "Associated consoles","Unzip after download","Rebuild playlists",
            "Cover arts folder","Download cover arts","Hide duplicate titles"};
        copy_field(label,ll,fx[r]);
        switch(r){
          case R_NRO:      snprintf(val,vl,"%s",g_ranro[0]?g_ranro:"(auto-detect)"); break;
          case R_PLAYLIST: snprintf(val,vl,"%s",g_ra_dir); break;
          case R_SAVES:    snprintf(val,vl,"%s",g_sav_dir); break;
          case R_STATES:   snprintf(val,vl,"%s",g_sta_dir); break;
          case R_CONSOLES: assigned_text(0,val,vl); break;
          case R_UNZIP:    unzip_text(0,val,vl); break;
          case R_COVERS:   snprintf(val,vl,"%s",g_ra_covers[0]?g_ra_covers:"(not set)"); break;
          case R_GETCOV:   covers_text(0,val,vl); break;
          case R_DUPES:    dupes_text(0,val,vl); break;
          case R_REBUILD:  snprintf(val,vl,"press A  (adds every downloaded game to RetroArch)"); break;
        }
    }
}
// Description shown in the hover tooltip for RetroArch row r.
static void ra_row_desc(int r,char*out,int osz){
    if(r<NRSET){
        static const char* d[NRSET]={
            "Full path to the RetroArch .nro. Leave unset to auto-detect the usual location.",
            "Folder where RetroArch keeps its playlist (.lpl) files.",
            "Saves are found through RetroArch's own settings. This is one more place to look, if you keep some elsewhere.",
            "States are found through RetroArch's own settings. This is one more place to look.",
            "Which systems launch through RetroArch. A opens the checklist.",
            UNZIP_TIP,
            "Rewrites RetroArch playlists so every downloaded game shows up.",
            "RetroArch's thumbnails folder; the browser opens where RetroArch keeps it. Covers are filed there the way RetroArch looks for them.",
            "Gets the cover of each game on this console, for the systems ticked under Associated consoles. Nothing else is downloaded.",
            DUPES_TIP};
        copy_field(out,osz,d[r]);
    } else out[0]=0;
}
static void rows_text(int from,int total){ if(total>RA_VIS){ char sc[48]; snprintf(sc,sizeof sc,"%d-%d of %d",from+1,from+RA_VIS,total); text_r(&g_small,g_w-36,g_h-17.5f,sc,DIM); } }
static void draw_ra_settings(int sel){
    frame_begin(); topbar(g_result[0]?g_result:"RetroArch settings");
    int total=ra_row_count();
    if(sel<g_ra_scroll) g_ra_scroll=sel; if(sel>=g_ra_scroll+RA_VIS) g_ra_scroll=sel-RA_VIS+1;
    if(g_ra_scroll>total-RA_VIS) g_ra_scroll=total-RA_VIS; if(g_ra_scroll<0) g_ra_scroll=0;
    float y=96, rh=64;
    for(int slot=0; slot<RA_VIS; slot++){ int r=g_ra_scroll+slot; if(r>=total) break;
        char label[96],val[256]; ra_row_text(r,label,sizeof(label),val,sizeof(val));
        settings_row(slot,sel-g_ra_scroll,y,rh,label,val); }
    { char desc[320]=""; if(sel>=0&&sel<total) ra_row_desc(sel,desc,sizeof(desc)); hover_tip(100+sel,desc); }
    footer("A Change|B Back"); rows_text(g_ra_scroll,total); draw_toast();
    frame_end();
}
// Settings of one custom emulator.
static int g_cust_scroll=0;
static void draw_emu_settings(int emu,int sel){
    frame_begin();
    char ttl[64]; snprintf(ttl,sizeof(ttl),"%s settings",emu_name(emu));
    topbar(g_result[0]?g_result:ttl);
    char l0[64]; snprintf(l0,sizeof(l0),"%s .nro path",emu_name(emu));
    const char* labels[NPSET]={l0,"Games / ISO folder",
        "Extra saves folder","Extra states folder",
        "Associated consoles","Unzip after download",
        "Launch into",
        "Cover arts folder","Download cover arts","Hide duplicate titles","Delete this emulator"};
    const char*en=emu_name(emu);
    const char*nro=emu_nro(emu),*gm=emu_games(emu),*sv=emu_sav(emu),*st=emu_sta(emu); char d0[140],d1[140],d2[160],d3[160],d4[140];
    snprintf(d0,sizeof(d0),"Full path to the %s .nro that games launch through. A opens a file browser.",en);
    snprintf(d1,sizeof(d1),"Folder on the SD card where %s keeps its game ISOs.",en);
    int known=!!ci_find(en,"sw2")||ci_find(en,"ppsspp")||ci_find(en,"dolphin")||ci_find(en,"melon")||ci_find(nro,"sw2")||ci_find(nro,"ppsspp")||ci_find(nro,"dolphin")||ci_find(nro,"melon");
    snprintf(d2,sizeof(d2),known?"romM2NX already knows where %s keeps saves. Only set this if you moved them.":"The folder where %s keeps its save files.",en);
    snprintf(d3,sizeof(d3),known?"romM2NX already knows where %s keeps states. Only set this if you moved them.":"The folder where %s keeps its save states.",en);
    snprintf(d4,sizeof(d4),"Which systems launch through %s. A opens the checklist.",en);
    const char* d6="Boot straight into the game, or open the emulator's own menu with no game loaded.";
    char d7[200],d8[200],d9[200];
    snprintf(d7,sizeof(d7),"The folder where %s looks for cover pictures. Leave it unset if it doesn't use any: no covers are downloaded then.",en);
    snprintf(d8,sizeof(d8),"Gets the cover of each game on this console, only for the systems %s runs, and puts them in its cover arts folder.",en);
    snprintf(d9,sizeof(d9),"Takes %s out of romM2NX. The emulator itself, your games and your saves stay on the SD card.",en);
    const char* descs[NPSET]={d0,d1,
        d2,d3,
        d4,UNZIP_TIP,
        d6,
        d7,d8,DUPES_TIP,d9};
    char vals[NPSET][256];
    snprintf(vals[P_NRO],256,"%s",nro[0]?nro:"(not set)");
    snprintf(vals[P_GAMES],256,"%s",gm[0]?gm:"(not set)");
    snprintf(vals[P_SAVES],256,"%s",sv[0]?sv:known?"automatic":"(not set)");
    snprintf(vals[P_STATES],256,"%s",st[0]?st:known?"automatic":"(not set)");
    assigned_text(emu,vals[P_CONSOLES],256); unzip_text(emu,vals[P_UNZIP],256);
    snprintf(vals[P_COVERS],256,"%s",emu_covers(emu)[0]?emu_covers(emu):"(not set)");
    covers_text(emu,vals[P_GETCOV],256); dupes_text(emu,vals[P_DUPES],256);
    snprintf(vals[P_DELETE],256,"remove it from this list (asks first)");
    snprintf(vals[P_MENU],256,"%s",emu_menu(emu)?"Emulator menu":"The game");
    float y=96, rh=64; if(sel<g_cust_scroll) g_cust_scroll=sel; if(sel>=g_cust_scroll+RA_VIS) g_cust_scroll=sel-RA_VIS+1; if(g_cust_scroll>NPSET-RA_VIS) g_cust_scroll=NPSET-RA_VIS; if(g_cust_scroll<0) g_cust_scroll=0;
    for(int i=0;i<RA_VIS&&g_cust_scroll+i<NPSET;i++) settings_row(i,sel-g_cust_scroll,y,rh,labels[g_cust_scroll+i],vals[g_cust_scroll+i]);

    hover_tip((emu==1?200:300)+sel, (sel>=0&&sel<NPSET)?descs[sel]:"");
    footer("A Change|B Back"); rows_text(g_cust_scroll,NPSET); draw_toast();
    frame_end();
}

static void dl_fail(const char*why){
    if(g_dl.f){ fclose(g_dl.f); g_dl.f=NULL; }
    if(g_dl.sock>=0){ close(g_dl.sock); g_dl.sock=-1; }
    g_dl.active=0; g_dl.state=3; logline("download failed: %s",why?why:"");
}

// ---- parallel chunked downloader ------------------------------------------
// The file is cut into 32 MB chunks. Four worker threads each claim the next
// unclaimed chunk, fetch it with an HTTP Range request, and write it into place.
// Workers keep claiming chunks until none are left, so all four stay busy to the
// very end (no slow tail running on a single stream), and a dropped connection
// only resumes the rest of one chunk instead of failing the whole download.
#define DL_WORKERS 4
#define DL_CHUNK   (32L*1024*1024)
#define SEG_STAGE  (4*1024*1024)            // per-worker buffer: coalesce small recvs into big SD writes
#define DL_CHUNK_MIN (4L*1024*1024)         // small files: four equal parts, but not below this
#define DL_RETRIES 4                        // tries without a single byte before giving up...
#define DL_GIVE_UP_SEC 90                   // ...and at least this long, so Wi-Fi can come back
// A connection now and then goes quiet for 5 seconds or more while the others carry on, and
// a file waits for its slowest part. So a quiet one is dropped after a second and opened
// again at the byte it had reached. The wait doubles each time that brings nothing, so a
// server that is really slow is left in peace.
#define DL_QUIET_MS   1000
#define DL_ANSWER_MS  4000                  // for the headers, which can take the server longer
#define DL_WAIT_MAX   15000
typedef struct { int idx, chunks, retries, quiet, patience; long got; double t_net, t_write, t_total, t_open, t_quiet; } Worker;
static Worker g_wk[DL_WORKERS];
static Thread g_wkth[DL_WORKERS];
static int    g_nwk=0, g_wkrun=0, g_seg_err=0, g_wk_live=0, g_fin=0, g_use_range=0;
static long   g_nchunks=0, g_next_chunk=0, g_chunk=DL_CHUNK;
static int    g_wfd=-1;                      // shared output file descriptor
static Mutex  g_wlock;                        // serializes lseek+write on g_wfd
static char   g_dl_path[512], g_dl_auth[320];
static double g_dl_start=0;
static long   g_written=0;                    // bytes actually written to SD (integrity check)
static double now_sec(void);

// exFAT/FAT reject : * ? " < > | and control characters in names. "A: B" becomes "A - B".
static void fat_safe_name(char*s){
    char out[256]; int o=0;
    for(int i=0; s[i] && o<250; i++){ unsigned char c=(unsigned char)s[i];
        if(c==':'){ if(o>0 && out[o-1]!=' ') out[o++]=' '; out[o++]='-'; }
        else if(c=='/'||c=='\\'||c=='*'||c=='?'||c=='"'||c=='<'||c=='>'||c=='|'||c<32) out[o++]='_';
        else if(c>=0x80){ if(o==0||out[o-1]!='_') out[o++]='_'; }   // non-ASCII (e.g. en-dash in a title): collapse a byte-run to one '_'
        else out[o++]=(char)c; }
    while(o>0 && (out[o-1]==' '||out[o-1]=='.')) o--;     // no trailing space or dot
    out[o]=0; strcpy(s,out);
}

// One large serialized write to the shared fd. Returns 1 if every byte landed.
static int seg_write(Worker*w,long off,const char*buf,long n){
    double t0=now_sec(); long done=0;
    mutexLock(&g_wlock);
    if(lseek(g_wfd,off,SEEK_SET)==(off_t)off){
        while(done<n){ ssize_t r=write(g_wfd,buf+done,(size_t)(n-done)); if(r<=0)break; done+=r; } }
    mutexUnlock(&g_wlock);
    w->t_write+=now_sec()-t0;
    __atomic_add_fetch(&g_written,done,__ATOMIC_RELAXED);
    return done==n;
}
// Read a fresh connection's response headers. Returns header length or -1.
static int read_headers(int sock,char*hdr,int hsz,const char**body,int*bodylen){
    int hlen=0,n; hdr[0]=0; *body=NULL; *bodylen=0;
    while(hlen<hsz-1){ n=net_recv(sock,hdr+hlen,hsz-1-hlen); if(n<=0)break; hlen+=n; hdr[hlen]=0;
        char*p=strstr(hdr,"\r\n\r\n"); if(p){ *body=p+4; *bodylen=hlen-(int)(*body-hdr); return hlen; } }
    return -1;
}
static void status_line(const char*hdr,char*out,int osz){
    int i=0; while(hdr[i]&&hdr[i]!='\r'&&hdr[i]!='\n'&&i<osz-1){ out[i]=hdr[i]; i++; } out[i]=0;
}
static int longer(int ms,int times){ int max=DL_WAIT_MAX; if(srv_far()){ ms*=3; max*=2; } while(times-->0 && ms<max) ms*=2; return ms<max?ms:max; }     // over the internet a pause is more normal than on Wi-Fi at home
// The size of the parts a file is fetched in: 32 MB, or a quarter of a smaller file
static long chunk_for(long total){
    long c=(total/DL_WORKERS+0xFFFFF)&~0xFFFFFL;
    return c<DL_CHUNK_MIN?DL_CHUNK_MIN:c>DL_CHUNK?DL_CHUNK:c;
}
// "Content-Range: bytes FROM-TO/TOTAL": is it the part that was asked for, of the same file?
static int right_part(const char*hdr,long pos,long end,long total,long*from){
    const char*cr=ci_find(hdr,"content-range:"); *from=-1; if(!cr) return 0;
    cr+=strlen("content-range:"); while(*cr==' ') cr++; if(!strncmp(cr,"bytes",5)) cr+=5; while(*cr==' ') cr++;
    if(*cr<'0'||*cr>'9') return 0;
    char*e; *from=strtol(cr,&e,10); long to=-1, all=-1;
    if(*e=='-') to=strtol(e+1,&e,10);
    if(*e=='/' && e[1]>='0' && e[1]<='9') all=strtol(e+1,NULL,10);
    return *from==pos && to==end && (all<0 || all==total);
}
// One connection attempt for bytes [*ppos,end] (or the whole file when !use_range).
// Returns 1 = finished, 0 = dropped (retry from *ppos), -1 = fatal (don't retry).
static int fetch_attempt(Worker*w,long*ppos,long end,int use_range,char*stg){
    char range[64], hdr[4096], fl[96]; const char*extra=NULL, *bs=NULL; int binh=0; long pos=*ppos;
    if(use_range){ snprintf(range,sizeof(range),"Range: bytes=%ld-%ld\r\n",pos,end); extra=range; }
    double topen=now_sec();
    int sock=http_open_ex(g_dl_path,g_dl_auth,extra,NULL);
    if(sock<0){ w->t_open+=now_sec()-topen; logline("worker %d: connect failed",w->idx); return 0; }
    if(use_range) net_wait(sock,longer(DL_ANSWER_MS,w->patience));
    int hl=read_headers(sock,hdr,sizeof(hdr),&bs,&binh); w->t_open+=now_sec()-topen;
    if(hl<0){ net_close(sock); w->patience++; logline("worker %d: no response in %.1fs",w->idx,now_sec()-topen); return 0; }
    status_line(hdr,fl,sizeof(fl));
    // a ranged request MUST come back 206; a 200 would be the whole file, and
    // writing it into this chunk's spot would silently corrupt the ISO
    if(use_range ? !strstr(fl," 206") : !strstr(fl," 200")){
        net_close(sock); logline("worker %d: bad status '%s'",w->idx,fl);
        if(strstr(fl," 401")||strstr(fl," 403")||strstr(fl," 404")||strstr(fl," 416")) return -1;   // retrying won't help
        return 0; }
    // ...and it must be the part that was asked for
    if(use_range){ long from;
        if(!right_part(hdr,pos,end,g_dl.total,&from)){ net_close(sock); logline("worker %d: asked for bytes %ld-%ld, got other ones (from %ld)",w->idx,pos,end,from); return 0; } }
    // (without ranges a dropped connection can't be resumed: there the long wait stays)
    if(use_range) net_wait(sock,longer(DL_QUIET_MS,w->patience));
    long remaining=use_range?(end-pos+1):-1, off=pos, fill=0, here=0; int done=0, werr=0; double saved=0;
    if(binh>0){ long take=binh; if(remaining>=0 && take>remaining) take=remaining;
        memcpy(stg,bs,(size_t)take); fill=take; w->got+=take; __atomic_add_fetch(&g_dl.done,take,__ATOMIC_RELAXED);
        if(remaining>=0) remaining-=take; }
    for(;;){
        if(remaining==0){ done=1; break; }
        if(__atomic_load_n(&g_seg_err,__ATOMIC_ACQUIRE)) break;           // stopped, or another worker failed
        if(fill==SEG_STAGE){ if(!seg_write(w,off,stg,fill)){ werr=1; break; } off+=fill; fill=0; saved=now_sec(); }
        long want=SEG_STAGE-fill; if(want>262144) want=262144; if(remaining>=0 && want>remaining) want=remaining;
        double all0=g_dl.done, tn=now_sec(); int n=net_recv(sock,stg+fill,(size_t)want), er=errno; double took=now_sec()-tn; w->t_net+=took;
        if(n>0){ here+=n; if(here>=(1L<<20)) w->patience=0; fill+=n; w->got+=n; __atomic_add_fetch(&g_dl.done,n,__ATOMIC_RELAXED); if(remaining>=0) remaining-=n; continue; }
        if(n==0 && remaining<0){ done=1; break; }            // plain GET: server closing = end of file
        if(use_range && n<0 && (er==EAGAIN||er==EWOULDBLOCK)){
            // For finding out why: how far this connection was, how long after a save to the
            // SD card, and what the others got in the meantime
            w->quiet++; w->t_quiet+=took; w->patience++;
            logline("worker %d: quiet for %.1fs after %ld KB (last save %.1fs before, others got %ld KB) - opening it again at byte %ld",
                    w->idx,took,here>>10,saved>0?tn-saved:0.0,(long)((g_dl.done-all0)/1024),off+fill);
            break; }
        logline("worker %d: connection dropped (%s), %ld bytes left in chunk",w->idx,n==0?"closed":strerror(er),remaining);
        break;
    }
    net_close(sock);
    if(!werr && fill>0){ if(seg_write(w,off,stg,fill)) off+=fill; else werr=1; }   // keep what arrived
    *ppos=off;                                                 // next attempt resumes right after it
    if(werr){ logline("worker %d: SD write failed",w->idx); return -1; }
    return done?1:0;
}
// Fetch one chunk, resuming after drops. A connection that keeps making progress
// is never abandoned; only DL_RETRIES drops in a row with zero progress fail it.
static int fetch_range(Worker*w,long start,long end,int use_range,char*stg){
    long pos=start; int stalls=0; double last=now_sec();
    for(int guard=0; guard<100000; guard++){
        if(__atomic_load_n(&g_seg_err,__ATOMIC_ACQUIRE)) return 0;
        long before=pos; int quiet=w->quiet;
        int r=fetch_attempt(w,&pos,end,use_range,stg);
        if(r==1) return 1;
        if(r<0 || !use_range) return 0;                      // fatal, or can't resume without ranges
        if(__atomic_load_n(&g_seg_err,__ATOMIC_ACQUIRE)) return 0;
        if(pos>before){ stalls=0; last=now_sec(); } else stalls++;
        if(stalls>=DL_RETRIES && now_sec()-last>=DL_GIVE_UP_SEC) return 0;
        w->retries++;
        if(w->quiet==quiet) svcSleepThread(stalls ? 300000000LL*(stalls<5?stalls:5) : 50000000LL);   // short backoff
    }
    return 0;
}
static void dl_worker(void*a){
    Worker*w=(Worker*)a; double tb=now_sec();
    char*stg=malloc(SEG_STAGE);
    if(!stg){ logline("worker %d: out of memory",w->idx); __atomic_store_n(&g_seg_err,1,__ATOMIC_RELEASE); }
    else for(;;){
        if(__atomic_load_n(&g_seg_err,__ATOMIC_ACQUIRE)) break;          // another worker hit a fatal error
        long ci=__atomic_fetch_add(&g_next_chunk,1,__ATOMIC_ACQ_REL);
        if(ci>=g_nchunks) break;                                           // no chunks left to claim
        long start=0, end=-1;
        if(g_use_range){ start=ci*g_chunk; end=start+g_chunk-1; if(end>g_dl.total-1) end=g_dl.total-1; }
        if(!fetch_range(w,start,end,g_use_range,stg)){
            if(!__atomic_load_n(&g_seg_err,__ATOMIC_ACQUIRE)) logline("worker %d: chunk %ld failed after retries",w->idx,ci);          // not when it was only told to stop
            __atomic_store_n(&g_seg_err,1,__ATOMIC_RELEASE); break; }
        w->chunks++;
    }
    if(stg) free(stg);
    w->t_total=now_sec()-tb;
    logline("worker %d: %d chunks, %.1f MB in %.1fs = %.2f MB/s | network %.1fs, SD %.1fs, opening %.1fs, retries %d, quiet %d times (%.1fs)",
            w->idx, w->chunks, w->got/1048576.0, w->t_total, w->t_total>0?(w->got/1048576.0)/w->t_total:0.0, w->t_net, w->t_write, w->t_open, w->retries, w->quiet, w->t_quiet);
    if(__atomic_sub_fetch(&g_wk_live,1,__ATOMIC_ACQ_REL)==0) __atomic_store_n(&g_fin,1,__ATOMIC_RELEASE);
}
// Probe the file: total size, whether the server honors byte ranges, and filename.
static int dl_probe(const char*path,const char*auth,char*fname,int fnsz,long*total,int*ranges){
    char hdr[4096], fl[96]; const char*bs; int binh;
    for(int attempt=0; attempt<2; attempt++){
        if(attempt>0) svcSleepThread(500000000LL);
        int sock=http_open_ex(path,auth,"Range: bytes=0-0\r\n",NULL);
        if(sock<0) continue;
        if(attempt==0) net_wait(sock,longer(DL_ANSWER_MS,0));
        int hl=read_headers(sock,hdr,sizeof(hdr),&bs,&binh); net_close(sock);
        if(hl<0){ logline("DL probe: no response (try %d)",attempt+1); continue; }
        status_line(hdr,fl,sizeof(fl)); logline("DL probe: %s",fl);
        long tot=-1; int rng=0;
        if(strstr(fl," 206")){ rng=1; const char*cr=ci_find(hdr,"content-range:");        // bytes 0-0/TOTAL
            if(cr){ const char*sl=strchr(cr,'/'); if(sl) tot=strtol(sl+1,NULL,10); } }
        else if(strstr(fl," 200")){ const char*cl=ci_find(hdr,"content-length:"); if(cl) tot=strtol(cl+strlen("content-length:"),NULL,10); }
        else return 0;                                     // 401/403/404/etc
        char fn[256]=""; const char*cd=ci_find(hdr,"content-disposition:");
        if(cd){ const char*f=ci_find(cd,"filename="); if(f){ f+=strlen("filename="); if(*f=='"')f++; int j=0;
            while(*f&&*f!='"'&&*f!=';'&&*f!='\r'&&*f!='\n'&&j<255) fn[j++]=*f++; fn[j]=0; } }
        copy_field(fname,fnsz,fn);
        *total=tot; *ranges=rng; return 1;
    }
    return -1;                                             // no answer at all
}
// The folder of a system inside the downloads folder.
static void folder_name(const char*slug,char*o,int osz){ char t[256]; copy_field(t,SLUG_SZ,slug[0]?slug:"misc"); fat_safe_name(t); t[SLUG_SZ-1]=0; copy_field(o,osz,t[0]?t:"misc"); }
// Begin a background download: probe, open the output file, then launch workers.
static void start_download(int id, const char*name, const char*slugin){
    if(g_dl.active){ return; }
    if(g_user[0]==0){ return; }
    copy_field(g_dl.name,sizeof(g_dl.name),name); g_dl.id=id; g_dl.done=0; g_dl.total=-1; g_dl.f=NULL; g_dl.sock=-1; g_dl.state=0;
    g_dl.rate=0; g_dl.rate_last_bytes=0; g_dl.rate_last_t=0;
    make_auth(g_dl_auth,sizeof(g_dl_auth));
    char label[384]; url_encode(name[0]?name:"rom",label,sizeof(label));
    snprintf(g_dl_path,sizeof(g_dl_path),"/api/roms/%d/content/%s",id,label);
    char fname[256]=""; long total=-1; int ranges=0;
    int pr=dl_probe(g_dl_path,g_dl_auth,fname,sizeof(fname),&total,&ranges);
    if(pr<0){                                              // server or Wi-Fi gone: keep the queue and try again later, instead of failing every game in it
        static int waits=0; if(g_qcount<MAX_QUEUE){ g_qhead=(g_qhead+MAX_QUEUE-1)%MAX_QUEUE; g_queue[g_qhead].id=id; copy_field(g_queue[g_qhead].name,sizeof(g_queue[0].name),g_dl.name); copy_field(g_queue[g_qhead].slug,sizeof(g_queue[0].slug),slugin); g_qcount++; }
        double w=now_sec()<g_qwait+30?20<<(waits<4?++waits:4):(waits=0,20); g_qwait=now_sec()+w; g_dl.state=0; logline("no answer from the server - trying %s again in %.0fs",g_dl.name,w); toast("The server isn't answering. The queue waits and tries again."); return; }
    if(!pr){ dl_fail("probe/auth"); return; }
    if(total>0){ struct statvfs v; if(statvfs("sdmc:/",&v)==0&&(double)v.f_bavail*v.f_frsize<(double)total+64e6){      // before a file of that size is made
        char m[180]; snprintf(m,sizeof m,"No room on the SD card for %.100s",g_dl.name); toast(m); logline("%s (%ld bytes)",m,total); dl_fail("SD card full"); return; } }
    if(!fname[0]) copy_field(fname,sizeof(fname),name);
    url_decode(fname); fat_safe_name(fname); if(!fname[0]) copy_field(fname,sizeof(fname),"download.bin");
    char slug[256]; copy_field(g_dl.slug,sizeof(g_dl.slug),(slugin&&slugin[0])?slugin:"misc"); folder_name(g_dl.slug,slug,sizeof slug);
    copy_field(g_dl.folder,sizeof(g_dl.folder),slug);
    copy_field(g_dl.fname,sizeof(g_dl.fname),fname);        // the actual name the file is saved under (for post-download moves)
    char dir[320]; mkdir(g_dl_base,0777); snprintf(dir,sizeof(dir),"%s/%s",g_dl_base,slug); mkdir(dir,0777);
    char full[600]; snprintf(full,sizeof(full),"%s/%s.part",dir,fname);   // .part until every byte has arrived
    int fd=open(full,O_WRONLY|O_CREAT|O_TRUNC,0777);
    if(fd<0){ logline("can't create %s: %s",full,strerror(errno)); dl_fail("open file"); return; }
    if(total>0 && ftruncate(fd,total)!=0){ lseek(fd,total-1,SEEK_SET); char z=0; (void)write(fd,&z,1); lseek(fd,0,SEEK_SET); }  // preallocate
    g_wfd=fd; g_dl.total=total; mutexInit(&g_wlock);
    g_use_range=(ranges && total>0);
    g_chunk=chunk_for(total);
    g_nchunks=g_use_range?((total+g_chunk-1)/g_chunk):1;
    int W=(int)(g_nchunks<DL_WORKERS?g_nchunks:DL_WORKERS);
    for(int i=0;i<W;i++){ memset(&g_wk[i],0,sizeof(Worker)); g_wk[i].idx=i; }
    g_next_chunk=0; g_nwk=W; g_seg_err=0; g_fin=0; g_wk_live=W; g_written=0;
    { struct timeval tv; gettimeofday(&tv,NULL); g_dl_start=(double)tv.tv_sec+tv.tv_usec/1e6; }
    g_dl.active=1; g_dl.state=1;
    for(int i=0;i<W;i++){ threadCreate(&g_wkth[i],dl_worker,&g_wk[i],NULL,0x40000,0x2C,-2); threadStart(&g_wkth[i]); }
    g_wkrun=1;
    logline("download started: %s -> %s (%ld bytes, %ld chunk%s, %d worker%s)",fname,dir,total,g_nchunks,g_nchunks>1?"s":"",W,W>1?"s":"");
}

static int queue_has(int id){ for(int i=0;i<g_qcount;i++) if(g_queue[(g_qhead+i)%MAX_QUEUE].id==id) return 1; return 0; }
static void enqueue_q(int id,const char*name,const char*slug){
    if(queue_has(id)||uz_on(id)) return;            // already waiting, or here and being unzipped
    if(g_qcount>=MAX_QUEUE){ logline("queue full"); return; }
    int idx=(g_qhead+g_qcount)%MAX_QUEUE;
    g_queue[idx].id=id; copy_field(g_queue[idx].name,sizeof(g_queue[idx].name),name);
    copy_field(g_queue[idx].slug,sizeof(g_queue[idx].slug),slug);
    g_qcount++; logline("queued: %s (%d in queue)",name,g_qcount);
}
static void enqueue_dl(Game*g){
    if(g->installed) return;                        // already on the card
    enqueue_q(g->id,g->name,g->slug);
}
static void clear_queue(void){ g_qwait=0; g_qhead=0; g_qcount=0; logline("download queue cleared"); }
static double g_quit_until=0;
static void stop_downloads(void){          // join workers before tearing down sockets on exit
    if(g_dl.active){
        __atomic_store_n(&g_seg_err,1,__ATOMIC_RELEASE);      // workers stop claiming chunks
        for(int i=0;i<g_nwk;i++) threadWaitForExit(&g_wkth[i]);
        g_dl.active=0; g_wkrun=0; g_nwk=0;
        if(g_wfd>=0){ close(g_wfd); g_wfd=-1; }
        logline("downloads stopped on exit");
    }
    g_qhead=0; g_qcount=0;
}
static void start_next(void){
    if(g_dl.active || g_uz.st || g_ud.on || g_qcount==0 || now_sec()<g_qwait) return;      // unzipping needs the free space, so the next one waits
    QItem q=g_queue[g_qhead]; g_qhead=(g_qhead+1)%MAX_QUEUE; g_qcount--;
    start_download(q.id,q.name,q.slug);
}

// The ROM's on-disk filename without its final extension; falls back to the title.
static void game_base(const Game*g,char*out,int osz){
    const char*src=g->path[0]?g->path:g->name;
    const char*slash=strrchr(src,'/'); const char*bs=strrchr(src,'\\'); if(bs>slash)slash=bs;
    copy_field(out,osz,slash?slash+1:src);
    char*dot=strrchr(out,'.'); if(dot&&dot!=out)*dot=0;
}
// Find this game's downloaded ROM on the SD card (downloads/<slug>/<base>.<ext>).
// Scan one directory for a file whose basename (extension stripped) matches base or its fat-safe form.
// True if fname's stem (its name minus the final extension) equals any non-empty candidate.
static int stem_matches(const char*fname,const char*const cands[],int nc){
    char nm[256]; copy_field(nm,sizeof(nm),fname); char*dot=strrchr(nm,'.'); if(dot&&dot!=nm)*dot=0;
    for(int i=0;i<nc;i++) if(cands[i][0] && !strcmp(nm,cands[i])) return 1;
    return 0;
}
static int is_picture(const char*n){ const char*x=strrchr(n,'.'); return x&&(!strcasecmp(x,".png")||!strcasecmp(x,".jpg")||!strcasecmp(x,".jpeg")||!strcasecmp(x,".webp")||!strcasecmp(x,".gif")); }
// While a list of games is checked, each folder is read once and remembered.
static struct { char dir[400]; char*names; size_t len; struct { uint64_t h; size_t o; }*e; int n, ecap; } g_dc[2]; static int g_dcon=0, g_dcnext=0;
static uint64_t stem_hash(const char*s,size_t n){ uint64_t h=1469598103934665603ull; while(n--){ h^=(unsigned char)*s++; h*=1099511628211ull; } return h; }
static void dc_clear(void){ for(int i=0;i<2;i++){ free(g_dc[i].names); g_dc[i].names=NULL; g_dc[i].len=0; g_dc[i].n=0; g_dc[i].dir[0]=0; } g_dcnext=0; }
static int dc_get(const char*dir){
    for(int i=0;i<2;i++) if(!strcmp(g_dc[i].dir,dir)) return i;
    int k=g_dcnext; g_dcnext=(k+1)%2; free(g_dc[k].names); g_dc[k].names=NULL; g_dc[k].len=0; g_dc[k].n=0; copy_field(g_dc[k].dir,sizeof g_dc[k].dir,dir); size_t cap=0; DIR*d=opendir(dir); if(!d) return k; struct dirent*e;
    while((e=readdir(d))){ if(e->d_name[0]=='.'||is_picture(e->d_name)) continue; size_t n=strlen(e->d_name)+1; if(g_dc[k].len+n>cap){ cap=(cap+n)*2+4096; char*p=realloc(g_dc[k].names,cap); if(!p) break; g_dc[k].names=p; } if(g_dc[k].n==g_dc[k].ecap){ int c=g_dc[k].ecap?g_dc[k].ecap*2:256; void*q=realloc(g_dc[k].e,(size_t)c*sizeof*g_dc[k].e); if(!q) break; g_dc[k].e=q; g_dc[k].ecap=c; }
        const char*dot=strrchr(e->d_name,'.'); g_dc[k].e[g_dc[k].n].h=stem_hash(e->d_name,dot&&dot!=e->d_name?(size_t)(dot-e->d_name):n-1); g_dc[k].e[g_dc[k].n++].o=g_dc[k].len; memcpy(g_dc[k].names+g_dc[k].len,e->d_name,n); g_dc[k].len+=n; }
    closedir(d); return k; }
static int gl_scan_dir(const char*dir,const char*const cands[],int nc,char*out,int osz){
    if(g_dcon&&strlen(dir)<sizeof g_dc[0].dir){ int k=dc_get(dir); uint64_t h[4]; for(int i=0;i<4;i++) h[i]=i<nc&&cands[i][0]?stem_hash(cands[i],strlen(cands[i])):0;
        for(int i=0;i<g_dc[k].n;i++){ uint64_t x=g_dc[k].e[i].h; if(x!=h[0]&&x!=h[1]&&x!=h[2]&&x!=h[3]) continue; const char*nm=g_dc[k].names+g_dc[k].e[i].o; if(stem_matches(nm,cands,nc)){ snprintf(out,osz,"%s/%s",dir,nm); return 1; } } return 0; }
    DIR*d=opendir(dir); if(!d) return 0; struct dirent*e; int found=0;
    while((e=readdir(d))){ if(e->d_name[0]=='.'||is_picture(e->d_name)) continue;   // a cover named after the game isn't the game
        if(stem_matches(e->d_name,cands,nc)){ snprintf(out,osz,"%s/%s",dir,e->d_name); found=1; break; } }
    closedir(d); return found;
}
// ---- installed-file index -------------------------------------------------
// Remember exactly where each downloaded game landed, keyed by RomM's stable rom id, plus its
// slug and display name. game_local_path() uses the path for reliable install detection (no
// filename guessing), and build_offline_library() uses the name+slug to present a launchable
// library when the server can't be reached. Line format: id<TAB>slug<TAB>name<TAB>path.
#define INST_MAX 8192
static struct { int id; char slug[SLUG_SZ]; char name[160]; char path[512]; } g_inst[INST_MAX];
static int g_ninst=0;
static void inst_load(void){
    g_ninst=0; FILE*f=fopen(INST_PATH,"r"); if(!f) return;
    char line[920];
    while(g_ninst<INST_MAX && fgets(line,sizeof(line),f)){
        size_t L=strlen(line); while(L>0 && (line[L-1]=='\n'||line[L-1]=='\r')) line[--L]=0;
        char*t1=strchr(line,'\t'); if(!t1) continue; *t1=0;
        int id=atoi(line); if(id<=0) continue;
        char *slug="", *name="", *path="";
        char*t2=strchr(t1+1,'\t');
        if(t2){ *t2=0; slug=t1+1; char*t3=strchr(t2+1,'\t');
                if(t3){ *t3=0; name=t2+1; path=t3+1; }    // new: id,slug,name,path
                else { path=t2+1; } }                     // 3 fields: treat as id,slug,path
        else { path=t1+1; }                               // legacy 1.05: id,path
        if(!path[0]) continue;
        g_inst[g_ninst].id=id;
        copy_field(g_inst[g_ninst].slug,sizeof(g_inst[g_ninst].slug),slug);
        copy_field(g_inst[g_ninst].name,sizeof(g_inst[g_ninst].name),name);
        copy_field(g_inst[g_ninst].path,sizeof(g_inst[g_ninst].path),path);
        g_ninst++;
    }
    fclose(f);
}
static void inst_save(void){
    FILE*f=fopen(INST_PATH,"w"); if(!f) return;
    for(int i=0;i<g_ninst;i++) fprintf(f,"%d\t%s\t%s\t%s\n",g_inst[i].id,g_inst[i].slug,g_inst[i].name,g_inst[i].path);
    fclose(f);
}
static int g_inst_dirty=0;
static void inst_set_ex(int id,const char*slug,const char*name,const char*path,int save){   // record/update where this rom id landed
    if(id<=0||!path||!path[0]) return;
    int i=0; for(;i<g_ninst;i++) if(g_inst[i].id==id) break;
    if(i==g_ninst){ if(g_ninst>=INST_MAX) return; g_ninst++; }
    g_inst[i].id=id;
    copy_field(g_inst[i].slug,sizeof(g_inst[i].slug),slug?slug:"");
    copy_field(g_inst[i].name,sizeof(g_inst[i].name),name?name:"");
    copy_field(g_inst[i].path,sizeof(g_inst[i].path),path);
    if(save) inst_save(); else g_inst_dirty=1;
}
static void inst_set(int id,const char*slug,const char*name,const char*path){ inst_set_ex(id,slug,name,path,1); }
static void inst_drop_path(const char*path){             // a downloaded file was deleted
    int w=0; for(int i=0;i<g_ninst;i++) if(strcasecmp(g_inst[i].path,path)) g_inst[w++]=g_inst[i]; if(w!=g_ninst){ g_ninst=w; inst_save(); } }
static void inst_slug(int id,const char*slug){            // the library was renamed on the server: launch by the new name offline too
    if(slug[0]) for(int i=0;i<g_ninst;i++) if(g_inst[i].id==id){ if(strcmp(g_inst[i].slug,slug)){ copy_field(g_inst[i].slug,sizeof(g_inst[i].slug),slug); g_inst_dirty=1; } return; } }
static int installed_in(const char*slug){ int n=0; for(int i=0;i<g_ninst;i++) if(!strcasecmp(g_inst[i].slug,slug)) n++; return n; }
static int inst_lookup(int id,char*out,int osz){         // 1 if we recorded a path for this id AND it still exists
    if(id<=0) return 0;
    for(int i=0;i<g_ninst;i++) if(g_inst[i].id==id){
        struct stat st; if(stat(g_inst[i].path,&st)==0){ copy_field(out,osz,g_inst[i].path); return 1; }
        return 0;   // recorded but the file is gone (deleted or moved) -> let the folder scan decide
    }
    return 0;
}
// Build a launchable library from the index when the server can't be reached: every recorded
// game whose file still exists on the SD card, as one flat "Installed (offline)" list. Launch
// works because game_local_path() resolves the path by rom id and routing uses the stored slug.
static int build_offline_library(void){
    reset_games();
    for(int i=0;i<g_ninst;i++){
        struct stat st; if(stat(g_inst[i].path,&st)!=0) continue;   // skip entries whose file is gone
        Game one,*g=&one; memset(g,0,sizeof(*g)); g->desc=(char*)"";
        g->id=g_inst[i].id;
        const char*sl=strrchr(g_inst[i].path,'/');
        const char*nm=g_inst[i].name[0]?g_inst[i].name:(sl?sl+1:g_inst[i].path);
        copy_field(g->name,sizeof(g->name),nm);
        copy_field(g->slug,sizeof(g->slug),g_inst[i].slug);
        g->installed=1; g->cover_state=0; g->desc_state=2;   // cover_state 0: load the cached cover from SD if present; desc 2=none offline
        if(games_add(g,1)<0) break;
    }
    g_cur_pid=-1; copy_field(g_cur_platform,sizeof(g_cur_platform),"Installed (offline)");
    g_total=g_ngames; g_offset=g_ngames; rebuild_view();
    logline("offline library: %d installed game(s) from index",g_ngames);
    return g_ngames;
}

static int game_local_path(const Game*g,char*out,int osz){
    if(inst_lookup(g->id,out,osz)) return 1;   // exact path the app recorded at download time - no name guessing
    // Match the file by every name it could have been saved under: the download/display base,
    // its FAT-sanitised form, and the exact RomM fs_name (what the downloader actually writes) +
    // its FAT form. fs_name is the reliable key when the display name or full_path differ from
    // the on-disk filename (e.g. PSP ISOs auto-moved into PPSSPP's Games folder).
    char base[256]; game_base(g,base,sizeof(base));
    char b2[256]; copy_field(b2,sizeof(b2),base); fat_safe_name(b2);
    char fsb[256]=""; if(g->fsname[0]){ copy_field(fsb,sizeof(fsb),g->fsname); char*dot=strrchr(fsb,'.'); if(dot&&dot!=fsb)*dot=0; }
    char fsb2[256]; copy_field(fsb2,sizeof(fsb2),fsb); fat_safe_name(fsb2);
    const char*cands[4]={base,b2,fsb,fsb2}; int nc=4;
    char slug[256]; folder_name(g->slug,slug,sizeof slug);
    char dir[400]; snprintf(dir,sizeof(dir),"%s/%s",g_dl_base,slug);
    if(gl_scan_dir(dir,cands,nc,out,osz)) return 1;
    if(strlen(g->slug)>31){ snprintf(slug,sizeof slug,"%.31s",g->slug); fat_safe_name(slug); snprintf(dir,sizeof(dir),"%s/%s",g_dl_base,slug); if(gl_scan_dir(dir,cands,nc,out,osz)) return 1; }      // earlier versions cut the folder's name off there
    // PPSSPP (and any emu with a Games/ISO folder) has its disc image auto-moved there - look too.
    const char*gd=emu_games(emu_for_game(g));
    if(gd[0] && gl_scan_dir(gd,cands,nc,out,osz)) return 1;
    return 0;
}
// Mark every loaded game as installed-or-not by checking the download folder once.
static void refresh_from(int from){                       // the games from this one on; keeps what it read of the folders for the next page
    char tmp[700]; g_dcon=1;
    for(int i=from;i<g_ngames;i++){ Game*g=&g_games[i]; g->installed = game_local_path(g,tmp,sizeof(tmp)) ? 1 : 0; char p2[8];
        if(g->installed && !inst_lookup(g->id,p2,sizeof p2)) inst_set_ex(g->id,g->slug,g->name,tmp,0);    // found by name: remember it, so it works offline too
        else if(g->installed) inst_slug(g->id,g->slug); }
    g_dcon=0; if(g_inst_dirty){ g_inst_dirty=0; inst_save(); }
}
static void refresh_installed(void){ dc_clear(); refresh_from(0); rebuild_view(); }   // keep the view (and any "Installed" filter) consistent with install state
// Once a frame while the library is on screen: adds the page that arrived and asks for the next.
// The game you are on stays selected, wherever the new ones are sorted in.
static void list_pump(int*sel){
    mutexLock(&g_bgm); PageJob j=g_pj; if(j.st==2) g_pj.st=0; mutexUnlock(&g_bgm);
    if(j.st==2){
        if(j.gen!=g_listgen||j.off!=g_offset) games_free(j.v,j.n);
        else if(j.res==1){ if(j.total>=0) g_total=j.total; int from=g_ngames, at=(*sel>=0&&*sel<g_nview)?g_vidx[*sel]:-1, was=*sel;
            if(j.n==0){ free(j.v); g_total=g_offset; } else if(games_add(j.v,j.n)<0){ games_free(j.v,j.n); g_total=g_offset; logline("list: out of memory at %d games",g_ngames); }
            else { free(j.v); g_offset+=j.n; refresh_from(from); rebuild_view(); if(at>=0) for(int v=0;v<g_nview;v++) if(g_vidx[v]==at){ *sel=v; break; }
                int cols=g_view?1:GRID_COLS, dr=*sel/cols-was/cols; if(dr){ g_grid_scroll+=dr; if(g_grid_scroll<0) g_grid_scroll=0; if(!g_view) g_grid_px+=dr*grid_rowh(); } }
            g_pjfail=0; g_pjlim=PAGE_BIG; g_pjnext=0; if(!list_loading()) logline("list: all %d games loaded, %d duplicate(s) hidden",g_ngames,g_ndup); }
        else if(j.res==-2){ if(g_pjlim>1) g_pjlim=g_pjlim>10?g_pjlim/5:1; else { logline("list: skipping entry %d",g_offset); g_offset++; g_pjlim=PAGE_BIG; } g_pjnext=now_sec()+0.5; }
        else { g_pjnext=now_sec()+(2<<(g_pjfail<4?g_pjfail++:4)); logline("list: no answer at %d of %d, trying again",g_offset,g_total); } }
    if(j.st!=1&&list_loading()&&now_sec()>=g_pjnext){ PageJob n; memset(&n,0,sizeof n); n.gen=g_listgen; n.off=g_offset; n.lim=g_pjlim; page_base(n.base,sizeof n.base); n.st=1; mutexLock(&g_bgm); g_pj=n; mutexUnlock(&g_bgm); }
}
// ------------------------------------------------------------------ saves & states
// The formats and folders live in sv_emu.c / sv_fmt.c. This is the per-game screen, the
// transfers, and the optional "send it after I've played" check.
typedef struct { int id,kind; char file[256],tag[48],slot[48],hash[40],dl[400],shot[400]; long size; long long when; GLuint tex; int tw,th,tried; } SvRemote;
typedef struct { int kind; char path[700],name[300],thumb[720]; long size; long long when; } SvBak;
#define SV_MAXR 200
static SvGame   g_sg; static SvLocal g_sl[64]; static SvRemote g_sr[SV_MAXR]; static SvBak g_sb[64];
static struct { char hash[33]; int done; GLuint tex; int tw,th,tried; } g_slx[64];
static int g_nsl=0,g_nsr=0,g_nsb=0,g_stab=0,g_spane=0,g_ssel[3][2],g_sscr[3][2],g_sonline=0;
static char g_sname[128],g_serr[120];
static PadState*g_pad=NULL;
static char g_sum[96]; static int g_sum_id=-1;

static const char* ra_find_nro(void){
    const char*cand[]={ g_ranro,"sdmc:/switch/RetroArch-Switch2/retroarch_switch2.nro","sdmc:/switch/retroarch/retroarch_switch2.nro","sdmc:/switch/retroarch/retroarch.nro","sdmc:/switch/retroarch.nro","sdmc:/retroarch/retroarch.nro","sdmc:/retroarch/retroarch_switch2.nro" };
    static char hit[256]; for(size_t i=0;i<sizeof(cand)/sizeof(cand[0]);i++){ struct stat st; if(cand[i][0]&&stat(cand[i],&st)==0){ copy_field(hit,sizeof hit,cand[i]); return hit; } } return NULL;
}
static void sv_for_game(const Game*g,SvGame*s){
    memset(s,0,sizeof *s); int e=emu_for_game(g); s->rom_id=g->id; s->is_ra=e==0; copy_field(s->emu_name,sizeof s->emu_name,emu_name(e)); copy_field(s->slug,sizeof s->slug,g->slug);
    const char*n=e?emu_nro(e):ra_find_nro(); copy_field(s->nro,sizeof s->nro,n?n:""); if(!game_local_path(g,s->rom,sizeof s->rom)) s->rom[0]=0;
    char b[256]; if(g->fsname[0]) copy_field(b,sizeof b,g->fsname); else { game_base(g,b,sizeof b); strncat(b,".x",sizeof(b)-strlen(b)-1); } fat_safe_name(b); copy_field(s->fsname,sizeof s->fsname,b);
    copy_field(s->user_sav,sizeof s->user_sav,emu_sav(e)); copy_field(s->user_sta,sizeof s->user_sta,emu_sta(e)); copy_field(s->user_games,sizeof s->user_games,emu_games(e)); sv_setup(s);
}
static void saves_summary(const Game*g,char*out,int osz){
    int key=g->id*2+(g->installed?1:0); if(g_sum_id!=key){ static SvLocal l[64]; SvGame s; sv_for_game(g,&s); int n=sv_scan(&s,l,64),a=0,b=0; for(int i=0;i<n;i++){ if(l[i].kind==SV_STATE) b++; else if(l[i].label[0]!='?') a++; } g_sum_id=key;
        if(s.profile==SP_NSWITCH) snprintf(g_sum,sizeof g_sum,"Not available for this system"); else if(!a&&!b) snprintf(g_sum,sizeof g_sum,"None on this console yet"); else snprintf(g_sum,sizeof g_sum,"%d save%s, %d state%s on this console",a,a==1?"":"s",b,b==1?"":"s"); }
    copy_field(out,osz,g_sum);
}
static long long iso_time(const char*s){                 // "2026-12-23T20:15:01.123Z" -> seconds since 1970, UTC
    int y,mo,d,h,mi,se; if(sscanf(s,"%d-%d-%dT%d:%d:%d",&y,&mo,&d,&h,&mi,&se)!=6) return 0; y-=mo<=2; long long era=y/400; unsigned yoe=(unsigned)(y-era*400),doy=(153*(mo+(mo>2?-3:9))+2)/5+d-1,doe=yoe*365+yoe/4-yoe/100+doy; return (era*146097+(long long)doe-719468)*86400+h*3600+mi*60+se;
}
static void fmt_when(long long t,char*o,int n){ o[0]=0; if(t<946684800) return; time_t a=(time_t)t,b=time(NULL); struct tm x,y; localtime_r(&a,&x); localtime_r(&b,&y); if(x.tm_year==y.tm_year&&x.tm_yday==y.tm_yday) strftime(o,n,"Today %H:%M",&x); else strftime(o,n,x.tm_year==y.tm_year?"%b %d, %H:%M":"%b %d %Y",&x); }
static void sv_free_tex(void){ for(int i=0;i<64;i++) if(g_slx[i].tex) glDeleteTextures(1,&g_slx[i].tex); for(int i=0;i<g_nsr;i++) if(g_sr[i].tex) glDeleteTextures(1,&g_sr[i].tex); memset(g_slx,0,sizeof g_slx); }
static int rcmp(const void*a,const void*b){ const SvRemote*x=a,*y=b; return x->when<y->when?1:x->when>y->when?-1:y->id-x->id; }
static void js_str(cJSON*o,const char*k,char*out,int n){ cJSON*j=cJSON_GetObjectItem(o,k); copy_field(out,n,cJSON_IsString(j)?j->valuestring:""); }
static void path_encode(const char*in,char*out,int n){ int o=0; for(;*in&&o<n-4;in++){ unsigned char c=*in; if(c<=32||c>126||c=='"'||c=='['||c==']'||c=='<'||c=='>'){ snprintf(out+o,4,"%%%02X",c); o+=3; } else out[o++]=c; } out[o]=0; }
static int sv_list_remote(int rom,int kind){             // appends to g_sr; 1 ok, 0 failed (g_serr says why)
    char auth[320],p[96]; make_auth(auth,sizeof auth); snprintf(p,sizeof p,"/api/%s?rom_id=%d",kind?"states":"saves",rom);
    int got=http_get(p,auth,g_resp,sizeof g_resp); if(got<=0){ snprintf(g_serr,sizeof g_serr,"Can't reach the server"); return 0; }
    const char*sp=strchr(g_resp,' '); int code=sp?atoi(sp+1):0; if(code!=200){ snprintf(g_serr,sizeof g_serr,code==401||code==403?"Your login isn't allowed to read saves (HTTP %d)":"The server answered with an error (HTTP %d)",code); logline("%s -> %d",p,code); return 0; }
    char*b=strstr(g_resp,"\r\n\r\n"); b=b?b+4:g_resp; char*st=strpbrk(b,"[{"); cJSON*root=st?cJSON_Parse(st):NULL; cJSON*arr=root&&cJSON_IsObject(root)?cJSON_GetObjectItem(root,"items"):root,*it; if(!cJSON_IsArray(arr)){ cJSON_Delete(root); snprintf(g_serr,sizeof g_serr,"Couldn't read the server's list"); logline("%s: unreadable reply (%d bytes)",p,got); return 0; }
    cJSON_ArrayForEach(it,arr){ if(g_nsr>=SV_MAXR) break; cJSON*jid=cJSON_GetObjectItem(it,"id"),*jm=cJSON_GetObjectItem(it,"missing_from_fs"),*js=cJSON_GetObjectItem(it,"file_size_bytes"),*sh=cJSON_GetObjectItem(it,"screenshot"); if(!cJSON_IsNumber(jid)||cJSON_IsTrue(jm)) continue;
        SvRemote*r=&g_sr[g_nsr++]; memset(r,0,sizeof *r); r->id=jid->valueint; r->kind=kind; js_str(it,"file_name",r->file,sizeof r->file); js_str(it,"emulator",r->tag,sizeof r->tag); js_str(it,"slot",r->slot,sizeof r->slot); js_str(it,"content_hash",r->hash,sizeof r->hash);
        if(kind&&!r->tag[0]) js_str(it,"core",r->tag,sizeof r->tag); char t[400]; js_str(it,"updated_at",t,sizeof t); r->when=iso_time(t); js_str(it,"download_path",t,sizeof t); path_encode(t,r->dl,sizeof r->dl); r->size=cJSON_IsNumber(js)?(long)js->valuedouble:0; if(cJSON_IsObject(sh)){ js_str(sh,"download_path",t,sizeof t); path_encode(t,r->shot,sizeof r->shot); } }
    cJSON_Delete(root); return 1;
}
static void sv_scan_local(void){
    for(int i=0;i<64;i++) if(g_slx[i].tex) glDeleteTextures(1,&g_slx[i].tex); memset(g_slx,0,sizeof g_slx); g_nsl=sv_scan(&g_sg,g_sl,64); g_sum_id=-1; g_nsb=0;
    char d[300]; snprintf(d,sizeof d,"%s/%d",SV_BACKUP,g_sg.rom_id); DIR*dp=opendir(d); struct dirent*e; if(!dp) return;       // <time>_<s|t>_<name>
    while((e=readdir(dp))&&g_nsb<64){ const char*n=e->d_name,*u=strchr(n,'_'); if(!u||(u[1]!='s'&&u[1]!='t')||u[2]!='_') continue; SvBak*b=&g_sb[g_nsb++]; memset(b,0,sizeof *b); b->kind=u[1]=='t'; snprintf(b->path,sizeof b->path,"%s/%s",d,n); copy_field(b->name,sizeof b->name,u+3); b->size=sv_file_size(b->path);
        struct tm t; memset(&t,0,sizeof t); if(sscanf(n,"%4d%2d%2d-%2d%2d%2d",&t.tm_year,&t.tm_mon,&t.tm_mday,&t.tm_hour,&t.tm_min,&t.tm_sec)==6){ t.tm_year-=1900; t.tm_mon--; t.tm_isdst=-1; b->when=(long long)mktime(&t); } snprintf(b->thumb,sizeof b->thumb,"%s/%.*s_p_%s.png",d,(int)(u-n),n,u+3); }
    closedir(dp); for(int i=1;i<g_nsb;i++) for(int j=i;j>0&&strcmp(g_sb[j].path,g_sb[j-1].path)>0;j--){ SvBak t=g_sb[j]; g_sb[j]=g_sb[j-1]; g_sb[j-1]=t; }     // newest first
}
static void sv_refresh_remote(void){
    for(int i=0;i<g_nsr;i++) if(g_sr[i].tex) glDeleteTextures(1,&g_sr[i].tex); g_nsr=0; g_serr[0]=0; g_sonline=0; if(!have_server()||!g_user[0]){ snprintf(g_serr,sizeof g_serr,"Set up your server in Settings first"); return; }
    if(sv_list_remote(g_sg.rom_id,0)&&sv_list_remote(g_sg.rom_id,1)) g_sonline=1; qsort(g_sr,g_nsr,sizeof g_sr[0],rcmp);
}
static void open_saves(const Game*g){
    sv_free_tex(); g_nsr=g_nsl=0; copy_field(g_sname,sizeof g_sname,g->name); sv_for_game(g,&g_sg); sv_clean_tmp(); sv_scan_local(); g_stab=g_spane=0; memset(g_ssel,0,sizeof g_ssel); memset(g_sscr,0,sizeof g_sscr);
    logline("saves: \"%s\" -> %s, data %s, id %s, rom %s",g->name,g_sg.tag,g_sg.dir[0],g_sg.id[0]?g_sg.id:"-",g_sg.rom[0]?g_sg.rom:"(not on SD)"); logline("saves: states in %s",g_sg.dir[1]); for(int i=0;i<g_nsl;i++) logline("  %s: %s (%ld bytes)",g_sl[i].label,g_sl[i].path,g_sl[i].size); if(g_sg.note[0]) logline("  note: %s",g_sg.note);
    frame_begin(); copy_field(g_topicon,sizeof g_topicon,g->slug); topbar(g->name); const char*m="Checking the server..."; text(&g_font,g_w*0.5f-text_w(&g_font,m)*0.5f,g_h*0.5f,m,0,DIM); footer(""); frame_end();
    sv_refresh_remote(); logline("saves: server has %d%s%s",g_nsr,g_serr[0]?" - ":"",g_serr); for(int i=0;i<g_nsl;i++) if(g_sl[i].kind==SV_STATE){ int any=0; for(int j=0;j<g_nsl;j++) if(g_sl[j].kind==SV_SAVE&&g_sl[j].label[0]!='?') any=1; for(int j=0;j<g_nsr;j++) if(!g_sr[j].kind) any=1; if(!any) g_stab=1; break; }
}
// Which list index the visible row v of a pane is, for the current tab. -1 = none.
static int sv_nth(int pane,int v){ if(g_stab==2) return pane==0&&v>=0&&v<g_nsb?v:-1; int k=0,n=pane?g_nsr:g_nsl; for(int i=0;i<n;i++) if((pane?g_sr[i].kind:g_sl[i].kind)==g_stab&&k++==v) return i; return -1; }
static int sv_count(int pane){ int n=0; while(sv_nth(pane,n)>=0) n++; return n; }
static int same_hash(const char*h,int kind,int pane){ if(!h[0]) return 0; if(pane){ for(int i=0;i<g_nsr;i++) if(g_sr[i].kind==kind&&!strcasecmp(g_sr[i].hash,h)) return 1; } else for(int i=0;i<g_nsl;i++) if(g_sl[i].kind==kind&&g_slx[i].done&&!strcasecmp(g_slx[i].hash,h)) return 1; return 0; }
static void sv_hash_one(int i){ char f[700],e[200]; g_slx[i].done=1; if(g_sl[i].label[0]=='?'||g_sl[i].size>(96L<<20)) return; if(sv_export(&g_sg,&g_sl[i],f,sizeof f,e,sizeof e)) sv_hash_file(f,g_slx[i].hash); else logline("saves: %s: %s",g_sl[i].label,e); }
static GLuint tex_from_file(const char*p,int*w,int*h){ int c; unsigned char*px=stbi_load(p,w,h,&c,4); if(!px) return 0; GLuint t=make_tex(px,*w,*h,1); stbi_image_free(px); return t; }
#define SVR_H 60.0f
#define SVR_Y 178.0f
static int sv_vis(void){ return 7; }
static void sv_pane_box(int p,float*x,float*w){ *w=(g_w-56-16)/2.0f; *x=28+p*(*w+16); }
static void nice_emu(const char*t,char*o,int n){ static const struct{const char*a,*b;} M[]={{"sw2ps2","SW2PS2"},{"sw2nes","SW2NES"},{"sw2snes","SW2SNES"},{"ppsspp","PPSSPP"},{"dolphin","Dolphin"},{"melonds","melonDS"},{"mgba","mGBA"},{"snes9x","Snes9x"},{"gambatte","Gambatte"},{"fceumm","FCEUmm"},{"genesis_plus_gx","Genesis Plus GX"},{"mupen64plus_next","Mupen64Plus"},{"pcsx_rearmed","PCSX ReARMed"},{"fbneo","FBNeo"},{"flycast","Flycast"}}; for(size_t i=0;i<sizeof M/sizeof*M;i++) if(!strcasecmp(t,M[i].a)){ copy_field(o,n,M[i].b); return; } copy_field(o,n,t[0]?t:"unknown emulator"); }
// "State slot 3   Switch 2" from "Game [Switch 2].state3", "ULUS10041_1.00_0.ppst", "GALE01.s02", "Game.ml1" ...
static void remote_state_label(const SvRemote*r,char*o,int n){
    const char*f=r->file,*s=NULL,*x=strrchr(f,'.'); for(const char*q=f;(q=strstr(q,".state"));q++) s=q; char dev[60]="",sl[40]="Save state"; int sw2=!strncmp(r->tag,"sw2",3);
    const char*br=strrchr(f,'['),*eb=br?strchr(br,']'):NULL; if(eb&&!isdigit((unsigned char)br[1])) snprintf(dev,sizeof dev,"   %.*s",(int)fmin(48,eb-br-1),br+1);
    if(s){ if(!strcmp(s,".state.auto")) copy_field(sl,sizeof sl,"Auto state"); else if(!strcmp(s,".state99")&&sw2) copy_field(sl,sizeof sl,"Quick resume state"); else snprintf(sl,sizeof sl,"State slot %d",s[6]?atoi(s+6):sw2?1:0); }
    else if(x&&!strcasecmp(x,".ppst")){ const char*e=br?br-1:x,*u=e; while(u>f&&isdigit((unsigned char)u[-1])) u--; if(u<e) snprintf(sl,sizeof sl,"State slot %d",atoi(u)+1); }
    else if(x&&(x[1]=='s'||!strncmp(x,".ml",3))){ const char*d=x+1; while(*d&&!isdigit((unsigned char)*d)) d++; if(*d) snprintf(sl,sizeof sl,"State slot %d",atoi(d)); }
    snprintf(o,n,"%s%s",sl,dev);
}
static void draw_saves(void){
    static const char*TN[3]={"Game saves","Save states","Backups"}; frame_begin(); float x=28; char ln[260],a[40],b[40];
    x+=key_glyph(x,110,"ZL")+10; for(int i=0;i<3;i++){ float w=text_w(&g_mid,TN[i])+36; if(i==g_stab){ sel_box(x,90,w,40); text(&g_mid,x+18,117.5f,TN[i],0,ONC); } else text(&g_mid,x+18,117.5f,TN[i],0,DIM); x+=w+6; } key_glyph(x+4,110,"ZR");
    nice_emu(g_sg.tag,a,sizeof a); snprintf(ln,sizeof ln,"%s%s%s",a,g_sg.id[0]?"   ":"",g_sg.id); text_r(&g_small,g_w-36,117,ln,DIM);
    for(int p=0;p<2;p++){ float px,pw; sv_pane_box(p,&px,&pw); panel(px,142,pw,SVR_Y-142+sv_vis()*SVR_H+8); const char*hd=g_stab==2?(p?"About backups":"Kept on this console"):(p?"On your RomM server":"On this console"); text(&g_small,px+18,167,hd,pw-36,ACC);
        int n=sv_count(p),*sel=&g_ssel[g_stab][p],*sc=&g_sscr[g_stab][p]; if(*sel>n-1)*sel=n-1; if(*sel<0)*sel=0; if(*sel<*sc)*sc=*sel; if(*sel>=*sc+sv_vis())*sc=*sel-sv_vis()+1;
        if(n>sv_vis()){ snprintf(ln,sizeof ln,"%d of %d",*sel+1,n); text_r(&g_small,px+pw-18,167,ln,DIM); }
        if(!n){ const char*m=g_stab==2?(p?"Before anything here is replaced, romM2NX puts a copy of it in this list, so a wrong download can always be undone.\n\nThe last 20 are kept for each game. They're on the SD card in\nswitch/romm/backups":"Nothing has been replaced yet."):p?(g_sonline?(g_stab?"No save states for this game on the server yet.":"No saves for this game on the server yet."):g_serr):g_sg.note[0]?g_sg.note:(g_stab?"No save states found. Make one in the emulator and it will show up here.":"No save found. Save once inside the game and it will show up here.");
            char w[8][200]; int k; wrap_text(&g_small,m,pw-60,w,8,&k); for(int i=0;i<k;i++) text(&g_small,px+30,228+i*27,w[i],pw-50,DIM); if(!p&&g_stab<2&&g_sg.dir[g_stab][0]){ text(&g_small,px+30,228+k*27+20,"Looked in:",0,DIM); char dw[3][200]; int q=0; const char*dd=g_sg.dir[g_stab]; if(!strncmp(dd,"sdmc:",5)) dd+=5; for(;*dd&&q<3;q++){ int L=0; while(dd[L]&&L<190){ char t[200]; snprintf(t,sizeof t,"%.*s",L+1,dd); if(text_w(&g_small,t)>pw-60) break; L++; } snprintf(dw[q],200,"%.*s",L,dd); dd+=L; text(&g_small,px+30,228+k*27+46+q*24,dw[q],0,TXT); } }
            continue; }
        for(int v=*sc;v<n&&v<*sc+sv_vis();v++){ int i=sv_nth(p,v),on=p==g_spane&&v==*sel; float y=SVR_Y+(v-*sc)*SVR_H; char lab[120],sub[200],sz[24],wh[40],em[48]; const char*bd=""; int bc=0; GLuint tx=0; int tw=0,th=0;
            if(g_stab==2){ SvBak*k=&g_sb[i]; snprintf(lab,sizeof lab,"%s from %s",k->kind?"State":"Save",(fmt_when(k->when,wh,sizeof wh),wh[0]?wh:"earlier")); human_size(k->size,sz,sizeof sz); snprintf(sub,sizeof sub,"%s   %s",sz,k->name); }
            else if(p==0){ SvLocal*l=&g_sl[i]; copy_field(lab,sizeof lab,l->label); human_size(l->size,sz,sizeof sz); fmt_when(l->mtime,wh,sizeof wh); nice_emu(l->tag,em,sizeof em); snprintf(sub,sizeof sub,"%s%s%s   %s%s",sz,wh[0]?"   ":"",wh,em,l->current?"":", another folder"); if(l->label[0]=='?'){ copy_field(lab,sizeof lab,l->label+2); copy_field(sub,sizeof sub,l->where); bd="Not matched"; bc=2; } else if(same_hash(g_slx[i].hash,g_stab,1)){ bd="On server"; bc=1; } else if(g_slx[i].done&&g_sonline&&g_slx[i].hash[0]) bd="Not uploaded"; tx=g_slx[i].tex; tw=g_slx[i].tw; th=g_slx[i].th; }
            else { SvRemote*r=&g_sr[i]; human_size(r->size,sz,sizeof sz); fmt_when(r->when,wh,sizeof wh); nice_emu(r->tag,em,sizeof em); if(g_stab==0) snprintf(lab,sizeof lab,"%s",strstr(r->slot,"rtc")?"Clock data (rtc)":!r->slot[0]||!strcmp(r->slot,"autosave")?"Game save":r->slot); else remote_state_label(r,lab,sizeof lab);
                snprintf(sub,sizeof sub,"%s%s%s   %s",wh,wh[0]?"   ":"",sz,em); if(same_hash(r->hash,g_stab,0)){ bd="Same as here"; bc=1; } else { int first=1; for(int j=0;j<i;j++) if(g_sr[j].kind==r->kind&&!strcmp(g_sr[j].slot,r->slot)) first=0; if(first&&g_stab==0) bd="Newest"; } tx=r->tex; tw=r->tw; th=r->th; }
            if(on) sel_box(px+8,y,pw-16,SVR_H-5); else if(p!=g_spane&&v==*sel&&n>1) rbox(px+8,y,pw-16,SVR_H-5,look()->rad,TXT_R,TXT_G,TXT_B,0.05f,NULL,0); float tx0=px+22; if(tx){ draw_fill(px+16,y+6,72,43,4,tx,tw,th); tx0=px+100; } float right=px+pw-20;
            if(bd[0]){ float w=text_w(&g_small,bd)+20; if(bc==1) pill(right-w,y+14,w,27,GOOD); else if(bc==2) pill(right-w,y+14,w,27,WARN); else pill(right-w,y+14,w,27,on?g_on[0]:DIM_R,on?g_on[1]:DIM_G,on?g_on[2]:DIM_B,0.18f); if(bc) text(&g_small,right-w+10,y+33.5f,bd,0,1,1,1,1); else if(on) text(&g_small,right-w+10,y+33.5f,bd,0,ONC); else text(&g_small,right-w+10,y+33.5f,bd,0,TXT); right-=w+12; }
            if(on){ text(&g_mid,tx0,y+25,lab,right-tx0,ONC); text(&g_small,tx0,y+46,sub,right-tx0,g_on[0],g_on[1],g_on[2],0.82f); } else { text(&g_mid,tx0,y+25,lab,right-tx0,TXT); text(&g_small,tx0,y+46,sub,right-tx0,DIM); } } }
    int i=sv_nth(g_spane,g_ssel[g_stab][g_spane]); ln[0]=0; if(i>=0&&g_stab<2){ if(g_spane==0) snprintf(ln,sizeof ln,"%s",g_sl[i].label[0]=='?'?"This save isn't tagged with this game's id. Only upload it if you're sure it belongs to this game.":g_sl[i].where); else snprintf(ln,sizeof ln,"%s",g_sr[i].file); } if(!ln[0]) snprintf(ln,sizeof ln,"%s",g_sg.note); if(!g_toast[0]||now_sec()>=g_toast_until) text(&g_small,36,g_h-48-16,ln,g_w-72,DIM);
    copy_field(g_topicon,sizeof g_topicon,g_sg.slug); topbar(g_sname); (void)b;
    footer(g_stab==2?"A Restore this backup|ZL/ZR Switch list|B Back":g_spane==0?"A Upload to RomM|> Server list|ZL/ZR Switch list|Y Refresh|B Back":"A Download to this console|< Console list|ZL/ZR Switch list|Y Refresh|B Back"); draw_toast(); frame_end();
}
// Background work for the visible rows, one item per frame so the screen never stalls for long.
static void sv_idle(void){
    if(g_stab==2) return; for(int v=0;v<sv_vis();v++){ int i=sv_nth(0,g_sscr[g_stab][0]+v); if(i<0) break; if(!g_slx[i].done){ sv_hash_one(i); return; } if(!g_slx[i].tried){ g_slx[i].tried=1; if(g_sl[i].thumb[0]) g_slx[i].tex=tex_from_file(g_sl[i].thumb,&g_slx[i].tw,&g_slx[i].th); return; } }
    if(g_sonline) for(int v=0;v<sv_vis();v++){ int i=sv_nth(1,g_sscr[g_stab][1]+v); if(i<0) break; SvRemote*r=&g_sr[i]; if(!r->tried){ r->tried=1; if(r->shot[0]){ char t[300]; snprintf(t,sizeof t,"%s/shot",SV_TMP); mkdir(SV_TMP,0777); if(http_get_file(r->shot,t,0,NULL)>0) r->tex=tex_from_file(t,&r->tw,&r->th); return; } } }
}

// ---- dialogs and transfers ----
static int confirm(const char*title,const char*const*lines,int n,const char*warn,const char*yes){      // blocks; 1 = A
    char w[4][200]; int k=0; if(warn&&warn[0]) wrap_text(&g_small,warn,660,w,4,&k); float H=150+n*30+(k?k*25+18:0),x,y; padUpdate(g_pad);
    while(appletMainLoop()){ padUpdate(g_pad); u64 b=padGetButtonsDown(g_pad); if(b&HidNpadButton_A) return 1; if(b&HidNpadButton_B) return 0;
        dialog_begin(740,H,title,&x,&y); for(int i=0;i<n;i++) text(&g_small,x+30,y+88+i*30,lines[i],680,DIM); float yy=y+88+n*30+4; for(int i=0;i<k;i++) text(&g_small,x+30,yy+i*25,w[i],680,WARN);
        float bx=x+30,by=y+H-34; bx+=key_glyph(bx,by,"A")+8; text(&g_mid,bx,by+7,yes,0,ACC); bx+=text_w(&g_mid,yes)+34; bx+=key_glyph(bx,by,"B")+8; text(&g_mid,bx,by+7,"Cancel",0,DIM); frame_end(); }
    return 0;
}
static char g_xt[80],g_xn[256]; static double g_xnext=0;
static int xfer_cb(double done,double total){
    if(now_sec()<g_xnext&&done<total) return 1; g_xnext=now_sec()+0.05; if(!appletMainLoop()) return 0; padUpdate(g_pad); if(padGetButtonsDown(g_pad)&HidNpadButton_B) return 0;
    float x,y; dialog_begin(740,200,g_xt,&x,&y); text(&g_small,x+30,y+84,g_xn,680,DIM); bar_progress(x+30,y+106,680,14,total>0?done/total:0); char a[24],b[24],s[80]; human_size((long)done,a,sizeof a); human_size((long)total,b,sizeof b); snprintf(s,sizeof s,total>0?"%s of %s":"%s",a,b); text(&g_small,x+30,y+162,s,300,DIM); float k=x+600; k+=key_glyph(k,y+156,"B")+8; text(&g_small,k,y+162,"Cancel",0,DIM); frame_end(); return 1;
}
static void http_reason(int code,char*o,int n){ if(code==-2) snprintf(o,n,"Cancelled"); else if(code==-3) snprintf(o,n,"Couldn't read the file from the SD card"); else if(code<0) snprintf(o,n,"Lost the connection to the server"); else if(code==401||code==403) snprintf(o,n,"Your RomM login isn't allowed to upload (HTTP %d)",code); else if(code==413) snprintf(o,n,"The server says the file is too big (HTTP 413)"); else if(code==404) snprintf(o,n,"The server no longer has this game (HTTP 404)"); else snprintf(o,n,"The server refused it (HTTP %d) - see log.txt",code); }
// Uploads one local item. quiet = no dialogs. 1 uploaded, 2 the server already had it, 0 failed (why).
static int sv_send(SvGame*s,const SvLocal*l,int quiet,char*why,int wsz){
    char f[700],h[33]="",e1[800],e2[200],e3[64],p[1500]; why[0]=0; if(!sv_export(s,l,f,sizeof f,why,wsz)) return 0; sv_hash_file(f,h); if(same_hash(h,l->kind,1)) return 2;
    url_encode(l->tag,e2,sizeof e2); url_encode(l->slot,e3,sizeof e3); if(l->kind==SV_SAVE) snprintf(p,sizeof p,"/api/saves?rom_id=%d&emulator=%s&slot=%s",s->rom_id,e2,e3); else snprintf(p,sizeof p,"/api/states?rom_id=%d&emulator=%s",s->rom_id,e2); (void)e1;
    char shot[300]=""; if(l->kind==SV_STATE&&l->thumb[0]){ const char*x=strrchr(l->thumb,'.'); snprintf(shot,sizeof shot,"%s%s",l->upname,x?x:".png"); }
    snprintf(g_xt,sizeof g_xt,l->kind?"Uploading state":"Uploading save"); copy_field(g_xn,sizeof g_xn,l->upname); g_xnext=0;
    int c=http_post_files(p,l->kind?"stateFile":"saveFile",l->upname,f,"screenshotFile",shot,shot[0]?l->thumb:NULL,quiet?NULL:xfer_cb); if(c==200||c==201){ logline("uploaded %s (%s) to rom %d",l->upname,l->tag,s->rom_id); return 1; }
    http_reason(c,why,wsz); logline("upload of %s failed: %s",l->upname,why); return 0;
}
static void sv_do_upload(int i){
    SvLocal*l=&g_sl[i]; char why[200],m[260],l1[200],l2[200],sz[24],wh[40]; if(!g_sonline){ toast(g_serr[0]?g_serr:"The server isn't reachable"); return; } human_size(l->size,sz,sizeof sz); fmt_when(l->mtime,wh,sizeof wh);
    if(l->label[0]=='?'){ snprintf(l1,sizeof l1,"%s",l->label+2); snprintf(l2,sizeof l2,"To: %s",g_sname); const char*L[2]={l1,l2}; if(!confirm("Upload this save?",L,2,"It isn't tagged with this game's id. If it belongs to another game, it will be filed under the wrong one.","Upload")) return; }
    if(l->kind==SV_STATE) for(int j=0;j<g_nsr;j++) if(g_sr[j].kind==SV_STATE&&!strcmp(g_sr[j].file,l->upname)&&(!g_slx[i].hash[0]||strcasecmp(g_sr[j].hash,g_slx[i].hash))){ char w2[40]; fmt_when(g_sr[j].when,w2,sizeof w2); snprintf(l1,sizeof l1,"This console:  %s   %s   %s",l->label,sz,wh); snprintf(l2,sizeof l2,"Server:  uploaded %s",w2); const char*L[2]={l1,l2}; if(!confirm("Replace the state on the server?",L,2,"RomM keeps one copy per slot for this console, so the older one will be gone.","Replace it")) return; break; }
    int r=sv_send(&g_sg,l,0,why,sizeof why); if(r==1){ sv_refresh_remote(); snprintf(m,sizeof m,"%s uploaded",l->label[0]=='?'?l->label+2:l->label); toast(m); } else if(r==2) toast("The server already has this exact file"); else toast(why);
}
static int has_autostate(void){ for(int i=0;i<g_nsl;i++) if(g_sl[i].kind==SV_STATE&&g_sl[i].current&&(strstr(g_sl[i].label,"Auto")||strstr(g_sl[i].label,"Quick"))) return 1; return 0; }
// Shows what is about to be replaced. file: what it's called, when/size: the incoming copy.
static int sv_ask_replace(int kind,const char*file,const char*tag,long size,long long when,const char*from){
    char dst[700],why[256],l1[220],l2[260],a[24],b[24],w1[40],w2[40],warn[420]=""; int r=sv_target(&g_sg,kind,file,tag,dst,sizeof dst,why,sizeof why); if(!r){ toast(why); logline("restore refused: %s",why); return 0; } int hit=-1; for(int i=0;i<g_nsl&&hit<0;i++) if(g_sl[i].kind==kind&&!strcasecmp(g_sl[i].path,dst)&&g_sl[i].label[0]!='?') hit=i;
    human_size(size,a,sizeof a); fmt_when(when,w1,sizeof w1); snprintf(l1,sizeof l1,"%s:  %s   %s",from,w1,a); if(hit>=0){ human_size(g_sl[hit].size,b,sizeof b); fmt_when(g_sl[hit].mtime,w2,sizeof w2); snprintf(l2,sizeof l2,"This console:  %s   %s   (backed up first)",w2,b); } else snprintf(l2,sizeof l2,"This console:  nothing there yet"); char l3[260]; snprintf(l3,sizeof l3,"Goes to:  %s",dst+(strncmp(dst,"sdmc:",5)?0:5));
    if(r==2) snprintf(warn,sizeof warn,"%s",why); else if(kind==SV_SAVE&&hit>=0&&!g_sl[hit].key[0]&&size>0&&g_sl[hit].size>0&&size!=g_sl[hit].size&&g_sg.profile!=SP_MELONDS) snprintf(warn,sizeof warn,"The two saves are different sizes, so this one may come from another emulator.");
    if(kind==SV_SAVE&&has_autostate()){ size_t L=strlen(warn); snprintf(warn+L,sizeof(warn)-L,"%sThis game also has an auto state here. If the emulator resumes from it, reset the game to see this save.",L?" ":""); }
    const char*L[3]={l1,l2,l3}; return confirm(kind?"Put this state on the console?":"Put this save on the console?",L,3,warn,hit>=0?"Replace it":"Download"); }
static void sv_do_download(int i){
    SvRemote r=g_sr[i]; char p[500],t[300],msg[400]; if(!sv_ask_replace(r.kind,r.file,r.tag,r.size,r.when,"Server")) return; mkdir(BASE_DIR,0777); mkdir(SV_TMP,0777); snprintf(t,sizeof t,"%s/download.bin",SV_TMP);
    snprintf(g_xt,sizeof g_xt,r.kind?"Downloading state":"Downloading save"); copy_field(g_xn,sizeof g_xn,r.file); g_xnext=0; snprintf(p,sizeof p,"/api/%s/%d/content",r.kind?"states":"saves",r.id); long n=http_get_file(p,t,r.size,xfer_cb); if(n<-2&&r.dl[0]){ g_xnext=0; n=http_get_file(r.dl,t,r.size,xfer_cb); }      // older servers only have the file's own path
    if(n==-2){ toast("Cancelled. Nothing was changed."); return; } if(n<=0){ toast(n<-2?"The server couldn't send that file. Nothing was changed.":"The download broke off. Nothing was changed."); return; }
    char dst[700],why[256]; sv_target(&g_sg,r.kind,r.file,r.tag,dst,sizeof dst,why,sizeof why); int ok=sv_restore(&g_sg,r.kind,r.file,r.tag,t,msg,sizeof msg); logline("restore %s: %s",r.file,msg); if(ok&&r.kind==SV_STATE){ char th[720]; sv_thumb_target(&g_sg,dst,th,sizeof th); if(th[0]){ remove(th); if(r.shot[0]) http_get_file(r.shot,th,0,NULL); } }
    remove(t); sv_scan_local(); toast(msg);
}
static void sv_do_backup(int i){ SvBak b=g_sb[i]; char msg[400],t[300]; if(!sv_ask_replace(b.kind,b.name,g_sg.tag,b.size,b.when,"Backup")) return; mkdir(SV_TMP,0777); snprintf(t,sizeof t,"%s/restore.bin",SV_TMP); if(!sv_copy_file(b.path,t)){ toast("Couldn't read the backup"); return; }    // work on a copy: making room for a new backup may drop this one
    int ok=sv_restore(&g_sg,b.kind,b.name,g_sg.tag,t,msg,sizeof msg); (void)ok; logline("restore backup %s: %s",b.name,msg); remove(t); sv_scan_local(); toast(msg); }
static int saves_input(u64 k){                           // returns 0 when the user leaves
    if(k&HidNpadButton_B){ sv_free_tex(); g_nsr=0; return 0; }
    if(g_tap){ float x=28+34; if(g_tapy>=86&&g_tapy<134){ static const char*TN[3]={"Game saves","Save states","Backups"}; for(int i=0;i<3;i++){ float w=text_w(&g_mid,TN[i])+36; if(g_tapx>=x&&g_tapx<x+w) g_stab=i; x+=w+6; } g_tap=0; }
        else for(int p=0;p<2;p++){ float px,pw; sv_pane_box(p,&px,&pw); if(g_tapx>=px&&g_tapx<px+pw&&g_tapy>=SVR_Y&&g_tapy<SVR_Y+sv_vis()*SVR_H){ int v=g_sscr[g_stab][p]+(int)((g_tapy-SVR_Y)/SVR_H); if(sv_nth(p,v)>=0){ if(g_spane==p&&g_ssel[g_stab][p]==v) k|=HidNpadButton_A; g_spane=p; g_ssel[g_stab][p]=v; } g_tap=0; } } }
    if(k&HidNpadButton_ZR) g_stab=(g_stab+1)%3; if(k&HidNpadButton_ZL) g_stab=(g_stab+2)%3; if(g_stab==2) g_spane=0;
    if(k&(HidNpadButton_Left|HidNpadButton_StickLLeft)) g_spane=0; if(k&(HidNpadButton_Right|HidNpadButton_StickLRight)&&g_stab<2) g_spane=1;
    int n=sv_count(g_spane),*s=&g_ssel[g_stab][g_spane]; if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)&&*s<n-1) (*s)++; if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)&&*s>0) (*s)--; { int d=consume_drag(SVR_H); *s-=d; if(*s>n-1)*s=n-1; if(*s<0)*s=0; }
    if(k&HidNpadButton_Y){ sv_scan_local(); sv_refresh_remote(); toast(g_sonline?"Refreshed":g_serr); }
    if(k&HidNpadButton_A){ int i=sv_nth(g_spane,*s); if(i>=0){ g_under=draw_saves; if(g_stab==2) sv_do_backup(i); else if(g_spane==0) sv_do_upload(i); else sv_do_download(i); g_under=NULL; g_toast_until=now_sec()+6; } }
    return 1;
}

// ---- after playing: send the save of the game that was last started from here ----
#define LAST_PATH "sdmc:/switch/romm/lastgame.txt"
static void last_game_write(const Game*g){ if(!g_autosave){ remove(LAST_PATH); return; } FILE*f=fopen(LAST_PATH,"w"); if(!f) return; fprintf(f,"%d\t%s\t%s\t%s\n",g->id,g->slug,g->name,g->fsname); static SvLocal l[64]; SvGame s; sv_for_game(g,&s); int n=sv_scan(&s,l,64); for(int i=0;i<n;i++) if(l[i].kind==SV_SAVE&&l[i].current&&l[i].label[0]!='?'){ char p[700],e[200],h[33]; if(sv_export(&s,&l[i],p,sizeof p,e,sizeof e)&&sv_hash_file(p,h)) fprintf(f,"%s\n",h); } fclose(f); }
static void last_game_check(void){                       // at start-up; only ever adds a version on the server
    if(!g_autosave) return; FILE*f=fopen(LAST_PATH,"r"); if(!f) return; char ln[700],was[32][33]; int nw=0; static Game g; memset(&g,0,sizeof g); if(fgets(ln,sizeof ln,f)){ ln[strcspn(ln,"\r\n")]=0; char*a=strchr(ln,'\t'),*b=a?strchr(a+1,'\t'):NULL,*c=b?strchr(b+1,'\t'):NULL; if(c){ *a=*b=*c=0; g.id=atoi(ln); copy_field(g.slug,sizeof g.slug,a+1); copy_field(g.name,sizeof g.name,b+1); copy_field(g.fsname,sizeof g.fsname,c+1); } } while(nw<32&&fgets(ln,sizeof ln,f)){ ln[strcspn(ln,"\r\n")]=0; copy_field(was[nw++],33,ln); } fclose(f); if(g.id<=0){ remove(LAST_PATH); return; }
    static SvLocal l[64]; SvGame s; sv_for_game(&g,&s); int n=sv_scan(&s,l,64),sent=0,bad=0; char why[200]=""; for(int i=0;i<n;i++){ if(l[i].kind!=SV_SAVE||!l[i].current||l[i].label[0]=='?') continue; char p[700],h[33]; if(!sv_export(&s,&l[i],p,sizeof p,why,sizeof why)||!sv_hash_file(p,h)){ bad=1; continue; } int same=0; for(int j=0;j<nw;j++) if(!strcmp(was[j],h)) same=1; if(same) continue;
        if(!sent&&!bad){ g_sg=s; frame_begin(); topbar(""); snprintf(ln,sizeof ln,"Backing up your %.80s save to RomM...",g.name); text(&g_font,g_w*0.5f-text_w(&g_font,ln)*0.5f,g_h*0.5f,ln,0,TXT); frame_end(); g_nsr=0; if(!sv_list_remote(g.id,0)){ copy_field(why,sizeof why,g_serr); bad=1; break; } } int r=sv_send(&s,&l[i],1,why,sizeof why); if(r) sent++; else bad=1; }
    g_nsr=0; if(bad){ snprintf(ln,sizeof ln,"Couldn't back up your %.60s save: %s",g.name,why); toast(ln); logline("%s",ln); return; }      // keep the note, so it tries again next time
    remove(LAST_PATH); if(sent){ snprintf(ln,sizeof ln,"Your %.80s save is backed up to RomM",g.name); toast(ln); logline("%s",ln); }
}

// Chain-load the game's emulator with its ROM.
static void launch_game(const Game*g){
    if(uz_on(g->id)){ toast("Still unzipping this game. You can play it when that's done"); return; }
    char rom[700]; if(!game_local_path(g,rom,sizeof(rom))){ toast("Download the game first"); return; }
    if(!envHasNextLoad()){ toast("Can't chain-load here - launch from hbmenu"); return; }
    int emu=emu_for_game(g);
    const char*nro=NULL;
    if(emu!=0){                                     // SW2PS2 / PPSSPP: use the configured .nro
        const char*e=emu_nro(emu);
        if(e[0]){ struct stat st; if(stat(e,&st)==0) nro=e; }
        if(!nro){ char m[120]; snprintf(m,sizeof(m),"Set the %s .nro in settings",emu_name(emu)); toast(m); return; }
    } else {                                        // RetroArch: configured path, else auto-detect
        nro=ra_find_nro();
        if(!nro){ toast("RetroArch .nro not found - set it in settings"); return; }
    }
    // Boot straight into the game: argv[0] = emulator .nro (so its resources resolve),
    // argv[1] = the ROM path. The per-emulator "Launch into: menu" toggle keeps the old
    // behaviour (open the emulator with no content) for anyone who wants it.
    char romarg[700]; copy_field(romarg,sizeof(romarg),rom);
    int is_ra = (emu==0);
    if(!is_ra){ const char*e=emu_nro(emu); const char*b=strrchr(e,'/'); b=b?b+1:e;
                if(!strncasecmp(b,"retroarch",9)) is_ra=1; }   // a custom emulator pointed at RetroArch
    if(is_ra && !strncmp(romarg,"sdmc:",5)) memmove(romarg,romarg+5,strlen(romarg+5)+1);  // RA content form carries no sdmc: prefix
    static char args[1500];
    const char *loadnro = nro;
    if(emu_menu(emu)) snprintf(args,sizeof(args),"\"%s\"",nro);     // menu-only: no content arg
    else if(is_ra){
        // RetroArch "cores" are whole NROs with one core statically linked; the frontend NRO is
        // only a launcher. Chain-load the core NRO itself, picked from the ROM's platform folder.
        // The core comes from the game's system (sv_core_for_slug); the folder it sits in is the fallback.
        char coreslot[400]=""; const char*core=sv_core_for_slug(g->slug);
        if(!core){ const char*sl=strrchr(romarg,'/'); if(sl){ const char*se=sl; while(se>romarg&&se[-1]!='/') se--; char sys[48]; snprintf(sys,sizeof sys,"%.*s",(int)(sl-se),se); core=sv_core_for_slug(sys); } }
        SvGame sg; sv_for_game(g,&sg); const char*croot=sg.root[0]?sg.root:"sdmc:/retroarch";      // where this RetroArch keeps cores/
        if(core) snprintf(coreslot,sizeof(coreslot),"%s/cores/%s_libretro_libnx.nro",croot,core);
        struct stat cst;
        if(!coreslot[0] || stat(coreslot,&cst)!=0){   // no core for this system, or not installed: open the frontend menu
            snprintf(args,sizeof(args),"\"%s\"",nro); loadnro=nro;
            logline("RA core %s missing for \"%s\" - opening RetroArch's menu instead",coreslot[0]?coreslot:"(none)",g->slug);
        } else {
            // argv[0] is skipped by RA (optind=1); argv[1] must be the content, with no options before it.
            snprintf(args,sizeof(args),"\"%s\" \"%s\"",coreslot,romarg);
            loadnro = coreslot;
        }
    }
    else {
        const char*b=strrchr(nro,'/'); b=b?b+1:nro;    // emulator .nro basename, for per-emulator boot quirks
        if(!strncasecmp(b,"sw2ps2",6)){
            // SW2PS2 ignores argv; on startup it boots whatever its launch.json names
            // ({"dir","name"} with dir/name an existing file). Write that, then open the nro.
            char dpart[700]; copy_field(dpart,sizeof(dpart),rom);
            char*sl=strrchr(dpart,'/'); const char*npart=rom;
            if(sl){ *sl=0; npart=sl+1; }
            // FAT names can't contain " or \, so no JSON escaping is needed.
            char js[1500]; int jn=snprintf(js,sizeof(js),"{\"dir\":\"%s\",\"name\":\"%s\"}",dpart,npart);
            mkdir("sdmc:/switch/sw2ps2",0777);
            FILE*jf=fopen("sdmc:/switch/sw2ps2/launch.json","wb");
            if(jf){ fwrite(js,1,(size_t)jn,jf); fclose(jf); logline("SW2PS2 launch.json -> dir=%s name=%s",dpart,npart); }
            else logline("SW2PS2: couldn't write launch.json - will open to the menu");
            snprintf(args,sizeof(args),"\"%s\"",nro);
        } else if(!strncasecmp(b,"n-launcher",10) || !strncasecmp(b,"nlauncher",9)){
            // N-launcher has no public way to boot one title directly, so open its list.
            snprintf(args,sizeof(args),"\"%s\"",nro);
            logline("N-launcher: opening its menu (direct boot not supported)");
        } else {
            snprintf(args,sizeof(args),"\"%s\" \"%s\"",nro,romarg);   // PPSSPP, Dolphin, melonDS: accept argv[1]
        }
    }
    last_game_write(g);
    envSetNextLoad(loadnro,args);
    logline("opening args=%s (emu=%s); ROM present at %s",args,emu_name(emu),rom);
    g_launch=1;   // breaks the main loop; the emulator loads when romM2NX exits
}

// ---- self-update over HTTPS (libcurl) --------------------------------------
// A small modal drawn live while the new .nro downloads (fed by the curl progress hook).
static void draw_update_modal(void){
    frame_begin(); topbar("Updating romM2NX");
    float bw=760, bh=240, bx=(g_w-bw)*0.5f, by=(g_h-bh)*0.5f;
    panel(bx,by,bw,bh);
    text(&g_font,bx+30,by+54,"Downloading update...",bw-60,TXT);
    float px=bx+30, py=by+96, pw=bw-60, ph=28;
    double frac = g_upd_total>0 ? g_upd_now/g_upd_total : 0; if(frac<0)frac=0; if(frac>1)frac=1;
    bar_progress(px,py,pw,ph,frac);
    char line[96];
    if(g_upd_total>0) snprintf(line,sizeof(line),"%.1f / %.1f MB   (%d%%)",g_upd_now/1048576.0,g_upd_total/1048576.0,(int)(frac*100));
    else              snprintf(line,sizeof(line),"%.1f MB",g_upd_now/1048576.0);
    text(&g_small,px,py+ph+30,line,pw,TXT_R,TXT_G,TXT_B,1.0f);
    text(&g_small,bx+30,by+bh-22,"Keep romM2NX open until this finishes.",bw-60,DIM_R,DIM_G,DIM_B,1.0f);
    frame_end();
}
// curl progress hook: stash byte counts and paint a frame so the bar moves during the transfer.
static int upd_progress(void*p,curl_off_t dltotal,curl_off_t dlnow,curl_off_t ultotal,curl_off_t ulnow){
    (void)p;(void)ultotal;(void)ulnow;
    g_upd_total=(double)dltotal; g_upd_now=(double)dlnow;
    draw_update_modal();
    return 0;
}
// Downloads a URL to a file, following redirects (GitHub asset URLs 302 to a CDN).
// NOTE: TLS peer verification is disabled for now (no CA bundle on the console); this
// is a known limitation to harden later, acceptable for fetching a public release.
static int https_to_file(const char*url,const char*path,int progress){
    FILE*f=fopen(path,"wb"); if(!f) return 0;
    CURL*c=curl_easy_init(); if(!c){ fclose(f); return 0; }
    curl_easy_setopt(c,CURLOPT_URL,url);
    curl_easy_setopt(c,CURLOPT_WRITEDATA,f);             // default writer = fwrite to this FILE
    curl_easy_setopt(c,CURLOPT_FOLLOWLOCATION,1L);
    curl_easy_setopt(c,CURLOPT_SSL_VERIFYPEER,0L);
    curl_easy_setopt(c,CURLOPT_SSL_VERIFYHOST,0L);
    curl_easy_setopt(c,CURLOPT_USERAGENT,"romM2NX");     // GitHub requires a User-Agent
    curl_easy_setopt(c,CURLOPT_CONNECTTIMEOUT,15L);
    curl_easy_setopt(c,CURLOPT_NOSIGNAL,1L);
    if(progress){ curl_easy_setopt(c,CURLOPT_NOPROGRESS,0L);
                  curl_easy_setopt(c,CURLOPT_XFERINFOFUNCTION,upd_progress);
                  curl_easy_setopt(c,CURLOPT_XFERINFODATA,NULL); }
    CURLcode r=curl_easy_perform(c);
    long code=0; curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&code);
    curl_easy_cleanup(c); fclose(f);
    if(r!=CURLE_OK){ logline("https %s: curl error %d",url,(int)r); return 0; }
    if(code && code!=200 && code!=206){ logline("https %s: HTTP %ld",url,code); return 0; }
    return 1;
}
// Semantic version order: 2.0.0-beta.1 < 2.0.0-beta.2 < 2.0.0 < 2.0.1. Old two-part tags (1.06) work too.
static int ver_cmp(const char*a,const char*b){
    if(*a=='v'||*a=='V')a++; if(*b=='v'||*b=='V')b++;
    for(int i=0;i<3;i++){ long x=0,y=0; while(isdigit((unsigned char)*a)) x=x*10+(*a++-'0'); while(isdigit((unsigned char)*b)) y=y*10+(*b++-'0'); if(x!=y) return x<y?-1:1; if(*a=='.')a++; if(*b=='.')b++; }
    if(!*a||!*b) return *a?-1:*b?1:0;                    // a pre-release comes before the release itself
    while(*a&&*b){ if(isdigit((unsigned char)*a)&&isdigit((unsigned char)*b)){ long x=strtol(a,(char**)&a,10),y=strtol(b,(char**)&b,10); if(x!=y) return x<y?-1:1; } else { if(*a!=*b) return *a<*b?-1:1; a++; b++; } }
    return *a?1:*b?-1:0;
}
// Ask GitHub for the newest release; fill g_upd_tag / g_upd_url and set g_upd_state.
// Stable channel uses /releases/latest (GitHub skips pre-releases there). Beta channel pulls
// the full /releases list and takes the highest version, so pre-releases are included.
static void check_update(void){
    char jp[256]; snprintf(jp,sizeof(jp),"%s/update.json",BASE_DIR);
    if(!https_to_file(g_beta?GH_LIST:GH_LATEST,jp,0)){ g_upd_state=3; copy_field(g_result,sizeof(g_result),"Update check failed - no network or GitHub unreachable"); return; }
    long len=0; char*body=NULL; FILE*f=fopen(jp,"rb");
    if(f){ fseek(f,0,SEEK_END); len=ftell(f); fseek(f,0,SEEK_SET); if(len>0&&len<2000000){ body=malloc(len+1); if(body){ if(fread(body,1,len,f)!=(size_t)len){ free(body); body=NULL; } else body[len]=0; } } fclose(f); }
    if(!body){ g_upd_state=3; copy_field(g_result,sizeof(g_result),"Update check failed - couldn't read response"); return; }
    cJSON*root=cJSON_Parse(body); free(body);
    if(!root){ g_upd_state=3; copy_field(g_result,sizeof(g_result),"Update check failed - bad response"); return; }
    // Beta: the response is an array of releases. Take the highest version that has an .nro, whatever order GitHub lists them in.
    cJSON*rel=NULL; if(!cJSON_IsArray(root)) rel=root; else { cJSON*r=NULL; const char*best=NULL; cJSON_ArrayForEach(r,root){ cJSON*t=cJSON_GetObjectItem(r,"tag_name"),*as=cJSON_GetObjectItem(r,"assets"),*x=NULL; int nro=0; if(!cJSON_IsString(t)||cJSON_IsTrue(cJSON_GetObjectItem(r,"draft"))) continue;
        if(cJSON_IsArray(as)) cJSON_ArrayForEach(x,as){ cJSON*n=cJSON_GetObjectItem(x,"name"); if(cJSON_IsString(n)&&strlen(n->valuestring)>4&&!strcasecmp(n->valuestring+strlen(n->valuestring)-4,".nro")) nro=1; } if(nro&&(!best||ver_cmp(t->valuestring,best)>0)){ best=t->valuestring; rel=r; } } }
    if(!rel){ g_upd_state=3; copy_field(g_result,sizeof(g_result),g_beta?"No beta releases published yet":"Update check failed - no release found"); cJSON_Delete(root); return; }
    cJSON*jt=cJSON_GetObjectItem(rel,"tag_name");
    const char*tag=cJSON_IsString(jt)?jt->valuestring:"";
    g_upd_url[0]=0;
    cJSON*assets=cJSON_GetObjectItem(rel,"assets"),*a=NULL;
    if(cJSON_IsArray(assets)) cJSON_ArrayForEach(a,assets){
        cJSON*jn=cJSON_GetObjectItem(a,"name"),*ju=cJSON_GetObjectItem(a,"browser_download_url");
        if(cJSON_IsString(jn)&&cJSON_IsString(ju)){ const char*nm=jn->valuestring; size_t L=strlen(nm);
            if(L>4 && !strcasecmp(nm+L-4,".nro")){ copy_field(g_upd_url,sizeof(g_upd_url),ju->valuestring); } }
    }
    copy_field(g_upd_tag,sizeof(g_upd_tag),tag);
    const char*ch = g_beta?"beta":"stable";
    if(!tag[0]){ g_upd_state=3; copy_field(g_result,sizeof(g_result),"Update check failed - no release found"); }
    else if(ver_cmp(tag,ROMM_VER)<=0){ g_upd_state=1; snprintf(g_result,sizeof(g_result),"Up to date (v%s, %s channel)",ROMM_VER,ch); }   // never "update" to an older version
    else if(!g_upd_url[0]){ g_upd_state=3; snprintf(g_result,sizeof(g_result),"%s is out, but it has no .nro asset yet",tag); }
    else { g_upd_state=2; snprintf(g_result,sizeof(g_result),"Update %s is available (%s)",tag,ch); }
    cJSON_Delete(root);
}
// Step 1: download the new .nro beside the running one (progress window shown live).
// Leaves the current app untouched; the swap happens only once the user confirms the restart.
static void do_update(void){
    if(g_upd_state!=2 || !g_upd_url[0]) return;
    if(!g_self_nro[0]){ g_upd_state=3; copy_field(g_result,sizeof(g_result),"Can't self-update: launch path unknown. Download manually from GitHub."); return; }
    g_upd_state=4; g_upd_now=g_upd_total=0;
    snprintf(g_upd_tmp,sizeof(g_upd_tmp),"%s.new",g_self_nro);
    if(!https_to_file(g_upd_url,g_upd_tmp,1)){ remove(g_upd_tmp); g_upd_tmp[0]=0; g_upd_state=3; copy_field(g_result,sizeof(g_result),"Update download failed - left current version in place"); return; }
    struct stat st; if(stat(g_upd_tmp,&st)!=0 || st.st_size<65536){ remove(g_upd_tmp); g_upd_tmp[0]=0; g_upd_state=3; copy_field(g_result,sizeof(g_result),"Update file looks too small - aborted"); return; }
    g_upd_state=6;   // downloaded; wait for the restart prompt
}
// The "update ready" prompt shown after the download finishes.
static void draw_update_done_modal(void){
    frame_begin(); topbar("Update ready");
    float bw=760, bh=240, bx=(g_w-bw)*0.5f, by=(g_h-bh)*0.5f;
    panel(bx,by,bw,bh);
    char l[96]; snprintf(l,sizeof(l),"Update %s downloaded.",g_upd_tag[0]?g_upd_tag:"");
    text(&g_font,bx+30,by+58,l,bw-60,TXT);
    text(&g_small,bx+30,by+100,"romM2NX will close and reopen on the new version.",bw-60,TXT_R,TXT_G,TXT_B,1.0f);
    { float kx=bx+30,ky=by+bh-40; kx+=key_glyph(kx,ky,"A")+8; text(&g_mid,kx,ky+7,"Restart now",0,ACC); kx+=text_w(&g_mid,"Restart now")+30; kx+=key_glyph(kx,ky,"B")+8; text(&g_mid,kx,ky+7,"Later",0,DIM); }
    frame_end();
}
// Step 2: swap the downloaded .nro in and relaunch into it (called when the user picks "Restart now").
static void apply_update_and_restart(void){
    remove(g_self_nro);
    if(rename(g_upd_tmp,g_self_nro)!=0){ g_upd_state=3; snprintf(g_result,sizeof(g_result),"Couldn't replace the app file (errno %d)",errno); return; }
    g_upd_tmp[0]=0;
    logline("updated to %s at %s",g_upd_tag,g_self_nro);
    if(envHasNextLoad()){ static char a[600]; snprintf(a,sizeof(a),"\"%s\"",g_self_nro); envSetNextLoad(g_self_nro,a); g_launch=1; g_upd_state=5; }
    else { g_upd_state=5; snprintf(g_result,sizeof(g_result),"Updated to %s - please relaunch romM2NX",g_upd_tag); }
}
// Delete a game's downloaded ROM from the SD card (two-press confirm from the detail screen).
static double g_del_confirm_until=0;
// Downloads-tab Minus delete: same two-press confirm, remembering which row was armed.
static double g_dlf_confirm_until=0;
static int    g_dlf_confirm_idx=-1;
static void delete_game(const Game*g){
    if(uz_on(g->id)){ toast("This game is being unzipped. Stop that first"); return; }
    char rom[700]; if(!game_local_path(g,rom,sizeof(rom))){ toast("Nothing to delete - not downloaded"); return; }
    if(remove(rom)==0){ char m[260]; const char*bn=strrchr(rom,'/'); bn=bn?bn+1:rom; snprintf(m,sizeof(m),"Deleted: %s",bn); toast(m); logline("deleted %s",rom); inst_drop_path(rom); }
    else { toast("Couldn't delete the file"); logline("delete failed %s: %s",rom,strerror(errno)); }
    scan_downloads(); refresh_installed();
}

static double now_sec(void){ struct timeval tv; gettimeofday(&tv,NULL); return (double)tv.tv_sec + tv.tv_usec/1e6; }

static void miss_done(int id);               // one less in Missing downloads
static void uz_pump(int leaving);
// Called each frame on the main thread: refresh the speed readout and, once the
// background threads report done, join them and finalize the download.
static void pump_download(void){
    if(!g_dl.active) return;
    // Speed readout = average over the last ~4 s (8 samples, 0.5 s apart). Wi-Fi delivers
    // data in bursts, so a 0.5 s snapshot swings wildly; a 4 s window shows the real rate.
    static double st[8]; static long sb[8]; static int sn=0, sh=0;
    double t=now_sec(); long d=g_dl.done;
    if(g_dl.rate_last_t==0){ st[0]=t; sb[0]=d; sh=1; sn=1; g_dl.rate=0; g_dl.rate_last_t=t; g_dl.rate_last_bytes=d; }
    else if(t-g_dl.rate_last_t>=0.5){
        st[sh]=t; sb[sh]=d; sh=(sh+1)%8; if(sn<8)sn++;
        int old=(sn<8)?0:sh;                       // oldest sample in the ring
        double span=t-st[old];
        if(span>0.01) g_dl.rate=(float)((double)(d-sb[old])/span);
        g_dl.rate_last_t=t; g_dl.rate_last_bytes=d;
    }
    if(!__atomic_load_n(&g_fin,__ATOMIC_ACQUIRE)) return;    // workers still transferring
    if(g_wkrun){ for(int i=0;i<g_nwk;i++){ threadWaitForExit(&g_wkth[i]); threadClose(&g_wkth[i]); } g_wkrun=0; }
    if(g_wfd>=0){ close(g_wfd); g_wfd=-1; }
    g_dl.active=0;
    double el=now_sec()-g_dl_start; if(el<0.001)el=0.001;
    double tw=0; int rt=0; for(int i=0;i<g_nwk;i++){ tw+=g_wk[i].t_write; rt+=g_wk[i].retries; }
    logline("transfer: %.1f MB in %.1fs = %.2f MB/s avg (%d workers, %ld chunks, %d retries) | SD lock busy %.0f%% of the time",
            g_dl.done/1048576.0, el, (g_dl.done/1048576.0)/el, g_nwk, g_nchunks, rt, 100.0*tw/el);
    if(g_seg_err || (g_dl.total>0 && g_written != g_dl.total)){   // more than the file has: a part was written twice
        g_dl.state=3;
        logline("download INCOMPLETE: %s (%ld received, %ld written, of %ld bytes) - delete and re-download",g_dl.name,g_dl.done,g_written,g_dl.total);
    } else {
        g_dl.state=2;
        logline("download done: %s (%ld of %ld bytes written)",g_dl.name,g_written,g_dl.total);
        char finalpath[700]="";
        // The file was written as <fname>.part; rename to the real name only now, so its
        // presence means "complete". An interrupted download leaves the .part, which
        // refresh_installed() and the missing scan then correctly ignore.
        { char part[700],fin2[700];
          snprintf(part,sizeof(part),"%s/%s/%s.part",g_dl_base,g_dl.folder,g_dl.fname);
          snprintf(fin2,sizeof(fin2),"%s/%s/%s",g_dl_base,g_dl.folder,g_dl.fname);
          remove(fin2); if(rename(part,fin2)!=0) logline("rename failed for %s (errno %d)",g_dl.fname,errno);
          copy_field(finalpath,sizeof(finalpath),fin2); }
        g_ud.on=1; g_ud.id=g_dl.id; copy_field(g_ud.slug,sizeof g_ud.slug,g_dl.slug); copy_field(g_ud.name,sizeof g_ud.name,g_dl.name); copy_field(g_ud.path,sizeof g_ud.path,finalpath);      // uz_pump() unzips it if that is wanted, and puts it away
        uz_pump(0); return;
    }
    scan_downloads(); dc_clear(); rebuild_view();
}
// The playlist of the folder a game is in.
static void write_list_of(const char*path,const char*slug){ char f[256]; size_t n=strlen(g_dl_base); const char*sl=strrchr(path,'/'); if(!strncasecmp(path,g_dl_base,n)&&path[n]=='/'&&sl>path+n+1) snprintf(f,sizeof f,"%.*s",(int)(sl-(path+n+1)),path+n+1); else folder_name(slug,f,sizeof f); write_playlist(f); }
// A finished download, unzipped or not: playlist, the emulator's games folder, and the list of what is here.
static void dl_finish(int id,const char*slug,const char*name,const char*path){
    char finalpath[700]; copy_field(finalpath,sizeof finalpath,path); const char*fname=strrchr(path,'/'); fname=fname?fname+1:path;
    write_list_of(path,slug);
    // PPSSPP can't point elsewhere for ISOs, so move a finished PSP disc image into its
    // Games folder: if the routed emulator has one set, move the finished file into it
    // (any type - .iso/.cso for PPSSPP, .nup for a Switch 2 launcher, etc.).
    { int me=emu_for_slug(slug);
      if(me>=1){
        const char*gd=emu_games(me);
        if(gd[0]){
            char dst[700]; snprintf(dst,sizeof(dst),"%s/%s",gd,fname);
            if(strcmp(path,dst)!=0){
                mkdir(gd,0777);
                remove(dst);                 // clear any stale copy so rename can't fail with EEXIST (errno 17)
                if(rename(path,dst)==0){ logline("moved %s -> %s",fname,gd); copy_field(finalpath,sizeof(finalpath),dst); }
                else logline("move failed for %s (errno %d) - left in downloads",fname,errno);
            }
        } else logline("move skipped (%s): no games folder set",emu_name(me));
      } }
    miss_done(id);
    inst_set(id,slug,name,finalpath);   // remember id->slug/name/path: reliable detection + offline library
    for(int i=0;i<g_ngames;i++) if(g_games[i].id==id) g_games[i].installed=1;     // update its badge + any installed filter
    scan_downloads(); dc_clear(); rebuild_view();
}

// ---- unzipping -------------------------------------------------------------
// <game>.zip becomes <game>.iso (or whatever is inside) next to it. The new file is a .part until all of it is
// written and its checksum matches, and only then is the archive deleted. Anything that goes wrong leaves the archive as it was.
#define UZ_MARK "sdmc:/switch/romm/unzipping.txt"      // the unfinished file, in case the console goes off in the middle
static long sd_free_bytes(void);
static void uz_thread(void*a){ (void)a; int ok=unp_run(g_uz.src,&g_uz.u,g_uz.fd,&g_uz.done,&g_uz.stop,g_uz.why,sizeof g_uz.why); if(close(g_uz.fd)!=0&&ok){ ok=0; snprintf(g_uz.why,sizeof g_uz.why,"The SD card couldn't be written to"); } g_uz.ok=ok; __atomic_store_n(&g_uz.fin,1,__ATOMIC_RELEASE); }
static void uz_room(long long size,char*o,int n){ char a[24],b[24]; long fr=sd_free_bytes(); human_size((long)size+64000000,a,sizeof a); human_size(fr,b,sizeof b); snprintf(o,n,"Unzipping needs %s of free space and there is %s",a,b); }
static int uz_fits(long long size){ long fr=sd_free_bytes(); return fr<0||(double)fr>=(double)size+64e6; }
// 1 = started. 0 = why says what's wrong. inner: keep the name the game has in the archive.
static int uz_start(int id,const char*slug,const char*name,const char*src,const UnpInfo*u,int by_hand,int inner,char*why,int wn){
    if(g_uz.st){ snprintf(why,wn,"Another game is being unzipped. Try again in a moment"); return 0; } const char*sl=strrchr(src,'/'); if(!sl){ snprintf(why,wn,"Its folder can't be found"); return 0; } struct stat st;
    char base[256]; if(inner){ copy_field(base,sizeof base,u->inner); fat_safe_name(base); } else copy_field(base,sizeof base,sl+1); char*dot=strrchr(base,'.'); if(dot&&dot!=base) *dot=0; char ext[16]; copy_field(ext,sizeof ext,u->ext);
    snprintf(g_uz.dst,sizeof g_uz.dst,"%.*s/%s.%s",(int)(sl-src),src,base,ext); snprintf(g_uz.tmp,sizeof g_uz.tmp,"%s.part",g_uz.dst);
    if(stat(g_uz.dst,&st)==0){ snprintf(why,wn,"%.120s is already there",strrchr(g_uz.dst,'/')+1); return 0; } if(!uz_fits(u->size)){ uz_room(u->size,why,wn); return 0; }
    { FILE*f=fopen(UZ_MARK,"w"); if(f){ fprintf(f,"%s\n",g_uz.tmp); fclose(f); } }
    g_uz.fd=open(g_uz.tmp,O_WRONLY|O_CREAT|O_TRUNC,0777); if(g_uz.fd<0){ snprintf(why,wn,"The SD card couldn't be written to (%s)",strerror(errno)); remove(UZ_MARK); return 0; }
    if(ftruncate(g_uz.fd,(off_t)u->size)!=0&&u->size>0xFFFFFFFFLL){ close(g_uz.fd); remove(g_uz.tmp); remove(UZ_MARK); snprintf(why,wn,"The SD card can't hold files over 4 GB (FAT32)"); return 0; }      // takes the room now
    g_uz.id=id; g_uz.by_hand=by_hand; copy_field(g_uz.slug,sizeof g_uz.slug,slug); copy_field(g_uz.name,sizeof g_uz.name,name); copy_field(g_uz.src,sizeof g_uz.src,src); g_uz.u=*u; g_uz.done=0; g_uz.stop=g_uz.fin=g_uz.ok=0; g_uz.why[0]=0; g_uz.t0=now_sec(); g_uc.id=0; if(!g_dl.active) g_dl.state=0;
    if(R_FAILED(threadCreate(&g_uz.th,uz_thread,NULL,NULL,0x80000,0x2D,2))&&R_FAILED(threadCreate(&g_uz.th,uz_thread,NULL,NULL,0x80000,0x2D,-2))){ close(g_uz.fd); remove(g_uz.tmp); remove(UZ_MARK); snprintf(why,wn,"Not enough memory"); return 0; }
    threadStart(&g_uz.th); g_uz.st=1; logline("unzip: %s (%s inside, %lld bytes)",src,u->inner,u->size); return 1; }
static int uz_busy_file(const char*p){ return (g_uz.st&&(!strcasecmp(p,g_uz.src)||!strcasecmp(p,g_uz.tmp)))||(g_ud.on&&!strcasecmp(p,g_ud.path)); }
static const char* arc_ext(const char*path){ const char*x=strrchr(path,'.'); return x?x:""; }
// Once a frame: puts away what is done and starts on what just arrived. leaving: the app is closing, start nothing.
static void uz_pump(int leaving){
    if(g_uz.st&&__atomic_load_n(&g_uz.fin,__ATOMIC_ACQUIRE)){
        threadWaitForExit(&g_uz.th); threadClose(&g_uz.th); g_uz.st=0; g_uz.last=1; g_uc.id=0; g_sum_id=-1; int ok=g_uz.ok; double el=now_sec()-g_uz.t0; char m[400]; const char*x=arc_ext(g_uz.src);
        if(ok&&rename(g_uz.tmp,g_uz.dst)!=0){ ok=0; snprintf(g_uz.why,sizeof g_uz.why,"The SD card couldn't be written to (%s)",strerror(errno)); }
        if(ok){ logline("unzip: done, %s, %lld bytes in %.1fs = %.1f MB/s",strrchr(g_uz.dst,'/')+1,g_uz.u.size,el,g_uz.u.size/1048576.0/(el>0.001?el:0.001)); if(remove(g_uz.src)!=0) logline("unzip: couldn't delete %s: %s",g_uz.src,strerror(errno)); }
        else { remove(g_uz.tmp); logline("unzip: %s kept as it is: %s",g_uz.src,g_uz.why); }
        remove(UZ_MARK);
        if(!g_uz.by_hand) dl_finish(g_uz.id,g_uz.slug,g_uz.name,ok?g_uz.dst:g_uz.src);
        else { if(ok){ inst_set(g_uz.id,g_uz.slug,g_uz.name,g_uz.dst); write_list_of(g_uz.dst,g_uz.slug); } scan_downloads(); refresh_installed(); }
        if(ok) snprintf(m,sizeof m,"%.120s is unzipped",g_uz.name); else if(g_uz.stop) snprintf(m,sizeof m,"Stopped. %.100s stays a %s",g_uz.name,x); else snprintf(m,sizeof m,"%.80s stays a %s. %.200s",g_uz.name,x,g_uz.why);
        if(!leaving&&(g_uz.by_hand||!ok)) toast(m); }
    if(g_ud.on&&!g_uz.st){ char why[200]=""; int going=0; UnpInfo u;
        const char*x=arc_ext(g_ud.path); int arc=!strcasecmp(x,".zip")||!strcasecmp(x,".7z")||!strcasecmp(x,".rar"); if(arc&&!csv_has(g_unzip,g_ud.slug)) logline("unzip: automatic is off for \"%s\"",g_ud.slug);
        if(!leaving&&arc&&csv_has(g_unzip,g_ud.slug)&&!uz_arcade(g_ud.slug)){
            if(!unp_look(g_ud.path,&u)) logline("unzip: %s left as it is: %s%s",g_ud.path,u.why,u.head);      // several files, a disc set and so on: that's fine, nothing to say
            else if(!(going=uz_start(g_ud.id,g_ud.slug,g_ud.name,g_ud.path,&u,0,0,why,sizeof why))){ char m[400]; snprintf(m,sizeof m,"%.80s stays a %s. %s",g_ud.name,arc_ext(g_ud.path),why); toast(m); logline("unzip: %s",m); } }
        g_ud.on=0; if(!going) dl_finish(g_ud.id,g_ud.slug,g_ud.name,g_ud.path); } }
static void uz_quit(void){ if(g_uz.st){ g_uz.stop=1; while(!__atomic_load_n(&g_uz.fin,__ATOMIC_ACQUIRE)) svcSleepThread(5000000LL); } uz_pump(1); }      // leaving: stop, and keep the archive
static void uz_cleanup(void){                             // at start-up: a half-written game from when the console went off
    FILE*f=fopen(UZ_MARK,"r"); if(!f) return; char p[760]=""; if(fgets(p,sizeof p,f)) p[strcspn(p,"\r\n")]=0; fclose(f); if(is_part(p)&&remove(p)==0) logline("unzip: removed unfinished %s",p); remove(UZ_MARK); }
static int uz_can(const Game*g,const char*path){
    int same=g_uc.id==g->id&&!strcmp(g_uc.path,path); if(same&&(g_uc.ok||!g_uc.arc||g_uc.u.type||now_sec()<g_uc.t)) return g_uc.ok;      // a file that couldn't be read is looked at again
    g_uc.id=g->id; copy_field(g_uc.path,sizeof g_uc.path,path); memset(&g_uc.u,0,sizeof g_uc.u); g_uc.note[0]=0; g_uc.t=now_sec()+3; const char*x=arc_ext(path); g_uc.arc=!strcasecmp(x,".zip")||!strcasecmp(x,".7z")||!strcasecmp(x,".rar"); g_uc.ok=0; if(!g_uc.arc) return 0;
    if(uz_arcade(g->slug)){ g_uc.u.type=UNP_ZIP; copy_field(g_uc.note,sizeof g_uc.note,"arcade game"); snprintf(g_uc.u.why,sizeof g_uc.u.why,"Arcade games have to stay zipped, the emulator reads the archive itself"); }
    else { g_uc.ok=unp_look(path,&g_uc.u); if(!g_uc.ok) snprintf(g_uc.note,sizeof g_uc.note,"%s",g_uc.u.files>1?"several files inside":"press A to see why"); }
    if(!same){ if(g_uc.ok) logline("unzip: offered for %s: %s, %lld bytes",path,g_uc.u.inner,g_uc.u.size); else logline("unzip: not offered for %s [%s]: %s%s",path,g->slug,g_uc.u.why,g_uc.u.head); }
    return g_uc.ok; }
static int g_ugame=0, g_ubtn=0; static void under_detail(void){ if(g_ugame<g_ngames) draw_detail(g_ugame,g_ubtn); }
// The button on the game's page.
static void uz_press(const Game*g){
    char l[3][300],a[24],b[24],why[200]; const char*L[3]={l[0],l[1],l[2]}; g_ugame=(int)(g-g_games); g_ubtn=D_DOWNLOAD; g_under=under_detail;
    if(uz_on(g->id)){ int id=g->id; if(g_uz.st&&g_uz.id==id){ snprintf(l[0],300,"The %s stays on the SD card as it is. Press B to go on unzipping.",arc_ext(g_uz.src)); if(confirm("Stop unzipping?",L,1,"","Stop")&&g_uz.st&&g_uz.id==id) g_uz.stop=1; } g_under=NULL; return; }
    if(g_uc.id!=g->id||!g_uc.ok){ g_under=NULL; if(g_uc.id==g->id){ snprintf(why,sizeof why,"%s",g_uc.u.why); toast(why); } return; } UnpInfo u=g_uc.u; char src[700]; copy_field(src,sizeof src,g_uc.path); struct stat st; long sz=stat(src,&st)==0?(long)st.st_size:0;
    if(g_uz.st||g_ud.on){ g_under=NULL; toast("Another game is being unzipped. Try again in a moment"); return; } if(!uz_fits(u.size)){ g_under=NULL; uz_room(u.size,why,sizeof why); toast(why); return; }
    human_size(sz,a,sizeof a); human_size((long)u.size,b,sizeof b); snprintf(l[0],300,"Now:  %.200s   %s",strrchr(src,'/')?strrchr(src,'/')+1:src,a); snprintf(l[1],300,"Inside:  %.200s   %s",u.inner,b); snprintf(l[2],300,"Until the %s is gone, the SD card needs %s more room. It has enough.",arc_ext(src),b);
    char w[200]; snprintf(w,sizeof w,"The %s is deleted once the unzipped game is checked. If the game already runs fine from the %s, there is no need for this.",arc_ext(src),arc_ext(src));
    int yes=confirm("Unzip this game?",L,3,w,"Unzip"); g_under=NULL; if(!yes) return; SvGame s; sv_for_game(g,&s);
    if(!uz_start(g->id,g->slug,g->name,src,&u,1,s.profile==SP_MELONDS,why,sizeof why)) toast(why); }      // melonDS names saves after the game in the archive

// ---- folder browser (SD card only) ----------------------------------------
// Used by the Download folder and RetroArch playlist folder settings so nobody
// has to type a path. It never leaves sdmc:/, and won't accept the SD root itself.
#define FB_MAX 256
// pickfile=0 -> choose a folder; pickfile=1 -> choose a file matching ext. The first
// ndir entries are directories (listed first); the rest are files.
typedef struct { int active, target, sel, n, ndir, pickfile, emu; char path[256]; char msg[160]; char ext[16]; char ent[FB_MAX][256]; } FolderBrowser;
static FolderBrowser g_fb;

// Which config string each browser target writes, its display label, and whether it picks a file.
static int   fb_is_file(int t){ return t==FB_RA_NRO || t==FB_CUST_NRO; }
static char* fb_cust_field(int t){   // the editable string on the currently-targeted custom emulator
    if(g_fb.emu<1 || g_fb.emu>g_ncust) return g_dl_base; CustEmu*c=&g_cust[g_fb.emu-1];
    switch(t){ case FB_CUST_NRO: return c->nro; case FB_CUST_GAMES: return c->games;
               case FB_CUST_SAVES: return c->sav; case FB_CUST_STATES: return c->sta; case FB_CUST_COVERS: return c->covers; }
    return g_dl_base; }
static char* fb_dst(int t){ switch(t){
    case FB_DLDIR: return g_dl_base;
    case FB_RA_PLAYLIST: return g_ra_dir;   case FB_RA_SAVES: return g_sav_dir;
    case FB_RA_STATES: return g_sta_dir;    case FB_RA_NRO: return g_ranro;
    case FB_RA_COVERS: return g_ra_covers;
    case FB_CUST_NRO: case FB_CUST_GAMES: case FB_CUST_SAVES: case FB_CUST_STATES: case FB_CUST_COVERS: return fb_cust_field(t); }
    return g_dl_base; }
static const char* fb_label(int t){ static char l[80]; switch(t){
    case FB_DLDIR: return "Download folder";
    case FB_RA_PLAYLIST: return "Playlist folder";  case FB_RA_SAVES: return "Saves folder";
    case FB_RA_STATES: return "States folder";       case FB_RA_NRO: return "RetroArch .nro";
    case FB_CUST_NRO:    snprintf(l,sizeof(l),"%s .nro",emu_name(g_fb.emu)); return l;
    case FB_CUST_GAMES:  snprintf(l,sizeof(l),"%s games/ISO folder",emu_name(g_fb.emu)); return l;
    case FB_CUST_SAVES:  snprintf(l,sizeof(l),"%s saves folder",emu_name(g_fb.emu)); return l;
    case FB_CUST_STATES: snprintf(l,sizeof(l),"%s states folder",emu_name(g_fb.emu)); return l;
    case FB_RA_COVERS:   return "RetroArch cover arts folder";
    case FB_CUST_COVERS: snprintf(l,sizeof(l),"%s cover arts folder",emu_name(g_fb.emu)); return l; }
    return "Folder"; }

static int fb_is_root(const char*p){ return !strcmp(p,"sdmc:/") || !strcmp(p,"sdmc:"); }
static int fb_cmp(const void*a,const void*b){ return strcasecmp((const char*)a,(const char*)b); }
static void fb_join(char*out,int osz,const char*base,const char*name){
    size_t L=strlen(base); snprintf(out,osz,(L&&base[L-1]=='/')?"%s%s":"%s/%s",base,name);
}
static void fb_up(char*p){
    if(fb_is_root(p)){ strcpy(p,"sdmc:/"); return; }
    size_t L=strlen(p); if(L>6 && p[L-1]=='/') p[--L]=0;
    char*s=strrchr(p,'/'); if(!s){ strcpy(p,"sdmc:/"); return; }
    if(s==strchr(p,'/')) s[1]=0; else *s=0;          // "sdmc:/switch" -> "sdmc:/"
}
static int fb_entry_isdir(const char*dirpath,struct dirent*e){
    int isdir=-1;
#ifdef DT_DIR
    if(e->d_type==DT_DIR) isdir=1; else if(e->d_type!=DT_UNKNOWN) isdir=0;
#endif
    if(isdir<0){ char full[600]; fb_join(full,sizeof(full),dirpath,e->d_name);
        struct stat st; isdir=(stat(full,&st)==0 && S_ISDIR(st.st_mode)); }
    return isdir;
}
static int ends_with_ci(const char*s,const char*suf){
    if(!suf[0]) return 1; size_t ls=strlen(s),lf=strlen(suf);
    return lf<=ls && strcasecmp(s+ls-lf,suf)==0;
}
static void fb_load(void){
    g_fb.n=0; g_fb.sel=0; g_fb.ndir=0;
    DIR*d=opendir(g_fb.path);
    if(!d){ snprintf(g_fb.msg,sizeof(g_fb.msg),"Can't open this folder"); return; }
    struct dirent*e;
    while((e=readdir(d)) && g_fb.n<FB_MAX){            // pass 1: directories
        if(e->d_name[0]=='.') continue;
        if(fb_entry_isdir(g_fb.path,e)) copy_field(g_fb.ent[g_fb.n++],256,e->d_name); }
    closedir(d);
    g_fb.ndir=g_fb.n; qsort(g_fb.ent,(size_t)g_fb.ndir,256,fb_cmp);
    if(g_fb.pickfile){                                // pass 2: files matching ext, listed after the dirs
        DIR*d2=opendir(g_fb.path);
        if(d2){ while((e=readdir(d2)) && g_fb.n<FB_MAX){ if(e->d_name[0]=='.') continue;
                if(fb_entry_isdir(g_fb.path,e)) continue;
                if(ends_with_ci(e->d_name,g_fb.ext)) copy_field(g_fb.ent[g_fb.n++],256,e->d_name); }
            closedir(d2); }
        if(g_fb.n>g_fb.ndir) qsort(g_fb.ent[g_fb.ndir],(size_t)(g_fb.n-g_fb.ndir),256,fb_cmp);
    }
}
static void fb_open(int target,const char*start){
    memset(&g_fb,0,sizeof(g_fb)); g_fb.active=1; g_fb.target=target;
    g_fb.pickfile=fb_is_file(target);
    copy_field(g_fb.ext,sizeof(g_fb.ext), g_fb.pickfile?".nro":"");
    copy_field(g_fb.path,sizeof(g_fb.path),(start && !strncmp(start,"sdmc:/",6))?start:"sdmc:/switch");
    for(int i=0;i<32;i++){ DIR*d=opendir(g_fb.path); if(d){ closedir(d); break; } fb_up(g_fb.path); }  // nearest folder (strips any filename)
    fb_load();
}
static int path_inside(const char*dir,const char*p){  // p is dir itself or somewhere below it
    size_t n=strlen(dir); while(n&&dir[n-1]=='/') n--; return !strncasecmp(dir,p,n)&&(!p[n]||p[n]=='/'); }
static void fb_commit_folder(void){                   // "X: use this folder" (folder mode only)
    if((g_fb.target==FB_CUST_COVERS||g_fb.target==FB_RA_COVERS) && path_inside(g_dl_base,g_fb.path)){
        snprintf(g_fb.msg,sizeof(g_fb.msg),"That's romM2NX's own downloads folder. Pick the folder the emulator reads covers from."); return; }
    char*dst=fb_dst(g_fb.target); copy_field(dst,256,g_fb.path);
    size_t L=strlen(dst); if(L>6 && dst[L-1]=='/') dst[L-1]=0;
    save_config(); snprintf(g_result,sizeof(g_result),"%s set to %s",fb_label(g_fb.target),dst); g_fb.active=0;
}
static void draw_fb(void){
    frame_begin();
    char ttl[128]; snprintf(ttl,sizeof(ttl),"%s %s",g_fb.pickfile?"Select":"Choose",fb_label(g_fb.target));
    topbar(ttl);
    text(&g_font,40,110,g_fb.path,g_w-80,TXT_R,TXT_G,TXT_B,1.0f);
    if(g_fb.msg[0]) text(&g_font,40,140,g_fb.msg,g_w-80,g_acc[0],g_acc[1],g_acc[2],1.0f);
    int root=fb_is_root(g_fb.path), rows=g_fb.n+(root?0:1);
    float top=156; int rh=42, vis=(int)((g_h-48-top)/rh); if(vis<1)vis=1;
    int scroll=g_fb_scroll; if(g_fb.sel<scroll)scroll=g_fb.sel; if(g_fb.sel>=scroll+vis)scroll=g_fb.sel-vis+1; if(scroll<0)scroll=0; g_fb_scroll=scroll;
    if(rows==0) text(&g_font,60,top+40,g_fb.pickfile?"Nothing here - go up a level (B).":"No folders here. Press Y to create one.",g_w-120,DIM_R,DIM_G,DIM_B,1.0f);
    for(int r=scroll;r<rows&&r<scroll+vis;r++){ float ry=top+(r-scroll)*rh;
        char lbl[300]; int sel=(r==g_fb.sel);
        if(!root && r==0) snprintf(lbl,sizeof(lbl),"..   (up one level)");
        else { int j=r-(root?0:1); int isdir=(j<g_fb.ndir); snprintf(lbl,sizeof(lbl),isdir?"%s/":"%s",g_fb.ent[j]); }
        if(sel) sel_box(28,ry,g_w-56,rh-4);
        float base=ry+rh*0.5f+g_font.px*0.34f;
        text(&g_font,44,base,lbl,g_w-80,sel?g_on[0]:TXT_R,sel?g_on[1]:TXT_G,sel?g_on[2]:TXT_B,1.0f);
    }
    footer(g_fb.pickfile?"A Open|B Up a level|- Cancel"
                        :"A Open|B Up a level|X Use this folder|Y New folder|- Cancel");
    frame_end();
}
// Handle one frame of input while the browser is open.
static void fb_input(u64 k){
    int root=fb_is_root(g_fb.path), rows=g_fb.n+(root?0:1);
    if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(g_fb.sel<rows-1) g_fb.sel++; }
    if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(g_fb.sel>0) g_fb.sel--; }
    if(k&HidNpadButton_A){
        if(rows>0){
            if(!root && g_fb.sel==0){ fb_up(g_fb.path); g_fb.msg[0]=0; fb_load(); }
            else { int j=g_fb.sel-(root?0:1);
                if(j<g_fb.ndir){ char np[600]; fb_join(np,sizeof(np),g_fb.path,g_fb.ent[j]); copy_field(g_fb.path,sizeof(g_fb.path),np); g_fb.msg[0]=0; fb_load(); }
                else if(g_fb.pickfile){ char full[600]; fb_join(full,sizeof(full),g_fb.path,g_fb.ent[j]);
                    char*dst=fb_dst(g_fb.target); copy_field(dst,256,full); save_config();
                    snprintf(g_result,sizeof(g_result),"%s set to %s",fb_label(g_fb.target),full); g_fb.active=0; }
            } } }
    else if(k&HidNpadButton_B){
        if(root) g_fb.active=0; else { fb_up(g_fb.path); g_fb.msg[0]=0; fb_load(); } }
    else if((k&HidNpadButton_X) && !g_fb.pickfile){
        if(root) snprintf(g_fb.msg,sizeof(g_fb.msg),"Pick or create a folder - files can't go in the root of the SD card");
        else fb_commit_folder(); }
    else if((k&HidNpadButton_Y) && !g_fb.pickfile){
        char nm[96]="";
        if(ask("New folder name",0,nm,sizeof(nm)) && nm[0]){
            fat_safe_name(nm);
            if(nm[0]){ char np[600]; fb_join(np,sizeof(np),g_fb.path,nm);
                if(mkdir(np,0777)==0 || errno==EEXIST){ copy_field(g_fb.path,sizeof(g_fb.path),np);
                    snprintf(g_fb.msg,sizeof(g_fb.msg),"Created - press X to use this folder"); }
                else snprintf(g_fb.msg,sizeof(g_fb.msg),"Couldn't create that folder");
                fb_load(); } } }
    else if(k&HidNpadButton_Minus) g_fb.active=0;
}

// ---- console picker: assign platforms to an emulator with checkboxes ---------
#define CP_OLD 64
typedef struct { int active, emu, sel, nold, unz, n, row[MAX_PLATFORMS]; char old[CP_OLD][SLUG_SZ]; } ConsolePick;   // unz: ticking what to unzip, for the systems in row[], instead of what the emulator runs
static ConsolePick g_cp;
// --- Missing downloads: scan every system for games not yet on the SD card ---
// A scan borrows the library list and needs the search cleared. lib_keep() remembers what the
// user was looking at and lib_restore() puts it back.
static struct { int pid; char name[64], q[192]; Game*games; int*vidx; int n, cap, total, offset, tex; } g_keep;
static void lib_keep(void){          // puts the list aside as it is, covers and all
    g_keep.pid=g_cur_pid; copy_field(g_keep.name,sizeof g_keep.name,g_cur_platform); copy_field(g_keep.q,sizeof g_keep.q,g_searchq); g_searchq[0]=0;
    g_keep.games=g_games; g_keep.vidx=g_vidx; g_keep.n=g_ngames; g_keep.cap=g_gcap; g_keep.total=g_total; g_keep.offset=g_offset; g_keep.tex=g_texcount;
    g_games=NULL; g_vidx=NULL; g_ngames=g_nview=g_gcap=g_total=g_offset=g_texcount=g_ndup=0; g_listgen++; }
static void lib_restore(void){
    reset_games(); free(g_games); free(g_vidx); g_games=g_keep.games; g_vidx=g_keep.vidx; g_ngames=g_keep.n; g_gcap=g_keep.cap; g_total=g_keep.total; g_offset=g_keep.offset; g_texcount=g_keep.tex;
    g_cur_pid=g_keep.pid; copy_field(g_cur_platform,sizeof g_cur_platform,g_keep.name); copy_field(g_searchq,sizeof g_searchq,g_keep.q); refresh_installed(); }
// ---- a game's page, opened from the Downloads tab
// The library's list is put aside, the page gets a list of one game, and leaving it puts everything back.
static struct { int on, lmode, gsel, filter; } g_pk;
static int file_is_game(const Game*g,const char*slug,const char*file){          // the file name this game was downloaded as
    char a[256],b[256]; folder_name(g->slug,a,sizeof a); if(strcasecmp(a,slug)&&!(strlen(g->slug)>31&&!strncasecmp(a,slug,31)&&strlen(slug)<=31)) return 0; copy_field(a,sizeof a,g->fsname); fat_safe_name(a); if(!strcasecmp(a,file)) return 1;
    copy_field(b,sizeof b,file); char*d=strrchr(a,'.'); if(d&&d!=a) *d=0; d=strrchr(b,'.'); if(d&&d!=b) *d=0; return a[0]&&!strcasecmp(a,b); }
static int peek_ask(const char*path,Game**v,int*n){ char auth[320]; make_auth(auth,sizeof auth); *v=NULL; *n=0; int t=0; if(http_get(path,auth,g_resp,sizeof g_resp)<=0||!status_is_200(g_resp)) return 0; char*b=strstr(g_resp,"\r\n\r\n"); if(!b) return 0; b+=4;
    if(strstr(path,"roms?")) return parse_games(b,v,n,&t)>=0; size_t L=strlen(b); char*w=malloc(L+16); if(!w) return 0; snprintf(w,L+16,"{\"items\":[%s]}",b); int r=parse_games(w,v,n,&t)>0&&(*v)[0].id>0; free(w); return r; }
// id: the game, or 0 to work it out from the file ("<system>/<name>" in the downloads folder). 1 = the page can be shown.
static int peek_open(int id,const char*rel,int lmode,int gsel){
    char full[700]=""; Game one; memset(&one,0,sizeof one); one.desc=(char*)""; int have=0, online=g_cur_pid!=-1&&g_nplat>0&&have_server()&&g_user[0]; const char*sl=rel?strchr(rel,'/'):NULL;
    if(rel){ snprintf(full,sizeof full,"%s/%s",g_dl_base,rel); if(is_part(rel)){ if(g_uz.st&&!strcasecmp(full,g_uz.tmp)) id=g_uz.id; else if(g_dl.active&&sl&&!strncasecmp(sl+1,g_dl.fname,strlen(g_dl.fname))) id=g_dl.id; else { toast("This download isn't finished. Get the game again from the Library"); return 0; } } }
    if(!id&&g_ud.on&&!strcasecmp(g_ud.path,full)) id=g_ud.id; if(!id&&g_uz.st&&!strcasecmp(g_uz.src,full)) id=g_uz.id;
    if(!id) for(int i=0;i<g_ninst;i++) if(!strcasecmp(g_inst[i].path,full)){ id=g_inst[i].id; break; }
    if(id&&online){ char q[64]; Game*v; int n; snprintf(q,sizeof q,"/api/roms/%d",id); if(peek_ask(q,&v,&n)){ one=v[0]; free(v); have=1; } }
    if(!have&&!id&&sl&&online){ char slug[SLUG_SZ],t[200],e[400],q[560]; snprintf(slug,sizeof slug,"%.*s",(int)(sl-rel<SLUG_SZ-1?sl-rel:SLUG_SZ-1),rel); copy_field(t,sizeof t,sl+1); char*d=strrchr(t,'.'); if(d&&d!=t) *d=0;      // not in the list of what is here: ask the server, first with the whole name, then with its title
        for(int k=0;k<2&&!have;k++){ if(k){ t[strcspn(t,"([_")]=0; for(int L=(int)strlen(t);L>0&&t[L-1]==' ';) t[--L]=0; if(strlen(t)<2) break; } url_encode(t,e,sizeof e); snprintf(q,sizeof q,"/api/roms?search_term=%s&limit=40&offset=0" ROMS_SLIM,e); Game*v; int n;
            if(peek_ask(q,&v,&n)){ for(int i=0;i<n&&!have;i++) if(file_is_game(&v[i],slug,sl+1)){ one=v[i]; v[i].desc_state=0; have=1; } games_free(v,n); } } if(have) id=one.id; }
    if(!have&&id){ int i=0; while(i<g_ninst&&g_inst[i].id!=id) i++; one.id=id; one.desc_state=2; if(i<g_ninst){ copy_field(one.name,sizeof one.name,g_inst[i].name[0]?g_inst[i].name:sl?sl+1:""); copy_field(one.slug,sizeof one.slug,g_inst[i].slug); have=1; }      // offline, or the server no longer has it
        else if(g_dl.active&&g_dl.id==id){ copy_field(one.name,sizeof one.name,g_dl.name); copy_field(one.slug,sizeof one.slug,g_dl.slug); have=1; } else if(g_uz.st&&g_uz.id==id){ copy_field(one.name,sizeof one.name,g_uz.name); copy_field(one.slug,sizeof one.slug,g_uz.slug); have=1; } }
    if(!have){ toast(online?"No game in your RomM library matches this file":"Your RomM server isn't reachable, so this file's game can't be looked up"); return 0; }
    g_pk.on=1; g_pk.lmode=lmode; g_pk.gsel=gsel; g_pk.filter=g_filter; int off=g_cur_pid==-1; lib_keep(); g_filter=0; g_cur_pid=off?-1:0;
    g_toast_until=0; const char*pn=ra_system_name(one.slug); if(!pn) pn=one.slug; for(int i=0;i<g_nplat;i++) if(!strcasecmp(g_platforms[i].slug,one.slug)) pn=g_platforms[i].name; copy_field(g_cur_platform,sizeof g_cur_platform,one.platform[0]?one.platform:pn);
    if(games_add(&one,1)<0){ if(one.desc_state==1) free(one.desc); g_pk.on=0; g_filter=g_pk.filter; lib_restore(); return 0; } g_total=g_offset=1; refresh_installed(); logline("downloads: opened %s (rom %d)",one.name,one.id); return 1; }
static int peek_close(int*gsel){ if(!g_pk.on) return 0; g_pk.on=0; g_filter=g_pk.filter; lib_restore(); *gsel=g_pk.gsel; if(*gsel>g_nview-1) *gsel=g_nview-1; if(*gsel<0) *gsel=0; return 1; }
// A progress window for work that takes a while; B stops it.
static char g_cvt[80], g_cvl[200]; static int g_cvi=0, g_cvn=0; static double g_cvnext=0;
static int cov_dialog(void){                              // one frame of progress; 0 = the user pressed B
    if(!appletMainLoop()) return 0; padUpdate(g_pad); if(padGetButtonsDown(g_pad)&HidNpadButton_B) return 0;
    float x,y; dialog_begin(740,200,g_cvt,&x,&y); text(&g_small,x+30,y+84,g_cvl,680,DIM); bar_progress(x+30,y+106,680,14,g_cvn>0?(double)g_cvi/g_cvn:0);
    char s[48]; snprintf(s,sizeof s,"%d of %d",g_cvi,g_cvn); if(g_cvn>0) text(&g_small,x+30,y+162,s,300,DIM);
    float k=x+600; k+=key_glyph(k,y+156,"B")+8; text(&g_small,k,y+162,"Cancel",0,DIM); frame_end(); return 1; }
static void under_settings(void){ g_tip_since=now_sec(); draw_settings(S_MISSING); }
static MissItem*g_ml=NULL; static int g_nml=0, g_mlcap=0;     // every missing game, from the last scan
static int miss_add(const Game*g,int pid){
    if(g_nml==g_mlcap){ int c=g_mlcap?g_mlcap*2:512; MissItem*n=realloc(g_ml,(size_t)c*sizeof*n); if(!n) return 0; g_ml=n; g_mlcap=c; }
    MissItem*m=&g_ml[g_nml++]; m->id=g->id; m->pid=pid; m->size=g->size; copy_field(m->name,sizeof m->name,g->name); copy_field(m->slug,sizeof m->slug,g->slug); return 1; }
static void miss_done(int id){
    for(int i=0;i<g_nml;i++) if(g_ml[i].id==id){ for(int k=0;k<g_nmiss;k++) if(g_miss[k].pid==g_ml[i].pid&&g_miss[k].missing>0){ g_miss[k].missing--; g_miss_total--; if(g_ml[i].size>0) g_miss[k].bytes-=g_ml[i].size; }
        memmove(&g_ml[i],&g_ml[i+1],(size_t)(g_nml-i-1)*sizeof*g_ml); g_nml--; return; } }
// Goes through every game of every system, a page at a time, so the size of a library doesn't matter.
// 1 done, 0 cancelled, -1 the server stopped answering.
static int scan_missing(void){
    int all=0, seen=0, r=1; for(int i=0;i<g_nplat;i++) all+=g_platforms[i].count;
    lib_keep(); g_nmiss=0; g_miss_total=0; g_nml=0; g_miss_scanned=0; g_under=under_settings; copy_field(g_cvt,sizeof g_cvt,"Looking for missing games"); g_cvn=all;
    for(int i=0;i<g_nplat&&r==1;i++){ const Platform p=g_platforms[i]; int miss=0,tot=0; long by=0; copy_field(g_cvl,sizeof g_cvl,p.name); g_cvi=seen<all?seen:all; if(!cov_dialog()){ r=0; break; }
        if(load_games_for_platform(p.id,p.name)<0){ r=-1; break; }
        while(list_loading()){ g_cvi=seen+g_ngames<all?seen+g_ngames:all; if(!cov_dialog()){ r=0; break; } if(load_more()<0){ r=-1; break; } }
        if(r!=1) break;
        int keepf=g_filter; g_filter=0; refresh_installed(); g_filter=keepf; tot=g_ngames; seen+=g_ngames;           // a game you have in another version, or a hidden duplicate, isn't missing
        for(int j=0;j<g_ngames;j++) if(!g_games[j].installed&&!g_games[j].hidden&&!g_games[j].owned&&miss_add(&g_games[j],p.id)){ miss++; if(g_games[j].size>0) by+=g_games[j].size; }
        tot-=g_ndup;
        if(miss&&g_nmiss<MAX_PLATFORMS){ g_miss[g_nmiss].pid=p.id; g_miss[g_nmiss].missing=miss; g_miss[g_nmiss].total=tot; g_miss[g_nmiss].bytes=by; g_nmiss++; g_miss_total+=miss; } }
    g_under=NULL; g_miss_scanned=r==1; if(r!=1){ g_nmiss=0; g_miss_total=0; g_nml=0; }
    logline("missing scan: %s, %d of %d games missing across %d system(s)",r==1?"done":r?"server stopped answering":"cancelled",g_miss_total,seen,g_nmiss);
    lib_restore(); return r;
}
static void disk_size(long v,char*o,int n){ if(v>=1000000000L) snprintf(o,n,"%.1f GB",v/1e9); else snprintf(o,n,"%.0f MB",v/1e6); }   // counted like the free space in the corner
static long sd_free_bytes(void){ struct statvfs v; return statvfs("sdmc:/",&v)==0?(long)((double)v.f_bavail*v.f_frsize):-1; }
// Queues the missing games of one system (pid), or of all of them (0), after asking.
static void queue_missing(int pid,const char*what,void(*under)(void)){
    int n=0; long by=0; char have[8]; for(int i=0;i<g_nml;i++){ const MissItem*m=&g_ml[i]; if((!pid||m->pid==pid)&&!queue_has(m->id)&&!inst_lookup(m->id,have,sizeof have)&&!(g_dl.active&&g_dl.id==m->id)){ n++; if(m->size>0) by+=m->size; } }
    if(!n){ toast("Those are all downloaded or in the queue already"); return; }
    int room=MAX_QUEUE-g_qcount; long fr=sd_free_bytes(); char l1[160],l2[120],a[24],b[24],w[260]="",yes[40],m[120];
    if(n>1){ disk_size(by,a,sizeof a); disk_size(fr,b,sizeof b); snprintf(l1,sizeof l1,"%d games from %s, %s together",n,what,a); snprintf(l2,sizeof l2,"Free on the SD card: %s",fr>=0?b:"unknown");
        if(fr>=0&&by>fr) copy_field(w,sizeof w,"They don't all fit. Games there is no room for are skipped."); else if(n>room) snprintf(w,sizeof w,"The queue has room for %d of them. Do the rest afterwards.",room);
        const char*L[2]={l1,l2}; snprintf(yes,sizeof yes,"Download %d games",n); g_under=under; int ok=confirm("Download all of these?",L,2,w,yes); g_under=NULL; if(!ok) return; }
    int was=g_qcount; for(int i=0;i<g_nml&&g_qcount<MAX_QUEUE;i++){ const MissItem*x=&g_ml[i]; if((!pid||x->pid==pid)&&!inst_lookup(x->id,have,sizeof have)&&!(g_dl.active&&g_dl.id==x->id)) enqueue_q(x->id,x->name,x->slug); }
    int q=g_qcount-was; start_next(); if(q<n) snprintf(m,sizeof m,"Queued %d games. The queue is full now.",q); else snprintf(m,sizeof m,"Queued %d game%s",q,q==1?"":"s"); toast(m); logline("missing downloads: %s",m);
}
static void sd_free(char*out,int osz){        // free space on the SD card, via statvfs
    struct statvfs v;
    if(statvfs("sdmc:/",&v)==0)
        snprintf(out,osz,"%.1f GB free of %.1f GB",
                 (double)v.f_bavail*v.f_frsize/1e9,(double)v.f_blocks*v.f_frsize/1e9);
    else copy_field(out,osz,"");
}
static void load_missing_games(int pid){          // the scan's list for one system, without what has arrived since
    char have[8]; g_nmg=0; free(g_mg); g_mg=malloc(((size_t)g_nml+1)*sizeof*g_mg); if(!g_mg) return;
    for(int i=0;i<g_nml;i++) if(g_ml[i].pid==pid&&!inst_lookup(g_ml[i].id,have,sizeof have)) g_mg[g_nmg++]=g_ml[i];
}
static int g_missg_scroll=0;
static void draw_missg(int sel){
    frame_begin(); topbar("Missing games");
    float y=96, rh=58;
    int nrows=g_nmg+1;                       // rows plus the "Queue all" row
    int vis=(int)((g_h-60-y)/rh); if(vis<1)vis=1;
    int scroll=g_missg_scroll;
    if(sel<scroll)scroll=sel;
    if(sel>=scroll+vis)scroll=sel-vis+1;
    if(scroll>nrows-vis)scroll=nrows-vis;
    if(scroll<0)scroll=0;
    g_missg_scroll=scroll;
    for(int i=scroll;i<nrows&&i<scroll+vis;i++){
        char lab[128], val[64], hs[24];
        if(i<g_nmg){
            human_size(g_mg[i].size,hs,sizeof(hs));
            copy_field(lab,sizeof(lab),g_mg[i].name);
            snprintf(val,sizeof(val),"%s",hs[0]?hs:"size unknown");
        } else {
            copy_field(lab,sizeof(lab),"Queue all");
            snprintf(val,sizeof(val),"%d game(s)",g_nmg);
        }
        settings_row(i,sel,y-scroll*rh,rh,lab,val);
    }
    footer("A Download|B Back");
    draw_toast();
    frame_end();
}
static int g_miss_scroll=0, g_misel=0, g_migsel=0;
static void draw_miss(int sel){
    char fr[64]; sd_free(fr,sizeof(fr));
    frame_begin(); topbar("Missing downloads");
    float y=96, rh=64;
    int nrows=g_nmiss+1;                      // per-system rows + the "Download all" row
    int vis=(int)((g_h-60-y)/rh); if(vis<1)vis=1;
    int scroll=g_miss_scroll;
    if(sel<scroll)scroll=sel;
    if(sel>=scroll+vis)scroll=sel-vis+1;
    if(scroll>nrows-vis)scroll=nrows-vis;
    if(scroll<0)scroll=0;
    g_miss_scroll=scroll;
    for(int i=scroll;i<nrows&&i<scroll+vis;i++){
        char lab[64], val[96];
        if(i<g_nmiss){
            const char*pn="?";
            for(int p=0;p<g_nplat;p++) if(g_platforms[p].id==g_miss[i].pid){ pn=g_platforms[p].name; break; }
            copy_field(lab,sizeof(lab),pn);
            char hs[24]; human_size(g_miss[i].bytes,hs,sizeof(hs));
            snprintf(val,sizeof(val),"%d missing of %d   %s",g_miss[i].missing,g_miss[i].total,hs);
        } else {
            copy_field(lab,sizeof(lab),"Download all");
            snprintf(val,sizeof(val),"%d game(s)",g_miss_total);
        }
        settings_row(i,sel,y-scroll*rh,rh,lab,val);
    }
    footer("A Open|Y Download all of it|B Back");
    if(fr[0]){ float fw=text_w(&g_font,fr);
               text(&g_font,g_w-40-fw,g_h-18,fr,0,g_acc[0],g_acc[1],g_acc[2],1.0f); }
    draw_toast();
    frame_end();
}
static void under_miss(void){ draw_miss(g_misel); }
static void under_missg(void){ draw_missg(g_migsel); }
static const char* plat_name(int pid){ for(int i=0;i<g_nplat;i++) if(g_platforms[i].id==pid) return g_platforms[i].name; return "this system"; }
static void cpick_open(int emu,int unz){
    g_cp.unz=unz; g_cp.n=0; g_cp.active=1; g_cp.emu=emu; g_cp.sel=0; g_cp_scroll=0; g_toast_until=0;
    if(g_nplat==0 && have_server() && g_user[0]) load_platforms();   // populate the list if we haven't yet
    // Ticked systems the library doesn't have (renamed, removed) come first. They used to be
    // left out, so there was no way to untick them.
    g_cp.nold=0; if(unz){ for(int i=0;i<g_nplat;i++) if(emu_for_slug(g_platforms[i].slug)==emu&&!uz_arcade(g_platforms[i].slug)) g_cp.row[g_cp.n++]=i; return; }
    char s[SLUG_SZ]; const char*set=emu_consoles(emu);
    for(int i=0;g_cp.nold<CP_OLD&&csv_nth(set,i,s,sizeof s);i++) if(!plat_known(s)) copy_field(g_cp.old[g_cp.nold++],sizeof(g_cp.old[0]),s);
}
static int cpick_rows(void){ return g_cp.unz?g_cp.n:g_cp.nold+g_nplat; }
static int cpick_plat(int r){ return g_cp.unz?g_cp.row[r]:r<g_cp.nold?-1:r-g_cp.nold; }
static const char* cpick_slug(int r){ int p=cpick_plat(r); return p<0?g_cp.old[r]:g_platforms[p].slug; }
static void draw_cpick(void){
    frame_begin();
    char ct[64]; snprintf(ct,sizeof(ct),g_cp.unz?"%s - unzip after download":"%s - associated consoles",emu_name(g_cp.emu));
    topbar(ct);
    const char*set = g_cp.unz?g_unzip:emu_consoles(g_cp.emu); int rows=cpick_rows();
    if(rows==0){
        text(&g_font,60,180,g_cp.unz&&g_nplat?"Nothing to unzip here. Tick this emulator's systems under Associated consoles first.":"No libraries loaded yet. Set up your server first, then come back.",g_w-120,DIM_R,DIM_G,DIM_B,1.0f);
        footer("B Back"); frame_end(); return;
    }
    float top=92, rh=46; int vis=(int)((g_h-48-top)/rh); if(vis<1)vis=1;
    int scroll=g_cp_scroll; if(g_cp.sel<scroll)scroll=g_cp.sel; if(g_cp.sel>=scroll+vis)scroll=g_cp.sel-vis+1; if(scroll<0)scroll=0; g_cp_scroll=scroll;
    for(int i=scroll;i<rows&&i<scroll+vis;i++){ float ry=top+(i-scroll)*rh; int sel=(i==g_cp.sel), pi=cpick_plat(i), old=pi<0; const Platform*p=old?NULL:&g_platforms[pi];
        if(sel) sel_box(28,ry,g_w-56,rh-4);
        float base=ry+rh*0.5f+g_font.px*0.34f;
        int on=csv_has(set,cpick_slug(i));
        // checkbox
        float bx=44, bs=22, by=ry+(rh-4-bs)*0.5f;
        rect(bx,by,bs,bs, sel?g_on[0]:0.20f, sel?g_on[1]:0.22f, sel?g_on[2]:0.26f, 1.0f);
        rect(bx+2,by+2,bs-4,bs-4, sel?g_acc[0]*0.4f+0.1f:PANEL_R, sel?g_acc[1]*0.4f+0.1f:PANEL_G, sel?g_acc[2]*0.4f+0.1f:PANEL_B,1.0f);
        if(on){ thick_line(bx+5,by+11, bx+9,by+16, 3.2f, 0.16f,0.70f,0.42f,1.0f);
                thick_line(bx+9,by+16, bx+17,by+6, 3.2f, 0.16f,0.70f,0.42f,1.0f); }
        char cnt[64]; if(!old) snprintf(cnt,sizeof(cnt),"%d game%s",p->count,p->count==1?"":"s"); else copy_field(cnt,sizeof(cnt),!g_nplat?"library not loaded":on?"not in your library any more":"unassigned");
        float cw=text_w(&g_font,cnt), cx=old?g_w-52-cw:g_w-220;
        text(&g_font,bx+bs+16,base,old?cpick_slug(i):p->name,cx-bx-bs-40,sel?g_on[0]:TXT_R,sel?g_on[1]:TXT_G,sel?g_on[2]:TXT_B,1.0f);
        text(&g_font,cx,base,cnt,0,sel?g_on[0]:DIM_R,sel?g_on[1]:DIM_G,sel?g_on[2]:DIM_B,1.0f);
    }
    footer(!g_cp.unz&&csv_gone(set)?"A Tick or untick|X Unassign the ones no longer in your library|B Save and go back":"A Tick or untick|B Save and go back");
    draw_toast(); frame_end();
}
static void cpick_input(u64 k){
    int rows=cpick_rows();
    if(rows==0){ if(k&HidNpadButton_B) g_cp.active=0; return; }
    if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(g_cp.sel<rows-1) g_cp.sel++; }
    if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(g_cp.sel>0) g_cp.sel--; }
    char*set=g_cp.unz?g_unzip:emu_consoles(g_cp.emu);
    if(k&HidNpadButton_A){
        const char*slug=cpick_slug(g_cp.sel);
        if(!slug[0]){ toast("This library has no slug to assign"); }
        else if(g_cp.unz){ if(csv_has(set,slug)) csv_remove(set,CONSOLE_CSV,slug); else csv_add(set,CONSOLE_CSV,slug); logline("unzip after download: %s",g_unzip[0]?g_unzip:"off"); }
        else if(csv_has(set,slug)){ csv_remove(set,CONSOLE_CSV,slug); logline("unassigned %s from %s",slug,emu_name(g_cp.emu)); }
        else { csv_add(set,CONSOLE_CSV,slug);                       // exclusive: clear it from the other emulators
               for(int e=0;e<nemu();e++) if(e!=g_cp.emu) csv_remove(emu_consoles(e),CONSOLE_CSV,slug); }
        save_config();
    }
    if(k&HidNpadButton_X && !g_cp.unz && csv_gone(set)){ int n=0;
        char o[48]; for(int i=0;csv_nth(set,i,o,sizeof o);) if(plat_known(o)) i++; else { int b=csv_count(set); csv_remove(set,CONSOLE_CSV,o); if(csv_count(set)==b) break; logline("unassigned %s from %s (not in the library)",o,emu_name(g_cp.emu)); n++; }
        save_config(); char m[64]; snprintf(m,sizeof m,"Unassigned %d system%s",n,n==1?"":"s"); toast(m); }
    if(k&HidNpadButton_B) g_cp.active=0;
}

// ---- cover arts for an emulator -------------------------------------------------
// Gets the covers of the games on this console, for the systems one emulator runs, into
// <downloads>/covers/<system>/<title>.png, and moves each one on to the emulator's own cover folder,
// so there is never more than one picture of a game.
// Does nothing unless the emulator has both a system and a cover arts folder.
typedef struct { int id, twin; char slug[SLUG_SZ], title[128], sys[SLUG_SZ], stem[256], label[256], url[2][256]; } CovItem;   // url: full size, small
static CovItem*g_cov=NULL; static int g_ncov=0, g_covcap=0;
static int g_ue=0, g_us=0;
static void under_emu(void){ g_tip_since=now_sec(); if(g_ue) draw_emu_settings(g_ue,g_us); else draw_ra_settings(g_us); }
static int cov_cb(double done,double total){ (void)done; (void)total; if(now_sec()<g_cvnext) return 1; g_cvnext=now_sec()+0.05; return cov_dialog(); }

static int has_letter(const char*s){ for(;*s;s++) if(isalnum((unsigned char)*s)) return 1; return 0; }
static CovItem* cov_add(int id,const char*slug,const char*title,const char*sys){
    if(g_ncov==g_covcap){ int c=g_covcap?g_covcap*2:64; CovItem*n=realloc(g_cov,(size_t)c*sizeof*n); if(!n) return NULL; g_cov=n; g_covcap=c; }
    CovItem*c=&g_cov[g_ncov]; memset(c,0,sizeof*c); c->id=id; copy_field(c->slug,sizeof c->slug,slug); copy_field(c->title,sizeof c->title,title); copy_field(c->stem,sizeof c->stem,title);
    { char*w=c->stem; for(const char*r=c->stem;*r;r++){ if(*r=='?'||*r=='*') continue; *w++=*r=='"'?'\'':*r=='/'||*r=='\\'||*r=='|'?'-':*r; } *w=0; } fat_safe_name(c->stem);   // keep names tidy: "Who?" -> "Who", not "Who_"
    char sy[256]; copy_field(sy,sizeof sy,sys); fat_safe_name(sy); if(!has_letter(sy)){ copy_field(sy,sizeof sy,slug); fat_safe_name(sy); } copy_field(c->sys,sizeof c->sys,sy);
    if(!has_letter(c->stem)) snprintf(c->stem,sizeof c->stem,"Game %d",id);          // a title with no Latin letters at all
    for(int i=0;i<g_ncov;i++) if(!strcasecmp(g_cov[i].stem,c->stem)){ if(!strcasecmp(g_cov[i].sys,c->sys)){ if(!g_ue) continue; logline("covers: %s is here twice for %s - one picture for both",title,sys); return NULL; } c->twin=1; }   // same title on two systems
    g_ncov++; return c;
}
static void cov_label(CovItem*c,const char*rom){          // RetroArch looks pictures up by the playlist's name for the game: its file name
    const char*b=strrchr(rom,'/'); copy_field(c->label,sizeof c->label,b?b+1:rom); char*d=strrchr(c->label,'.'); if(d&&d!=c->label) *d=0; for(d=c->label;*d;d++) if(strchr("&*/:`<>?\\|\"",*d)) *d='_'; }
// Every installed game of the emulator's systems. 1 ok, 0 cancelled, -1 the server stopped answering.
static int cov_gather(const char*set){
    g_ncov=0; for(int i=0;i<g_nplat;i++){ const Platform p=g_platforms[i]; if(!csv_has(set,p.slug)) continue;
        snprintf(g_cvl,sizeof g_cvl,"%s",p.name); g_cvi=0; g_cvn=p.count; if(!cov_dialog()) return 0;
        if(load_games_for_platform(p.id,p.name)<0) return -1;
        while(list_loading()){ g_cvi=g_ngames; g_cvn=g_total; if(!cov_dialog()) return 0; if(load_more()<0) return -1; }
        refresh_installed(); char rom[700];
        for(int j=0;j<g_ngames;j++){ const Game*g=&g_games[j]; if(!g->installed||!game_local_path(g,rom,sizeof rom)) continue;
            CovItem*c=cov_add(g->id,g->slug[0]?g->slug:p.slug,g->name,p.name); if(!c) continue; cov_label(c,rom); copy_field(c->url[0],sizeof c->url[0],g->coverl); copy_field(c->url[1],sizeof c->url[1],g->cover); } }
    return 1;
}
// What a picture really is. RomM calls every cover .png, but keeps whatever the source sent.
static const char* pic_ext(const char*file){
    unsigned char b[12]={0}; FILE*f=fopen(file,"rb"); if(!f) return NULL; size_t n=fread(b,1,12,f); fclose(f); if(n<12) return NULL;
    if(!memcmp(b,"\x89PNG\r\n\x1a\n",8)) return ".png"; if(b[0]==0xFF&&b[1]==0xD8&&b[2]==0xFF) return ".jpg"; if(!memcmp(b,"RIFF",4)&&!memcmp(b+8,"WEBP",4)) return ".webp"; if(!memcmp(b,"GIF8",4)) return ".gif"; return NULL; }
static void png_part(FILE*f,const char*type,const unsigned char*d,unsigned n){
    unsigned char h[8]={(unsigned char)(n>>24),(unsigned char)(n>>16),(unsigned char)(n>>8),(unsigned char)n}; memcpy(h+4,type,4); fwrite(h,1,8,f); if(n) fwrite(d,1,n,f);
    unsigned long c=crc32(0,h+4,4); if(n) c=crc32(c,d,n); unsigned char e[4]={(unsigned char)(c>>24),(unsigned char)(c>>16),(unsigned char)(c>>8),(unsigned char)c}; fwrite(e,1,4,f); }
static int pic_to_png(const char*src,const char*dst){     // RetroArch only reads thumbnails that are real PNGs
    int w,h,ch,ok=0; unsigned char*px=stbi_load(src,&w,&h,&ch,3); if(!px) return 0; size_t row=(size_t)w*3+1; unsigned char*raw=malloc(row*h); uLongf z=compressBound(row*h); unsigned char*out=raw?malloc(z):NULL;
    if(out){ for(int y=0;y<h;y++){ unsigned char*r=raw+row*y; const unsigned char*s=px+(size_t)w*3*y; r[0]=1; for(int x=0;x<w*3;x++) r[1+x]=(unsigned char)(s[x]-(x>=3?s[x-3]:0)); }
        if(compress2(out,&z,raw,row*h,6)==Z_OK){ FILE*f=fopen(dst,"wb"); if(f){ unsigned char hd[13]={(unsigned char)(w>>24),(unsigned char)(w>>16),(unsigned char)(w>>8),(unsigned char)w,(unsigned char)(h>>24),(unsigned char)(h>>16),(unsigned char)(h>>8),(unsigned char)h,8,2,0,0,0};
            fwrite("\x89PNG\r\n\x1a\n",1,8,f); png_part(f,"IHDR",hd,13); png_part(f,"IDAT",out,(unsigned)z); png_part(f,"IEND",NULL,0); ok=!ferror(f); if(fclose(f)!=0) ok=0; if(!ok) remove(dst); } } }
    free(out); free(raw); stbi_image_free(px); return ok; }

// Fetches one cover to tmp. 1 = got it (*ext), 0 = the server has none, -1 = connection trouble, -2 = cancelled.
static int cov_fetch(CovItem*c,const char*tmp,const char**ext){
    char t2[340]; snprintf(t2,sizeof t2,"%s.webp",tmp); int lost=0,webp=0;
    for(int u=0;u<2;u++){ if(!c->url[u][0]) continue; long n=-1; for(int t=0;t<2&&n==-1;t++) n=http_get_file(c->url[u],tmp,0,cov_cb);
        if(n==-2){ remove(t2); return -2; } if(n==-1){ lost=1; continue; } if(n<=0) continue;
        const char*x=pic_ext(tmp); if(!x){ logline("covers: %s is not a picture",c->url[u]); continue; }
        if(!strcmp(x,".webp")){ if(!webp){ remove(t2); if(rename(tmp,t2)==0) webp=1; } continue; }        // few emulators read WebP: RomM's small copy is usually a PNG
        remove(t2); *ext=x; return 1; }
    if(webp){ remove(tmp); if(rename(t2,tmp)==0){ *ext=".webp"; return 1; } } return lost?-1:0;
}
// Same card, so this is instant. The Switch won't rename over an existing file: clear the old one then.
static int cov_move(const char*a,const char*b){ if(rename(a,b)==0) return 1; remove(b); return rename(a,b)==0; }
// Files a fetched cover as downloads/covers/<system>/<title>, then moves it to the emulator's folder,
// under another name if the emulator needs one. If that fails it stays in downloads. 1 = moved.
static int cov_store(const CovItem*c,const char*tmp,const char*ext,int emu,const char*dest){
    char dir[400],lib[700],out[1000],stem[900]; snprintf(dir,sizeof dir,"%s/%s",g_dl_base,COVERS_DIR); mkdir(g_dl_base,0777); mkdir(dir,0777); snprintf(dir,sizeof dir,"%s/%s/%s",g_dl_base,COVERS_DIR,c->sys); mkdir(dir,0777);
    snprintf(lib,sizeof lib,"%s/%s%s",dir,c->stem,ext); if(!cov_move(tmp,lib)){ logline("covers: can't write %s: %s",lib,strerror(errno)); return 0; }
    int ok;
    if(emu){ if(c->twin) snprintf(stem,sizeof stem,"%s/%s (%s)",dest,c->stem,c->sys); else snprintf(stem,sizeof stem,"%s/%s",dest,c->stem);
        snprintf(out,sizeof out,"%s%s",stem,ext); ok=cov_move(lib,out);
        static const char*X[]={".png",".jpg",".webp",".gif"}; if(ok) for(int i=0;i<4;i++) if(strcmp(X[i],ext)){ char old[1000]; snprintf(old,sizeof old,"%s%s",stem,X[i]); remove(old); } }     // the same cover from before, in another format
    else { const char*sn=ra_system_name(c->slug); snprintf(out,sizeof out,"%s/%s",dest,sn?sn:c->slug); mkdir(out,0777); snprintf(out,sizeof out,"%s/%s/Named_Boxarts",dest,sn?sn:c->slug); mkdir(out,0777); size_t L=strlen(out); snprintf(out+L,sizeof(out)-L,"/%s.png",c->label);
        if(!strcmp(ext,".png")) ok=cov_move(lib,out); else if((ok=pic_to_png(lib,out))) remove(lib); }
    if(!ok) logline("covers: couldn't move %s to %s (errno %d) - left in downloads",lib,out,errno); else logline("covers: %s%s -> %s",c->stem,ext,out);
    rmdir(dir); return ok;                                // only goes when it is empty
}
static void covers_run(int e,int row){
    const char*set=emu_consoles(e); const char*dest=emu_covers(e); char m[190];
    // Without a system it can't know which games, and without a folder nobody would see the covers.
    if(!set[0]){ snprintf(m,sizeof m,"Tick %s's consoles first, under Associated consoles",emu_name(e)); toast(m); logline("covers: %s has no systems",emu_name(e)); return; }
    if(!dest[0]){ toast("Set the cover arts folder first"); logline("covers: %s has no cover arts folder",emu_name(e)); return; }
    if(path_inside(g_dl_base,dest)){ toast("The cover arts folder can't be inside romM2NX's downloads folder"); return; }
    mkdir(dest,0777); struct stat st; if(stat(dest,&st)!=0||!S_ISDIR(st.st_mode)){ toast("The cover arts folder isn't there any more. Set it again."); logline("covers: no folder %s",dest); return; }
    g_ue=e; g_us=row; g_under=under_emu; g_get_wait=15; snprintf(g_cvt,sizeof g_cvt,"Looking for installed games"); g_cvl[0]=0; g_cvi=g_cvn=0;
    if(g_nplat==0&&have_server()&&g_user[0]) load_platforms();
    int here=0; for(int i=0;i<g_nplat;i++) if(csv_has(set,g_platforms[i].slug)) here++;
    if(!g_nplat) toast("Your RomM server can't be reached");
    else if(!here){ snprintf(m,sizeof m,"Your library has none of %s's consoles. Check Associated consoles.",emu_name(e)); toast(m); }
    else {
        lib_keep();
        logline("covers: looking for installed games of %s (%s)",emu_name(e),set); int r=cov_gather(set);
        lib_restore();
        if(r==0) toast("Cancelled. Nothing was downloaded.");
        else if(r<0) toast("The server stopped answering. Nothing was downloaded.");
        else if(!g_ncov) toast("No games for these consoles are on this console");
        else {
            char l1[80],l2[300]="",l3[300]; snprintf(l1,sizeof l1,"%d cover%s, for the games on this console:",g_ncov,g_ncov==1?"":"s");
            for(int i=0;i<g_ncov;){ int j=i; while(j<g_ncov&&!strcmp(g_cov[j].sys,g_cov[i].sys)) j++; size_t L=strlen(l2); if(L<220) snprintf(l2+L,sizeof(l2)-L,"%s%s %d",L?",  ":"",g_cov[i].sys,j-i); i=j; }
            snprintf(l3,sizeof l3,"To:  %s",strncmp(dest,"sdmc:",5)?dest:dest+5); const char*L[3]={l1,l2,l3};
            if(confirm("Download cover arts?",L,3,"Pictures there with the same name are replaced.","Download")){
                char tmp[300]; mkdir(SV_TMP,0777); snprintf(tmp,sizeof tmp,"%s/cover",SV_TMP); int got=0,none=0,bad=0,run=0,stop=0; snprintf(g_cvt,sizeof g_cvt,"Downloading cover arts"); g_cvn=g_ncov;
                for(int i=0;i<g_ncov&&!stop;i++){ CovItem*c=&g_cov[i]; const char*ext=NULL; g_cvi=i; copy_field(g_cvl,sizeof g_cvl,c->title); if(!cov_dialog()){ stop=1; break; }
                    int f=cov_fetch(c,tmp,&ext); if(f==-2) stop=1; else if(f==-1){ bad++; logline("covers: no answer for %s",c->title); if(++run>=3) stop=2; }
                    else { run=0; if(f==0){ none++; logline("covers: the server has none for %s",c->title); } else if(cov_store(c,tmp,ext,e,dest)) got++; else bad++; } }
                remove(tmp); { char cd[300]; snprintf(cd,sizeof cd,"%s/%s",g_dl_base,COVERS_DIR); rmdir(cd); } size_t n=snprintf(m,sizeof m,"%s%d cover%s saved",stop==1?"Stopped. ":stop==2?"Lost the server. ":"",got,got==1?"":"s"); if(none) n+=snprintf(m+n,sizeof(m)-n,", %d ha%s none on your server",none,none==1?"s":"ve"); if(bad) snprintf(m+n,sizeof(m)-n,", %d failed (see log.txt)",bad);
                toast(m); g_toast_until=now_sec()+7; logline("covers: %s",m); } } }
    free(g_cov); g_cov=NULL; g_ncov=g_covcap=0; g_get_wait=60; g_under=NULL;
}
// Where RetroArch itself says its thumbnails are; the folder browser opens there.
static const char* ra_thumbs_dir(void){
    static char out[256]; const char*n=ra_find_nro(); char d[256]; copy_field(d,sizeof d,n?n:""); char*sl=strrchr(d,'/'); if(sl)*sl=0; const char*R[]={d,"sdmc:/retroarch","sdmc:/switch/retroarch","sdmc:/switch/RetroArch-Switch2"}; char ln[1024];
    for(int i=0;i<4;i++){ if(!R[i][0]) continue; char p[320]; snprintf(p,sizeof p,"%s/retroarch.cfg",R[i]); FILE*f=fopen(p,"r"); if(!f) continue; out[0]=0;
        while(fgets(ln,sizeof ln,f)){ const char*k=ln+strspn(ln," \t"); if(strncmp(k,"thumbnails_directory",20)) continue; char*v=strchr(ln,'"'),*q=v?strchr(v+1,'"'):NULL; if(!q) continue; *q=0; v++;
            if(v[0]==':') snprintf(out,sizeof out,"%s/%s",R[i],v+1+strspn(v+1,"/\\")); else if(v[0]=='/') snprintf(out,sizeof out,"sdmc:%s",v); else if(!strncmp(v,"sdmc:/",6)) copy_field(out,sizeof out,v); }
        fclose(f); if(out[0]) return out; }
    for(int i=0;i<4;i++){ if(!R[i][0]) continue; snprintf(out,sizeof out,"%s/thumbnails",R[i]); struct stat st; if(stat(out,&st)==0) return out; }
    return "sdmc:/retroarch/thumbnails"; }
// Takes a custom emulator out of the list. Its systems fall back to RetroArch; no files are touched.
static int emu_delete(int e,int row){
    if(e<1||e>g_ncust) return 0; char t[96],l1[160],nm[32]; copy_field(nm,sizeof nm,emu_name(e)); int n=csv_count(emu_consoles(e))-csv_gone(emu_consoles(e)); snprintf(t,sizeof t,"Delete %s from romM2NX?",nm);
    if(n) snprintf(l1,sizeof l1,"Its %d console%s go%s back to RetroArch until you give %s to another emulator.",n,n==1?"":"s",n==1?"es":"",n==1?"it":"them"); else copy_field(l1,sizeof l1,"No consoles are assigned to it.");
    const char*L[2]={l1,"The emulator itself, your games, saves and covers stay on the SD card."}; g_ue=e; g_us=row; g_under=under_emu; int ok=confirm(t,L,2,NULL,"Delete"); g_under=NULL; if(!ok) return 0;
    for(int i=e-1;i<g_ncust-1;i++) g_cust[i]=g_cust[i+1]; memset(&g_cust[--g_ncust],0,sizeof g_cust[0]); save_config(); logline("emulator deleted: %s",nm); snprintf(t,sizeof t,"%s was deleted",nm); toast(t); return 1;
}

// ---- touch hit-tests: return the index a tap lands on, or -1 ----------------
static int topbar_hit(void){
    if(!g_tap || g_tapy<0 || g_tapy>74) return -1;
    for(int i=0;i<3;i++){ float w,x=tab_x(i,&w); if(g_tapx>=x&&g_tapx<x+w) return i; }
    return -1;
}
static int list_row_hit(float top,float rh,int scroll,int count){   // generic vertical list
    if(!g_tap || g_tapy<top || g_tapy>=g_h-48) return -1;
    int idx=scroll+(int)((g_tapy-top)/rh); return (idx>=0 && idx<count)?idx:-1;
}
static int grid_hit(void){
    if(!g_tap) return -1;
    int cols=GRID_COLS; float marginx=40, top=96;
    float cellw=(g_w-2*marginx)/cols, coverw=cellw-24, coverh=coverw*1.35f, cellh=coverh+44;
    int visrows=(int)((g_h-48-top)/cellh); if(visrows<1)visrows=1;
    if(g_tapy<top || g_tapx<marginx || g_tapx>=g_w-marginx) return -1;
    int c=(int)((g_tapx-marginx)/cellw); if(c<0||c>=cols) return -1;
    int rrel=(int)((g_tapy-top)/cellh); if(rrel<0||rrel>=visrows) return -1;
    int v=(g_grid_scroll+rrel)*cols+c; return (v>=0 && v<g_nview)?v:-1;
}
static int detail_hit(void){ if(!g_tap) return -1; for(int b=0;b<D_NBTN;b++){ float x,y,w,h; detail_btn(b,&x,&y,&w,&h); if(hit(x,y,w,h)) return b; } return -1; }

// http:// over the internet: anyone on the way can read the password.
static int plain_ok(const NetAddr*a){
    if(a->tls||net_private(a->host)) return 1; char l[200]; snprintf(l,sizeof l,"%.120s is on the internet, without https.",a->host); const char*L[]={l,"Your RomM password and your games would travel unencrypted."};
    return confirm("Use it without encryption?",L,2,"If your server has https, press B and enter the address with https:// in front.","Use it anyway"); }
#define ADDR_HINT "http://192.168.1.100:8080 or https://romm.example.com"
static void edit_server(void){                               // Settings: the server address
    char e[170]=""; if(g_srv.host[0]) net_text(&g_srv,e,sizeof e); if(!ask("RomM server, e.g. " ADDR_HINT,0,e,sizeof e)) return;
    char*p=e; while(*p==' ') p++; NetAddr a; memset(&a,0,sizeof a); if(*p&&!net_parse(p,&a)){ snprintf(g_conn_result,sizeof g_conn_result,"\"%.60s\" isn't a server address",p); return; }
    if(!strcmp(a.host,g_srv.host)&&!strcmp(a.port,g_srv.port)&&a.tls==g_srv.tls) return; if(*p&&!plain_ok(&a)) return;
    srv_set(&a); g_conn_result[0]=0; save_config(); reset_games(); g_nplat=0; }      // the Library tab connects to the new one

// ---- first-run login splash -------------------------------------------------
static int needs_login(void){ return !have_server() || g_user[0]==0; }
// A branded full-screen frame used between the setup keyboard prompts.
static void splash_frame(const char*line1,const char*line2){
    frame_begin();
    draw_icon("switch-2",g_w*0.5f-70,g_h*0.5f-250,140,1); const char*ttl="romM2NX";
    text(&g_big, g_w*0.5f-text_w(&g_big,ttl)*0.5f, g_h*0.5f-70, ttl,0, g_acc[0],g_acc[1],g_acc[2],1.0f);
    if(line1&&line1[0]) text(&g_font, g_w*0.5f-text_w(&g_font,line1)*0.5f, g_h*0.5f-4, line1,g_w-80, TXT_R,TXT_G,TXT_B,1.0f);
    if(line2&&line2[0]) text(&g_small,g_w*0.5f-text_w(&g_small,line2)*0.5f, g_h*0.5f+34, line2,g_w-80, DIM_R,DIM_G,DIM_B,1.0f);
    frame_end();
}
// Show a splash with an A/B choice; returns 1 for A, 0 for B.
static int splash_prompt(PadState*pad,const char*line1,const char*line2){
    while(appletMainLoop()){
        padUpdate(pad); u64 k=padGetButtonsDown(pad);
        splash_frame(line1,line2);
        if(k&HidNpadButton_A) return 1;
        if(k&HidNpadButton_B) return 0;
    }
    return 0;
}
// First-boot setup: ask for the server address, verify it's reachable, then username + password.
// Runs only when there's no saved login; "Clear saved login" brings it back on the next launch.
static int plain_ok(const NetAddr*a);
static void first_login_flow(PadState*pad){
    for(;;){
        char e[170]=""; if(g_srv.host[0]) net_text(&g_srv,e,sizeof e);
        splash_frame("Welcome. Enter your RomM server address.","http://192.168.1.100:8080  on your home network, or  https://romm.example.com  from anywhere");
        if(!ask("RomM server, e.g. " ADDR_HINT,0,e,sizeof(e)) || !e[0]){
            if(have_server()) break; if(splash_prompt(pad,"romM2NX needs your RomM server's address to show your library.","A: enter it now        B: skip, set it up later in Settings")) continue; return;
        }
        NetAddr a; if(!net_parse(e,&a)){ if(splash_prompt(pad,"That doesn't look like a server address.","A: type it again        B: skip, set it up later in Settings")) continue; return; }
        if(!plain_ok(&a)) continue; srv_set(&a);
        splash_frame("Checking your server...",NULL);
        if(!test_connection()){
            if(splash_prompt(pad, g_conn_result, "A: type it again        B: use it anyway")) continue;
        }
        break;
    }
    { char u[64]=""; copy_field(u,sizeof(u),g_user);
      splash_frame("Now your RomM username.",NULL);
      if(ask("RomM username",0,u,sizeof(u))) copy_field(g_user,sizeof(g_user),u); }
    { char p[64]="";
      splash_frame("And your RomM password.",NULL);
      if(ask("RomM password",1,p,sizeof(p))) copy_field(g_pass,sizeof(g_pass),p); }
    save_config();
}

int main(int argc, char**argv){
    // Remember the path we were launched from, so the self-updater can replace it.
    if(argc>0 && argv[0]){ const char*p=argv[0]; size_t L=strlen(p);
        if(L>4 && !strcasecmp(p+L-4,".nro")) copy_field(g_self_nro,sizeof(g_self_nro),p); }
    padConfigureInput(1,HidNpadStyleSet_NpadStandard); PadState pad; padInitializeDefault(&pad); g_pad=&pad;
    hidInitializeTouchScreen();
    mkdir("sdmc:/switch",0777); mkdir(BASE_DIR,0777);
    // Big TCP buffers = wide receive window = downloads can hit real LAN speed.
    SocketInitConfig scfg = *socketGetDefaultInitConfig();
    scfg.tcp_tx_buf_size     = 0x40000;    // 256 KB
    scfg.tcp_rx_buf_size     = 0x100000;   // 1 MB
    scfg.tcp_tx_buf_max_size = 0x100000;   // 1 MB
    scfg.tcp_rx_buf_max_size = 0x400000;   // 4 MB
    scfg.sb_efficiency       = 8;
    scfg.num_bsd_sessions    = 12;         // room for several concurrent download streams
    Result src=socketInitialize(&scfg);
    if(R_FAILED(src)){ logline("sockets: large config rejected (0x%x), trying smaller",(unsigned)src);
        scfg.num_bsd_sessions=8; scfg.sb_efficiency=4; src=socketInitialize(&scfg); }
    if(R_FAILED(src)){ logline("sockets: smaller config rejected (0x%x) - using DEFAULT (small buffers, 3 sessions)",(unsigned)src);
        socketInitializeDefault(); }
    else logline("sockets: custom config active (rx %u KB, max %u KB, efficiency %u, sessions %u)",
                 (unsigned)(scfg.tcp_rx_buf_size/1024),(unsigned)(scfg.tcp_rx_buf_max_size/1024),(unsigned)scfg.sb_efficiency,(unsigned)scfg.num_bsd_sessions);
    logline("romM2NX " ROMM_VER);
    curl_global_init(CURL_GLOBAL_DEFAULT);   // for the HTTPS self-updater

    load_config();                           // before the first frame, so it already has the right look
    if(gl_init()<0){ return 1; }
    apply_theme();
    plInitialize(PlServiceType_User);
    PlFontData fd; bool havefont = R_SUCCEEDED(plGetSharedFontByType(&fd,PlSharedFontType_Standard));
    if(havefont){ const unsigned char*tt=(const unsigned char*)fd.address; bake_font(&g_font,tt,26.0f); bake_font(&g_big,tt,40.0f); bake_font(&g_mid,tt,22.0f); bake_font(&g_small,tt,18.5f); }
    else logline("shared font load failed");

    bg_start();
    uz_cleanup(); inst_load();   // remembered download locations (rom id -> on-disk path) for reliable install detection
    if(needs_login()) first_login_flow(&pad);   // first boot (or after Clear saved login): guided setup
    if(strcmp(g_seenver,ROMM_VER)!=0){ g_changelog=1; g_cl_first=1; g_cl_scroll=0; }   // first launch of a new version
    Mode lmode=MODE_PLATFORMS; int psel=0, gsel=0, dsel=0, ssel=0, bsel=0, rasel=0, pssel=0, emusel=0, svsel=0;
    if(have_server()&&g_user[0]&&load_platforms()>0){ g_tab=0; lmode=MODE_PLATFORMS; }
    else if(have_server()&&g_user[0]&&build_offline_library()>0){ g_tab=0; lmode=MODE_LIST; }   // server unreachable: show downloaded games
    else g_tab=2;   // no server/login yet -> start on Settings

    if(g_nplat>0) last_game_check();         // came back from a game? send its save if that is switched on

    while(appletMainLoop()){
        covers_pump();
        padUpdate(&pad); u64 k=padGetButtonsDown(&pad);
        if(k&HidNpadButton_Plus){
            if(g_dl.active || g_qcount>0 || g_uz.st){
                if(now_sec()<g_quit_until){ stop_downloads(); break; }   // second press within the window: stop and quit
                g_quit_until=now_sec()+4.0;
                char m[96];
                if(g_dl.active) snprintf(m,sizeof(m),"Download in progress - press + again to quit");
                else if(g_uz.st) snprintf(m,sizeof(m),"Unzipping a game - press + again to stop and quit");
                else            snprintf(m,sizeof(m),"%d queued - press + again to quit",g_qcount);
                toast(m);
            } else break;
        }
        // Hold-to-repeat for the d-pad / stick directions: after a short delay, a held
        // direction fires repeatedly so you can scroll long lists without tapping each step.
        { static const u64 RPT = HidNpadButton_Up|HidNpadButton_Down|HidNpadButton_Left|HidNpadButton_Right
                                |HidNpadButton_StickLUp|HidNpadButton_StickLDown|HidNpadButton_StickLLeft|HidNpadButton_StickLRight;
          u64 held=padGetButtons(&pad)&RPT; double tnow=now_sec();
          static u64 rpt_mask=0; static double rpt_next=0;
          if(held!=rpt_mask){ rpt_mask=held; rpt_next=tnow+0.40; }        // direction changed: wait before repeating
          else if(held && tnow>=rpt_next){ k|=held; rpt_next=tnow+0.07; } // steady hold: repeat ~14x/sec
        }
        pump_download();   // advance any background download
        uz_pump(0);        // and any unzipping
        start_next();      // begin the next queued download when idle

        // touchscreen: a press+release that didn't move is a tap; a moved finger drags.
        // Coordinates are in UI pixels (the panel is 1280x720).
        g_tap=0; HidTouchScreenState ts={0};
        if(hidGetTouchScreenStates(&ts,1) && ts.count>0){
            float tx=ts.touches[0].x*(float)g_w/1280.0f, ty=ts.touches[0].y*(float)g_h/720.0f;
            if(!g_was_touch){ g_touch_sx=tx; g_touch_sy=ty; g_touch_lasty=ty; g_touch_dragged=0; g_drag_accum=0; }
            else { float dy=ty-g_touch_lasty; g_touch_lasty=ty;
                   if(fabsf(ty-g_touch_sy)>14) g_touch_dragged=1;
                   if(g_touch_dragged) g_drag_accum+=dy; }
            g_was_touch=1;
        } else {
            if(g_was_touch && !g_touch_dragged){ g_tap=1; g_tapx=g_touch_sx; g_tapy=g_touch_sy; }
            g_was_touch=0; g_drag_accum=0;
        }

        // Tapping a tab works from ANY screen, including Settings sub-menus and the browser.
        { int th=topbar_hit(); if(th>=0){
            g_fb.active=0; g_cp.active=0; g_subscreen=SUB_MAIN; changelog_dismiss();
            if(lmode==MODE_DETAIL||lmode==MODE_SAVES) lmode=MODE_LIST; if(peek_close(&gsel)) lmode=g_pk.lmode;
            if(th!=g_tab){ g_tab=th; if(g_tab==1)scan_downloads();
                if(g_tab==0&&g_nplat==0&&have_server()&&g_user[0]){ if(load_platforms()>0)lmode=MODE_PLATFORMS; else if(build_offline_library()>0)lmode=MODE_LIST; } }
            g_tap=0;
        } }

        // L/R shoulder buttons switch tabs - works from the detail screen AND the settings
        // sub-menus (which it closes on the way out). Only a true picker (folder/console) or
        // the connection-result screen holds L/R for itself.
        int modal = (g_tab==0 && lmode==MODE_RESULT) || g_fb.active || g_cp.active;
        if(!modal){
            int nt=g_tab;
            if(k&HidNpadButton_R)nt=(g_tab+1)%3; else if(k&HidNpadButton_L)nt=(g_tab+2)%3;
            if(nt!=g_tab){ if(lmode==MODE_DETAIL||lmode==MODE_SAVES)lmode=MODE_LIST; if(peek_close(&gsel)) lmode=g_pk.lmode; g_subscreen=SUB_MAIN; changelog_dismiss(); g_tab=nt;
                if(g_tab==1)scan_downloads();
                if(g_tab==0&&g_nplat==0&&have_server()&&g_user[0]){ if(load_platforms()>0)lmode=MODE_PLATFORMS; else if(build_offline_library()>0)lmode=MODE_LIST; }
            }
        }

        // Changelog overlay. Shown here (after the tab/L-R handlers) so L/R or a tab tap can leave it.
        if(g_changelog){
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)) g_cl_scroll++;
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(g_cl_scroll>0)g_cl_scroll--; }
            if(k&(HidNpadButton_A|HidNpadButton_B)) changelog_dismiss();
            if(g_changelog){ draw_changelog(g_cl_scroll, !g_cl_first); continue; }
        }

        // Update-ready prompt (after a download finishes): A restarts into the new build, B defers.
        if(g_upd_state==6){
            if(k&HidNpadButton_A){ apply_update_and_restart(); if(g_launch) break; continue; }
            if(k&HidNpadButton_B){ if(g_upd_tmp[0]) remove(g_upd_tmp); g_upd_tmp[0]=0; g_upd_state=2;
                copy_field(g_result,sizeof(g_result),"Update ready - install it anytime from Check for updates"); continue; }
            draw_update_done_modal(); continue;
        }

        if(g_tab==0){                      // ---------- Library ----------
            if(lmode==MODE_LIST||lmode==MODE_DETAIL) list_pump(&gsel);
            if(lmode==MODE_PLATFORMS){
                { int th=plat_hit(); if(th>=0){ psel=th; k|=HidNpadButton_A; g_tap=0; } }
                int col=g_pview?1:PG_COLS;
                { int d=consume_drag(g_pview?PL_ROWH:PG_CH); if(d) psel-=d*col; }
                if(k&HidNpadButton_Y){ g_pview^=1; g_plat_scroll=0; g_plat_px=0; save_config(); }
                if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(psel+col<g_nplat) psel+=col; else if(psel/col<(g_nplat-1)/col) psel=g_nplat-1; }
                if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(psel-col>=0) psel-=col; }
                if(!g_pview&&(k&(HidNpadButton_Right|HidNpadButton_StickLRight))) psel++;
                if(!g_pview&&(k&(HidNpadButton_Left|HidNpadButton_StickLLeft))) psel--;
                if(psel>g_nplat-1) psel=g_nplat-1; if(psel<0) psel=0;
                if(k&HidNpadButton_A){ g_search[0]=0; g_searchq[0]=0;   // fresh platform: drop any prior search
                    if(g_nplat>0 && load_games_for_platform(g_platforms[psel].id,g_platforms[psel].name)>0){ gsel=0; lmode=MODE_LIST; refresh_installed(); rebuild_view(); } }
                if(k&HidNpadButton_X){                         // X: search every system at once
                    char q[64]; q[0]=0;
                    if(ask("Search all systems by name",0,q,sizeof(q)) && q[0]){
                        copy_field(g_search,sizeof(g_search),q); build_searchq();
                        if(load_search_all()>0){ gsel=0; lmode=MODE_LIST; refresh_installed(); rebuild_view(); g_grid_scroll=0; g_grid_px=0;
                            toast(g_nview? "Results from all systems" : "No matches"); }
                        else toast("No matches");
                    }
                }
                draw_platforms(psel);
            } else if(lmode==MODE_LIST){
                if(k&HidNpadButton_Y){ g_view^=1; g_grid_scroll=0; g_grid_px=0; save_config(); }   // covers <-> list
                // --- search / sort / filter (operate on the whole system, so pull all pages first) ---
                if(k&HidNpadButton_X){                         // X: edit the name search ("" clears it) - server-side
                    char q[64]; copy_field(q,sizeof(q),g_search);
                    if(ask("Search this system by name (leave blank to clear)",0,q,sizeof(q))){
                        copy_field(g_search,sizeof(g_search),q); build_searchq();
                        load_games_for_platform(g_cur_pid,g_cur_platform); refresh_installed(); rebuild_view();
                        gsel=0; g_grid_scroll=0; g_grid_px=0;
                        if(g_search[0]) toast(g_nview? "Search applied" : "No matches"); else toast("Search cleared");
                    }
                }
                if(k&HidNpadButton_ZL){                        // ZL: cycle filter All -> Installed -> Not installed
                    int cur=(gsel>=0&&gsel<g_nview)?g_vidx[gsel]:-1;
                    g_filter=(g_filter+1)%3; rebuild_view();
                    gsel=0; for(int v=0;v<g_nview;v++) if(g_vidx[v]==cur){ gsel=v; break; }
                    g_grid_scroll=0; g_grid_px=0; toast(FILTER_NAMES[g_filter]);
                }
                if(k&HidNpadButton_ZR){                        // ZR: cycle sort A-Z -> Z-A -> Installed first
                    int cur=(gsel>=0&&gsel<g_nview)?g_vidx[gsel]:-1;
                    g_sort=(g_sort+1)%3; rebuild_view();
                    gsel=0; for(int v=0;v<g_nview;v++) if(g_vidx[v]==cur){ gsel=v; break; }
                    g_grid_scroll=0; g_grid_px=0; toast(SORT_NAMES[g_sort]);
                }
                if(g_view){                                    // text list: one column, up/down by 1
                    { int th=list_text_hit(); if(th>=0){ gsel=th; k|=HidNpadButton_A; g_tap=0; } }
                    { int s=consume_drag(LV_ROWH); if(s){ gsel-=s; } }
                    if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ gsel++; }
                    if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ gsel--; }
                } else {                                       // cover grid
                    { int th=grid_hit(); if(th>=0){ gsel=th; k|=HidNpadButton_A; g_tap=0; } }
                    { float ch=((g_w-80)/(float)GRID_COLS-24)*1.35f+44; int s=consume_drag(ch); if(s){ gsel-=s*GRID_COLS; } }
                    if(k&(HidNpadButton_Right|HidNpadButton_StickLRight)){ gsel++; }
                    if(k&(HidNpadButton_Left|HidNpadButton_StickLLeft)){ gsel--; }
                    if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(gsel+GRID_COLS<g_nview)gsel+=GRID_COLS; }
                    if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(gsel-GRID_COLS>=0)gsel-=GRID_COLS; }
                }
                if(gsel>g_nview-1)gsel=g_nview-1; if(gsel<0)gsel=0;   // clamp to the (possibly filtered) view
                if((k&HidNpadButton_StickR) && g_nview>0 && gsel>=0 && gsel<g_nview) launch_game(&g_games[g_vidx[gsel]]);  // RS: launch straight away
                if((k&HidNpadButton_A) && g_nview>0){ lmode=MODE_DETAIL;
                    bsel=(gsel>=0&&gsel<g_nview&&g_games[g_vidx[gsel]].installed)?D_PLAY:D_DOWNLOAD; g_detail_open_t=now_sec(); }
                if(k&HidNpadButton_B){ if(g_cur_pid!=-1) lmode=MODE_PLATFORMS; }   // offline flat list (-1) has no systems screen to go back to
                if(g_view) draw_list_text(gsel); else draw_list(gsel);
            } else if(lmode==MODE_SAVES){
                if(!saves_input(k)) lmode=MODE_DETAIL;
                if(lmode==MODE_SAVES){ draw_saves(); sv_idle(); } else draw_detail(g_vidx[gsel],bsel);
            } else {  // MODE_DETAIL — navigable buttons: Download / Open in emulator + full-width Delete
                if(gsel<0||gsel>=g_nview){ lmode=MODE_LIST; }   // the view shifted under us (e.g. a filter hid this game)
                else {
                Game*gg=&g_games[g_vidx[gsel]]; if(bsel==D_DOWNLOAD&&gg->installed&&!uz_btn(gg)) bsel=D_PLAY;   // it just finished
                { int th=detail_hit(); if(th>=0){ bsel=th; k|=HidNpadButton_A; g_tap=0; } }
                // [Play|Download] / [Saves & states] / [Delete]
                if(k&(HidNpadButton_Left|HidNpadButton_StickLLeft)){ if(bsel==D_DOWNLOAD)bsel=D_PLAY; }
                if(k&(HidNpadButton_Right|HidNpadButton_StickLRight)){ if(bsel==D_PLAY&&(!gg->installed||uz_btn(gg)))bsel=D_DOWNLOAD; }
                if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(bsel==D_DELETE)bsel=D_SAVES; else if(bsel==D_SAVES)bsel=gg->installed?D_PLAY:D_DOWNLOAD; }
                if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(bsel==D_DOWNLOAD||bsel==D_PLAY)bsel=D_SAVES; else if(bsel==D_SAVES)bsel=D_DELETE; }
                if(k&HidNpadButton_StickR) launch_game(gg);
                if(bsel!=D_DELETE) g_del_confirm_until=0;           // leaving Delete cancels the pending confirm
                if(k&HidNpadButton_A){
                    switch(bsel){
                        case D_DOWNLOAD: if(uz_btn(gg)){ uz_press(gg); break; } if(gg->installed){ toast("Already on this console"); break; } enqueue_dl(gg);
                            toast(g_dl.active||g_uz.st ? "Added to the download queue" : "Download started"); break;
                        case D_SAVES:    open_saves(gg); lmode=MODE_SAVES; break;
                        case D_PLAY:     launch_game(gg);       break;
                        case D_DELETE: { char rp[700];
                            if(uz_on(gg->id)){ toast("This game is being unzipped. Stop that first"); break; } if(!game_local_path(gg,rp,sizeof(rp))){ toast("Nothing to delete - not downloaded"); break; }
                            if(now_sec()<g_del_confirm_until){ g_del_confirm_until=0; delete_game(gg); refresh_installed(); rebuild_view();
                                if(gsel>=g_nview)gsel=g_nview-1; if(gsel<0)gsel=0; if(g_nview==0)lmode=MODE_LIST; }
                            else { g_del_confirm_until=now_sec()+4.0; toast("Press Delete again to remove this download"); }
                            break; }
                    } }
                else if(k&HidNpadButton_B){ lmode=MODE_LIST; }
                }
                if(g_pk.on&&lmode==MODE_LIST){ if(peek_close(&gsel)) lmode=g_pk.lmode; g_tab=1; scan_downloads(); if(dsel>g_ndlf-1) dsel=g_ndlf-1; if(dsel<0) dsel=0; draw_downloads(dsel); }      // back to where it was opened
                else if(lmode==MODE_SAVES) draw_saves();
                else if(lmode==MODE_DETAIL && gsel>=0 && gsel<g_nview) draw_detail(g_vidx[gsel],bsel);
                else if(g_view)draw_list_text(gsel); else draw_list(gsel);
            }
        } else if(g_tab==1){               // ---------- Downloads ----------
            { int top=dl_panel()?200:90;
              int th=list_row_hit((float)top,42,g_dl_scroll,g_ndlf), id=0, go=0; if(th>=0){ dsel=th; g_tap=0; go=1; }
              else if(g_tap&&top==200&&g_tapy>=86&&g_tapy<188){ g_tap=0; id=g_dl.active?g_dl.id:g_uz.st?g_uz.id:g_dl.id; go=id>0; }      // the game at the top
              if((k&HidNpadButton_A)&&g_ndlf>0) go=1;
              if(go){ if(dsel>g_ndlf-1)dsel=g_ndlf-1; if(dsel<0)dsel=0; if(peek_open(id,id?NULL:g_dlf[dsel],lmode,gsel)){ g_dlf_confirm_until=0; g_tab=0; lmode=MODE_DETAIL; gsel=0; bsel=g_games[g_vidx[0]].installed?D_PLAY:D_DOWNLOAD; g_detail_open_t=now_sec(); draw_detail(g_vidx[0],bsel); continue; } } }
            { int s=consume_drag(42); if(s){ dsel-=s; if(dsel<0)dsel=0; else if(dsel>g_ndlf-1)dsel=g_ndlf-1; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(dsel<g_ndlf-1)dsel++; g_dlf_confirm_until=0; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(dsel>0)dsel--; g_dlf_confirm_until=0; }
            if(k&HidNpadButton_Y && g_qcount>0){ clear_queue(); toast("Queue cleared"); }   // Y: drop everything still waiting
            if(k&HidNpadButton_Minus && dsel>=0 && dsel<g_ndlf){      // Minus: delete the selected file - TWO presses
                if(now_sec()<g_dlf_confirm_until && g_dlf_confirm_idx==dsel){   // second press within the window: delete
                    g_dlf_confirm_until=0; g_dlf_confirm_idx=-1;
                    char p[700]; snprintf(p,sizeof(p),"%s/%s",g_dl_base,g_dlf[dsel]);
                    if(uz_busy_file(p)) toast("This game is being unzipped. Stop that first, on its page");
                    else if(remove(p)==0){ inst_drop_path(p);
                        for(int i=dsel;i<g_ndlf-1;i++){ copy_field(g_dlf[i],sizeof(g_dlf[i]),g_dlf[i+1]); g_dlfsz[i]=g_dlfsz[i+1]; }
                        g_ndlf--; if(dsel>g_ndlf-1)dsel=g_ndlf-1; if(dsel<0)dsel=0;
                        refresh_installed(); toast("Deleted from SD card");
                    } else toast("Delete failed");
                } else {                                                        // first press: arm + warn, nothing deleted yet
                    g_dlf_confirm_until=now_sec()+4.0; g_dlf_confirm_idx=dsel;
                    const char*bn=strrchr(g_dlf[dsel],'/'); bn=bn?bn+1:g_dlf[dsel];
                    char m[220]; snprintf(m,sizeof(m),"Delete \"%s\" from the SD card? Press Minus again to confirm",bn);
                    toast(m);
                }
            }
            if(dsel>g_ndlf-1)dsel=g_ndlf-1; if(dsel<0)dsel=0;
            draw_downloads(dsel);
        } else if(g_fb.active){             // ---------- Folder / file browser (from Settings) ----------
            { int rows=g_fb.n+(fb_is_root(g_fb.path)?0:1);
              int th=list_row_hit(156,42,g_fb_scroll,rows); if(th>=0){ g_fb.sel=th; k|=HidNpadButton_A; g_tap=0; }
              int s=consume_drag(42); if(s){ g_fb.sel-=s; if(g_fb.sel<0)g_fb.sel=0; else if(g_fb.sel>rows-1)g_fb.sel=rows-1; } }
            fb_input(k);
            if(g_fb.active) draw_fb();
            else if(g_subscreen==SUB_RA) draw_ra_settings(rasel);
            else if(g_subscreen==SUB_CUST) draw_emu_settings(g_cur_emu,pssel);
            else if(g_subscreen==SUB_SERVER) draw_server_settings(svsel);
            else draw_settings(ssel);
        } else if(g_cp.active){            // ---------- Settings > console picker ----------
            { int nr=cpick_rows(), th=list_row_hit(92,46,g_cp_scroll,nr); if(th>=0){ g_cp.sel=th; k|=HidNpadButton_A; g_tap=0; }
              int s=consume_drag(46); if(s){ g_cp.sel-=s; if(g_cp.sel<0)g_cp.sel=0; else if(g_cp.sel>nr-1)g_cp.sel=nr>0?nr-1:0; } }
            cpick_input(k);
            if(g_cp.active) draw_cpick();
            else if(g_subscreen==SUB_RA) draw_ra_settings(rasel);
            else if(g_subscreen==SUB_CUST) draw_emu_settings(g_cur_emu,pssel);
            else draw_settings(ssel);
        } else if(g_subscreen==SUB_EMU){   // ---------- Settings > Emulator settings list ----------
            int n=nemu(), rows=n+1;        // emulators + the "Add a new emulator" row
            { int th=list_row_hit(96,64,g_emu_scroll,rows); if(th>=0){ emusel=th; k|=HidNpadButton_A; g_tap=0; } }
            { int s=consume_drag(64); if(s){ emusel-=s; if(emusel<0)emusel=0; else if(emusel>rows-1)emusel=rows-1; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(emusel<rows-1)emusel++; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(emusel>0)emusel--; }
            if(emusel>rows-1)emusel=rows-1; if(emusel<0)emusel=0;
            if(k&HidNpadButton_A){
                if(emusel==0){ g_subscreen=SUB_RA; rasel=0; g_ra_scroll=0; g_result[0]=0; }
                else if(emusel<n){ g_cur_emu=emusel; g_subscreen=SUB_CUST; pssel=0; g_cust_scroll=0; g_result[0]=0; }
                else {   // "Add a new emulator"
                    char nm[32]=""; if(g_ncust>=MAX_CUST){ snprintf(g_result,sizeof(g_result),"Emulator limit reached"); }
                    else if(ask("New emulator name (e.g. Dolphin)",0,nm,sizeof(nm)) && nm[0]){
                        CustEmu*c=&g_cust[g_ncust]; memset(c,0,sizeof(*c)); copy_field(c->name,sizeof(c->name),nm);
                        g_ncust++; g_cur_emu=g_ncust; pssel=0; g_cust_scroll=0; g_subscreen=SUB_CUST; save_config(); g_result[0]=0; }
                }
            }
            if(k&HidNpadButton_B){ g_subscreen=SUB_MAIN; g_result[0]=0; }
            draw_emu_list(emusel);
        } else if(g_subscreen==SUB_RA){    // ---------- Settings > RetroArch sub-screen ----------
            int ratot=ra_row_count();
            { int th=list_row_hit(96,64,g_ra_scroll,ratot); if(th>=0){ rasel=th; k|=HidNpadButton_A; g_tap=0; } }
            { int s=consume_drag(64); if(s){ rasel-=s; if(rasel<0)rasel=0; else if(rasel>ratot-1)rasel=ratot-1; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(rasel<ratot-1)rasel++; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(rasel>0)rasel--; }
            if(rasel>ratot-1)rasel=ratot-1; if(rasel<0)rasel=0;   // associated consoles may have changed
            if(rasel==R_DUPES){ if(k&(HidNpadButton_Right|HidNpadButton_StickLRight)) dupes_step(0,1); if(k&(HidNpadButton_Left|HidNpadButton_StickLLeft)) dupes_step(0,-1); }
            if(k&HidNpadButton_A){
                if(rasel==R_NRO){ g_result[0]=0; fb_open(FB_RA_NRO, g_ranro[0]?g_ranro:"sdmc:/switch"); }
                else if(rasel==R_PLAYLIST){ g_result[0]=0; fb_open(FB_RA_PLAYLIST,g_ra_dir); }
                else if(rasel==R_SAVES){ g_result[0]=0; fb_open(FB_RA_SAVES,g_sav_dir); }
                else if(rasel==R_STATES){ g_result[0]=0; fb_open(FB_RA_STATES,g_sta_dir); }
                else if(rasel==R_CONSOLES){ g_result[0]=0; cpick_open(0,0); }
                else if(rasel==R_UNZIP){ g_result[0]=0; cpick_open(0,1); }
                else if(rasel==R_COVERS){ g_result[0]=0; fb_open(FB_RA_COVERS, g_ra_covers[0]?g_ra_covers:ra_thumbs_dir()); }
                else if(rasel==R_GETCOV){ g_result[0]=0; covers_run(0,rasel); }
                else if(rasel==R_DUPES) dupes_step(0,1);
                else if(rasel==R_REBUILD){ int ns=rebuild_all_playlists(); snprintf(g_result,sizeof(g_result),"Rebuilt %d playlist(s) - reload playlists in RetroArch",ns); }
            }
            if(k&HidNpadButton_B){ g_subscreen=SUB_EMU; g_result[0]=0; }
            if(g_subscreen==SUB_RA) draw_ra_settings(rasel); else draw_emu_list(emusel);
        } else if(g_subscreen==SUB_CUST){   // ---------- Settings > one custom emulator ----------
            int e=g_cur_emu;
            { int th=list_row_hit(96,64,g_cust_scroll,NPSET); if(th>=0){ pssel=th; k|=HidNpadButton_A; g_tap=0; } }
            { int s=consume_drag(64); if(s){ pssel-=s; if(pssel<0)pssel=0; else if(pssel>NPSET-1)pssel=NPSET-1; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(pssel<NPSET-1)pssel++; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(pssel>0)pssel--; }
            if(pssel==P_DUPES&&e>=1&&e<=g_ncust){ if(k&(HidNpadButton_Right|HidNpadButton_StickLRight)) dupes_step(e,1); if(k&(HidNpadButton_Left|HidNpadButton_StickLLeft)) dupes_step(e,-1); }
            if(k&HidNpadButton_A && e>=1 && e<=g_ncust){
                if(pssel==P_NRO){ g_result[0]=0; fb_open(FB_CUST_NRO, emu_nro(e)[0]?emu_nro(e):"sdmc:/switch"); g_fb.emu=e; }
                else if(pssel==P_GAMES){ g_result[0]=0; fb_open(FB_CUST_GAMES, emu_games(e)[0]?emu_games(e):"sdmc:/switch"); g_fb.emu=e; }
                else if(pssel==P_SAVES){ g_result[0]=0; fb_open(FB_CUST_SAVES, emu_sav(e)[0]?emu_sav(e):"sdmc:/switch"); g_fb.emu=e; }
                else if(pssel==P_STATES){ g_result[0]=0; fb_open(FB_CUST_STATES, emu_sta(e)[0]?emu_sta(e):"sdmc:/switch"); g_fb.emu=e; }
                else if(pssel==P_COVERS){ g_result[0]=0; fb_open(FB_CUST_COVERS, emu_covers(e)[0]?emu_covers(e):"sdmc:/switch"); g_fb.emu=e; }
                else if(pssel==P_GETCOV){ g_result[0]=0; covers_run(e,pssel); }
                else if(pssel==P_DUPES) dupes_step(e,1);
                else if(pssel==P_DELETE){ g_result[0]=0; if(emu_delete(e,pssel)){ g_subscreen=SUB_EMU; emusel=e<nemu()?e:nemu()-1; g_cur_emu=1; pssel=0; } }
                else if(pssel==P_CONSOLES){ g_result[0]=0; cpick_open(e,0); }
                else if(pssel==P_UNZIP){ g_result[0]=0; cpick_open(e,1); }
                else if(pssel==P_MENU){ g_cust[e-1].menu = !g_cust[e-1].menu; save_config(); g_result[0]=0; }
            }
            if(k&HidNpadButton_B){ g_subscreen=SUB_EMU; g_result[0]=0; }
            if(g_cp.active) draw_cpick(); else if(g_subscreen==SUB_CUST) draw_emu_settings(g_cur_emu,pssel); else draw_emu_list(emusel);
        } else if(g_subscreen==SUB_SERVER){   // ---------- Settings > Server setup ----------
            { int th=list_row_hit(96,64,0,NSVSET); if(th>=0){ svsel=th; k|=HidNpadButton_A; g_tap=0; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(svsel<NSVSET-1)svsel++; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(svsel>0)svsel--; }
            if(svsel>NSVSET-1)svsel=NSVSET-1; if(svsel<0)svsel=0;
            if(k&HidNpadButton_A){
                if(svsel==SV_SERVER) edit_server();
                else if(svsel==SV_USER){ char e[64]; copy_field(e,sizeof(e),g_user); if(ask("RomM username",0,e,sizeof(e))){ copy_field(g_user,sizeof(g_user),e); save_config(); } }
                else if(svsel==SV_PASS){ char e[64]=""; if(ask("RomM password",1,e,sizeof(e))){ copy_field(g_pass,sizeof(g_pass),e); save_config(); } }
                else if(svsel==SV_TEST){ copy_field(g_conn_result,sizeof(g_conn_result),"Testing connection..."); draw_server_settings(svsel); test_connection(); }
                else if(svsel==SV_DLDIR){ g_result[0]=0; fb_open(FB_DLDIR,g_dl_base); }
                else if(svsel==SV_BETA){ g_beta=!g_beta; g_upd_state=0; g_result[0]=0; save_config(); }
                else if(svsel==SV_CLEAR){ g_user[0]=0; g_pass[0]=0; g_conn_result[0]=0; save_config();
                    snprintf(g_result,sizeof(g_result),"Login cleared - setup returns on next launch"); }
            }
            if(k&HidNpadButton_B){ g_subscreen=SUB_MAIN; g_result[0]=0; }
            if(g_subscreen==SUB_SERVER) draw_server_settings(svsel); else draw_settings(ssel);
        } else if(g_subscreen==SUB_MISS){  // ---------- Settings > Missing downloads ----------
            int nrows=g_nmiss+1;           // per-system rows + the "Download all" row
            { int th=list_row_hit(96,64,g_miss_scroll,nrows); if(th>=0){ ssel=th; k|=HidNpadButton_A; g_tap=0; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(ssel<nrows-1)ssel++; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(ssel>0)ssel--; }
            if(ssel>nrows-1)ssel=nrows-1; if(ssel<0)ssel=0;
            if(k&HidNpadButton_A){
                if(ssel==g_nmiss){ if(g_miss_total>0){ char w[40]; snprintf(w,sizeof w,"%d system%s",g_nmiss,g_nmiss==1?"":"s"); g_misel=ssel; queue_missing(0,w,under_miss); } }
                else if(g_nmiss>0){ load_missing_games(g_miss[ssel].pid); g_subscreen=SUB_MISSG; gsel=0; g_missg_scroll=0; g_result[0]=0; }
            }
            if(k&HidNpadButton_Y && ssel<g_nmiss){ g_misel=ssel; queue_missing(g_miss[ssel].pid,plat_name(g_miss[ssel].pid),under_miss); }
            if(k&HidNpadButton_B){ g_subscreen=SUB_MAIN; ssel=S_MISSING; g_result[0]=0; }
            draw_miss(ssel);
        } else if(g_subscreen==SUB_MISSG){ // ---------- Settings > Missing downloads > one system ----------
            int nrows=g_nmg+1;             // per-game rows + the "Queue all" row
            { int th=list_row_hit(96,58,g_missg_scroll,nrows); if(th>=0){ gsel=th; k|=HidNpadButton_A; g_tap=0; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(gsel<nrows-1)gsel++; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(gsel>0)gsel--; }
            if(gsel>nrows-1)gsel=nrows-1; if(gsel<0)gsel=0;
            if(k&HidNpadButton_A){
                if(gsel==g_nmg){ if(g_nmg>0){ g_migsel=gsel; queue_missing(g_mg[0].pid,plat_name(g_mg[0].pid),under_missg); } }
                else if(gsel<g_nmg){ enqueue_q(g_mg[gsel].id,g_mg[gsel].name,g_mg[gsel].slug); start_next();
                        char m[96]; snprintf(m,sizeof(m),"Queued %s",g_mg[gsel].name); toast(m); }
            }
            if(k&HidNpadButton_B){ g_subscreen=SUB_MISS; g_result[0]=0; }
            draw_missg(gsel);
        } else {                           // ---------- Settings (main) ----------
            { int th=list_row_hit(88,SET_RH,0,NSET); if(th>=0){ ssel=th; k|=HidNpadButton_A; g_tap=0; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(ssel<NSET-1)ssel++; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(ssel>0)ssel--; }
            if(ssel==S_LOOK){ int d=(k&(HidNpadButton_Right|HidNpadButton_StickLRight))?1:(k&(HidNpadButton_Left|HidNpadButton_StickLLeft))?NLOOKS-1:0; if(d){ g_look=(look()-LOOKS+d)%NLOOKS; save_config(); } }
            if(ssel==S_AUTOSAVE&&(k&(HidNpadButton_Right|HidNpadButton_StickLRight|HidNpadButton_Left|HidNpadButton_StickLLeft))) k|=HidNpadButton_A;
            if(ssel==S_THEME){
                if(k&(HidNpadButton_Right|HidNpadButton_StickLRight)){ g_accent=g_accent+1>=NTHEMES?-1:g_accent+1; save_config(); }
                if(k&(HidNpadButton_Left|HidNpadButton_StickLLeft)){ g_accent=g_accent<0?NTHEMES-1:g_accent-1; save_config(); }
            }
            if(k&HidNpadButton_A){
                if(ssel==S_SERVERSETUP){ g_subscreen=SUB_SERVER; svsel=0; g_result[0]=0; }
                else if(ssel==S_MISSING){ g_result[0]=0; if(!g_nplat&&have_server()&&g_user[0]) load_platforms();
                    int r=g_nplat?scan_missing():-1; if(r==1){ g_subscreen=SUB_MISS; ssel=0; g_miss_scroll=0; } else toast(r?"Your RomM server isn't answering":"Scan cancelled"); }
                else if(ssel==S_THEME){ g_accent=g_accent+1>=NTHEMES?-1:g_accent+1; save_config(); }
                else if(ssel==S_LOOK){ g_look=(look()-LOOKS+1)%NLOOKS; save_config(); }
                else if(ssel==S_AUTOSAVE){ g_autosave^=1; save_config(); }
                else if(ssel==S_EMU){ g_subscreen=SUB_EMU; emusel=0; g_result[0]=0; }
                else if(ssel==S_UPDATE){ if(g_upd_state==2) do_update();
                    else { copy_field(g_result,sizeof(g_result),"Checking GitHub for updates..."); draw_settings(ssel); check_update(); } }
                else if(ssel==S_CHANGELOG){ g_changelog=1; g_cl_scroll=0; g_cl_first=0; }
            }
            draw_settings(ssel);
        }

        if(g_launch) break;   // a game asked to launch via RetroArch; exit so hbloader chain-loads it
    }

    uz_quit(); bg_stop();
    if(havefont) plExit();
    eglMakeCurrent(g_dpy,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
    eglDestroyContext(g_dpy,g_ctx); eglDestroySurface(g_dpy,g_surf); eglTerminate(g_dpy);
    socketExit();
    return 0;
}
