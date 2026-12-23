// SPDX-License-Identifier: MIT
// Author: porkchopkiller
// romM2NX — a native RomM client for the jailbroken Switch 2 (kaiHEN / Ounce).
// GLES UI (dark RomM theme) with system-font text. Backend: config, auth, browse,
// parallel chunked ROM download, plus save / save-state upload to the RomM server.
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
#include <dirent.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <switch.h>
#include <curl/curl.h>     // HTTPS, for the GitHub self-updater only (RomM traffic still uses raw sockets)
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include "cJSON.h"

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
#define PAGE_LIMIT  50
#define MAX_GAMES   1000
#define MAX_TEX     256
#define GRID_COLS   6

// ---- RomM-ish dark theme colors (0..1) ----
#define BG_R 0.075f
#define BG_G 0.082f
#define BG_B 0.102f
#define PANEL_R 0.12f
#define PANEL_G 0.13f
#define PANEL_B 0.16f
#define TXT_R 0.92f
#define TXT_G 0.93f
#define TXT_B 0.96f
#define ROMM_VER "1.06"
// Save / save-state sync UI. 1 = include it (beta channel). 0 = omit the game-menu
// Upload/Download save & state buttons and their settings rows (main 1.03 release).
// The Makefile can override this with -DROMM_SAVESYNC=0.
#ifndef ROMM_SAVESYNC
#define ROMM_SAVESYNC 0
#endif
#define DIM_R 0.55f
#define DIM_G 0.58f
#define DIM_B 0.66f

// ------------------------------------------------------------------ backend
static char g_host[128] = "", g_port[8] = "", g_user[64] = "", g_pass[64] = "";
static char g_resp[524288];
static unsigned char g_img[1<<20];   // 1 MB scratch for cover downloads

typedef struct { int id; char name[128]; char platform[48]; char slug[32]; char path[256];
                 char fsname[160];                                     // RomM fs_name: the exact on-disk filename it downloads as
                 char cover[256]; GLuint tex; int texw, texh; int cover_state; int installed;
                 char desc[768]; int desc_state; long size; } Game;  // cover_state/desc_state: 0 untried,1 loaded,2 none
static Game g_games[MAX_GAMES];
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
static int  g_filter = 0;        // 0 = all, 1 = installed only, 2 = not installed
static int  g_vidx[MAX_GAMES];
static int  g_nview  = 0;
static const char* SORT_NAMES[3]   = {"A-Z","Z-A","Installed first"};
static const char* FILTER_NAMES[3] = {"All","Installed","Not installed"};
static void rebuild_view(void);   // defined below; called after each load

#define NTHEMES 15
// the first five keep their old slots so a saved theme index still means the same color
static const float THEMES[NTHEMES][3] = {
    {0.47f,0.40f,0.92f},{0.20f,0.55f,0.95f},{0.90f,0.33f,0.42f},{0.24f,0.74f,0.55f},{0.95f,0.60f,0.20f},
    {0.10f,0.66f,0.66f},{0.93f,0.42f,0.71f},{0.96f,0.82f,0.25f},{0.30f,0.80f,0.95f},{0.33f,0.30f,0.75f},
    {0.62f,0.85f,0.25f},{0.75f,0.12f,0.24f},{0.85f,0.65f,0.13f},{0.45f,0.52f,0.60f},{0.92f,0.92f,0.95f} };
static const char* THEME_NAMES[NTHEMES] = {"Purple","Blue","Red","Green","Orange",
    "Teal","Pink","Yellow","Cyan","Indigo","Lime","Crimson","Gold","Slate","White"};
static float g_acc[3] = {0.47f,0.40f,0.92f};
static float g_on[3]  = {1.0f,1.0f,1.0f};   // text color that stays legible on top of the accent
static int   g_theme = 0;
static int   g_beta  = 0;             // update channel: 0 = stable releases only, 1 = include pre-releases
static char  g_conn_result[96] = ""; // last "Test server connection" outcome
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
#define CONSOLE_CSV 640
static char  g_ra_consoles[CONSOLE_CSV]  = "";
// User-defined emulators. RetroArch is emulator 0 (uses the g_ra_* / g_sav_dir / g_sta_dir
// globals above); emulator index e>=1 is g_cust[e-1]. A fresh install has none of these -
// the user adds them from Settings > Emulator settings > Add a new emulator.
#define MAX_CUST 16
typedef struct { char name[32], nro[256], games[256], sav[256], sta[256];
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

typedef struct { int active, sock, state, id; FILE*f; long done, total; char name[128]; char slug[32]; char fname[256];
                 long rate_last_bytes; double rate_last_t; float rate; } DL; // id=RomM rom id; name=display, fname=on-disk file; state: 1 active,2 done,3 fail
static DL g_dl = { .sock=-1 };
#define MAX_QUEUE 512
typedef struct { int id; char name[128]; char slug[32]; } QItem;
static QItem g_queue[MAX_QUEUE]; static int g_qhead=0, g_qcount=0;

typedef enum { MODE_MENU, MODE_PLATFORMS, MODE_LIST, MODE_DETAIL, MODE_RESULT } Mode;
static char g_result[256] = "";

#define MAX_PLATFORMS 128
typedef struct { int id; char name[64]; char slug[48]; int count; } Platform;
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
    strncpy(dst, src, n - 1); dst[n - 1] = 0;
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
static const char* emu_playlist(int e){ return (e>=1&&e<=g_ncust)?"" : g_ra_dir; }
static const char* emu_saveext(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].saveext : ".srm"; }
static const char* emu_stateext(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].stateext : ".state"; }
// Save-naming mode: 0 = by ROM filename (RetroArch, SW2 family, Dolphin, melonDS), 1 = by disc/game id (PPSSPP).
static int emu_idmode(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].idmode : 0; }   // RetroArch = filename
static int emu_menu(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].menu : 0; }        // 0 = boot into the game
static const char* emu_games(int e){ return (e>=1&&e<=g_ncust)?g_cust[e-1].games : ""; }
// The nth comma-separated entry of a CSV set (0-based). 1 on success.
static int csv_nth(const char*csv,int idx,char*out,int osz){
    int i=0; for(const char*p=csv;*p;){ const char*e=strchr(p,','); size_t n=e?(size_t)(e-p):strlen(p);
        if(i==idx){ if((int)n>=osz)n=osz-1; memcpy(out,p,n); out[n]=0; return 1; }
        i++; if(!e) break; p=e+1; }
    return 0;
}
// RetroArch per-console extension override. kind: 0 save, 1 state. Falls back to .srm/.state.
static void ra_console_ext(const char*slug,int kind,char*out,int osz){
    copy_field(out,osz, kind?".state":".srm");                 // default
    if(!slug[0]) return;
    size_t sl=strlen(slug);
    for(const char*p=g_ra_exts;*p;){ const char*e=strchr(p,';'); size_t n=e?(size_t)(e-p):strlen(p);
        if(n>sl+1 && !strncasecmp(p,slug,sl) && p[sl]=='|'){
            const char*s=p+sl+1; const char*bar=memchr(s,'|',n-sl-1);   // s = saveext, after | = stateext
            if(bar){ if(kind==0){ size_t L=(size_t)(bar-s); if(L){ if((int)L>=osz)L=osz-1; memcpy(out,s,L); out[L]=0; } }
                     else { const char*t=bar+1; size_t L=n-(size_t)(t-p); if(L){ if((int)L>=osz)L=osz-1; memcpy(out,t,L); out[L]=0; } } }
            return; }
        if(!e) break; p=e+1; }
}
static void ra_console_ext_set(const char*slug,int kind,const char*val){
    char cur_s[16],cur_t[16]; ra_console_ext(slug,0,cur_s,sizeof cur_s); ra_console_ext(slug,1,cur_t,sizeof cur_t);
    if(kind==0) copy_field(cur_s,sizeof cur_s,val); else copy_field(cur_t,sizeof cur_t,val);
    // rebuild g_ra_exts without this slug, then append the new entry
    char out[RA_EXTS_MAX]; int o=0; size_t sl=strlen(slug);
    for(const char*p=g_ra_exts;*p;){ const char*e=strchr(p,';'); size_t n=e?(size_t)(e-p):strlen(p);
        int same=(n>sl && !strncasecmp(p,slug,sl) && p[sl]=='|');
        if(!same && n){ if(o && o<(int)sizeof(out)-1) out[o++]=';';
            for(size_t i=0;i<n && o<(int)sizeof(out)-1;i++) out[o++]=p[i]; }
        if(!e) break; p=e+1; }
    out[o]=0;
    char entry[64]; snprintf(entry,sizeof entry,"%s|%s|%s",slug,cur_s,cur_t);
    if(o && o<(int)sizeof(out)-1) out[o++]=';'; for(const char*q=entry;*q && o<(int)sizeof(out)-1;q++) out[o++]=*q; out[o]=0;
    copy_field(g_ra_exts,sizeof(g_ra_exts),out);
}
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

static void apply_theme(void){ if(g_theme<0||g_theme>=NTHEMES)g_theme=0; g_acc[0]=THEMES[g_theme][0]; g_acc[1]=THEMES[g_theme][1]; g_acc[2]=THEMES[g_theme][2];
    float L=0.299f*g_acc[0]+0.587f*g_acc[1]+0.114f*g_acc[2];   // perceived brightness of the accent
    if(L>0.6f){ g_on[0]=0.06f; g_on[1]=0.07f; g_on[2]=0.09f; }  // light accent -> dark text
    else      { g_on[0]=g_on[1]=g_on[2]=1.0f; }                 // dark accent  -> white text
}
static void save_config(void){ FILE*f=fopen(CONFIG_PATH,"w"); if(!f)return;
    fprintf(f,"host=%s\nport=%s\nuser=%s\npass=%s\ndlbase=%s\nraplaylists=%s\nsavesdir=%s\nstatesdir=%s\nranro=%s\n"
              "raconsoles=%s\nraexts=%s\nseenver=%s\ntheme=%d\nbeta=%d\nncust=%d\n",
            g_host,g_port,g_user,g_pass,g_dl_base,g_ra_dir,g_sav_dir,g_sta_dir,g_ranro,
            g_ra_consoles,g_ra_exts,g_seenver,g_theme,g_beta,g_ncust);
    for(int i=0;i<g_ncust;i++){ CustEmu*c=&g_cust[i];
        fprintf(f,"cust%d_name=%s\ncust%d_nro=%s\ncust%d_games=%s\ncust%d_sav=%s\ncust%d_sta=%s\n"
                  "cust%d_consoles=%s\ncust%d_saveext=%s\ncust%d_stateext=%s\ncust%d_idmode=%d\ncust%d_menu=%d\n",
            i,c->name, i,c->nro, i,c->games, i,c->sav, i,c->sta, i,c->consoles, i,c->saveext, i,c->stateext, i,c->idmode, i,c->menu); }
    fclose(f); }
static void load_config(void){
    FILE*f=fopen(CONFIG_PATH,"r"); if(!f){apply_theme();return;} char line[320];
    CustEmu mps2, mpsp; memset(&mps2,0,sizeof(mps2)); memset(&mpsp,0,sizeof(mpsp));
    int seen_ps2=0, seen_psp=0, newfmt=0;              // old ps2/psp keys migrate into custom emulators
    while(fgets(line,sizeof(line),f)){ char*nl=strpbrk(line,"\r\n"); if(nl)*nl=0; char*eq=strchr(line,'='); if(!eq)continue; *eq=0;
        const char*k=line,*v=eq+1;
        if(!strcmp(k,"host"))copy_field(g_host,sizeof(g_host),v);
        else if(!strcmp(k,"port"))copy_field(g_port,sizeof(g_port),v);
        else if(!strcmp(k,"user"))copy_field(g_user,sizeof(g_user),v);
        else if(!strcmp(k,"pass"))copy_field(g_pass,sizeof(g_pass),v);
        else if(!strcmp(k,"dlbase")){ if(v[0])copy_field(g_dl_base,sizeof(g_dl_base),v); }
        else if(!strcmp(k,"raplaylists")){ if(v[0])copy_field(g_ra_dir,sizeof(g_ra_dir),v); }
        else if(!strcmp(k,"savesdir")){ if(v[0])copy_field(g_sav_dir,sizeof(g_sav_dir),v); }
        else if(!strcmp(k,"statesdir")){ if(v[0])copy_field(g_sta_dir,sizeof(g_sta_dir),v); }
        else if(!strcmp(k,"ranro")){ if(v[0])copy_field(g_ranro,sizeof(g_ranro),v); }
        else if(!strcmp(k,"raconsoles")){ copy_field(g_ra_consoles,sizeof(g_ra_consoles),v); }
        else if(!strcmp(k,"raexts")){ copy_field(g_ra_exts,sizeof(g_ra_exts),v); }
        else if(!strcmp(k,"seenver")){ copy_field(g_seenver,sizeof(g_seenver),v); }
        else if(!strcmp(k,"theme"))g_theme=atoi(v);
        else if(!strcmp(k,"beta"))g_beta=atoi(v)?1:0;
        else if(!strcmp(k,"ncust")){ int n=atoi(v); if(n>g_ncust && n<=MAX_CUST)g_ncust=n; newfmt=1; }
        else if(!strncmp(k,"cust",4) && k[4]>='0' && k[4]<='9'){     // cust<N>_<field>=value
            int idx=atoi(k+4); const char*us=strchr(k+4,'_');
            if(us && idx>=0 && idx<MAX_CUST){ const char*fld=us+1; CustEmu*c=&g_cust[idx]; newfmt=1;
                if(idx+1>g_ncust) g_ncust=idx+1;
                if(!strcmp(fld,"name"))copy_field(c->name,sizeof(c->name),v);
                else if(!strcmp(fld,"nro"))copy_field(c->nro,sizeof(c->nro),v);
                else if(!strcmp(fld,"games"))copy_field(c->games,sizeof(c->games),v);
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

static int connect_timeout(int sock, struct sockaddr*addr, socklen_t alen, int ms){
    int flags=fcntl(sock,F_GETFL,0); fcntl(sock,F_SETFL,flags|O_NONBLOCK);
    int r=connect(sock,addr,alen); if(r==0){fcntl(sock,F_SETFL,flags);return 0;}
    if(errno!=EINPROGRESS)return -1;
    struct pollfd pfd={.fd=sock,.events=POLLOUT}; r=poll(&pfd,1,ms);
    if(r==0){errno=ETIMEDOUT;return -1;} if(r<0)return -1;
    int se=0; socklen_t sl=sizeof(se); getsockopt(sock,SOL_SOCKET,SO_ERROR,&se,&sl); fcntl(sock,F_SETFL,flags);
    if(se!=0){errno=se;return -1;} return 0;
}
static int http_open_ex(const char*host,const char*port,const char*path,const char*auth,const char*extra){
    struct addrinfo hints,*res=NULL; memset(&hints,0,sizeof(hints)); hints.ai_family=AF_INET; hints.ai_socktype=SOCK_STREAM;
    int gai=getaddrinfo(host,port,&hints,&res); if(gai!=0||!res){logline("getaddrinfo: %s",gai_strerror(gai)); return -1;}
    int sock=socket(res->ai_family,res->ai_socktype,res->ai_protocol); if(sock<0){logline("socket failed"); freeaddrinfo(res); return -1;}
    struct timeval tv={.tv_sec=RECV_TIMEOUT_SEC,.tv_usec=0}; setsockopt(sock,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof(tv));
    int rb=1<<21; setsockopt(sock,SOL_SOCKET,SO_RCVBUF,&rb,sizeof(rb));
    if(connect_timeout(sock,res->ai_addr,res->ai_addrlen,CONNECT_TIMEOUT_MS)<0){logline("connect: %s",strerror(errno)); close(sock); freeaddrinfo(res); return -1;}
    freeaddrinfo(res);
    char req[1024]; int rl=snprintf(req,sizeof(req),
        "GET %s HTTP/1.1\r\nHost: %s:%s\r\nUser-Agent: romM2NX/0.2\r\nAccept: */*\r\n%s%sConnection: close\r\n\r\n",
        path,host,port, auth?auth:"", extra?extra:"");
    if(send(sock,req,rl,0)<0){logline("send failed"); close(sock); return -1;} return sock;
}
static int http_open(const char*host,const char*port,const char*path,const char*auth){
    return http_open_ex(host,port,path,auth,NULL);
}
static int http_get(const char*host,const char*port,const char*path,const char*auth,char*buf,int bufsize){
    int sock=http_open(host,port,path,auth); if(sock<0)return -1;
    int total=0,n; while(total<bufsize-1){ n=recv(sock,buf+total,bufsize-1-total,0); if(n>0){total+=n;continue;} if(n==0)break; logline("recv stopped: %s",strerror(errno)); break; }
    buf[total]=0; close(sock); return total;
}

// Send every byte of buf (send() may deliver partial writes). 0 ok, -1 on error.
static int send_all(int sock,const char*buf,long len){ long off=0;
    while(off<len){ ssize_t s=send(sock,buf+off,(size_t)(len-off),0); if(s<=0) return -1; off+=s; } return 0; }

// multipart/form-data POST of one in-memory file field (e.g. saveFile / stateFile).
// Returns the HTTP status code (200/201 = success) or -1 on a transport error.
// Any response body is written to resp for logging.
static int http_post_file(const char*host,const char*port,const char*path,const char*auth,
                          const char*field,const char*filename,
                          const unsigned char*data,long dlen,char*resp,int respsize){
    struct addrinfo hints,*res=NULL; memset(&hints,0,sizeof(hints)); hints.ai_family=AF_INET; hints.ai_socktype=SOCK_STREAM;
    int gai=getaddrinfo(host,port,&hints,&res); if(gai!=0||!res){logline("post getaddrinfo: %s",gai_strerror(gai)); return -1;}
    int sock=socket(res->ai_family,res->ai_socktype,res->ai_protocol); if(sock<0){freeaddrinfo(res); return -1;}
    struct timeval tv={.tv_sec=RECV_TIMEOUT_SEC,.tv_usec=0}; setsockopt(sock,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof(tv));
    if(connect_timeout(sock,res->ai_addr,res->ai_addrlen,CONNECT_TIMEOUT_MS)<0){logline("post connect: %s",strerror(errno)); close(sock); freeaddrinfo(res); return -1;}
    freeaddrinfo(res);
    const char*bnd="----romM2NXboundaryZx9Qp7";          // fixed; binary save data won't contain this ASCII run
    char pre[640];
    int prelen=snprintf(pre,sizeof(pre),
        "--%s\r\nContent-Disposition: form-data; name=\"%s\"; filename=\"%s\"\r\n"
        "Content-Type: application/octet-stream\r\n\r\n", bnd,field,filename);
    char epi[64]; int epilen=snprintf(epi,sizeof(epi),"\r\n--%s--\r\n",bnd);
    long bodylen=(long)prelen+dlen+(long)epilen;
    char hdr[1200]; int hlen=snprintf(hdr,sizeof(hdr),
        "POST %s HTTP/1.1\r\nHost: %s:%s\r\nUser-Agent: romM2NX/0.2\r\nAccept: */*\r\n%s"
        "Content-Type: multipart/form-data; boundary=%s\r\nContent-Length: %ld\r\nConnection: close\r\n\r\n",
        path,host,port, auth?auth:"", bnd, bodylen);
    if(send_all(sock,hdr,hlen)<0 || send_all(sock,pre,prelen)<0 ||
       send_all(sock,(const char*)data,dlen)<0 || send_all(sock,epi,epilen)<0){
        logline("post send failed"); close(sock); return -1; }
    int total=0,n; while(total<respsize-1){ n=recv(sock,resp+total,respsize-1-total,0); if(n>0){total+=n;continue;} break; }
    resp[total]=0; close(sock);
    int code=-1; const char*sp=strchr(resp,' '); if(sp) code=atoi(sp+1);   // "HTTP/1.1 <code> ..."
    logline("POST %s -> %d (%ld-byte body)",path,code,bodylen);
    return code;
}

typedef void (*ProgCb)(const char*name,long done,long total);
static void fat_safe_name(char*s);   // defined below; used by the single-stream downloader too

static long http_download(const char*host,const char*port,const char*path,const char*auth,
                          const char*save_dir,const char*fallback,const char*dlname,ProgCb cb){
    int sock=http_open(host,port,path,auth); if(sock<0)return -1;
    char hdr[8192]; int hlen=0,n; const char*bodystart=NULL; int bodyinhdr=0;
    while(hlen<(int)sizeof(hdr)-1){ n=recv(sock,hdr+hlen,sizeof(hdr)-1-hlen,0); if(n<=0)break; hlen+=n; hdr[hlen]=0;
        char*p=strstr(hdr,"\r\n\r\n"); if(p){bodystart=p+4; bodyinhdr=hlen-(int)(bodystart-hdr); break;} }
    if(!bodystart){logline("no headers"); close(sock); return -1;}
    char fl[80]; int i=0; while(hdr[i]&&hdr[i]!='\r'&&i<(int)sizeof(fl)-1){fl[i]=hdr[i];i++;} fl[i]=0;
    logline("DL status: %s",fl);
    if(!strstr(fl," 200")){close(sock); return -1;}
    long clen=-1; const char*cl=ci_find(hdr,"content-length:"); if(cl)clen=strtol(cl+strlen("content-length:"),NULL,10);
    char fname[256]=""; const char*cd=ci_find(hdr,"content-disposition:");
    if(cd){ const char*fn=ci_find(cd,"filename="); if(fn){ fn+=strlen("filename="); if(*fn=='"')fn++; int j=0;
        while(*fn&&*fn!='"'&&*fn!=';'&&*fn!='\r'&&*fn!='\n'&&j<(int)sizeof(fname)-1) fname[j++]=*fn++; fname[j]=0; } }
    if(!fname[0])copy_field(fname,sizeof(fname),fallback); url_decode(fname);
    fat_safe_name(fname); if(!fname[0])copy_field(fname,sizeof(fname),"download.bin");
    char full[384]; snprintf(full,sizeof(full),"%s/%s",save_dir,fname);
    FILE*out=fopen(full,"wb"); if(!out){logline("cannot open %s",full); close(sock); return -1;}
    logline("saving as %s",fname);
    long written=0,lastshown=0;
    if(bodyinhdr>0){fwrite(bodystart,1,bodyinhdr,out); written+=bodyinhdr;}
    if(cb)cb(dlname,written,clen);
    static char buf[65536];
    while((n=recv(sock,buf,sizeof(buf),0))>0){ fwrite(buf,1,n,out); written+=n;
        if(written-lastshown>1048576){ lastshown=written; if(cb)cb(dlname,written,clen); } }
    fclose(out); close(sock);
    if(cb)cb(dlname,written,clen);
    return written;
}

static int ask(const char*guide,int password,char*out,int outsize){
    SwkbdConfig kbd; swkbdCreate(&kbd,0); swkbdConfigMakePresetDefault(&kbd); swkbdConfigSetGuideText(&kbd,guide);
    if(out[0])swkbdConfigSetInitialText(&kbd,out); if(password)swkbdConfigSetPasswordFlag(&kbd,1);
    swkbdConfigSetStringLenMax(&kbd,outsize-1); Result rc=swkbdShow(&kbd,out,outsize); swkbdClose(&kbd); return R_SUCCEEDED(rc);
}
static int status_is_200(const char*resp){ char fl[160]; int i=0; while(resp[i]&&resp[i]!='\r'&&resp[i]!='\n'&&i<159){fl[i]=resp[i];i++;} fl[i]=0; logline("Status: %s",fl); return strstr(fl," 200")!=NULL; }

static void reset_games(void){
    for(int i=0;i<g_ngames;i++) if(g_games[i].tex){ glDeleteTextures(1,&g_games[i].tex); g_games[i].tex=0; }
    g_ngames=0; g_total=0; g_offset=0; g_texcount=0;
}
// Append one page of games to g_games (does not reset). Returns # added, or -1 on error.
static void fold_ascii(char*dst,size_t n,const char*src);   // defined below; accent-folds display names
static int parse_append(const char*body){
    cJSON*root=cJSON_Parse(body); if(!root)return -1;
    cJSON*items=cJSON_GetObjectItemCaseSensitive(root,"items"); if(!cJSON_IsArray(items)){cJSON_Delete(root);return -1;}
    cJSON*jtot=cJSON_GetObjectItem(root,"total"); if(cJSON_IsNumber(jtot))g_total=jtot->valueint;
    int n=cJSON_GetArraySize(items), added=0;
    for(int i=0;i<n&&g_ngames<MAX_GAMES;i++){ cJSON*it=cJSON_GetArrayItem(items,i);
        cJSON*jid=cJSON_GetObjectItem(it,"id"),*jname=cJSON_GetObjectItem(it,"name"),*jfs=cJSON_GetObjectItem(it,"fs_name"),
             *jplat=cJSON_GetObjectItem(it,"platform_display_name"),*jpath=cJSON_GetObjectItem(it,"full_path");
        Game*g=&g_games[g_ngames]; g->id=cJSON_IsNumber(jid)?jid->valueint:0;
        const char*nm=(cJSON_IsString(jname)&&jname->valuestring[0])?jname->valuestring:(cJSON_IsString(jfs)?jfs->valuestring:"(unknown)");
        fold_ascii(g->name,sizeof(g->name),nm);   // é -> e etc. so names render and match cleanly
        copy_field(g->platform,sizeof(g->platform),cJSON_IsString(jplat)?jplat->valuestring:"?");
        cJSON*jslug=cJSON_GetObjectItem(it,"platform_slug");
        copy_field(g->slug,sizeof(g->slug),cJSON_IsString(jslug)?jslug->valuestring:"");
        copy_field(g->path,sizeof(g->path),cJSON_IsString(jpath)?jpath->valuestring:"");
        copy_field(g->fsname,sizeof(g->fsname),cJSON_IsString(jfs)?jfs->valuestring:"");   // exact download filename, for install detection
        cJSON*jsz=cJSON_GetObjectItem(it,"fs_size_bytes"); g->size=cJSON_IsNumber(jsz)?(long)jsz->valuedouble:0;
        cJSON*jcov=cJSON_GetObjectItem(it,"path_cover_small");
        copy_field(g->cover,sizeof(g->cover),cJSON_IsString(jcov)?jcov->valuestring:"");
        char*qm=strchr(g->cover,'?'); if(qm)*qm=0;   // drop ?ts= cache-buster
        g->tex=0; g->texw=g->texh=0; g->cover_state=0; g->installed=0;
        // description: RomM usually carries an IGDB "summary" on the rom; if present, grab it now,
        // otherwise leave desc_state=0 so the detail screen lazily fetches the full rom record.
        g->desc[0]=0; g->desc_state=0;
        cJSON*jsum=cJSON_GetObjectItem(it,"summary");
        if(cJSON_IsString(jsum)&&jsum->valuestring[0]){ copy_field(g->desc,sizeof(g->desc),jsum->valuestring); g->desc_state=1; }
        g_ngames++; added++; }
    cJSON_Delete(root); return added;
}
static int parse_games(const char*body){ reset_games(); return parse_append(body); }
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
// Ping the RomM server (/api/heartbeat is public). Returns 1 if reachable with HTTP 200.
// Fills g_conn_result with a human-readable outcome either way.
static int test_connection(void){
    if(g_host[0]==0){ copy_field(g_conn_result,sizeof(g_conn_result),"Set a server address first"); return 0; }
    char auth[320]; make_auth(auth,sizeof(auth));
    int got=http_get(g_host,g_port,"/api/heartbeat",auth,g_resp,sizeof(g_resp));
    if(got<=0){ snprintf(g_conn_result,sizeof(g_conn_result),"Can't reach %s:%s - check the address and Wi-Fi",g_host,g_port[0]?g_port:"-"); return 0; }
    if(status_is_200(g_resp)){ snprintf(g_conn_result,sizeof(g_conn_result),"Connected to %s:%s",g_host,g_port); return 1; }
    snprintf(g_conn_result,sizeof(g_conn_result),"Reached %s:%s, but it didn't answer OK (check port/login)",g_host,g_port);
    return 0;
}
static int load_games(void){
    if(g_host[0]==0){logline("Set server first"); return -1;}
    if(g_user[0]==0){ if(!ask("RomM username",0,g_user,sizeof(g_user)))return -1; if(!ask("RomM password",1,g_pass,sizeof(g_pass))){g_user[0]=0;return -1;} }
    char auth[320]; make_auth(auth,sizeof(auth)); logline("Loading games from %s:%s",g_host,g_port);
    char path[224]; snprintf(path,sizeof(path),"/api/roms?limit=%d&offset=0%s",PAGE_LIMIT,g_searchq);
    int got=http_get(g_host,g_port,path,auth,g_resp,sizeof(g_resp)); if(got<=0){logline("no reply"); return -1;}
    if(!status_is_200(g_resp)){ logline("login/perm problem - clearing"); g_user[0]=0; g_pass[0]=0; return -1; }
    char*body=strstr(g_resp,"\r\n\r\n"); body=body?body+4:g_resp;
    int n=parse_games(body); if(n<0){logline("parse failed"); return -1;} save_config(); logline("Parsed %d games",n); return n;
}

static int load_platforms(void){
    if(g_host[0]==0){logline("Set server first"); return -1;}
    if(g_user[0]==0){ if(!ask("RomM username",0,g_user,sizeof(g_user)))return -1; if(!ask("RomM password",1,g_pass,sizeof(g_pass))){g_user[0]=0;return -1;} }
    char auth[320]; make_auth(auth,sizeof(auth));
    int got=http_get(g_host,g_port,"/api/platforms",auth,g_resp,sizeof(g_resp)); if(got<=0){logline("no reply (platforms)"); return -1;}
    if(!status_is_200(g_resp)){ logline("platforms not 200 - clearing login"); g_user[0]=0; g_pass[0]=0; return -1; }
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
        cJSON*jsl=cJSON_GetObjectItem(it,"slug"); copy_field(p->slug,sizeof(p->slug),cJSON_IsString(jsl)?jsl->valuestring:"");
        g_nplat++; }
    cJSON_Delete(root); save_config(); logline("Parsed %d platforms",g_nplat); return g_nplat;
}

static int load_games_for_platform(int pid, const char*pname){
    reset_games(); g_cur_pid=pid; copy_field(g_cur_platform,sizeof(g_cur_platform),pname?pname:"");
    char auth[320]; make_auth(auth,sizeof(auth));
    char path[224]; snprintf(path,sizeof(path),"/api/roms?platform_ids=%d&limit=%d&offset=0%s",pid,PAGE_LIMIT,g_searchq);
    logline("Loading platform %d (%s)",pid,pname?pname:"");
    int got=http_get(g_host,g_port,path,auth,g_resp,sizeof(g_resp)); if(got<=0){logline("no reply"); return -1;}
    if(!status_is_200(g_resp)){logline("roms not 200"); return -1;}
    char*body=strstr(g_resp,"\r\n\r\n"); body=body?body+4:g_resp;
    int added=parse_append(body); if(added<0){logline("parse failed"); return -1;}
    g_offset=g_ngames; rebuild_view();   // search is applied server-side via g_searchq; build filter/sort view
    logline("Loaded %d of %d games",g_ngames,g_total); return g_ngames;
}
// Search the whole library (all platforms) via the server-side search term.
static int load_search_all(void){
    reset_games(); g_cur_pid=0; copy_field(g_cur_platform,sizeof(g_cur_platform),"Search");
    char auth[320]; make_auth(auth,sizeof(auth));
    char path[224]; snprintf(path,sizeof(path),"/api/roms?limit=%d&offset=0%s",PAGE_LIMIT,g_searchq);
    logline("Search all: %s",g_search);
    int got=http_get(g_host,g_port,path,auth,g_resp,sizeof(g_resp)); if(got<=0){logline("no reply (search)"); return -1;}
    if(!status_is_200(g_resp)){logline("search not 200"); return -1;}
    char*body=strstr(g_resp,"\r\n\r\n"); body=body?body+4:g_resp;
    int added=parse_append(body); if(added<0){logline("parse failed"); return -1;}
    g_offset=g_ngames; rebuild_view(); logline("Search: %d of %d games",g_ngames,g_total); return g_ngames;
}

// Fetch the next page for the current platform and append. Returns # added.
static int load_more(void){
    if(g_ngames>=g_total || g_ngames>=MAX_GAMES) return 0;
    char auth[320]; make_auth(auth,sizeof(auth));
    char path[224];
    if(g_cur_pid) snprintf(path,sizeof(path),"/api/roms?platform_ids=%d&limit=%d&offset=%d%s",g_cur_pid,PAGE_LIMIT,g_offset,g_searchq);
    else          snprintf(path,sizeof(path),"/api/roms?limit=%d&offset=%d%s",PAGE_LIMIT,g_offset,g_searchq);
    int got=http_get(g_host,g_port,path,auth,g_resp,sizeof(g_resp)); if(got<=0) return 0;
    if(!status_is_200(g_resp)) return 0;
    char*body=strstr(g_resp,"\r\n\r\n"); body=body?body+4:g_resp;
    int added=parse_append(body); if(added>0){ g_offset+=added; logline("Loaded more: %d of %d",g_ngames,g_total); rebuild_view(); }
    return added;
}
// Pull every remaining page for this platform, so search/sort/filter see the whole set.
static void load_all_pages(void){ int guard=0; while(g_ngames<g_total && g_ngames<MAX_GAMES && guard<500){ if(load_more()<=0) break; guard++; } }

static int vcmp(const void*a,const void*b){     // comparator over g_games indices
    const Game*ga=&g_games[*(const int*)a], *gb=&g_games[*(const int*)b];
    if(g_sort==2 && ga->installed!=gb->installed) return gb->installed - ga->installed;   // installed first
    int c=strcasecmp(ga->name,gb->name); return g_sort==1 ? -c : c;
}
// Case-insensitive substring test (ASCII), avoiding a ctype.h dependency.
// Rebuild g_vidx from g_games applying the installed filter, then sort.
// (Search is done server-side via g_searchq, so g_games already holds only matching games.)
static void rebuild_view(void){
    g_nview=0;
    for(int i=0;i<g_ngames;i++){
        if(g_filter==1 && !g_games[i].installed) continue;
        if(g_filter==2 &&  g_games[i].installed) continue;
        g_vidx[g_nview++]=i;
    }
    if(g_nview>1) qsort(g_vidx,g_nview,sizeof(int),vcmp);
}

// ------------------------------------------------------------------ GLES UI
typedef struct { GLuint tex; stbtt_bakedchar cd[96]; float px; } Font;
static Font g_font, g_big, g_small;
static EGLDisplay g_dpy; static EGLSurface g_surf; static EGLContext g_ctx;
static int g_w = 1280, g_h = 720;
static GLuint g_prog, g_vao, g_vbo;
static GLint u_screen, u_color, u_tex, u_mode;

static const char *VS =
    "#version 300 es\nlayout(location=0) in vec2 aPos;layout(location=1) in vec2 aUV;"
    "uniform vec2 uScreen;out vec2 vUV;void main(){vec2 p=aPos/uScreen*2.0-1.0;p.y=-p.y;"
    "gl_Position=vec4(p,0.0,1.0);vUV=aUV;}";
static const char *FS =
    "#version 300 es\nprecision mediump float;in vec2 vUV;uniform sampler2D uTex;"
    "uniform vec4 uColor;uniform int uMode;out vec4 frag;void main(){"
    "if(uMode==1){float a=texture(uTex,vUV).r;frag=vec4(uColor.rgb,uColor.a*a);}"
    "else if(uMode==2){frag=texture(uTex,vUV);}else{frag=uColor;}}";

static GLuint compile(GLenum t, const char*src){ GLuint s=glCreateShader(t); glShaderSource(s,1,&src,NULL); glCompileShader(s);
    GLint ok; glGetShaderiv(s,GL_COMPILE_STATUS,&ok); if(!ok){char l[512]; glGetShaderInfoLog(s,512,NULL,l); logline("shader: %s",l);} return s; }

static int gl_init(void){
    g_dpy=eglGetDisplay(EGL_DEFAULT_DISPLAY); if(!eglInitialize(g_dpy,NULL,NULL)){logline("eglInitialize fail");return -1;}
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint cfga[]={EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
    EGLConfig cfg; EGLint ncfg; if(!eglChooseConfig(g_dpy,cfga,&cfg,1,&ncfg)||ncfg==0){logline("eglChooseConfig fail");return -1;}
    g_surf=eglCreateWindowSurface(g_dpy,cfg,nwindowGetDefault(),NULL); if(g_surf==EGL_NO_SURFACE){logline("surface fail");return -1;}
    EGLint ctxa[]={EGL_CONTEXT_MAJOR_VERSION,3,EGL_NONE}; g_ctx=eglCreateContext(g_dpy,cfg,EGL_NO_CONTEXT,ctxa);
    if(g_ctx==EGL_NO_CONTEXT){logline("context fail");return -1;}
    eglMakeCurrent(g_dpy,g_surf,g_surf,g_ctx);
    EGLint w=1280,h=720; eglQuerySurface(g_dpy,g_surf,EGL_WIDTH,&w); eglQuerySurface(g_dpy,g_surf,EGL_HEIGHT,&h); g_w=w; g_h=h;

    GLuint vs=compile(GL_VERTEX_SHADER,VS), fs=compile(GL_FRAGMENT_SHADER,FS);
    g_prog=glCreateProgram(); glAttachShader(g_prog,vs); glAttachShader(g_prog,fs); glLinkProgram(g_prog);
    u_screen=glGetUniformLocation(g_prog,"uScreen"); u_color=glGetUniformLocation(g_prog,"uColor");
    u_tex=glGetUniformLocation(g_prog,"uTex"); u_mode=glGetUniformLocation(g_prog,"uMode");

    glGenVertexArrays(1,&g_vao); glBindVertexArray(g_vao);
    glGenBuffers(1,&g_vbo); glBindBuffer(GL_ARRAY_BUFFER,g_vbo);
    glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,4*sizeof(float),(void*)0);
    glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,4*sizeof(float),(void*)(2*sizeof(float)));
    glEnableVertexAttribArray(0); glEnableVertexAttribArray(1);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    return 0;
}

static void bake_font(Font*f,const unsigned char*ttf,float px){
    f->px=px; int AW=512,AH=512; unsigned char*bmp=malloc(AW*AH);
    stbtt_BakeFontBitmap(ttf,0,px,bmp,AW,AH,32,96,f->cd);
    glGenTextures(1,&f->tex); glBindTexture(GL_TEXTURE_2D,f->tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glTexImage2D(GL_TEXTURE_2D,0,GL_R8,AW,AH,0,GL_RED,GL_UNSIGNED_BYTE,bmp);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    free(bmp);
}

static void quad(float x0,float y0,float x1,float y1,float u0,float v0,float u1,float v1){
    float v[]={x0,y0,u0,v0, x1,y0,u1,v0, x1,y1,u1,v1, x0,y0,u0,v0, x1,y1,u1,v1, x0,y1,u0,v1};
    glBufferData(GL_ARRAY_BUFFER,sizeof(v),v,GL_DYNAMIC_DRAW); glDrawArrays(GL_TRIANGLES,0,6);
}
static void rect(float x,float y,float w,float h,float r,float g,float b,float a){
    glUniform1i(u_mode,0); glUniform4f(u_color,r,g,b,a); quad(x,y,x+w,y+h,0,0,1,1);
}
static void text(Font*f,float x,float y,const char*s,float maxw,float r,float g,float b,float a){
    glUniform1i(u_mode,1); glUniform4f(u_color,r,g,b,a); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,f->tex);
    float x0=x;
    for(;*s;s++){ unsigned char c=*s; if(c<32||c>=128)continue; if(maxw>0&&(x-x0)>maxw)break;
        stbtt_aligned_quad q; stbtt_GetBakedQuad(f->cd,512,512,c-32,&x,&y,&q,1);
        quad(q.x0,q.y0,q.x1,q.y1,q.s0,q.t0,q.s1,q.t1); }
}
static void draw_image(float x,float y,float w,float h,GLuint tex){
    glUniform1i(u_mode,2); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,tex); quad(x,y,x+w,y+h,0,0,1,1);
}
// A solid line of given thickness between two arbitrary points (for the check mark).
static void thick_line(float ax,float ay,float bx,float by,float wdt,float r,float g,float b,float a){
    float dx=bx-ax,dy=by-ay,len=sqrtf(dx*dx+dy*dy); if(len<0.001f) return;
    float nx=-dy/len*wdt*0.5f, ny=dx/len*wdt*0.5f;
    float v[]={ax+nx,ay+ny,0,0, bx+nx,by+ny,0,0, bx-nx,by-ny,0,0,
               ax+nx,ay+ny,0,0, bx-nx,by-ny,0,0, ax-nx,ay-ny,0,0};
    glUniform1i(u_mode,0); glUniform4f(u_color,r,g,b,a);
    glBufferData(GL_ARRAY_BUFFER,sizeof(v),v,GL_DYNAMIC_DRAW); glDrawArrays(GL_TRIANGLES,0,6);
}
// Small green "installed" check badge, top-right of a cover at (cx,cy,cw).
static void draw_installed_badge(float cx,float cy,float cw){
    float bs=28, bx=cx+cw-bs-5, by=cy+5;
    rect(bx,by,bs,bs, 0.16f,0.70f,0.42f,1.0f);                 // green rounded-ish badge
    thick_line(bx+7,by+15, bx+12,by+21, 3.6f, 1,1,1,1);        // check: short down-stroke
    thick_line(bx+12,by+21, bx+22,by+8, 3.6f, 1,1,1,1);        // check: long up-stroke
}

// Fetch + decode a single game's cover into a GL texture. Blocking; call one per frame.
// Covers are cached to sdmc:/switch/romm/covers/<id> so they load from SD next launch
// instead of hitting the server again.
static void load_cover(Game*g){
    g->cover_state=2;                       // assume none unless we succeed
    if(g_texcount>=MAX_TEX) return;         // cap GPU memory; show placeholder beyond this
    char cache[320]; snprintf(cache,sizeof(cache),"%s/covers/%d",BASE_DIR,g->id);
    int w,h,ch; unsigned char*px=stbi_load(cache,&w,&h,&ch,4);   // 1) try the SD cache first (keyed by id; works offline)
    if(!px){                                                      // 2) cache miss -> fetch over the network (needs the URL)
        if(!g->cover[0]) return;            // no cached art and no URL (e.g. offline library) -> placeholder
        char auth[320]; make_auth(auth,sizeof(auth));
        int got=http_get(g_host,g_port,g->cover,auth,(char*)g_img,sizeof(g_img));
        if(got<=0) return;
        char*hdr=(char*)g_img; char*body=strstr(hdr,"\r\n\r\n"); if(!body) return; body+=4;
        int blen=got-(int)(body-hdr);
        px=stbi_load_from_memory((unsigned char*)body,blen,&w,&h,&ch,4);
        if(!px){ logline("cover decode fail id %d (webp?)",g->id); return; }
        char cdir[320]; snprintf(cdir,sizeof(cdir),"%s/covers",BASE_DIR); mkdir(cdir,0777);   // write cache
        FILE*cf=fopen(cache,"wb"); if(cf){ fwrite(body,1,blen,cf); fclose(cf); }
    }
    glGenTextures(1,&g->tex); glBindTexture(GL_TEXTURE_2D,g->tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT,4);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,px);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    stbi_image_free(px);
    g->texw=w; g->texh=h; g->cover_state=1; g_texcount++;
}

static void frame_begin(void){
    glViewport(0,0,g_w,g_h); glClearColor(BG_R,BG_G,BG_B,1.0f); glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(g_prog); glUniform2f(u_screen,(float)g_w,(float)g_h); glUniform1i(u_tex,0); glBindVertexArray(g_vao);
}
static void frame_end(void){ eglSwapBuffers(g_dpy,g_surf); }

static float text_w(Font*f,const char*s){ float w=0; for(;*s;s++){ unsigned char c=*s; if(c>=32&&c<128)w+=f->cd[c-32].xadvance; } return w; }
// Draw s horizontally centered on cx. Picks g_small automatically if it would
// otherwise overflow boxw, so button captions always fit their button.
static void text_fit_center(Font*f,Font*fallback,float cx,float baseline,float boxw,const char*s,float r,float g,float b,float a){
    Font*use=f; if(text_w(use,s)>boxw && fallback) use=fallback;
    float w=text_w(use,s); if(w>boxw)w=boxw;
    text(use,cx-w*0.5f,baseline,s,boxw,r,g,b,a);
}

// Horizontal marquee. If s fits in boxw, draw it normally. Otherwise scroll it
// left on a seamless loop, clipped to the cell with the GL scissor so it only
// moves while this cell is the hovered (selected) one.
static void text_scroll(Font*f,float x,float baseline,float boxw,float ytop,float boxh,
                        const char*s,float r,float g,float b,float a,double t){
    float tw=text_w(f,s);
    if(tw<=boxw){ text(f,x,baseline,s,boxw,r,g,b,a); return; }
    float gap=48.0f, period=tw+gap, speed=55.0f;              // scroll speed in px/sec
    float off=(float)fmod(t*speed,(double)period);
    int sx=(int)x, sy=(int)(g_h-(ytop+boxh)), sw=(int)boxw, sh=(int)boxh;   // scissor: origin bottom-left
    if(sx<0){sw+=sx;sx=0;} if(sy<0){sh+=sy;sy=0;} if(sw<0)sw=0; if(sh<0)sh=0;
    glEnable(GL_SCISSOR_TEST); glScissor(sx,sy,sw,sh);
    text(f,x-off,baseline,s,0,r,g,b,a);                      // maxw 0 -> let the scissor clip
    text(f,x-off+period,baseline,s,0,r,g,b,a);                // second copy wraps the gap seamlessly
    glDisable(GL_SCISSOR_TEST);
}

// Transient banner near the bottom of the screen. Auto-expires via g_toast_until.
static void draw_toast(void){
    if(g_toast[0]==0 || now_sec()>=g_toast_until) return;
    float tw=text_w(&g_font,g_toast), pad=26, bh=48;
    float bw=tw+2*pad; if(bw>g_w-40)bw=g_w-40;
    float bx=(g_w-bw)*0.5f, by=g_h-48-bh-16;
    rect(bx,by,bw,bh,g_acc[0],g_acc[1],g_acc[2],0.96f);
    rect(bx,by,bw,3,g_on[0],g_on[1],g_on[2],0.5f);
    text(&g_font,bx+pad,by+bh*0.5f+g_font.px*0.34f,g_toast,bw-2*pad,g_on[0],g_on[1],g_on[2],1.0f);
}

static const char* TABS[3]={"Library","Downloads","Settings"};
static void topbar(const char*subtitle){
    rect(0,0,g_w,74,PANEL_R,PANEL_G,PANEL_B,1.0f);
    text(&g_big,36,52,"romM2NX",0,g_acc[0],g_acc[1],g_acc[2],1.0f);
    float subx=36+text_w(&g_big,"romM2NX")+28;   // start the subtitle just past the title, whatever its width
    // tabs, right-aligned
    float tw[3], total=0;
    for(int i=0;i<3;i++){ tw[i]=text_w(&g_font,TABS[i])+28; total+=tw[i]+8; }
    float tx=g_w-total-16;
    float tabs_left=tx;
    for(int i=0;i<3;i++){
        if(i==g_tab){ rect(tx,18,tw[i],40,g_acc[0],g_acc[1],g_acc[2],0.9f); text(&g_font,tx+14,46,TABS[i],0,g_on[0],g_on[1],g_on[2],1.0f); }
        else text(&g_font,tx+14,46,TABS[i],0,DIM_R,DIM_G,DIM_B,1.0f);
        tx+=tw[i]+8;
    }
    // section info on the left, next to the title
    if(subtitle&&subtitle[0]){ float maxw=tabs_left-subx-20; if(maxw<120)maxw=120; text(&g_font,subx,48,subtitle,maxw,DIM_R,DIM_G,DIM_B,1.0f); }
}
static void footer(const char*hints){
    rect(0,g_h-48,g_w,48,PANEL_R,PANEL_G,PANEL_B,1.0f);
    text(&g_font,40,g_h-18,hints,g_w-80,DIM_R,DIM_G,DIM_B,1.0f);
}
// SD free-space string, cached and refreshed at most every few seconds (statvfs isn't free).
static void sd_free(char*out,int osz);        // defined later
static char g_sdfree_str[64]="";
static double g_sdfree_next=0;
static void sdfree_refresh(void){ if(now_sec()>=g_sdfree_next){ sd_free(g_sdfree_str,sizeof(g_sdfree_str)); g_sdfree_next=now_sec()+5.0; } }
// Footer that also shows SD free space, right-aligned in the accent colour (as on the
// Missing downloads screen). Hints keep the left, with room reserved so the two never overlap.
static void footer_sd(const char*hints){
    rect(0,g_h-48,g_w,48,PANEL_R,PANEL_G,PANEL_B,1.0f);
    sdfree_refresh();
    float fw = g_sdfree_str[0] ? text_w(&g_font,g_sdfree_str) : 0;
    if(g_sdfree_str[0]) text(&g_font,g_w-40-fw,g_h-18,g_sdfree_str,0,g_acc[0],g_acc[1],g_acc[2],1.0f);
    float hw = g_w-80 - (fw>0 ? fw+24 : 0); if(hw<120) hw=120;
    text(&g_font,40,g_h-18,hints,hw,DIM_R,DIM_G,DIM_B,1.0f);
}


static int visible_rows(void){ return (int)((g_h-74-48-10) / 46); }

// Shared header/footer for both library views, showing count + sort/filter/search state.
static void lib_subtitle(char*buf,int n){
    int o=snprintf(buf,n,"%s   %d/%d   %s",g_cur_platform,g_nview,g_total,SORT_NAMES[g_sort]);
    if(g_filter && o<n-2) o+=snprintf(buf+o,n-o,"   %s",FILTER_NAMES[g_filter]);
    if(g_search[0] && o<n-2) snprintf(buf+o,n-o,"   \"%s\"",g_search);
}
static const char* lib_hints(void){ return "A open   RS launch   X search   ZL filter   ZR sort   Y view   B systems"; }
// Centered message used when a search/filter leaves nothing to show.
static void draw_empty_library(void){
    const char*m = g_search[0] ? "No games match your search." : (g_filter==1?"No installed games here yet.":(g_filter==2?"Everything here is already installed.":"No games."));
    text(&g_font, g_w*0.5f-text_w(&g_font,m)*0.5f, g_h*0.45f, m, g_w-80, DIM_R,DIM_G,DIM_B,1.0f);
    const char*m2 = "X search   ZL filter   ZR sort";
    text(&g_small, g_w*0.5f-text_w(&g_small,m2)*0.5f, g_h*0.45f+34, m2, g_w-80, DIM_R,DIM_G,DIM_B,1.0f);
}

static void draw_list(int sel){
    int cols=GRID_COLS; float marginx=40, top=92;
    float availw=g_w-2*marginx; float cellw=availw/cols;
    float coverw=cellw-20; float coverh=coverw*1.35f; float cellh=coverh+42;
    int visrows=(int)((g_h-48-top)/cellh); if(visrows<1)visrows=1;
    int selrow=sel/cols; int scrollrow=g_grid_scroll;
    if(selrow<scrollrow)scrollrow=selrow; if(selrow>=scrollrow+visrows)scrollrow=selrow-visrows+1; if(scrollrow<0)scrollrow=0;
    g_grid_scroll=scrollrow;
    float target=scrollrow*cellh;                               // ease the pixel offset toward the target row
    g_grid_px += (target-g_grid_px)*0.30f; if(fabsf(target-g_grid_px)<0.5f) g_grid_px=target;
    char sub[128]; lib_subtitle(sub,sizeof(sub));
    frame_begin(); topbar(sub);
    if(g_nview==0){ draw_empty_library(); footer_sd(lib_hints()); draw_toast(); frame_end(); return; }
    float viewbot=g_h-48; int scy=(int)(g_h-viewbot), sch=(int)(viewbot-top); if(sch<0)sch=0;
    for(int v=0;v<g_nview;v++){ int r=v/cols,c=v%cols;
        float cx=marginx+c*cellw+10; float cy=top+r*cellh-g_grid_px; Game*g=&g_games[g_vidx[v]];
        if(cy+cellh<top-cellh || cy>viewbot) continue;          // cull rows fully outside the view
        glEnable(GL_SCISSOR_TEST); glScissor(0,scy,g_w,sch);    // (re)assert each item: text_scroll disables it
        if(g->cover_state==1&&g->tex){
            rect(cx,cy,coverw,coverh, 0.05f,0.05f,0.07f,1.0f);              // letterbox backdrop
            float iw=(float)g->texw, ih=(float)g->texh; if(iw<1)iw=1; if(ih<1)ih=1;
            float s=fminf(coverw/iw,coverh/ih); float dw=iw*s, dh=ih*s;     // fit, preserve aspect
            draw_image(cx+(coverw-dw)*0.5f, cy+(coverh-dh)*0.5f, dw, dh, g->tex);
        } else { rect(cx,cy,coverw,coverh,PANEL_R,PANEL_G,PANEL_B,1.0f);
               text(&g_font,cx+8,cy+coverh*0.5f,g->name,coverw-16,DIM_R,DIM_G,DIM_B,1.0f); }
        if(v==sel){ float t=4;
            rect(cx-t,cy-t,coverw+2*t,t,g_acc[0],g_acc[1],g_acc[2],1);
            rect(cx-t,cy+coverh,coverw+2*t,t,g_acc[0],g_acc[1],g_acc[2],1);
            rect(cx-t,cy-t,t,coverh+2*t,g_acc[0],g_acc[1],g_acc[2],1);
            rect(cx+coverw,cy-t,t,coverh+2*t,g_acc[0],g_acc[1],g_acc[2],1); }
        if(g->installed) draw_installed_badge(cx,cy,coverw);    // green check for downloaded games
        float tb=cy+coverh+22;
        if(v==sel) text_scroll(&g_font,cx,tb,coverw, cy+coverh+2,30, g->name, 1.0f,1.0f,1.0f,1.0f, now_sec());
        else       text(&g_font,cx,tb,g->name,coverw,TXT_R,TXT_G,TXT_B,1.0f);
    }
    glDisable(GL_SCISSOR_TEST);
    if(g_dl.active){ char fs[200]; int pct=g_dl.total>0?(int)(100.0*(double)g_dl.done/g_dl.total):0;
        if(g_qcount>0) snprintf(fs,sizeof(fs),"Downloading %s  %d%%   (+%d queued)",g_dl.name,pct,g_qcount);
        else snprintf(fs,sizeof(fs),"Downloading %s  %d%%   (Downloads tab)",g_dl.name,pct);
        footer(fs); }
    else footer_sd(lib_hints());
    draw_toast();
    frame_end();
    // lazily load one visible cover per frame so the UI stays responsive
    for(int r=scrollrow;r<scrollrow+visrows;r++) for(int c=0;c<cols;c++){ int v=r*cols+c;
        if(v<g_nview && g_games[g_vidx[v]].cover_state==0){ load_cover(&g_games[g_vidx[v]]); return; } }
}

// Alternate library view: a vertical text list with a small cover thumbnail per row.
#define LV_ROWH 76.0f
#define LV_TOP  92.0f
static void draw_cover_bg(Game*g);   // forward decl (defined below)
static void draw_list_text(int sel){
    float marginx=40, rowh=LV_ROWH, top=LV_TOP;
    int vis=(int)((g_h-48-top)/rowh); if(vis<1)vis=1;
    int scroll=g_grid_scroll;
    if(sel<scroll)scroll=sel; if(sel>=scroll+vis)scroll=sel-vis+1; if(scroll<0)scroll=0; g_grid_scroll=scroll;
    char sub[128]; lib_subtitle(sub,sizeof(sub));
    frame_begin();
    if(sel>=0 && sel<g_nview) draw_cover_bg(&g_games[g_vidx[sel]]);   // foggy backdrop of the selected cover
    topbar(sub);
    if(g_nview==0){ draw_empty_library(); footer_sd(lib_hints()); draw_toast(); frame_end(); return; }
    float thumbw=46, thumbh=thumbw*1.35f;
    for(int v=scroll;v<g_nview && v<scroll+vis;v++){ Game*g=&g_games[g_vidx[v]];
        float ry=top+(v-scroll)*rowh;
        if(v==sel) rect(marginx-10,ry-2,g_w-2*marginx+20,rowh-6,g_acc[0],g_acc[1],g_acc[2],0.22f);
        float tx=marginx+4, ty=ry+3;
        if(g->cover_state==1&&g->tex){ rect(tx,ty,thumbw,thumbh,0.05f,0.05f,0.07f,1.0f);
            float iw=(float)g->texw,ih=(float)g->texh; if(iw<1)iw=1; if(ih<1)ih=1;
            float s=fminf(thumbw/iw,thumbh/ih),dw=iw*s,dh=ih*s;
            draw_image(tx+(thumbw-dw)*0.5f,ty+(thumbh-dh)*0.5f,dw,dh,g->tex);
        } else rect(tx,ty,thumbw,thumbh,PANEL_R,PANEL_G,PANEL_B,1.0f);
        if(g->installed) draw_installed_badge(tx,ty,thumbw);
        float namex=tx+thumbw+18, namey=ry+rowh*0.5f+g_font.px*0.34f;
        if(v==sel) text_scroll(&g_font,namex,namey,g_w-namex-marginx, ry, rowh-6, g->name,1.0f,1.0f,1.0f,1.0f, now_sec());
        else       text(&g_font,namex,namey,g->name,g_w-namex-marginx,TXT_R,TXT_G,TXT_B,1.0f);
    }
    if(g_dl.active){ char fs[200]; int pct=g_dl.total>0?(int)(100.0*(double)g_dl.done/g_dl.total):0;
        snprintf(fs,sizeof(fs),"Downloading %s  %d%%",g_dl.name,pct); footer(fs); }
    else footer_sd(lib_hints());
    draw_toast();
    frame_end();
    for(int v=scroll;v<g_nview && v<scroll+vis;v++) if(g_games[g_vidx[v]].cover_state==0){ load_cover(&g_games[g_vidx[v]]); break; }
}
static int list_text_hit(void){
    if(!g_tap) return -1; if(g_tapy<LV_TOP) return -1;
    int rrel=(int)((g_tapy-LV_TOP)/LV_ROWH); int v=g_grid_scroll+rrel;
    if(v<0||v>=g_nview) return -1; return v;
}

// Soft, darkened wash of the cover filling the space between the top and bottom
// bars, so the detail screen has some life without hurting text legibility.
static void draw_cover_bg(Game*g){
    if(g->cover_state!=1 || !g->tex) return;
    float ax=0, ay=74, aw=(float)g_w, ah=(float)g_h-48-74;
    float iw=(float)g->texw, ih=(float)g->texh; if(iw<1)iw=1; if(ih<1)ih=1;
    float s=fmaxf(aw/iw, ah/ih); float dw=iw*s, dh=ih*s;         // cover-fit: fill the area, crop overflow
    int sy=(int)(g_h-(ay+ah));
    glEnable(GL_SCISSOR_TEST); glScissor(0,sy,(int)aw,(int)ah);  // keep the crop off the bars
    draw_image(ax+(aw-dw)*0.5f, ay+(ah-dh)*0.5f, dw, dh, g->tex);
    glDisable(GL_SCISSOR_TEST);
    rect(ax,ay,aw,ah, BG_R,BG_G,BG_B, 0.80f);                   // dark veil -> "foggy", keeps text readable
    rect(ax,ay,aw,ah, g_acc[0],g_acc[1],g_acc[2], 0.05f);       // whisper of accent for warmth
}
// One navigable UI button. focused -> lights up in the theme accent; disabled ->
// greyed, but still shows an accent focus ring when selected. Label auto-shrinks.
static void draw_button(float x,float y,float w,float h,Font*base,int focused,int enabled,const char*label){
    float br,bg,bb;
    if(focused&&enabled){ br=g_acc[0]; bg=g_acc[1]; bb=g_acc[2]; }
    else if(enabled){ br=PANEL_R; bg=PANEL_G; bb=PANEL_B; }
    else { br=0.10f; bg=0.10f; bb=0.12f; }
    rect(x,y,w,h,br,bg,bb,1.0f);
    if(focused){ float t=3; const float*a=g_acc;      // accent focus ring (visible even when disabled)
        rect(x-t,y-t,w+2*t,t,a[0],a[1],a[2],1); rect(x-t,y+h,w+2*t,t,a[0],a[1],a[2],1);
        rect(x-t,y-t,t,h+2*t,a[0],a[1],a[2],1); rect(x+w,y-t,t,h+2*t,a[0],a[1],a[2],1); }
    float tr,tg,tb;
    if(focused&&enabled){ tr=g_on[0]; tg=g_on[1]; tb=g_on[2]; }
    else if(enabled){ tr=TXT_R; tg=TXT_G; tb=TXT_B; }
    else { tr=0.45f; tg=0.47f; tb=0.52f; }
    text_fit_center(base,&g_small,x+w*0.5f,y+h*0.5f+base->px*0.34f,w-18,label,tr,tg,tb,1.0f);
}
static int game_local_path(const Game*g,char*out,int osz);    // defined with the download helpers below

// The detail screen's action buttons: a 2-col grid (0..5) then a full-width Delete (6).
enum { D_DOWNLOAD, D_PLAY, D_DELETE, D_SAVE_UP, D_SAVE_DN, D_STATE_UP, D_STATE_DN, D_NBTN };

// Pull the full rom record once to get its IGDB summary, when the games list didn't include one.
static void fetch_desc(Game*g){
    g->desc_state=2;                                       // assume none unless we parse one
    if(g_host[0]==0) return;
    char auth[320]; make_auth(auth,sizeof(auth));
    char path[64]; snprintf(path,sizeof(path),"/api/roms/%d",g->id);
    int got=http_get(g_host,g_port,path,auth,g_resp,sizeof(g_resp)); if(got<=0) return;
    if(!status_is_200(g_resp)) return;
    char*body=strstr(g_resp,"\r\n\r\n"); body=body?body+4:g_resp;
    cJSON*root=cJSON_Parse(body); if(!root) return;
    cJSON*js=cJSON_GetObjectItem(root,"summary");
    if(cJSON_IsString(js)&&js->valuestring[0]){ copy_field(g->desc,sizeof(g->desc),js->valuestring); g->desc_state=1; }
    cJSON_Delete(root);
}
// A description panel that gently auto-scrolls (vertical ping-pong) if the text overflows its box,
// beginning ~1.5 s after the detail screen opened. Clipped to the box with the GL scissor.
static void draw_desc(Game*g,float x,float y,float w,float h,double open_t){
    text(&g_small,x,y-12,"ABOUT",w,DIM_R,DIM_G,DIM_B,1.0f);
    rect(x,y,w,h, 0.04f,0.04f,0.06f,0.60f);
    const char*d = (g->desc_state==1&&g->desc[0]) ? g->desc
                 : (g->desc_state==2 ? "No description available." : "Loading description...");
    char lines[48][160]; int nl=0; char cur[160]; cur[0]=0; float maxw=w-28;
    for(const char*p=d; *p && nl<48; ){
        while(*p==' ')p++;
        if(*p=='\n'){ if(nl<48)copy_field(lines[nl++],sizeof(lines[0]),cur); cur[0]=0; p++; continue; }
        const char*we=p; while(*we && *we!=' ' && *we!='\n')we++;
        int wl=(int)(we-p); if(wl<=0) break; if(wl>159)wl=159;
        char word[160]; memcpy(word,p,wl); word[wl]=0; p=we;
        char trial[320]; snprintf(trial,sizeof(trial),"%s%s%s",cur,cur[0]?" ":"",word);
        if(!cur[0] || text_w(&g_font,trial)<=maxw) copy_field(cur,sizeof(cur),trial);
        else { if(nl<48)copy_field(lines[nl++],sizeof(lines[0]),cur); copy_field(cur,sizeof(cur),word); }
    }
    if(cur[0] && nl<48) copy_field(lines[nl++],sizeof(lines[0]),cur);
    float lh=28, pad=12, boxh=h-2*pad, contentH=nl*lh, off=0;
    if(contentH>boxh){ float range=contentH-boxh, sp=26.0f, hold=2.0f, period=range/sp, full=2*(period+hold);
        double tt=now_sec()-open_t-1.5; if(tt<0)tt=0; float ph=fmodf((float)tt,full);
        if(ph<hold) off=0; else if(ph<hold+period) off=(ph-hold)*sp;
        else if(ph<2*hold+period) off=range; else off=range-(ph-2*hold-period)*sp;
        if(off<0)off=0; if(off>range)off=range; }
    int sy=(int)(g_h-(y+pad+boxh)), sh=(int)boxh;
    glEnable(GL_SCISSOR_TEST); glScissor((int)x,sy<0?0:sy,(int)w,sh<0?0:sh);
    for(int i=0;i<nl;i++){ float ly=y+pad+(i+1)*lh-off; if(ly<y-lh||ly>y+h+lh) continue;
        text(&g_font,x+14,ly,lines[i],maxw,TXT_R,TXT_G,TXT_B,1.0f); }
    glDisable(GL_SCISSOR_TEST);
}

static void draw_detail(int sel,int bsel){
    Game*g=&g_games[sel];
    if(g->cover_state==0) load_cover(g);                   // fetch this game's art on first view
    if(g->desc_state==0) fetch_desc(g);                    // and its description (once)
    frame_begin();
    draw_cover_bg(g);                                      // foggy backdrop behind everything
    topbar("Game details");

    // --- cover art, top-left: natural aspect, no letterbox bars ---
    float cvx=56, cvy=104, maxw=300, maxh=432;
    if(g->cover_state==1 && g->tex){
        float iw=(float)g->texw, ih=(float)g->texh; if(iw<1)iw=1; if(ih<1)ih=1;
        float s=fminf(maxw/iw,maxh/ih); float dw=iw*s, dh=ih*s;
        draw_image(cvx,cvy,dw,dh,g->tex);
    } else {
        rect(cvx,cvy,maxw,maxw*1.35f, 0.08f,0.08f,0.10f,0.85f);
        text(&g_font,cvx+14,cvy+maxw*0.62f,g->name,maxw-28,DIM_R,DIM_G,DIM_B,1.0f);
    }

    // --- info column, to the right of the cover (kept left of the description panel) ---
    float ix=400, iy=148, infow=800-ix; char line[320];
    text(&g_big,ix,iy,g->name,infow,TXT_R,TXT_G,TXT_B,1.0f); iy+=54;
    snprintf(line,sizeof(line),"Platform:  %s",g->platform); text(&g_font,ix,iy,line,infow,DIM_R,DIM_G,DIM_B,1.0f); iy+=38;
    snprintf(line,sizeof(line),"ROM id:    %d",g->id);        text(&g_font,ix,iy,line,infow,DIM_R,DIM_G,DIM_B,1.0f); iy+=38;
    snprintf(line,sizeof(line),"File:      %s",g->path);      text(&g_font,ix,iy,line,infow,DIM_R,DIM_G,DIM_B,1.0f);

    char rompath[700]; int have=game_local_path(g,rompath,sizeof(rompath));   // already on the SD card?

    // --- navigable buttons: Download / Open in emulator, then a full-width Delete ---
    float ix0=400, bw=400, gap=14, half=(bw-gap)/2, cx2=ix0+half+gap;
    float r0y=300, r0h=80;                                 // Download / Open in emulator
    draw_button(ix0, r0y, half,r0h, &g_font,  bsel==D_DOWNLOAD, 1,    "Download");
    // "Open in emulator" only once the ROM is on the SD card; greyed + "Download first" before.
    draw_button(cx2, r0y, half,r0h, &g_small, bsel==D_PLAY,     have, have?"Open in emulator":"Download first");

    // --- full-width red Delete button ---
    float dy=r0y+r0h+gap, dh=60; int dfoc=(bsel==D_DELETE);
    float dr = have?(dfoc?0.95f:0.74f):0.22f, dgc=have?0.20f:0.13f, dbc=have?0.20f:0.14f;
    rect(ix0,dy,bw,dh, dr,dgc,dbc,1.0f);
    if(dfoc){ float t=3; rect(ix0-t,dy-t,bw+2*t,t,1,1,1,0.9f); rect(ix0-t,dy+dh,bw+2*t,t,1,1,1,0.9f);
              rect(ix0-t,dy-t,t,dh+2*t,1,1,1,0.9f); rect(ix0+bw,dy-t,t,dh+2*t,1,1,1,0.9f); }
    float dt=have?1.0f:0.5f;
    text_fit_center(&g_font,&g_small,ix0+bw*0.5f,dy+dh*0.5f+g_font.px*0.34f,bw-18,"Delete download",dt,dt*0.92f,dt*0.92f,1.0f);

#if ROMM_SAVESYNC
    // --- save / save-state sync (2x2): upload/download each, enabled once a server+login is set ---
    int sync_ok = g_host[0] && g_user[0];
    float sh=56, s2y=dy+dh+gap, s3y=s2y+sh+gap;
    draw_button(ix0, s2y, half,sh, &g_small, bsel==D_SAVE_UP,  sync_ok, "Upload save");
    draw_button(cx2, s2y, half,sh, &g_small, bsel==D_SAVE_DN,  sync_ok, "Download save");
    draw_button(ix0, s3y, half,sh, &g_small, bsel==D_STATE_UP, sync_ok, "Upload state");
    draw_button(cx2, s3y, half,sh, &g_small, bsel==D_STATE_DN, sync_ok, "Download state");
#endif

    // --- description panel, to the right of the buttons (auto-scrolls if long) ---
    float dx=ix0+bw+24; float dw2=g_w-dx-40; if(dw2>120){ float dpy=r0y-24, dph=(g_h-48)-dpy-24; draw_desc(g,dx,dpy,dw2,dph,g_detail_open_t); }

    footer_sd("D-pad / touch   A select   B back   L/R tabs");
    draw_toast();
    frame_end();
}

static void draw_platforms(int sel){
    int scroll=g_plat_scroll; int vis=visible_rows();
    if(sel<scroll)scroll=sel; if(sel>=scroll+vis)scroll=sel-vis+1; if(scroll<0)scroll=0;
    g_plat_scroll=scroll;
    char sub[64]; snprintf(sub,sizeof(sub),"Systems  (%d/%d)",g_nplat?sel+1:0,g_nplat);
    frame_begin(); topbar(sub);
    float top=84, rh=46;
    for(int i=scroll;i<g_nplat&&i<scroll+vis;i++){ float ry=top+(i-scroll)*rh;
        if(i==sel) rect(20,ry,g_w-40,rh-4,g_acc[0],g_acc[1],g_acc[2],0.85f);
        float base=ry+rh*0.5f+g_font.px*0.34f;
        float nr=(i==sel)?g_on[0]:TXT_R,ng=(i==sel)?g_on[1]:TXT_G,nb=(i==sel)?g_on[2]:TXT_B;
        text(&g_font,44,base,g_platforms[i].name,760,nr,ng,nb,1.0f);
        char cnt[32]; snprintf(cnt,sizeof(cnt),"%d games",g_platforms[i].count);
        text(&g_font,g_w-260,base,cnt,220,DIM_R,DIM_G,DIM_B,1.0f);
    }
    footer("Up/Down move   A open system   B menu   + exit");
    frame_end();
}

static void draw_result(void){
    frame_begin(); topbar("");
    text(&g_font,60,180,g_result,g_w-120,TXT_R,TXT_G,TXT_B,1.0f);
    footer("B back to list");
    frame_end();
}

#define MAX_DLF 512
static char g_dlf[MAX_DLF][160]; static long g_dlfsz[MAX_DLF]; static int g_ndlf=0;
static void scan_downloads(void){
    g_ndlf=0; DIR*d=opendir(g_dl_base); if(!d)return; struct dirent*e;
    while((e=readdir(d))){ if(e->d_name[0]=='.')continue;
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
    while((e=readdir(d))){ if(e->d_name[0]=='.')continue;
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
    while((e=readdir(d))){ if(e->d_name[0]=='.')continue;
        char sub[400]; snprintf(sub,sizeof(sub),"%s/%s",g_dl_base,e->d_name);
        struct stat st; if(stat(sub,&st)==0 && S_ISDIR(st.st_mode)){ if(write_playlist(e->d_name)>=0) systems++; } }
    closedir(d); logline("rebuild: %d system playlists written",systems); return systems;
}

static void draw_downloads(int sel){
    frame_begin();
    char sub[64]; snprintf(sub,sizeof(sub),"%d files",g_ndlf);
    topbar(sub);
    float top=90;
    if(g_dl.active || g_dl.state==2 || g_dl.state==3){
        rect(20,84,g_w-40,100,PANEL_R,PANEL_G,PANEL_B,1.0f);
        if(g_dl.active){
            char ln[220]; if(g_qcount>0) snprintf(ln,sizeof(ln),"Downloading: %s   (+%d queued)",g_dl.name,g_qcount);
            else snprintf(ln,sizeof(ln),"Downloading: %s",g_dl.name);
            text(&g_font,36,110,ln,g_w-72,TXT_R,TXT_G,TXT_B,1.0f);
            double frac=g_dl.total>0?(double)g_dl.done/g_dl.total:0; if(frac>1)frac=1;
            // size + percent + live speed, sitting ABOVE the bar
            char nums[128]; double mb=g_dl.done/1048576.0, sp=g_dl.rate/1048576.0;
            if(g_dl.total>0) snprintf(nums,sizeof(nums),"%.1f / %.1f MB   %d%%   %.2f MB/s",mb,g_dl.total/1048576.0,(int)(frac*100),sp);
            else             snprintf(nums,sizeof(nums),"%.1f MB   %.2f MB/s",mb,sp);
            text(&g_font,36,142,nums,g_w-72,DIM_R,DIM_G,DIM_B,1.0f);
            float bx=36,by=152,bw=g_w-72,bh=16;
            rect(bx,by,bw,bh,0.08f,0.08f,0.10f,1.0f);
            rect(bx,by,(float)(bw*frac),bh,g_acc[0],g_acc[1],g_acc[2],1.0f);
        } else if(g_dl.state==3){
            char ln[240]; snprintf(ln,sizeof(ln),"Failed (incomplete): %s  -  delete the file and re-download",g_dl.name);
            text(&g_font,36,132,ln,g_w-72,0.95f,0.42f,0.42f,1.0f);
        } else {
            char ln[200]; snprintf(ln,sizeof(ln),"Finished: %s",g_dl.name);
            text(&g_font,36,132,ln,g_w-72,g_acc[0],g_acc[1],g_acc[2],1.0f);
        }
        top=200;
    }
    int rh=42; int vis=(int)((g_h-48-top)/rh); if(vis<1)vis=1;
    int scroll=g_dl_scroll; if(sel<scroll)scroll=sel; if(sel>=scroll+vis)scroll=sel-vis+1; if(scroll<0)scroll=0;
    g_dl_scroll=scroll;
    if(g_ndlf==0) text(&g_font,60,top+40,"No downloads yet. Grab a game from the Library tab.",g_w-120,DIM_R,DIM_G,DIM_B,1.0f);
    for(int i=scroll;i<g_ndlf&&i<scroll+vis;i++){ float ry=top+(i-scroll)*rh;
        if(i==sel) rect(20,ry,g_w-40,rh-4,g_acc[0],g_acc[1],g_acc[2],0.85f);
        float base=ry+rh*0.5f+g_font.px*0.34f;
        char sz[24]; human_size(g_dlfsz[i],sz,sizeof(sz));
        float szw = sz[0]? text_w(&g_font,sz)+28 : 0;        // reserve room so the name never overlaps the size
        text(&g_font,44,base,g_dlf[i],g_w-80-szw,(i==sel)?g_on[0]:TXT_R,(i==sel)?g_on[1]:TXT_G,(i==sel)?g_on[2]:TXT_B,1.0f);
        if(sz[0]) text(&g_font,g_w-28-text_w(&g_font,sz),base,sz,0,(i==sel)?g_on[0]:DIM_R,(i==sel)?g_on[1]:DIM_G,(i==sel)?g_on[2]:DIM_B,1.0f);
    }
    footer_sd(g_ndlf>0 ? "Up/Down   Minus delete   Y clear queue   L/R tabs   + exit"
                       : "L/R switch tab   Up/Down scroll   + exit");
    draw_toast();   // so the + quit and Minus delete confirmation prompts show on this screen too
    frame_end();
}

// folder/file browser targets (NRO targets pick a file; the rest pick a folder)
enum { FB_DLDIR, FB_RA_PLAYLIST, FB_RA_SAVES, FB_RA_STATES, FB_RA_NRO,
       FB_CUST_NRO, FB_CUST_GAMES, FB_CUST_SAVES, FB_CUST_STATES };   // custom-emulator targets use g_fb.emu
// Main Settings screen (server/login/downloads moved into the Server setup submenu below).
enum { S_SERVERSETUP, S_MISSING, S_THEME, S_EMU, S_UPDATE, S_CHANGELOG, NSET };
// Missing-downloads scan state: per-system missing counts, and the game list for the drill-in screen.
static int  g_nmiss=0, g_miss_total=0, g_miss_scanned=0;
static struct { int pid, missing, total; long bytes; } g_miss[MAX_PLATFORMS];
static int g_nmg=0;
static struct { int id; char name[128]; char slug[32]; long size; } g_mg[1000];
// Server setup submenu rows.
enum { SV_SERVER, SV_USER, SV_PASS, SV_TEST, SV_DLDIR, SV_BETA, SV_CLEAR, NSVSET };
enum { R_NRO, R_PLAYLIST,
#if ROMM_SAVESYNC
       R_SAVES, R_STATES,
#endif
       R_CONSOLES, R_REBUILD, NRSET }; // RetroArch fixed rows (dynamic per-console rows follow)
enum { P_NRO, P_GAMES,
#if ROMM_SAVESYNC
       P_SAVES, P_STATES,
#endif
       P_CONSOLES,
#if ROMM_SAVESYNC
       P_IDMODE,
#endif
       P_MENU, NPSET }; // custom-emulator config rows

// Draw one label/value settings row with the shared look. Returns the row's top y.
static float settings_row(int i,int sel,float y,float rh,const char*label,const char*val){
    float ry=y+i*rh;
    if(i==sel) rect(30,ry,g_w-60,rh-8,g_acc[0],g_acc[1],g_acc[2],0.85f);
    // Label in the body font up top; the subtext/value below it in the smaller font so the
    // two lines don't crowd each other. Baselines are spaced for the taller row height.
    text(&g_font, 50,ry+26,label,g_w-100,(i==sel)?g_on[0]:DIM_R,(i==sel)?g_on[1]:DIM_G,(i==sel)?g_on[2]:DIM_B,1.0f);
    text(&g_small,52,ry+50,val,  g_w-104,(i==sel)?g_on[0]:TXT_R,(i==sel)?g_on[1]:TXT_G,(i==sel)?g_on[2]:TXT_B,1.0f);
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
    float lh=32, bh=pad*2+nl*lh; float by=g_h-56-bh;
    rect(bx,by,bw,bh, 0.05f,0.05f,0.07f,0.97f);
    rect(bx,by,bw,3, g_acc[0],g_acc[1],g_acc[2],1.0f);              // accent top edge
    for(int i=0;i<nl;i++) text(&g_font,bx+pad,by+pad+22+i*lh,lines[i],maxw,TXT_R,TXT_G,TXT_B,1.0f);
}
// Call every frame from a settings screen with a unique key for the focused row + its description.
static void hover_tip(int key,const char*desc){
    if(key!=g_tip_key){ g_tip_key=key; g_tip_since=now_sec(); return; }   // selection moved: restart timer
    if(desc && desc[0] && now_sec()-g_tip_since>=3.0) draw_tip_box(desc);
}
static const char* CHANGELOG =
"romM2NX  -  what's new\n"
"\n"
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
    frame_begin(); topbar(full?"What's new":"What's new in this version");
    float x=60, y=112, lh=30; int vis=(int)((g_h-48-112)/lh);
    // collect the lines we'll show (stop at "~~~" when not full; always skip the marker itself)
    char lines[80][200]; int total=0;
    for(const char*p=CHANGELOG; *p && total<80; ){
        const char*nl=strchr(p,'\n'); int len=nl?(int)(nl-p):(int)strlen(p);
        int L=len<199?len:199; char buf[200]; memcpy(buf,p,L); buf[L]=0;
        if(!strcmp(buf,"~~~")){ if(!full){ break; } }     // latest-only stops here; full skips the marker
        else { copy_field(lines[total++],sizeof(lines[0]),buf); }
        if(!nl) break; p=nl+1;
    }
    if(scroll>total-vis) scroll=total-vis; if(scroll<0) scroll=0;
    for(int i=scroll;i<total && i<scroll+vis;i++){ text(&g_font,x,y,lines[i],g_w-120,TXT_R,TXT_G,TXT_B,1.0f); y+=lh; }
    if(total>vis){ char sc[48]; snprintf(sc,sizeof(sc),"%d-%d of %d",scroll+1,(scroll+vis<total?scroll+vis:total),total);
        text(&g_font,g_w-190,96,sc,180,DIM_R,DIM_G,DIM_B,1.0f); }
    footer("Up/Down scroll   A or B close   L/R tabs");
    frame_end();
}
// Close the changelog overlay; on the auto first-launch show, remember this version so it won't reappear.
static void changelog_dismiss(void){
    if(!g_changelog) return;
    g_changelog=0;
    if(g_cl_first){ copy_field(g_seenver,sizeof(g_seenver),ROMM_VER); save_config(); g_cl_first=0; }
}
static void draw_settings(int sel){
    frame_begin(); topbar(g_result[0]?g_result:"Settings");
    const char* labels[NSET]={"Server setup","Missing downloads","Theme color","Emulator settings","Check for updates","Change logs"};
    char vals[NSET][256];
    snprintf(vals[S_SERVERSETUP],256,"server, login, downloads, update channel   (A to open)");
    snprintf(vals[S_MISSING],256, g_miss_scanned ? "%d missing across %d system(s)   (A to re-scan)"
                                                  : "scan the library for games not yet downloaded   (A to scan)",
             g_miss_total, g_nmiss);
    snprintf(vals[S_THEME],256,"%s   (Left/Right to change)",THEME_NAMES[g_theme]);
    { char el[256]; int o=snprintf(el,sizeof(el),"RetroArch");
      for(int i=0;i<g_ncust && o<200;i++) o+=snprintf(el+o,sizeof(el)-o,", %s",g_cust[i].name);
      snprintf(vals[S_EMU],256,"%s   (A to open)",el); }
    { const char*st = g_upd_state==2 ? "update available   (A to download)"
                    : g_upd_state==4 ? "downloading..."
                    : g_upd_state==6 ? "downloaded   (A to restart)"
                    : g_upd_state==5 ? "updated - restart romM2NX"
                    : "current: v" ROMM_VER "   (A to check)";
      if(g_beta) snprintf(vals[S_UPDATE],256,"BETA channel  -  %s",st);
      else       snprintf(vals[S_UPDATE],256,"%s",st); }
    snprintf(vals[S_CHANGELOG],256,"what's new this version   (A to view)");
    static const char* descs[NSET]={
        "Server address, login, download folder, connection test, and update channel.",
        "Scan every system for games on the server that aren't on your SD card yet, then queue them.",
        "Accent color used throughout the app. Press Left/Right to change it.",
        "Per-emulator setup: launch paths, folders, and which systems each one runs.",
        "Check GitHub for a newer release and install it in place, then restart.",
        "See what changed in this and past versions of romM2NX."};
    static const char* descs_beta = "You're on the BETA channel - updates include pre-release builds. Change it in Server setup.";
    float y=96, rh=64;
    for(int i=0;i<NSET;i++){
        float ry=settings_row(i,sel,y,rh,labels[i],vals[i]);
        if(i==S_THEME){   // swatch strip for every theme colour, current one ringed
            float sw=24, gap=8, tot=NTHEMES*(sw+gap)-gap, sx=g_w-50-tot, sy=ry+(rh-8-sw)*0.5f;
            for(int t=0;t<NTHEMES;t++){ float x=sx+t*(sw+gap);
                if(t==g_theme) rect(x-3,sy-3,sw+6,sw+6,(i==sel)?g_on[0]:TXT_R,(i==sel)?g_on[1]:TXT_G,(i==sel)?g_on[2]:TXT_B,1.0f);
                rect(x,sy,sw,sw,THEMES[t][0],THEMES[t][1],THEMES[t][2],1.0f); }
        }
    }
    hover_tip(sel, sel==S_UPDATE&&g_beta ? descs_beta : (sel>=0&&sel<NSET)?descs[sel]:"");
    // footer with the app version in the bottom-left corner (and the channel when on beta)
    rect(0,g_h-48,g_w,48,PANEL_R,PANEL_G,PANEL_B,1.0f);
    text(&g_font,16,g_h-18, g_beta? "v" ROMM_VER " (beta)" : "v" ROMM_VER,160,DIM_R,DIM_G,DIM_B,1.0f);
    text(&g_font,170,g_h-18,"L/R switch tab   Up/Down select   A edit   + exit",g_w-210,DIM_R,DIM_G,DIM_B,1.0f);
    frame_end();
}
// Settings > Server setup: server address, login, connection test, downloads, update channel.
static void draw_server_settings(int sel){
    frame_begin(); topbar(g_result[0]?g_result:"Server setup");
    const char* labels[NSVSET]={"Server address","Username","Password","Test server connection",
        "Download folder","Beta updates","Clear saved login"};
    char vals[NSVSET][256];
    snprintf(vals[SV_SERVER],256,"%s:%s",g_host[0]?g_host:"(not set)",g_port[0]?g_port:"-");
    snprintf(vals[SV_USER],256,"%s",g_user[0]?g_user:"(not set)");
    snprintf(vals[SV_PASS],256,"%s",g_pass[0]?"(set)":"(none)");
    snprintf(vals[SV_TEST],256,"%s",g_conn_result[0]?g_conn_result:"press A to check your server");
    snprintf(vals[SV_DLDIR],256,"%s   (A to browse)",g_dl_base);
    snprintf(vals[SV_BETA],256,"%s   (A to toggle)",g_beta?"On  -  includes pre-release builds":"Off  -  stable releases only");
    snprintf(vals[SV_CLEAR],256,"press A  (login splash returns on next launch)");
    static const char* descs[NSVSET]={
        "Address and port of your RomM server, e.g. 192.168.1.50:9024.",
        "The username you sign into RomM with.",
        "Password for your RomM account. Stored locally on the SD card.",
        "Ping your RomM server to confirm the address and login work.",
        "Folder on the SD card where downloaded games are saved, sorted by system.",
        "Beta updates receive pre-release builds from GitHub. Leave off for stable only.",
        "Forget the saved login. The first-time setup screen returns on the next launch."};
    float y=96, rh=64;
    for(int i=0;i<NSVSET;i++) settings_row(i,sel,y,rh,labels[i],vals[i]);
    hover_tip(500+sel, (sel>=0&&sel<NSVSET)?descs[sel]:"");
    footer("Up/Down select   A edit   B back   L/R tabs");
    frame_end();
}
// Settings > Emulator settings: RetroArch, then each custom emulator, then "Add a new emulator".
static void draw_emu_list(int sel){
    frame_begin(); topbar(g_result[0]?g_result:"Emulator settings");
    int n=nemu(); float y=96, rh=64;
    for(int e=0;e<n;e++){ char v[256]; snprintf(v,sizeof(v),"%d system(s) assigned   (A to open)",csv_count(emu_consoles(e)));
        settings_row(e,sel,y,rh,emu_name(e),v); }
    settings_row(n,sel,y,rh,"Add a new emulator", g_ncust<MAX_CUST?"type a name   (A)":"(limit reached)");
    char tip[160];
    if(sel==0) copy_field(tip,sizeof(tip),"RetroArch: multi-system. Launch path, folders, and assigned systems.");
    else if(sel==n) copy_field(tip,sizeof(tip),"Create a new emulator; it gets the same settings as the others (launch path, folders, consoles).");
    else if(sel>0&&sel<n) snprintf(tip,sizeof(tip),"%s: its launch path, folders, and which systems route to it.",emu_name(sel));
    else tip[0]=0;
    hover_tip(400+sel,tip);
    footer("Up/Down select   A open   B back   L/R tabs");
    frame_end();
}
// Total rows on the RetroArch screen. Per-console save/state extension rows are hidden for now
// (NRSET only); restore by returning NRSET + 2*csv_count(g_ra_consoles).
static int ra_row_count(void){ return NRSET; }
#define RA_VIS 9
// Fill label/val for RetroArch row r (r>=NRSET is a per-console extension row).
static void ra_row_text(int r,char*label,int ll,char*val,int vl){
    if(r<NRSET){
        static const char* fx[NRSET]={"RetroArch .nro path","Playlist folder",
#if ROMM_SAVESYNC
            "Saves folder","States folder",
#endif
            "Associated consoles","Rebuild playlists"};
        copy_field(label,ll,fx[r]);
        switch(r){
          case R_NRO:      snprintf(val,vl,"%s   (A to browse)",g_ranro[0]?g_ranro:"(auto-detect)"); break;
          case R_PLAYLIST: snprintf(val,vl,"%s   (A to browse)",g_ra_dir); break;
#if ROMM_SAVESYNC
          case R_SAVES:    snprintf(val,vl,"%s   (A to browse)",g_sav_dir); break;
          case R_STATES:   snprintf(val,vl,"%s   (A to browse)",g_sta_dir); break;
#endif
          case R_CONSOLES: snprintf(val,vl,"%d assigned   (A to choose)",csv_count(g_ra_consoles)); break;
          case R_REBUILD:  snprintf(val,vl,"press A  (adds every downloaded game to RetroArch)"); break;
        }
    } else {
        int c=(r-NRSET)/2, kind=(r-NRSET)%2; char slug[64]=""; csv_nth(g_ra_consoles,c,slug,sizeof(slug));
        char ext[16]; ra_console_ext(slug,kind,ext,sizeof(ext));
        snprintf(label,ll,"%s  -  %s extension",slug,kind?"state":"save");
        snprintf(val,vl,"%s   (A to edit)",ext[0]?ext:"(none)");
    }
}
// Description shown in the hover tooltip for RetroArch row r.
static void ra_row_desc(int r,char*out,int osz){
    if(r<NRSET){
        static const char* d[NRSET]={
            "Full path to the RetroArch .nro. Leave unset to auto-detect the usual location.",
            "Folder where RetroArch keeps its playlist (.lpl) files.",
#if ROMM_SAVESYNC
            "Folder where RetroArch stores in-game saves.",
            "Folder where RetroArch stores save states.",
#endif
            "Which systems launch through RetroArch. A opens the checklist.",
            "Rewrites RetroArch playlists so every downloaded game shows up."};
        copy_field(out,osz,d[r]);
    } else {
        int c=(r-NRSET)/2, kind=(r-NRSET)%2; char slug[64]=""; csv_nth(g_ra_consoles,c,slug,sizeof(slug));
        snprintf(out,osz,"File extension RetroArch uses for %s %ss (added because %s is an associated console).",
                 slug,kind?"save state":"save",slug);
    }
}
static void draw_ra_settings(int sel){
    frame_begin(); topbar(g_result[0]?g_result:"RetroArch settings");
    int total=ra_row_count();
    if(sel<g_ra_scroll) g_ra_scroll=sel; if(sel>=g_ra_scroll+RA_VIS) g_ra_scroll=sel-RA_VIS+1;
    if(g_ra_scroll>total-RA_VIS) g_ra_scroll=total-RA_VIS; if(g_ra_scroll<0) g_ra_scroll=0;
    float y=96, rh=64;
    for(int slot=0; slot<RA_VIS; slot++){ int r=g_ra_scroll+slot; if(r>=total) break;
        char label[96],val[256]; ra_row_text(r,label,sizeof(label),val,sizeof(val));
        settings_row(slot,sel-g_ra_scroll,y,rh,label,val); }
    if(total>RA_VIS){ char sc[48]; snprintf(sc,sizeof(sc),"%d-%d of %d",g_ra_scroll+1,
        (g_ra_scroll+RA_VIS<total?g_ra_scroll+RA_VIS:total),total);
        text(&g_font,g_w-160,86,sc,150,DIM_R,DIM_G,DIM_B,1.0f); }
    { char desc[192]=""; if(sel>=0&&sel<total) ra_row_desc(sel,desc,sizeof(desc)); hover_tip(100+sel,desc); }
    footer("Up/Down select   A edit   B back   (rest a moment for a hint)");
    frame_end();
}
// Shared settings screen for SW2PS2 (emu 1) and PPSSPP (emu 2).
static void draw_emu_settings(int emu,int sel){
    frame_begin();
    char ttl[64]; snprintf(ttl,sizeof(ttl),"%s settings",emu_name(emu));
    topbar(g_result[0]?g_result:ttl);
    char l0[64]; snprintf(l0,sizeof(l0),"%s .nro path",emu_name(emu));
    const char* labels[NPSET]={l0,"Games / ISO folder",
#if ROMM_SAVESYNC
        "Saves folder","States folder",
#endif
        "Associated consoles",
#if ROMM_SAVESYNC
        "Save naming",
#endif
        "Launch into"};
    const char*en=emu_name(emu);
    char d0[96],d1[96],d2[96],d3[96],d4[96];
    snprintf(d0,sizeof(d0),"Full path to the %s .nro that games launch through. A opens a file browser.",en);
    snprintf(d1,sizeof(d1),"Folder on the SD card where %s keeps its game ISOs.",en);
    snprintf(d2,sizeof(d2),"Folder where %s stores in-game saves.",en);
    snprintf(d3,sizeof(d3),"Folder where %s stores save states.",en);
    snprintf(d4,sizeof(d4),"Which systems launch through %s. A opens the checklist.",en);
    const char* d6="Boot straight into the game, or open the emulator's own menu with no game loaded.";
    const char* descs[NPSET]={d0,d1,
#if ROMM_SAVESYNC
        d2,d3,
#endif
        d4,
#if ROMM_SAVESYNC
        "How this emulator names save files. ROM filename for most; Game/disc ID for PPSSPP.",
#endif
        d6};
    char vals[NPSET][256];
    const char*nro=emu_nro(emu),*gm=emu_games(emu),*sv=emu_sav(emu),*st=emu_sta(emu);
    snprintf(vals[P_NRO],256,"%s   (A to browse)",nro[0]?nro:"(not set)");
    snprintf(vals[P_GAMES],256,"%s   (A to browse)",gm[0]?gm:"(not set)");
#if ROMM_SAVESYNC
    snprintf(vals[P_SAVES],256,"%s   (A to browse)",sv[0]?sv:"(not set)");
    snprintf(vals[P_STATES],256,"%s   (A to browse)",st[0]?st:"(not set)");
#endif
    snprintf(vals[P_CONSOLES],256,"%d assigned   (A to choose)",csv_count(emu_consoles(emu)));
#if ROMM_SAVESYNC
    snprintf(vals[P_IDMODE],256,"%s   (A to toggle)",emu_idmode(emu)?"Game / disc ID (PPSSPP)":"ROM filename (default)");
#endif
    snprintf(vals[P_MENU],256,"%s   (A to toggle)",emu_menu(emu)?"Emulator menu":"The game");
    float y=96, rh=64;
    for(int i=0;i<NPSET;i++) settings_row(i,sel,y,rh,labels[i],vals[i]);
    hover_tip((emu==1?200:300)+sel, (sel>=0&&sel<NPSET)?descs[sel]:"");
    footer("Up/Down select   A edit   B back   (rest a moment for a hint)");
    frame_end();
}

static void dl_progress(const char*name,long done,long total){
    frame_begin(); topbar("Downloading");
    text(&g_big,60,170,name,g_w-120,TXT_R,TXT_G,TXT_B,1.0f);
    float bx=60,by=230,bw=g_w-120,bh=36;
    rect(bx,by,bw,bh, PANEL_R,PANEL_G,PANEL_B,1.0f);
    float frac = (total>0)?((float)done/(float)total):0.0f; if(frac>1)frac=1;
    rect(bx,by,bw*frac,bh, g_acc[0],g_acc[1],g_acc[2],1.0f);
    char line[128];
    if(total>0) snprintf(line,sizeof(line),"%ld / %ld KB  (%d%%)",done/1024,total/1024,(int)(frac*100));
    else        snprintf(line,sizeof(line),"%ld KB",done/1024);
    text(&g_font,60,by+bh+40,line,g_w-120,DIM_R,DIM_G,DIM_B,1.0f);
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
#define DL_RETRIES 4
typedef struct { int idx, chunks, retries; long got; double t_net, t_write, t_total; } Worker;
static Worker g_wk[DL_WORKERS];
static Thread g_wkth[DL_WORKERS];
static int    g_nwk=0, g_wkrun=0, g_seg_err=0, g_wk_live=0, g_fin=0, g_use_range=0;
static long   g_nchunks=0, g_next_chunk=0;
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
    while(hlen<hsz-1){ n=recv(sock,hdr+hlen,hsz-1-hlen,0); if(n<=0)break; hlen+=n; hdr[hlen]=0;
        char*p=strstr(hdr,"\r\n\r\n"); if(p){ *body=p+4; *bodylen=hlen-(int)(*body-hdr); return hlen; } }
    return -1;
}
static void status_line(const char*hdr,char*out,int osz){
    int i=0; while(hdr[i]&&hdr[i]!='\r'&&hdr[i]!='\n'&&i<osz-1){ out[i]=hdr[i]; i++; } out[i]=0;
}
// One connection attempt for bytes [*ppos,end] (or the whole file when !use_range).
// Returns 1 = finished, 0 = dropped (retry from *ppos), -1 = fatal (don't retry).
static int fetch_attempt(Worker*w,long*ppos,long end,int use_range,char*stg){
    char range[64], hdr[4096], fl[96]; const char*extra=NULL, *bs=NULL; int binh=0; long pos=*ppos;
    if(use_range){ snprintf(range,sizeof(range),"Range: bytes=%ld-%ld\r\n",pos,end); extra=range; }
    int sock=http_open_ex(g_host,g_port,g_dl_path,g_dl_auth,extra);
    if(sock<0){ logline("worker %d: connect failed",w->idx); return 0; }
    if(read_headers(sock,hdr,sizeof(hdr),&bs,&binh)<0){ close(sock); logline("worker %d: no response",w->idx); return 0; }
    status_line(hdr,fl,sizeof(fl));
    // a ranged request MUST come back 206; a 200 would be the whole file, and
    // writing it into this chunk's spot would silently corrupt the ISO
    if(use_range ? !strstr(fl," 206") : !strstr(fl," 200")){
        close(sock); logline("worker %d: bad status '%s'",w->idx,fl);
        if(strstr(fl," 401")||strstr(fl," 403")||strstr(fl," 404")||strstr(fl," 416")) return -1;   // retrying won't help
        return 0; }
    long remaining=use_range?(end-pos+1):-1, off=pos, fill=0; int done=0, werr=0;
    if(binh>0){ long take=binh; if(remaining>=0 && take>remaining) take=remaining;
        memcpy(stg,bs,(size_t)take); fill=take; w->got+=take; __atomic_add_fetch(&g_dl.done,take,__ATOMIC_RELAXED);
        if(remaining>=0) remaining-=take; }
    for(;;){
        if(remaining==0){ done=1; break; }
        if(fill==SEG_STAGE){ if(!seg_write(w,off,stg,fill)){ werr=1; break; } off+=fill; fill=0; }
        long want=SEG_STAGE-fill; if(want>262144) want=262144; if(remaining>=0 && want>remaining) want=remaining;
        double tn=now_sec(); int n=recv(sock,stg+fill,(size_t)want,0); w->t_net+=now_sec()-tn;
        if(n>0){ fill+=n; w->got+=n; __atomic_add_fetch(&g_dl.done,n,__ATOMIC_RELAXED); if(remaining>=0) remaining-=n; continue; }
        if(n==0 && remaining<0){ done=1; break; }            // plain GET: server closing = end of file
        logline("worker %d: connection dropped (%s), %ld bytes left in chunk",w->idx,n==0?"closed":strerror(errno),remaining);
        break;
    }
    close(sock);
    if(!werr && fill>0){ if(seg_write(w,off,stg,fill)) off+=fill; else werr=1; }   // keep what arrived
    *ppos=off;                                                 // next attempt resumes right after it
    if(werr){ logline("worker %d: SD write failed",w->idx); return -1; }
    return done?1:0;
}
// Fetch one chunk, resuming after drops. A connection that keeps making progress
// is never abandoned; only DL_RETRIES drops in a row with zero progress fail it.
static int fetch_range(Worker*w,long start,long end,int use_range,char*stg){
    long pos=start; int stalls=0;
    for(int guard=0; guard<1000; guard++){
        if(__atomic_load_n(&g_seg_err,__ATOMIC_ACQUIRE)) return 0;
        long before=pos;
        int r=fetch_attempt(w,&pos,end,use_range,stg);
        if(r==1) return 1;
        if(r<0 || !use_range) return 0;                      // fatal, or can't resume without ranges
        if(pos>before) stalls=0; else stalls++;
        if(stalls>=DL_RETRIES) return 0;
        w->retries++; svcSleepThread(stalls ? 300000000LL*stalls : 50000000LL);   // short backoff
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
        if(g_use_range){ start=ci*DL_CHUNK; end=start+DL_CHUNK-1; if(end>g_dl.total-1) end=g_dl.total-1; }
        if(!fetch_range(w,start,end,g_use_range,stg)){
            logline("worker %d: chunk %ld failed after retries",w->idx,ci); __atomic_store_n(&g_seg_err,1,__ATOMIC_RELEASE); break; }
        w->chunks++;
    }
    if(stg) free(stg);
    w->t_total=now_sec()-tb;
    logline("worker %d: %d chunks, %.1f MB in %.1fs = %.2f MB/s | network %.1fs, SD %.1fs, retries %d",
            w->idx, w->chunks, w->got/1048576.0, w->t_total, w->t_total>0?(w->got/1048576.0)/w->t_total:0.0, w->t_net, w->t_write, w->retries);
    if(__atomic_sub_fetch(&g_wk_live,1,__ATOMIC_ACQ_REL)==0) __atomic_store_n(&g_fin,1,__ATOMIC_RELEASE);
}
// Probe the file: total size, whether the server honors byte ranges, and filename.
static int dl_probe(const char*path,const char*auth,char*fname,int fnsz,long*total,int*ranges){
    char hdr[4096], fl[96]; const char*bs; int binh;
    for(int attempt=0; attempt<2; attempt++){
        if(attempt>0) svcSleepThread(500000000LL);
        int sock=http_open_ex(g_host,g_port,path,auth,"Range: bytes=0-0\r\n");
        if(sock<0) continue;
        int hl=read_headers(sock,hdr,sizeof(hdr),&bs,&binh); close(sock);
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
    return 0;
}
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
    if(!dl_probe(g_dl_path,g_dl_auth,fname,sizeof(fname),&total,&ranges)){ dl_fail("probe/auth"); return; }
    if(!fname[0]) copy_field(fname,sizeof(fname),name);
    url_decode(fname); fat_safe_name(fname); if(!fname[0]) copy_field(fname,sizeof(fname),"download.bin");
    char slug[64]; copy_field(slug,sizeof(slug),(slugin&&slugin[0])?slugin:"misc"); fat_safe_name(slug); if(!slug[0]) strcpy(slug,"misc");
    copy_field(g_dl.slug,sizeof(g_dl.slug),slug);
    copy_field(g_dl.fname,sizeof(g_dl.fname),fname);        // the actual name the file is saved under (for post-download moves)
    char dir[320]; mkdir(g_dl_base,0777); snprintf(dir,sizeof(dir),"%s/%s",g_dl_base,slug); mkdir(dir,0777);
    char full[600]; snprintf(full,sizeof(full),"%s/%s.part",dir,fname);   // .part until every byte has arrived
    int fd=open(full,O_WRONLY|O_CREAT|O_TRUNC,0777);
    if(fd<0){ logline("can't create %s: %s",full,strerror(errno)); dl_fail("open file"); return; }
    if(total>0 && ftruncate(fd,total)!=0){ lseek(fd,total-1,SEEK_SET); char z=0; (void)write(fd,&z,1); lseek(fd,0,SEEK_SET); }  // preallocate
    g_wfd=fd; g_dl.total=total; mutexInit(&g_wlock);
    g_use_range=(ranges && total>0);
    g_nchunks=g_use_range?((total+DL_CHUNK-1)/DL_CHUNK):1;
    int W=(int)(g_nchunks<DL_WORKERS?g_nchunks:DL_WORKERS);
    for(int i=0;i<W;i++){ memset(&g_wk[i],0,sizeof(Worker)); g_wk[i].idx=i; }
    g_next_chunk=0; g_nwk=W; g_seg_err=0; g_fin=0; g_wk_live=W; g_written=0;
    { struct timeval tv; gettimeofday(&tv,NULL); g_dl_start=(double)tv.tv_sec+tv.tv_usec/1e6; }
    g_dl.active=1; g_dl.state=1;
    for(int i=0;i<W;i++){ threadCreate(&g_wkth[i],dl_worker,&g_wk[i],NULL,0x20000,0x2C,-2); threadStart(&g_wkth[i]); }
    g_wkrun=1;
    logline("download started: %s -> %s (%ld bytes, %ld chunk%s, %d worker%s)",fname,dir,total,g_nchunks,g_nchunks>1?"s":"",W,W>1?"s":"");
}

static int queue_has(int id){ for(int i=0;i<g_qcount;i++) if(g_queue[(g_qhead+i)%MAX_QUEUE].id==id) return 1; return 0; }
static void enqueue_q(int id,const char*name,const char*slug){
    if(queue_has(id)) return;                       // already waiting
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
static void clear_queue(void){ g_qhead=0; g_qcount=0; logline("download queue cleared"); }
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
    if(g_dl.active || g_qcount==0) return;
    QItem q=g_queue[g_qhead]; g_qhead=(g_qhead+1)%MAX_QUEUE; g_qcount--;
    start_download(q.id,q.name,q.slug);
}

// ---- save / save-state upload ---------------------------------------------
// Derive the content base name RetroArch uses for a game's saves: the ROM's
// on-disk filename with its final extension stripped. Falls back to the title.
static void game_base(const Game*g,char*out,int osz){
    const char*src=g->path[0]?g->path:g->name;
    const char*slash=strrchr(src,'/'); const char*bs=strrchr(src,'\\'); if(bs>slash)slash=bs;
    copy_field(out,osz,slash?slash+1:src);
    char*dot=strrchr(out,'.'); if(dot&&dot!=out)*dot=0;
}
// ---- game-id extraction (emulators name saves by an id read from the ROM itself) ----
// Implements the public SFO / ISO9660 / PS2 SYSTEM.CNF formats. .iso images only.
static uint32_t rd_le32(const unsigned char*p){ return p[0]|(p[1]<<8)|(p[2]<<16)|((uint32_t)p[3]<<24); }
static uint16_t rd_le16(const unsigned char*p){ return p[0]|(p[1]<<8); }
static int sfo_get(const unsigned char*sfo,size_t len,const char*key,char*out,int n){
    if(len<20 || memcmp(sfo,"\0PSF",4)) return -1;
    uint32_t keys=rd_le32(sfo+8), data=rd_le32(sfo+12), count=rd_le32(sfo+16);
    for(uint32_t i=0;i<count && 20+(size_t)i*16+16<=len;i++){ const unsigned char*e=sfo+20+i*16;
        uint32_t ko=keys+rd_le16(e), dl=rd_le32(e+4), dof=data+rd_le32(e+12);
        if(ko>=len || (uint64_t)dof+dl>len) continue;
        if(strcmp((const char*)sfo+ko,key)) continue;
        size_t l=(dl && sfo[dof+dl-1]==0)?dl-1:dl; if(l>=(size_t)n)l=n-1;
        memcpy(out,sfo+dof,l); out[l]=0; return 0; }
    return -1;
}
#define ISO_SECTOR 2048
static int iso_read(FILE*f,uint64_t off,void*buf,size_t len){ if(fseek(f,(long)off,SEEK_SET)!=0)return -1; return fread(buf,1,len,f)==len?0:-1; }
static int iso_find(FILE*f,uint32_t lba,uint32_t size,const char*name,uint32_t*olba,uint32_t*osize){
    if(size==0||size>4u*1024*1024) return -1;
    unsigned char*dir=malloc(size); if(!dir) return -1;
    if(iso_read(f,(uint64_t)lba*ISO_SECTOR,dir,size)!=0){ free(dir); return -1; }
    size_t nl=strlen(name); int rc=-1;
    for(uint32_t p=0;p<size;){ unsigned rl=dir[p];
        if(!rl){ p=(p/ISO_SECTOR+1)*ISO_SECTOR; continue; }
        if(p+33>size || p+rl>size) break;
        unsigned fl=dir[p+32]; const char*fn=(const char*)dir+p+33;
        if(fl>=nl && !strncasecmp(fn,name,nl) && (fl==nl || fn[nl]==';')){ *olba=rd_le32(dir+p+2); *osize=rd_le32(dir+p+10); rc=0; break; }
        p+=rl; }
    free(dir); return rc;
}
static unsigned char* iso_read_file(FILE*f,const char*folder,const char*file,size_t*outlen,size_t maxn){
    unsigned char pvd[ISO_SECTOR];
    if(iso_read(f,16*ISO_SECTOR,pvd,ISO_SECTOR)!=0 || memcmp(pvd+1,"CD001",5)) return NULL;
    uint32_t lba=rd_le32(pvd+156+2), size=rd_le32(pvd+156+10), l2,s2;
    if(folder){ if(iso_find(f,lba,size,folder,&l2,&s2)!=0) return NULL; lba=l2; size=s2; }
    uint32_t fl,fs; if(iso_find(f,lba,size,file,&fl,&fs)!=0) return NULL;
    if(fs==0||fs>maxn) return NULL;
    unsigned char*buf=malloc(fs); if(!buf) return NULL;
    if(iso_read(f,(uint64_t)fl*ISO_SECTOR,buf,fs)!=0){ free(buf); return NULL; }
    *outlen=fs; return buf;
}
static int psp_discid(const char*path,char*out,int n){               // "ULUS10041"
    FILE*f=fopen(path,"rb"); if(!f) return -1;
    size_t len; unsigned char*sfo=iso_read_file(f,"PSP_GAME","PARAM.SFO",&len,64*1024);
    int rc=-1; if(sfo){ rc=sfo_get(sfo,len,"DISC_ID",out,n); free(sfo); }
    fclose(f); return rc;
}
static int serial_from_cnf(const char*cnf,char*out,int n){           // "BOOT2 = cdrom0:\SLUS_205.52;1" -> "SLUS-20552"
    const char*b=strstr(cnf,"BOOT"); if(!b) return -1;
    const char*eol=b+strcspn(b,"\r\n"); const char*name=NULL;
    for(const char*p=b;p<eol;p++) if(*p=='\\'||*p==':') name=p+1;
    if(!name) return -1;
    char letters[8]="",digits[16]=""; int nl=0,nd=0;
    for(const char*p=name;p<eol&&*p!=';';p++){
        if(isalpha((unsigned char)*p)&&nd==0&&nl<6) letters[nl++]=(char)toupper((unsigned char)*p);
        else if(isdigit((unsigned char)*p)&&nd<10) digits[nd++]=*p; }
    letters[nl]=0; digits[nd]=0; if(nl<3||nd<4) return -1;
    snprintf(out,n,"%s-%s",letters,digits); return 0;
}
static int ps2_serial(const char*path,char*out,int n){
    FILE*f=fopen(path,"rb"); if(!f) return -1;
    size_t len; unsigned char*cnf=iso_read_file(f,NULL,"SYSTEM.CNF",&len,ISO_SECTOR*4);
    int rc=-1; if(cnf){ char buf[ISO_SECTOR*4+1]; size_t c=len<sizeof(buf)-1?len:sizeof(buf)-1; memcpy(buf,cnf,c); buf[c]=0; rc=serial_from_cnf(buf,out,n); free(cnf); }
    fclose(f); return rc;
}
// Recursively find a file whose name starts with `key` and ends with `ext`
// (both case-insensitive) — for id-named saves like "ULUS10041_1.00_0.ppst".
static int find_asset_id(const char*dir,const char*key,const char*ext,int depth,char*out,int osz){
    size_t kl=strlen(key), el=strlen(ext); if(!kl) return 0;
    DIR*d=opendir(dir); if(!d) return 0; struct dirent*de;
    while((de=readdir(d))){ if(de->d_name[0]=='.') continue;
        char full[768]; snprintf(full,sizeof(full),"%s/%s",dir,de->d_name);
        struct stat st; if(stat(full,&st)!=0 || !S_ISREG(st.st_mode)) continue;
        size_t L=strlen(de->d_name);
        if(L>=kl && L>=el && strncasecmp(de->d_name,key,kl)==0 && strcasecmp(de->d_name+L-el,ext)==0){ copy_field(out,osz,full); closedir(d); return 1; } }
    closedir(d);
    if(depth>0){ DIR*d2=opendir(dir); if(!d2) return 0;
        while((de=readdir(d2))){ if(de->d_name[0]=='.') continue;
            char sub[768]; snprintf(sub,sizeof(sub),"%s/%s",dir,de->d_name);
            struct stat st; if(stat(sub,&st)==0 && S_ISDIR(st.st_mode)){ if(find_asset_id(sub,key,ext,depth-1,out,osz)){ closedir(d2); return 1; } } }
        closedir(d2); }
    return 0;
}

// Recursively search dir (up to `depth` levels) for any file whose name matches
// one of the targets, case-insensitively. Returns 1 and fills fullout on a hit.
static int find_asset_rec(const char*dir,const char*const*targets,int ntarg,int depth,char*fullout,int osz){
    DIR*d=opendir(dir); if(!d) return 0; struct dirent*de;
    while((de=readdir(d))){ if(de->d_name[0]=='.') continue;
        char full[768]; snprintf(full,sizeof(full),"%s/%s",dir,de->d_name);
        struct stat st; if(stat(full,&st)!=0 || !S_ISREG(st.st_mode)) continue;
        for(int t=0;t<ntarg;t++) if(strcasecmp(de->d_name,targets[t])==0){ copy_field(fullout,osz,full); closedir(d); return 1; } }
    closedir(d);
    if(depth>0){ DIR*d2=opendir(dir); if(!d2) return 0;
        while((de=readdir(d2))){ if(de->d_name[0]=='.') continue;
            char sub[768]; snprintf(sub,sizeof(sub),"%s/%s",dir,de->d_name);
            struct stat st; if(stat(sub,&st)==0 && S_ISDIR(st.st_mode)){
                if(find_asset_rec(sub,targets,ntarg,depth-1,fullout,osz)){ closedir(d2); return 1; } } }
        closedir(d2);
    }
    return 0;
}
// Build the candidate filenames (<base><ext> and <fat-safe base><ext>) and search
// dir down to 3 levels deep (handles RetroArch's "sort saves into folders").
static int find_asset(const char*dir,const char*base,const char*const*exts,int nexts,char*fullout,int osz){
    char b2[256]; copy_field(b2,sizeof(b2),base); fat_safe_name(b2);
    const char*bases[2]={base,b2}; int nb=strcmp(base,b2)?2:1;
    char targets[24][300]; const char*tp[24]; int nt=0;
    for(int e=0;e<nexts && nt<24;e++) for(int bi=0;bi<nb && nt<24;bi++){
        snprintf(targets[nt],sizeof(targets[nt]),"%s%s",bases[bi],exts[e]); tp[nt]=targets[nt]; nt++; }
    return find_asset_rec(dir,tp,nt,3,fullout,osz);
}
// Find an .iso/.cso for this game to read its disc id / serial from: the emulator's
// games folder (matched by name) first, then the folder romM2NX downloaded it to.
static int find_emu_iso(const Game*g,int emu,char*out,int osz){
    static const char*iso_exts[]={".iso",".cso"};
    char base[256]; game_base(g,base,sizeof(base));
    const char*gd=emu_games(emu);
    if(gd[0] && find_asset(gd,base,iso_exts,2,out,osz)) return 1;
    char rp[700]; if(game_local_path(g,rp,sizeof(rp))){ const char*dot=strrchr(rp,'.');
        if(dot && (!strcasecmp(dot,".iso")||!strcasecmp(dot,".cso"))){ copy_field(out,osz,rp); return 1; } }
    return 0;
}
#define UPLOAD_MAX (64L*1024*1024)
static unsigned char* read_file_alloc(const char*path,long*outlen){
    FILE*f=fopen(path,"rb"); if(!f) return NULL;
    fseek(f,0,SEEK_END); long sz=ftell(f); fseek(f,0,SEEK_SET);
    if(sz<0 || sz>UPLOAD_MAX){ fclose(f); return NULL; }
    unsigned char*buf=malloc(sz>0?(size_t)sz:1); if(!buf){ fclose(f); return NULL; }
    long rd=(long)fread(buf,1,(size_t)sz,f); fclose(f);
    if(rd!=sz){ free(buf); return NULL; }
    *outlen=sz; return buf;
}
// kind: 0 = save (/api/saves, saveFile), 1 = state (/api/states, stateFile).
// Finds the game's local save/state file (named per the emulator's naming mode) and uploads it.
static void upload_asset(const Game*g,int kind){
    if(g_host[0]==0 || g_user[0]==0){ toast("Set up your server and login first"); return; }
    int emu=emu_for_game(g);                                 // route by associated console
    const char*dir   = kind? emu_sta(emu) : emu_sav(emu);
    const char*field = kind? "stateFile" : "saveFile";
    const char*api   = kind? "states" : "saves";
    if(!dir[0]){ char m[160]; snprintf(m,sizeof(m),"Set the %s %s folder in settings",emu_name(emu),kind?"states":"saves"); toast(m); return; }
    char full[700]; int found=0; char keydesc[160];
    if(emu_idmode(emu)==0){                       // filename mode: save is named after the ROM file (RetroArch, SW2*, Dolphin, melonDS)
        char rom[700],base[256];
        if(game_local_path(g,rom,sizeof(rom))){ const char*bn=strrchr(rom,'/'); bn=bn?bn+1:rom; copy_field(base,sizeof(base),bn); char*dot=strrchr(base,'.'); if(dot&&dot!=base)*dot=0; }
        else game_base(g,base,sizeof(base));
        char ext[16];
        if(emu==0) ra_console_ext(g->slug,kind,ext,sizeof(ext));      // RetroArch per-console override
        else copy_field(ext,sizeof(ext), kind?emu_stateext(emu):emu_saveext(emu));
        if(!ext[0]) copy_field(ext,sizeof(ext), kind?".state":".srm");
        if(!kind){ const char*se[1]={ext}; found=find_asset(dir,base,se,1,full,sizeof(full)); }
        else {                                    // states: the extension plus common slot variants
            char ex[12][24]; const char*sp[12]; int ne=0;
            snprintf(ex[ne],sizeof(ex[0]),"%s",ext); sp[ne]=ex[ne]; ne++;
            snprintf(ex[ne],sizeof(ex[0]),"%s.auto",ext); sp[ne]=ex[ne]; ne++;
            for(int s=1;s<=9 && ne<12;s++){ snprintf(ex[ne],sizeof(ex[0]),"%s%d",ext,s); sp[ne]=ex[ne]; ne++; }
            found=find_asset(dir,base,sp,ne,full,sizeof(full));
        }
        snprintf(keydesc,sizeof(keydesc),"\"%s\"%s",base,ext);
    } else {                                      // disc-id mode: save is named by the game's internal id (PPSSPP)
        char key[64]=""; const char*ext = kind? emu_stateext(emu):emu_saveext(emu);
        if(!ext[0]) copy_field(ext,sizeof(ext), kind?".ppst":".bin");
        char iso[700]; int haveiso=find_emu_iso(g,emu,iso,sizeof(iso));
        if(haveiso){ psp_discid(iso,key,sizeof(key)); if(!key[0]) ps2_serial(iso,key,sizeof(key)); }   // PSP disc id, else PS2 serial
        if(!key[0]){ char m[240]; snprintf(m,sizeof(m),"Couldn't read the %s game id - set its games/ISO folder in settings (.iso only)",emu_name(emu)); toast(m); logline("%s: id read failed for rom %d (iso=%d)",emu_name(emu),g->id,haveiso); return; }
        found = find_asset_id(dir,key,ext,3,full,sizeof(full));
        snprintf(keydesc,sizeof(keydesc),"%s*%s",key,ext);
    }
    if(!found){ char m[300]; snprintf(m,sizeof(m),"No local %s matching %s in %s",kind?"state":"save",keydesc,dir); toast(m); logline("%s",m); return; }
    long len=0; unsigned char*buf=read_file_alloc(full,&len);
    if(!buf){ toast("Couldn't read the local file (too big?)"); logline("upload: read failed %s",full); return; }
    const char*fn=strrchr(full,'/'); fn=fn?fn+1:full;
    // one frame of "please wait" so a slow Wi-Fi upload doesn't look like a freeze
    frame_begin(); topbar(kind?"Uploading state...":"Uploading save...");
    text(&g_big,60,170,fn,g_w-120,TXT_R,TXT_G,TXT_B,1.0f); footer("Sending to the RomM server..."); frame_end();
    char auth[320]; make_auth(auth,sizeof(auth));
    char apipath[160]; snprintf(apipath,sizeof(apipath),"/api/%s?rom_id=%d",api,g->id);
    int code=http_post_file(g_host,g_port,apipath,auth,field,fn,buf,len,g_resp,sizeof(g_resp));
    free(buf);
    if(code==200||code==201){ char m[260]; snprintf(m,sizeof(m),"%s uploaded: %s (%.1f KB)",kind?"State":"Save",fn,len/1024.0); toast(m); logline("%s",m); }
    else if(code==401||code==403){ toast("Upload rejected - check your login / permissions"); }
    else { char m[160]; snprintf(m,sizeof(m),"Upload failed (HTTP %d) - see log.txt",code); toast(m); logline("upload failed HTTP %d",code); }
}

// ---- save / save-state DOWNLOAD + RetroArch launch -------------------------
// GET a URL body straight to a local file. Returns bytes written, or -1.
static long http_body_to_file(const char*path,const char*auth,const char*outpath){
    int sock=http_open(g_host,g_port,path,auth); if(sock<0) return -1;
    char hdr[8192]; int hlen=0,n; const char*body=NULL; int binhdr=0;
    while(hlen<(int)sizeof(hdr)-1){ n=recv(sock,hdr+hlen,sizeof(hdr)-1-hlen,0); if(n<=0)break; hlen+=n; hdr[hlen]=0;
        char*p=strstr(hdr,"\r\n\r\n"); if(p){ body=p+4; binhdr=hlen-(int)(body-hdr); break; } }
    if(!body){ close(sock); return -1; }
    char fl[96]; status_line(hdr,fl,sizeof(fl)); if(!strstr(fl," 200")){ logline("asset GET: %s",fl); close(sock); return -1; }
    FILE*out=fopen(outpath,"wb"); if(!out){ logline("asset GET: cannot write %s",outpath); close(sock); return -1; }
    long written=0; if(binhdr>0){ fwrite(body,1,binhdr,out); written+=binhdr; }
    static char buf[65536]; while((n=recv(sock,buf,sizeof(buf),0))>0){ fwrite(buf,1,n,out); written+=n; }
    fclose(out); close(sock); return written;
}
// List a game's saves/states and return the newest (by updated_at). 1 found, 0 none, -1 error.
static int romm_latest_asset(const char*api,int rom_id,int*out_id,char*out_fname,int fnsz){
    char auth[320]; make_auth(auth,sizeof(auth));
    char path[96]; snprintf(path,sizeof(path),"/api/%s?rom_id=%d",api,rom_id);
    int got=http_get(g_host,g_port,path,auth,g_resp,sizeof(g_resp)); if(got<=0) return -1;
    if(!status_is_200(g_resp)) return -1;
    char*body=strstr(g_resp,"\r\n\r\n"); body=body?body+4:g_resp;
    cJSON*root=cJSON_Parse(body); if(!root) return -1;
    cJSON*arr = cJSON_IsArray(root)?root:NULL;          // response may be a bare array, or wrapped
    if(!arr) arr=cJSON_GetObjectItem(root,"items");
    if(!cJSON_IsArray(arr)) arr=cJSON_GetObjectItem(root,"saves");
    if(!cJSON_IsArray(arr)) arr=cJSON_GetObjectItem(root,"states");
    if(!cJSON_IsArray(arr)){ cJSON_Delete(root); return -1; }
    int n=cJSON_GetArraySize(arr); if(n<=0){ cJSON_Delete(root); return 0; }
    int best=-1; const char*bestt="";
    for(int i=0;i<n;i++){ cJSON*it=cJSON_GetArrayItem(arr,i);
        cJSON*ju=cJSON_GetObjectItem(it,"updated_at"); const char*u=cJSON_IsString(ju)?ju->valuestring:"";
        if(best<0 || strcmp(u,bestt)>=0){ best=i; bestt=u; } }         // ISO8601 sorts lexically
    cJSON*it=cJSON_GetArrayItem(arr,best);
    cJSON*jid=cJSON_GetObjectItem(it,"id"),*jfn=cJSON_GetObjectItem(it,"file_name");
    *out_id = cJSON_IsNumber(jid)?jid->valueint:-1;
    copy_field(out_fname,fnsz, cJSON_IsString(jfn)?jfn->valuestring:"");
    cJSON_Delete(root); return (*out_id>=0)?1:0;
}
// Find this game's downloaded ROM on the SD card (downloads/<slug>/<base>.<ext>).
// Scan one directory for a file whose basename (extension stripped) matches base or its fat-safe form.
// True if fname's stem (its name minus the final extension) equals any non-empty candidate.
static int stem_matches(const char*fname,const char*const cands[],int nc){
    char nm[256]; copy_field(nm,sizeof(nm),fname); char*dot=strrchr(nm,'.'); if(dot&&dot!=nm)*dot=0;
    for(int i=0;i<nc;i++) if(cands[i][0] && !strcmp(nm,cands[i])) return 1;
    return 0;
}
static int gl_scan_dir(const char*dir,const char*const cands[],int nc,char*out,int osz){
    DIR*d=opendir(dir); if(!d) return 0; struct dirent*e; int found=0;
    while((e=readdir(d))){ if(e->d_name[0]=='.') continue;
        if(stem_matches(e->d_name,cands,nc)){ snprintf(out,osz,"%s/%s",dir,e->d_name); found=1; break; } }
    closedir(d); return found;
}
// ---- installed-file index -------------------------------------------------
// Remember exactly where each downloaded game landed, keyed by RomM's stable rom id, plus its
// slug and display name. game_local_path() uses the path for reliable install detection (no
// filename guessing), and build_offline_library() uses the name+slug to present a launchable
// library when the server can't be reached. Line format: id<TAB>slug<TAB>name<TAB>path.
#define INST_MAX 2048
static struct { int id; char slug[40]; char name[160]; char path[512]; } g_inst[INST_MAX];
static int g_ninst=0;
static void inst_load(void){
    g_ninst=0; FILE*f=fopen(INST_PATH,"r"); if(!f) return;
    char line[840];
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
static void inst_set(int id,const char*slug,const char*name,const char*path){   // record/update where this rom id landed
    if(id<=0||!path||!path[0]) return;
    int i=0; for(;i<g_ninst;i++) if(g_inst[i].id==id) break;
    if(i==g_ninst){ if(g_ninst>=INST_MAX) return; g_ninst++; }
    g_inst[i].id=id;
    copy_field(g_inst[i].slug,sizeof(g_inst[i].slug),slug?slug:"");
    copy_field(g_inst[i].name,sizeof(g_inst[i].name),name?name:"");
    copy_field(g_inst[i].path,sizeof(g_inst[i].path),path);
    inst_save();
}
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
    for(int i=0;i<g_ninst && g_ngames<MAX_GAMES;i++){
        struct stat st; if(stat(g_inst[i].path,&st)!=0) continue;   // skip entries whose file is gone
        Game*g=&g_games[g_ngames]; memset(g,0,sizeof(*g));
        g->id=g_inst[i].id;
        const char*sl=strrchr(g_inst[i].path,'/');
        const char*nm=g_inst[i].name[0]?g_inst[i].name:(sl?sl+1:g_inst[i].path);
        copy_field(g->name,sizeof(g->name),nm);
        copy_field(g->slug,sizeof(g->slug),g_inst[i].slug);
        g->installed=1; g->cover_state=0; g->desc_state=2;   // cover_state 0: load the cached cover from SD if present; desc 2=none offline
        g_ngames++;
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
    char slug[64]; copy_field(slug,sizeof(slug),g->slug[0]?g->slug:"misc"); fat_safe_name(slug);
    char dir[400]; snprintf(dir,sizeof(dir),"%s/%s",g_dl_base,slug);
    if(gl_scan_dir(dir,cands,nc,out,osz)) return 1;
    // PPSSPP (and any emu with a Games/ISO folder) has its disc image auto-moved there - look too.
    const char*gd=emu_games(emu_for_game(g));
    if(gd[0] && gl_scan_dir(gd,cands,nc,out,osz)) return 1;
    return 0;
}
// Mark every loaded game as installed-or-not by checking the download folder once.
static void refresh_installed(void){
    char tmp[700];
    for(int i=0;i<g_ngames;i++) g_games[i].installed = game_local_path(&g_games[i],tmp,sizeof(tmp)) ? 1 : 0;
    rebuild_view();   // keep the view (and any "Installed" filter) consistent with install state
}
// Pull the newest save (kind 0) / state (kind 1) from the server into the local folder.
static void download_asset(const Game*g,int kind){
    if(g_host[0]==0 || g_user[0]==0){ toast("Set up your server and login first"); return; }
    const char*api=kind?"states":"saves";
    int emu=emu_for_game(g);                                 // route by associated console
    const char*dir = kind? emu_sta(emu) : emu_sav(emu);
    if(!dir[0]){ char m[160]; snprintf(m,sizeof(m),"Set the %s %s folder in settings",emu_name(emu),kind?"states":"saves"); toast(m); return; }
    int sid; char sfn[160]; int r=romm_latest_asset(api,g->id,&sid,sfn,sizeof(sfn));
    if(r==0){ char m[200]; snprintf(m,sizeof(m),"No %s on the server for this game",kind?"state":"save"); toast(m); return; }
    if(r<0){ toast("Couldn't list server saves (login / permissions?)"); return; }
    // Write it back under the exact name the server stored (the emulator-native name
    // it was uploaded with), so it round-trips for RetroArch, SW2PS2 and PPSSPP alike.
    const char*bn=strrchr(sfn,'/'); bn=bn?bn+1:sfn; if(!bn[0]) bn=kind?"state.bin":"save.bin";
    char out[700]; mkdir(dir,0777); snprintf(out,sizeof(out),"%s/%s",dir,bn);
    frame_begin(); topbar(kind?"Downloading state...":"Downloading save...");
    text(&g_big,60,170,sfn,g_w-120,TXT_R,TXT_G,TXT_B,1.0f); footer("Fetching from the RomM server..."); frame_end();
    char auth[320]; make_auth(auth,sizeof(auth));
    char path[128]; snprintf(path,sizeof(path),"/api/%s/%d/content",api,sid);
    long w=http_body_to_file(path,auth,out);
    if(w>0){ char m[300]; snprintf(m,sizeof(m),"%s downloaded -> %s (%.1f KB)",kind?"State":"Save",bn,w/1024.0); toast(m); logline("%s -> %s",m,out); }
    else { toast("Download failed - see log.txt"); logline("asset download failed for rom %d",g->id); }
}
// Chain-load the game's emulator (SW2PS2 for PS2 titles, else RetroArch) with its ROM.
static void launch_game(const Game*g){
    char rom[700]; if(!game_local_path(g,rom,sizeof(rom))){ toast("Download the game first"); return; }
    if(!envHasNextLoad()){ toast("Can't chain-load here - launch from hbmenu"); return; }
    int emu=emu_for_game(g);
    const char*nro=NULL;
    if(emu!=0){                                     // SW2PS2 / PPSSPP: use the configured .nro
        const char*e=emu_nro(emu);
        if(e[0]){ struct stat st; if(stat(e,&st)==0) nro=e; }
        if(!nro){ char m[120]; snprintf(m,sizeof(m),"Set the %s .nro in settings",emu_name(emu)); toast(m); return; }
    } else {                                        // RetroArch: configured path, else auto-detect
        const char*cand[]={ g_ranro,
            "sdmc:/switch/RetroArch-Switch2/retroarch_switch2.nro",
            "sdmc:/switch/retroarch/retroarch_switch2.nro",
            "sdmc:/switch/retroarch/retroarch.nro",
            "sdmc:/switch/retroarch.nro",
            "sdmc:/retroarch/retroarch.nro" };
        for(size_t i=0;i<sizeof(cand)/sizeof(cand[0]);i++){ if(!cand[i][0]) continue; struct stat st; if(stat(cand[i],&st)==0){ nro=cand[i]; break; } }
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
        static const struct { const char *sys, *core; } rasys[] = {
            {"gb","gambatte"},{"gbc","gambatte"},{"gba","mgba"},
            {"genesis","genesis_plus_gx"},{"nes","fceumm"},{"snes","snes9x"},
            {"n64","mupen64plus_next"},{"nds","melonds"},
            {"arcade","fbneo"},{"neogeo","fbneo"},   // arcade romsets (jpark.zip etc.) need the FBNeo core, not the GB default
        };
        char coreslot[160] = "sdmc:/retroarch/cores/gambatte_libretro_libnx.nro";
        const char *sl = strrchr(romarg,'/');
        if(sl){ const char *se=sl; while(se>romarg && se[-1]!='/') se--;
            char sys[24]; size_t nn=(size_t)(sl-se); if(nn>=sizeof(sys)) nn=sizeof(sys)-1;
            memcpy(sys,se,nn); sys[nn]='\0';
            for(size_t i=0;i<sizeof(rasys)/sizeof(rasys[0]);i++)
                if(!strcmp(sys,rasys[i].sys)){ snprintf(coreslot,sizeof(coreslot),"sdmc:/retroarch/cores/%s_libretro_libnx.nro",rasys[i].core); break; }
        }
        struct stat cst;
        if(stat(coreslot,&cst)!=0){            // core NRO not installed: fall back to opening the frontend menu
            snprintf(args,sizeof(args),"\"%s\"",nro); loadnro=nro;
            logline("RA core %s missing - opening RetroArch menu instead",coreslot);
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
    envSetNextLoad(loadnro,args);
    logline("opening args=%s (emu=%s); ROM present at %s",args,emu_name(emu),rom);
    g_launch=1;   // breaks the main loop; the emulator loads when romM2NX exits
}

// ---- self-update over HTTPS (libcurl) --------------------------------------
// A small modal drawn live while the new .nro downloads (fed by the curl progress hook).
static void draw_update_modal(void){
    frame_begin(); topbar("Updating romM2NX");
    float bw=760, bh=240, bx=(g_w-bw)*0.5f, by=(g_h-bh)*0.5f;
    rect(bx,by,bw,bh, 0.07f,0.07f,0.09f,0.98f);
    rect(bx,by,bw,3, g_acc[0],g_acc[1],g_acc[2],1.0f);
    text(&g_font,bx+30,by+54,"Downloading update...",bw-60,g_on[0],g_on[1],g_on[2],1.0f);
    float px=bx+30, py=by+96, pw=bw-60, ph=28;
    rect(px,py,pw,ph, 0.03f,0.03f,0.05f,1.0f);
    double frac = g_upd_total>0 ? g_upd_now/g_upd_total : 0; if(frac<0)frac=0; if(frac>1)frac=1;
    rect(px,py,(float)(pw*frac),ph, g_acc[0],g_acc[1],g_acc[2],1.0f);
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
// Ask GitHub for the newest release; fill g_upd_tag / g_upd_url and set g_upd_state.
// Stable channel uses /releases/latest (GitHub skips pre-releases there). Beta channel pulls
// the full /releases list and takes the newest entry, so pre-releases are included.
static void check_update(void){
    char jp[256]; snprintf(jp,sizeof(jp),"%s/update.json",BASE_DIR);
    if(!https_to_file(g_beta?GH_LIST:GH_LATEST,jp,0)){ g_upd_state=3; copy_field(g_result,sizeof(g_result),"Update check failed - no network or GitHub unreachable"); return; }
    long len=0; char*body=NULL; FILE*f=fopen(jp,"rb");
    if(f){ fseek(f,0,SEEK_END); len=ftell(f); fseek(f,0,SEEK_SET); if(len>0&&len<2000000){ body=malloc(len+1); if(body){ if(fread(body,1,len,f)!=(size_t)len){ free(body); body=NULL; } else body[len]=0; } } fclose(f); }
    if(!body){ g_upd_state=3; copy_field(g_result,sizeof(g_result),"Update check failed - couldn't read response"); return; }
    cJSON*root=cJSON_Parse(body); free(body);
    if(!root){ g_upd_state=3; copy_field(g_result,sizeof(g_result),"Update check failed - bad response"); return; }
    // Beta: the response is an array of releases (newest first) - use the first entry.
    cJSON*rel = cJSON_IsArray(root) ? cJSON_GetArrayItem(root,0) : root;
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
    const char*t=tag; if(t[0]=='v'||t[0]=='V') t++;      // compare "v1.1" to ROMM_VER "1.1"
    if(!tag[0]){ g_upd_state=3; copy_field(g_result,sizeof(g_result),"Update check failed - no release found"); }
    else if(!strcmp(t,ROMM_VER)){ g_upd_state=1; snprintf(g_result,sizeof(g_result),"Up to date (v%s, %s channel)",ROMM_VER,ch); }
    else if(!g_upd_url[0]){ g_upd_state=3; snprintf(g_result,sizeof(g_result),"%s is out, but it has no .nro asset yet",tag); }
    else { g_upd_state=2; snprintf(g_result,sizeof(g_result),"Update %s available (%s) - press A to download",tag,ch); }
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
    rect(bx,by,bw,bh, 0.07f,0.07f,0.09f,0.98f);
    rect(bx,by,bw,3, g_acc[0],g_acc[1],g_acc[2],1.0f);
    char l[96]; snprintf(l,sizeof(l),"Update %s downloaded.",g_upd_tag[0]?g_upd_tag:"");
    text(&g_font,bx+30,by+58,l,bw-60,g_on[0],g_on[1],g_on[2],1.0f);
    text(&g_small,bx+30,by+100,"romM2NX will close and reopen on the new version.",bw-60,TXT_R,TXT_G,TXT_B,1.0f);
    text(&g_font,bx+30,by+bh-34,"A  Restart now         B  Later",bw-60,g_acc[0],g_acc[1],g_acc[2],1.0f);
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
    char rom[700]; if(!game_local_path(g,rom,sizeof(rom))){ toast("Nothing to delete - not downloaded"); return; }
    if(remove(rom)==0){ char m[260]; const char*bn=strrchr(rom,'/'); bn=bn?bn+1:rom; snprintf(m,sizeof(m),"Deleted: %s",bn); toast(m); logline("deleted %s",rom); }
    else { toast("Couldn't delete the file"); logline("delete failed %s: %s",rom,strerror(errno)); }
    scan_downloads(); refresh_installed();
}

static double now_sec(void){ struct timeval tv; gettimeofday(&tv,NULL); return (double)tv.tv_sec + tv.tv_usec/1e6; }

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
    if(g_seg_err || (g_dl.total>0 && g_written < g_dl.total)){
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
          snprintf(part,sizeof(part),"%s/%s/%s.part",g_dl_base,g_dl.slug,g_dl.fname);
          snprintf(fin2,sizeof(fin2),"%s/%s/%s",g_dl_base,g_dl.slug,g_dl.fname);
          remove(fin2); if(rename(part,fin2)!=0) logline("rename failed for %s (errno %d)",g_dl.fname,errno);
          copy_field(finalpath,sizeof(finalpath),fin2); }
        write_playlist(g_dl.slug);
        // PPSSPP can't point elsewhere for ISOs, so move a finished PSP disc image into its
        // Games folder: if the routed emulator has one set, move the finished file into it
        // (any type - .iso/.cso for PPSSPP, .nup for a Switch 2 launcher, etc.).
        { int me=emu_for_slug(g_dl.slug);
          if(me>=1){
            const char*gd=emu_games(me);
            if(gd[0]){
                char src[700],dst[700];
                snprintf(src,sizeof(src),"%s/%s/%s",g_dl_base,g_dl.slug,g_dl.fname);
                snprintf(dst,sizeof(dst),"%s/%s",gd,g_dl.fname);
                if(strcmp(src,dst)!=0){
                    mkdir(gd,0777);
                    remove(dst);                 // clear any stale copy so rename can't fail with EEXIST (errno 17)
                    if(rename(src,dst)==0){ logline("moved %s -> %s",g_dl.fname,gd); copy_field(finalpath,sizeof(finalpath),dst); }
                    else logline("move failed for %s (errno %d) - left in downloads",g_dl.fname,errno);
                }
            } else logline("move skipped (%s): no games folder set",emu_name(me));
          } }
        inst_set(g_dl.id,g_dl.slug,g_dl.name,finalpath);   // remember id->slug/name/path: reliable detection + offline library
    }
    scan_downloads();
    refresh_installed(); rebuild_view();   // a game may have just become installed -> update badge + any installed filter
}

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
               case FB_CUST_SAVES: return c->sav; case FB_CUST_STATES: return c->sta; }
    return g_dl_base; }
static char* fb_dst(int t){ switch(t){
    case FB_DLDIR: return g_dl_base;
    case FB_RA_PLAYLIST: return g_ra_dir;   case FB_RA_SAVES: return g_sav_dir;
    case FB_RA_STATES: return g_sta_dir;    case FB_RA_NRO: return g_ranro;
    case FB_CUST_NRO: case FB_CUST_GAMES: case FB_CUST_SAVES: case FB_CUST_STATES: return fb_cust_field(t); }
    return g_dl_base; }
static const char* fb_label(int t){ static char l[80]; switch(t){
    case FB_DLDIR: return "Download folder";
    case FB_RA_PLAYLIST: return "Playlist folder";  case FB_RA_SAVES: return "Saves folder";
    case FB_RA_STATES: return "States folder";       case FB_RA_NRO: return "RetroArch .nro";
    case FB_CUST_NRO:    snprintf(l,sizeof(l),"%s .nro",emu_name(g_fb.emu)); return l;
    case FB_CUST_GAMES:  snprintf(l,sizeof(l),"%s games/ISO folder",emu_name(g_fb.emu)); return l;
    case FB_CUST_SAVES:  snprintf(l,sizeof(l),"%s saves folder",emu_name(g_fb.emu)); return l;
    case FB_CUST_STATES: snprintf(l,sizeof(l),"%s states folder",emu_name(g_fb.emu)); return l; }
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
static void fb_commit_folder(void){                   // "X: use this folder" (folder mode only)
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
        if(sel) rect(20,ry,g_w-40,rh-4,g_acc[0],g_acc[1],g_acc[2],0.85f);
        float base=ry+rh*0.5f+g_font.px*0.34f;
        text(&g_font,44,base,lbl,g_w-80,sel?g_on[0]:TXT_R,sel?g_on[1]:TXT_G,sel?g_on[2]:TXT_B,1.0f);
    }
    footer(g_fb.pickfile?"A open folder / pick .nro   B back   - cancel"
                        :"A open   B back   X use this folder   Y new folder   - cancel");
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
typedef struct { int active, emu, sel; } ConsolePick;   // emu: 0 = RetroArch, 1 = SW2PS2, 2 = PPSSPP
static ConsolePick g_cp;
#include <sys/statvfs.h>
// --- Missing downloads: scan every system for games not yet on the SD card ---
// The scans reload each platform's full list, so they must run with the library search
// cleared (otherwise a live search would hide games from the count); g_searchq is saved
// and restored around each scan, and restore_library() reloads what the user was viewing.
static void restore_library(void){
    if(g_cur_pid) load_games_for_platform(g_cur_pid,g_cur_platform);
    else if(g_nplat>0) load_games_for_platform(g_platforms[0].id,g_platforms[0].name);
    refresh_installed(); rebuild_view();
}
static void scan_missing(void){
    char saved[192]; copy_field(saved,sizeof(saved),g_searchq); g_searchq[0]=0;
    g_nmiss=0; g_miss_total=0;
    for(int i=0;i<g_nplat;i++){
        if(load_games_for_platform(g_platforms[i].id,g_platforms[i].name)>0){
            refresh_installed();
            int tot=g_ngames, miss=0; long by=0;
            for(int j=0;j<g_ngames;j++) if(!g_games[j].installed){ miss++; by+=g_games[j].size; }
            if(miss && g_nmiss<MAX_PLATFORMS){
                g_miss[g_nmiss].pid=g_platforms[i].id; g_miss[g_nmiss].missing=miss; g_miss[g_nmiss].total=tot;
                g_miss[g_nmiss].bytes=by;
                g_nmiss++; g_miss_total+=miss; } } }
    g_miss_scanned=1;
    logline("missing scan: %d across %d system(s)",g_miss_total,g_nmiss);
    copy_field(g_searchq,sizeof(g_searchq),saved);
    restore_library();
}
static void queue_missing_pid(int pid){
    char saved[192]; copy_field(saved,sizeof(saved),g_searchq); g_searchq[0]=0;
    for(int i=0;i<g_nplat;i++) if(g_platforms[i].id==pid){
        if(load_games_for_platform(pid,g_platforms[i].name)>0){
            refresh_installed();
            for(int j=0;j<g_ngames;j++) if(!g_games[j].installed) enqueue_dl(&g_games[j]); }
        break; }
    copy_field(g_searchq,sizeof(g_searchq),saved);
    start_next();
}
static void queue_missing(void){
    for(int i=0;i<g_nmiss;i++) queue_missing_pid(g_miss[i].pid);
    restore_library();
}
static void sd_free(char*out,int osz){        // free space on the SD card, via statvfs
    struct statvfs v;
    if(statvfs("sdmc:/",&v)==0)
        snprintf(out,osz,"%.1f GB free of %.1f GB",
                 (double)v.f_bavail*v.f_frsize/1e9,(double)v.f_blocks*v.f_frsize/1e9);
    else copy_field(out,osz,"");
}
static void load_missing_games(int pid){
    char saved[192]; copy_field(saved,sizeof(saved),g_searchq); g_searchq[0]=0;
    g_nmg=0;
    const char*pn="?";
    for(int i=0;i<g_nplat;i++) if(g_platforms[i].id==pid){ pn=g_platforms[i].name; break; }
    if(load_games_for_platform(pid,pn)>0){
        refresh_installed();
        for(int j=0;j<g_ngames && g_nmg<1000;j++) if(!g_games[j].installed){
            g_mg[g_nmg].id=g_games[j].id;
            copy_field(g_mg[g_nmg].name,sizeof(g_mg[g_nmg].name),g_games[j].name);
            copy_field(g_mg[g_nmg].slug,sizeof(g_mg[g_nmg].slug),g_games[j].slug);
            g_mg[g_nmg].size=g_games[j].size; g_nmg++; } }
    copy_field(g_searchq,sizeof(g_searchq),saved);
    restore_library();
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
            snprintf(val,sizeof(val),"%s   (A to queue)",hs[0]?hs:"size unknown");
        } else {
            copy_field(lab,sizeof(lab),"Queue all");
            snprintf(val,sizeof(val),"%d game(s)   (A to queue them all)",g_nmg);
        }
        settings_row(i,sel,y-scroll*rh,rh,lab,val);
    }
    footer("Up/Down select   A queue   B back");
    draw_toast();
    frame_end();
}
static int g_miss_scroll=0;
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
            snprintf(val,sizeof(val),"%d missing of %d   %s   (A open, Y queue)",g_miss[i].missing,g_miss[i].total,hs);
        } else {
            copy_field(lab,sizeof(lab),"Download all");
            snprintf(val,sizeof(val),"%d game(s)   (A to queue them all)",g_miss_total);
        }
        settings_row(i,sel,y-scroll*rh,rh,lab,val);
    }
    footer("Up/Down select   A open   Y queue system   B back");
    if(fr[0]){ float fw=text_w(&g_font,fr);
               text(&g_font,g_w-40-fw,g_h-18,fr,0,g_acc[0],g_acc[1],g_acc[2],1.0f); }
    draw_toast();
    frame_end();
}
static int load_platforms(void);                        // forward decl (defined earlier)
static void cpick_open(int emu){
    g_cp.active=1; g_cp.emu=emu; g_cp.sel=0;
    if(g_nplat==0 && g_host[0] && g_user[0]) load_platforms();   // populate the list if we haven't yet
}
static void draw_cpick(void){
    frame_begin();
    char ct[64]; snprintf(ct,sizeof(ct),"%s - associated consoles",emu_name(g_cp.emu));
    topbar(ct);
    const char*set = emu_consoles(g_cp.emu);
    if(g_nplat==0){
        text(&g_font,60,180,"No libraries loaded yet. Set your server in Settings, open the Library once, then come back.",g_w-120,DIM_R,DIM_G,DIM_B,1.0f);
        footer("B back"); frame_end(); return;
    }
    float top=92, rh=46; int vis=(int)((g_h-48-top)/rh); if(vis<1)vis=1;
    int scroll=g_cp_scroll; if(g_cp.sel<scroll)scroll=g_cp.sel; if(g_cp.sel>=scroll+vis)scroll=g_cp.sel-vis+1; if(scroll<0)scroll=0; g_cp_scroll=scroll;
    for(int i=scroll;i<g_nplat&&i<scroll+vis;i++){ float ry=top+(i-scroll)*rh; int sel=(i==g_cp.sel);
        if(sel) rect(20,ry,g_w-40,rh-4,g_acc[0],g_acc[1],g_acc[2],0.85f);
        float base=ry+rh*0.5f+g_font.px*0.34f;
        int on=csv_has(set,g_platforms[i].slug);
        // checkbox
        float bx=44, bs=22, by=ry+(rh-4-bs)*0.5f;
        rect(bx,by,bs,bs, sel?g_on[0]:0.20f, sel?g_on[1]:0.22f, sel?g_on[2]:0.26f, 1.0f);
        rect(bx+2,by+2,bs-4,bs-4, sel?g_acc[0]*0.4f+0.1f:PANEL_R, sel?g_acc[1]*0.4f+0.1f:PANEL_G, sel?g_acc[2]*0.4f+0.1f:PANEL_B,1.0f);
        if(on){ thick_line(bx+5,by+11, bx+9,by+16, 3.2f, 0.16f,0.70f,0.42f,1.0f);
                thick_line(bx+9,by+16, bx+17,by+6, 3.2f, 0.16f,0.70f,0.42f,1.0f); }
        text(&g_font,bx+bs+16,base,g_platforms[i].name,g_w-260,sel?g_on[0]:TXT_R,sel?g_on[1]:TXT_G,sel?g_on[2]:TXT_B,1.0f);
        char cnt[32]; snprintf(cnt,sizeof(cnt),"%d games",g_platforms[i].count);
        text(&g_font,g_w-220,base,cnt,200,sel?g_on[0]:DIM_R,sel?g_on[1]:DIM_G,sel?g_on[2]:DIM_B,1.0f);
    }
    footer("Up/Down move   A toggle   B save & back");
    frame_end();
}
static void cpick_input(u64 k){
    if(g_nplat==0){ if(k&HidNpadButton_B) g_cp.active=0; return; }
    if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(g_cp.sel<g_nplat-1) g_cp.sel++; }
    if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(g_cp.sel>0) g_cp.sel--; }
    if(k&HidNpadButton_A){
        char*set=emu_consoles(g_cp.emu);
        const char*slug=g_platforms[g_cp.sel].slug;
        if(!slug[0]){ toast("This library has no slug to assign"); }
        else if(csv_has(set,slug)) csv_remove(set,CONSOLE_CSV,slug);
        else { csv_add(set,CONSOLE_CSV,slug);                       // exclusive: clear it from the other emulators
               for(int e=0;e<nemu();e++) if(e!=g_cp.emu) csv_remove(emu_consoles(e),CONSOLE_CSV,slug); }
        save_config();
    }
    if(k&HidNpadButton_B) g_cp.active=0;
}

// ---- touch hit-tests: return the index a tap lands on, or -1 ----------------
static int topbar_hit(void){
    if(!g_tap || g_tapy<0 || g_tapy>74) return -1;
    float tw[3], total=0; for(int i=0;i<3;i++){ tw[i]=text_w(&g_font,TABS[i])+28; total+=tw[i]+8; }
    float x=g_w-total-16;
    for(int i=0;i<3;i++){ if(g_tapx>=x && g_tapx<x+tw[i]) return i; x+=tw[i]+8; }
    return -1;
}
static int list_row_hit(float top,float rh,int scroll,int count){   // generic vertical list
    if(!g_tap || g_tapy<top || g_tapy>=g_h-48) return -1;
    int idx=scroll+(int)((g_tapy-top)/rh); return (idx>=0 && idx<count)?idx:-1;
}
static int grid_hit(void){
    if(!g_tap) return -1;
    int cols=GRID_COLS; float marginx=40, top=92;
    float cellw=(g_w-2*marginx)/cols, coverw=cellw-20, coverh=coverw*1.35f, cellh=coverh+42;
    int visrows=(int)((g_h-48-top)/cellh); if(visrows<1)visrows=1;
    if(g_tapy<top || g_tapx<marginx || g_tapx>=g_w-marginx) return -1;
    int c=(int)((g_tapx-marginx)/cellw); if(c<0||c>=cols) return -1;
    int rrel=(int)((g_tapy-top)/cellh); if(rrel<0||rrel>=visrows) return -1;
    int v=(g_grid_scroll+rrel)*cols+c; return (v>=0 && v<g_nview)?v:-1;
}
static int detail_hit(void){      // mirrors draw_detail's button grid
    if(!g_tap) return -1;
    float ix0=400, bw=400, gap=14, half=(bw-gap)/2, cx2=ix0+half+gap;
    float r0y=300, r0h=80;
    if(hit(ix0,r0y,half,r0h)) return D_DOWNLOAD;
    if(hit(cx2,r0y,half,r0h)) return D_PLAY;
    float dy=r0y+r0h+gap, dh=60; if(hit(ix0,dy,bw,dh)) return D_DELETE;
#if ROMM_SAVESYNC
    float sh=56, s2y=dy+dh+gap, s3y=s2y+sh+gap;   // mirrors the 2x2 sync grid
    if(hit(ix0,s2y,half,sh)) return D_SAVE_UP;
    if(hit(cx2,s2y,half,sh)) return D_SAVE_DN;
    if(hit(ix0,s3y,half,sh)) return D_STATE_UP;
    if(hit(cx2,s3y,half,sh)) return D_STATE_DN;
#endif
    return -1;
}

// ---- first-run login splash -------------------------------------------------
static int needs_login(void){ return g_host[0]==0 || g_user[0]==0; }
// A branded full-screen frame used between the setup keyboard prompts.
static void splash_frame(const char*line1,const char*line2){
    frame_begin();
    rect(0,0,g_w,g_h, BG_R,BG_G,BG_B,1.0f);
    rect(0,0,g_w,6, g_acc[0],g_acc[1],g_acc[2],1.0f);
    const char*ttl="romM2NX";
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
static void first_login_flow(PadState*pad){
    for(;;){
        char e[160]; if(g_host[0])snprintf(e,sizeof(e),"%s:%s",g_host,g_port); else e[0]=0;
        splash_frame("Welcome. Enter your RomM server address.","for example  192.168.1.100:8080");
        if(!ask("RomM server address, e.g. 192.168.1.100:8080",0,e,sizeof(e)) || !e[0]){
            if(g_host[0]) break; else continue;   // a server address is required to continue
        }
        copy_field(g_host,sizeof(g_host),e); copy_field(g_port,sizeof(g_port),"8080");
        char*c=strchr(g_host,':'); if(c){*c=0; copy_field(g_port,sizeof(g_port),c+1);}
        splash_frame("Checking your server...",NULL);
        if(!test_connection()){
            if(splash_prompt(pad, g_conn_result, "A  re-enter address      B  use it anyway")) continue;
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
    padConfigureInput(1,HidNpadStyleSet_NpadStandard); PadState pad; padInitializeDefault(&pad);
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
    curl_global_init(CURL_GLOBAL_DEFAULT);   // for the HTTPS self-updater

    if(gl_init()<0){ return 1; }
    plInitialize(PlServiceType_User);
    PlFontData fd; bool havefont = R_SUCCEEDED(plGetSharedFontByType(&fd,PlSharedFontType_Standard));
    if(havefont){ bake_font(&g_font,(const unsigned char*)fd.address,26.0f); bake_font(&g_big,(const unsigned char*)fd.address,40.0f);
                  bake_font(&g_small,(const unsigned char*)fd.address,19.0f); }
    else logline("shared font load failed");

    load_config();
    inst_load();   // remembered download locations (rom id -> on-disk path) for reliable install detection
    if(needs_login()) first_login_flow(&pad);   // first boot (or after Clear saved login): guided setup
    if(strcmp(g_seenver,ROMM_VER)!=0){ g_changelog=1; g_cl_first=1; g_cl_scroll=0; }   // first launch of a new version
    Mode lmode=MODE_PLATFORMS; int psel=0, gsel=0, dsel=0, ssel=0, bsel=0, rasel=0, pssel=0, emusel=0, svsel=0;
    if(g_host[0]&&g_user[0]&&load_platforms()>0){ g_tab=0; lmode=MODE_PLATFORMS; }
    else if(g_host[0]&&g_user[0]&&build_offline_library()>0){ g_tab=0; lmode=MODE_LIST; }   // server unreachable: show downloaded games
    else g_tab=2;   // no server/login yet -> start on Settings

    while(appletMainLoop()){
        padUpdate(&pad); u64 k=padGetButtonsDown(&pad);
        if(k&HidNpadButton_Plus){
            if(g_dl.active || g_qcount>0){
                if(now_sec()<g_quit_until){ stop_downloads(); break; }   // second press within the window: stop and quit
                g_quit_until=now_sec()+4.0;
                char m[96];
                if(g_dl.active) snprintf(m,sizeof(m),"Download in progress - press + again to quit");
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
            if(lmode==MODE_DETAIL) lmode=MODE_LIST;
            if(th!=g_tab){ g_tab=th; if(g_tab==1)scan_downloads();
                if(g_tab==0&&g_nplat==0&&g_host[0]&&g_user[0]){ if(load_platforms()>0)lmode=MODE_PLATFORMS; else if(build_offline_library()>0)lmode=MODE_LIST; } }
            g_tap=0;
        } }

        // L/R shoulder buttons switch tabs - works from the detail screen AND the settings
        // sub-menus (which it closes on the way out). Only a true picker (folder/console) or
        // the connection-result screen holds L/R for itself.
        int modal = (g_tab==0 && lmode==MODE_RESULT) || g_fb.active || g_cp.active;
        if(!modal){
            int nt=g_tab;
            if(k&HidNpadButton_R)nt=(g_tab+1)%3; else if(k&HidNpadButton_L)nt=(g_tab+2)%3;
            if(nt!=g_tab){ if(lmode==MODE_DETAIL)lmode=MODE_LIST; g_subscreen=SUB_MAIN; changelog_dismiss(); g_tab=nt;
                if(g_tab==1)scan_downloads();
                if(g_tab==0&&g_nplat==0&&g_host[0]&&g_user[0]){ if(load_platforms()>0)lmode=MODE_PLATFORMS; else if(build_offline_library()>0)lmode=MODE_LIST; }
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
            if(lmode==MODE_PLATFORMS){
                { int th=list_row_hit(84,46,g_plat_scroll,g_nplat); if(th>=0){ psel=th; k|=HidNpadButton_A; g_tap=0; } }
                { int s=consume_drag(46); if(s){ psel-=s; if(psel<0)psel=0; else if(psel>g_nplat-1)psel=g_nplat-1; } }
                if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(psel<g_nplat-1)psel++; }
                if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(psel>0)psel--; }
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
                if(k&HidNpadButton_Y){ g_view^=1; }           // toggle cover grid <-> text list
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
                    load_all_pages(); refresh_installed();
                    int cur=(gsel>=0&&gsel<g_nview)?g_vidx[gsel]:-1;
                    g_filter=(g_filter+1)%3; rebuild_view();
                    gsel=0; for(int v=0;v<g_nview;v++) if(g_vidx[v]==cur){ gsel=v; break; }
                    g_grid_scroll=0; g_grid_px=0; toast(FILTER_NAMES[g_filter]);
                }
                if(k&HidNpadButton_ZR){                        // ZR: cycle sort A-Z -> Z-A -> Installed first
                    load_all_pages(); refresh_installed();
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
                    if(gsel >= g_nview - 8){ if(load_more()>0) refresh_installed(); }
                } else {                                       // cover grid
                    { int th=grid_hit(); if(th>=0){ gsel=th; k|=HidNpadButton_A; g_tap=0; } }
                    { float ch=((g_w-80)/(float)GRID_COLS-20)*1.35f+42; int s=consume_drag(ch); if(s){ gsel-=s*GRID_COLS; } }
                    if(k&(HidNpadButton_Right|HidNpadButton_StickLRight)){ gsel++; }
                    if(k&(HidNpadButton_Left|HidNpadButton_StickLLeft)){ gsel--; }
                    if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(gsel+GRID_COLS<g_nview)gsel+=GRID_COLS; }
                    if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(gsel-GRID_COLS>=0)gsel-=GRID_COLS; }
                    if(gsel >= g_nview - 2*GRID_COLS){ if(load_more()>0) refresh_installed(); }
                }
                if(gsel>g_nview-1)gsel=g_nview-1; if(gsel<0)gsel=0;   // clamp to the (possibly filtered) view
                if((k&HidNpadButton_StickR) && g_nview>0 && gsel>=0 && gsel<g_nview) launch_game(&g_games[g_vidx[gsel]]);  // RS: launch straight away
                if((k&HidNpadButton_A) && g_nview>0){ lmode=MODE_DETAIL;
                    bsel=(gsel>=0&&gsel<g_nview&&g_games[g_vidx[gsel]].installed)?D_PLAY:D_DOWNLOAD; g_detail_open_t=now_sec(); }
                if(k&HidNpadButton_B){ if(g_cur_pid!=-1) lmode=MODE_PLATFORMS; }   // offline flat list (-1) has no systems screen to go back to
                if(g_view) draw_list_text(gsel); else draw_list(gsel);
            } else {  // MODE_DETAIL — navigable buttons: Download / Open in emulator + full-width Delete
                if(gsel<0||gsel>=g_nview){ lmode=MODE_LIST; }   // the view shifted under us (e.g. a filter hid this game)
                else {
                Game*gg=&g_games[g_vidx[gsel]];
                { int th=detail_hit(); if(th>=0){ bsel=th; k|=HidNpadButton_A; g_tap=0; } }
                // grid nav:  [Download|Open]  /  [Delete]  /  [Upload save|Download save]  /  [Upload state|Download state]
                if(k&(HidNpadButton_Left|HidNpadButton_StickLLeft)){
                    if(bsel==D_PLAY)bsel=D_DOWNLOAD;
#if ROMM_SAVESYNC
                    else if(bsel==D_SAVE_DN)bsel=D_SAVE_UP; else if(bsel==D_STATE_DN)bsel=D_STATE_UP;
#endif
                }
                if(k&(HidNpadButton_Right|HidNpadButton_StickLRight)){
                    if(bsel==D_DOWNLOAD)bsel=D_PLAY;
#if ROMM_SAVESYNC
                    else if(bsel==D_SAVE_UP)bsel=D_SAVE_DN; else if(bsel==D_STATE_UP)bsel=D_STATE_DN;
#endif
                }
                if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){
                    if(bsel==D_DELETE)bsel=D_DOWNLOAD;
#if ROMM_SAVESYNC
                    else if(bsel==D_SAVE_UP||bsel==D_SAVE_DN)bsel=D_DELETE;
                    else if(bsel==D_STATE_UP)bsel=D_SAVE_UP; else if(bsel==D_STATE_DN)bsel=D_SAVE_DN;
#endif
                }
                if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){
                    if(bsel==D_DOWNLOAD||bsel==D_PLAY)bsel=D_DELETE;
#if ROMM_SAVESYNC
                    else if(bsel==D_DELETE)bsel=D_SAVE_UP;
                    else if(bsel==D_SAVE_UP)bsel=D_STATE_UP; else if(bsel==D_SAVE_DN)bsel=D_STATE_DN;
#endif
                }
                if(bsel!=D_DELETE) g_del_confirm_until=0;           // leaving Delete cancels the pending confirm
                if(k&HidNpadButton_A){
                    switch(bsel){
                        case D_DOWNLOAD: enqueue_dl(gg);
                            toast(g_dl.active ? "Added to the download queue - see the Downloads tab"
                                              : "Download started - check the Downloads tab for progress"); break;
                        case D_PLAY:     launch_game(gg);       break;
                        case D_DELETE: { char rp[700];
                            if(!game_local_path(gg,rp,sizeof(rp))){ toast("Nothing to delete - not downloaded"); break; }
                            if(now_sec()<g_del_confirm_until){ g_del_confirm_until=0; delete_game(gg); refresh_installed(); rebuild_view();
                                if(gsel>=g_nview)gsel=g_nview-1; if(gsel<0)gsel=0; if(g_nview==0)lmode=MODE_LIST; }
                            else { g_del_confirm_until=now_sec()+4.0; toast("Press Delete again to remove this download"); }
                            break; }
#if ROMM_SAVESYNC
                        case D_SAVE_UP:   upload_asset(gg,0);   break;
                        case D_SAVE_DN:   download_asset(gg,0); break;
                        case D_STATE_UP:  upload_asset(gg,1);   break;
                        case D_STATE_DN:  download_asset(gg,1); break;
#endif
                    } }
                else if(k&HidNpadButton_B){ lmode=MODE_LIST; }
                }
                if(lmode==MODE_DETAIL && gsel>=0 && gsel<g_nview) draw_detail(g_vidx[gsel],bsel);
                else if(g_view)draw_list_text(gsel); else draw_list(gsel);
            }
        } else if(g_tab==1){               // ---------- Downloads ----------
            { int top=(g_dl.active||g_dl.state==2||g_dl.state==3)?200:90;
              int th=list_row_hit((float)top,42,g_dl_scroll,g_ndlf); if(th>=0){ dsel=th; g_tap=0; } }
            { int s=consume_drag(42); if(s){ dsel-=s; if(dsel<0)dsel=0; else if(dsel>g_ndlf-1)dsel=g_ndlf-1; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(dsel<g_ndlf-1)dsel++; g_dlf_confirm_until=0; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(dsel>0)dsel--; g_dlf_confirm_until=0; }
            if(k&HidNpadButton_Y && g_qcount>0){ clear_queue(); toast("Queue cleared"); }   // Y: drop everything still waiting
            if(k&HidNpadButton_Minus && dsel>=0 && dsel<g_ndlf){      // Minus: delete the selected file - TWO presses
                if(now_sec()<g_dlf_confirm_until && g_dlf_confirm_idx==dsel){   // second press within the window: delete
                    g_dlf_confirm_until=0; g_dlf_confirm_idx=-1;
                    char p[256]; snprintf(p,sizeof(p),"%s/%s",g_dl_base,g_dlf[dsel]);
                    if(remove(p)==0){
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
            { int th=list_row_hit(92,46,g_cp_scroll,g_nplat); if(th>=0){ g_cp.sel=th; k|=HidNpadButton_A; g_tap=0; }
              int s=consume_drag(46); if(s){ g_cp.sel-=s; if(g_cp.sel<0)g_cp.sel=0; else if(g_cp.sel>g_nplat-1)g_cp.sel=g_nplat-1; } }
            cpick_input(k);
            if(g_cp.active) draw_cpick();
            else if(g_subscreen==SUB_RA) draw_ra_settings(rasel);
            else if(g_subscreen==SUB_CUST) draw_emu_settings(g_cur_emu,pssel);
            else draw_settings(ssel);
        } else if(g_subscreen==SUB_EMU){   // ---------- Settings > Emulator settings list ----------
            int n=nemu(), rows=n+1;        // emulators + the "Add a new emulator" row
            { int th=list_row_hit(96,64,0,rows); if(th>=0){ emusel=th; k|=HidNpadButton_A; g_tap=0; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(emusel<rows-1)emusel++; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(emusel>0)emusel--; }
            if(emusel>rows-1)emusel=rows-1; if(emusel<0)emusel=0;
            if(k&HidNpadButton_A){
                if(emusel==0){ g_subscreen=SUB_RA; rasel=0; g_ra_scroll=0; g_result[0]=0; }
                else if(emusel<n){ g_cur_emu=emusel; g_subscreen=SUB_CUST; pssel=0; g_result[0]=0; }
                else {   // "Add a new emulator"
                    char nm[32]=""; if(g_ncust>=MAX_CUST){ snprintf(g_result,sizeof(g_result),"Emulator limit reached"); }
                    else if(ask("New emulator name (e.g. Dolphin)",0,nm,sizeof(nm)) && nm[0]){
                        CustEmu*c=&g_cust[g_ncust]; memset(c,0,sizeof(*c)); copy_field(c->name,sizeof(c->name),nm);
                        g_ncust++; g_cur_emu=g_ncust; pssel=0; g_subscreen=SUB_CUST; save_config(); g_result[0]=0; }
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
            if(k&HidNpadButton_A){
                if(rasel==R_NRO){ g_result[0]=0; fb_open(FB_RA_NRO, g_ranro[0]?g_ranro:"sdmc:/switch"); }
                else if(rasel==R_PLAYLIST){ g_result[0]=0; fb_open(FB_RA_PLAYLIST,g_ra_dir); }
#if ROMM_SAVESYNC
                else if(rasel==R_SAVES){ g_result[0]=0; fb_open(FB_RA_SAVES,g_sav_dir); }
                else if(rasel==R_STATES){ g_result[0]=0; fb_open(FB_RA_STATES,g_sta_dir); }
#endif
                else if(rasel==R_CONSOLES){ g_result[0]=0; cpick_open(0); }
                else if(rasel==R_REBUILD){ int ns=rebuild_all_playlists(); snprintf(g_result,sizeof(g_result),"Rebuilt %d playlist(s) - reload playlists in RetroArch",ns); }
#if ROMM_SAVESYNC
                else if(rasel>=NRSET){               // per-associated-console save/state extension
                    int c=(rasel-NRSET)/2, kind=(rasel-NRSET)%2; char slug[64]=""; csv_nth(g_ra_consoles,c,slug,sizeof(slug));
                    if(slug[0]){ char e[16]; ra_console_ext(slug,kind,e,sizeof(e));
                        char prompt[128]; snprintf(prompt,sizeof(prompt),"%s %s extension, e.g. %s",slug,kind?"state":"save",kind?".state":".srm");
                        if(ask(prompt,0,e,sizeof(e))){ ra_console_ext_set(slug,kind,e); save_config(); } } }
#endif
            }
            if(k&HidNpadButton_B){ g_subscreen=SUB_EMU; g_result[0]=0; }
            if(g_subscreen==SUB_RA) draw_ra_settings(rasel); else draw_emu_list(emusel);
        } else if(g_subscreen==SUB_CUST){   // ---------- Settings > one custom emulator ----------
            int e=g_cur_emu;
            { int th=list_row_hit(96,64,0,NPSET); if(th>=0){ pssel=th; k|=HidNpadButton_A; g_tap=0; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(pssel<NPSET-1)pssel++; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(pssel>0)pssel--; }
            if(k&HidNpadButton_A && e>=1 && e<=g_ncust){
                if(pssel==P_NRO){ g_result[0]=0; fb_open(FB_CUST_NRO, emu_nro(e)[0]?emu_nro(e):"sdmc:/switch"); g_fb.emu=e; }
                else if(pssel==P_GAMES){ g_result[0]=0; fb_open(FB_CUST_GAMES, emu_games(e)[0]?emu_games(e):"sdmc:/switch"); g_fb.emu=e; }
#if ROMM_SAVESYNC
                else if(pssel==P_SAVES){ g_result[0]=0; fb_open(FB_CUST_SAVES, emu_sav(e)[0]?emu_sav(e):"sdmc:/switch"); g_fb.emu=e; }
                else if(pssel==P_STATES){ g_result[0]=0; fb_open(FB_CUST_STATES, emu_sta(e)[0]?emu_sta(e):"sdmc:/switch"); g_fb.emu=e; }
#endif
                else if(pssel==P_CONSOLES){ g_result[0]=0; cpick_open(e); }
#if ROMM_SAVESYNC
                else if(pssel==P_IDMODE){ g_cust[e-1].idmode = !g_cust[e-1].idmode; save_config(); g_result[0]=0; }
#endif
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
                if(svsel==SV_SERVER){ char e[160]; if(g_host[0])snprintf(e,sizeof(e),"%s:%s",g_host,g_port); else e[0]=0;
                    if(ask("RomM server, e.g. 192.168.1.100:8080",0,e,sizeof(e))){ copy_field(g_host,sizeof(g_host),e); copy_field(g_port,sizeof(g_port),"8080");
                        char*c=strchr(g_host,':'); if(c){*c=0; copy_field(g_port,sizeof(g_port),c+1);} g_conn_result[0]=0; save_config(); } }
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
                if(ssel==g_nmiss){ if(g_miss_total>0){ queue_missing(); start_next();
                        char m[96]; snprintf(m,sizeof(m),"Queued %d game(s)",g_miss_total); toast(m); } }
                else if(g_nmiss>0){ load_missing_games(g_miss[ssel].pid); g_subscreen=SUB_MISSG; gsel=0; g_missg_scroll=0; g_result[0]=0; }
            }
            if(k&HidNpadButton_Y && ssel<g_nmiss){ queue_missing_pid(g_miss[ssel].pid);
                char m[96]; snprintf(m,sizeof(m),"Queued %s",g_miss[ssel].missing==1?"1 game":"its games"); toast(m); }
            if(k&HidNpadButton_B){ g_subscreen=SUB_MAIN; ssel=S_MISSING; g_result[0]=0; }
            draw_miss(ssel);
        } else if(g_subscreen==SUB_MISSG){ // ---------- Settings > Missing downloads > one system ----------
            int nrows=g_nmg+1;             // per-game rows + the "Queue all" row
            { int th=list_row_hit(96,58,g_missg_scroll,nrows); if(th>=0){ gsel=th; k|=HidNpadButton_A; g_tap=0; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(gsel<nrows-1)gsel++; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(gsel>0)gsel--; }
            if(gsel>nrows-1)gsel=nrows-1; if(gsel<0)gsel=0;
            if(k&HidNpadButton_A){
                if(gsel==g_nmg){ for(int i=0;i<g_nmg;i++) enqueue_q(g_mg[i].id,g_mg[i].name,g_mg[i].slug); start_next();
                        char m[96]; snprintf(m,sizeof(m),"Queued %d game(s)",g_nmg); toast(m); }
                else if(gsel<g_nmg){ enqueue_q(g_mg[gsel].id,g_mg[gsel].name,g_mg[gsel].slug); start_next();
                        char m[96]; snprintf(m,sizeof(m),"Queued %s",g_mg[gsel].name); toast(m); }
            }
            if(k&HidNpadButton_B){ g_subscreen=SUB_MISS; g_result[0]=0; }
            draw_missg(gsel);
        } else {                           // ---------- Settings (main) ----------
            { int th=list_row_hit(96,64,0,NSET); if(th>=0){ ssel=th; k|=HidNpadButton_A; g_tap=0; } }
            if(k&(HidNpadButton_Down|HidNpadButton_StickLDown)){ if(ssel<NSET-1)ssel++; }
            if(k&(HidNpadButton_Up|HidNpadButton_StickLUp)){ if(ssel>0)ssel--; }
            if(ssel==S_THEME){
                if(k&(HidNpadButton_Right|HidNpadButton_StickLRight)){ g_theme=(g_theme+1)%NTHEMES; apply_theme(); save_config(); }
                if(k&(HidNpadButton_Left|HidNpadButton_StickLLeft)){ g_theme=(g_theme+NTHEMES-1)%NTHEMES; apply_theme(); save_config(); }
            }
            if(k&HidNpadButton_A){
                if(ssel==S_SERVERSETUP){ g_subscreen=SUB_SERVER; svsel=0; g_result[0]=0; }
                else if(ssel==S_MISSING){ copy_field(g_result,sizeof(g_result),"Scanning library..."); draw_settings(ssel);
                    scan_missing(); g_subscreen=SUB_MISS; ssel=0; g_miss_scroll=0; g_result[0]=0; }
                else if(ssel==S_THEME){ g_theme=(g_theme+1)%NTHEMES; apply_theme(); save_config(); }
                else if(ssel==S_EMU){ g_subscreen=SUB_EMU; emusel=0; g_result[0]=0; }
                else if(ssel==S_UPDATE){ if(g_upd_state==2) do_update();
                    else { copy_field(g_result,sizeof(g_result),"Checking GitHub for updates..."); draw_settings(ssel); check_update(); } }
                else if(ssel==S_CHANGELOG){ g_changelog=1; g_cl_scroll=0; g_cl_first=0; }
            }
            draw_settings(ssel);
        }

        if(g_launch) break;   // a game asked to launch via RetroArch; exit so hbloader chain-loads it
    }

    if(havefont) plExit();
    eglMakeCurrent(g_dpy,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
    eglDestroyContext(g_dpy,g_ctx); eglDestroySurface(g_dpy,g_surf); eglTerminate(g_dpy);
    socketExit();
    return 0;
}
