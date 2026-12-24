// SPDX-License-Identifier: GPL-3.0-or-later
// Author: porkchopkiller
#include "sv_emu.h"
#include "sv_fmt.h"
#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static const char* nn(const char*s){ return s?s:""; }
#define CP(d,s) snprintf(d,sizeof(d),"%s",nn(s))
#define N(a) ((int)(sizeof(a)/sizeof((a)[0])))
static const char* basen(const char*p){ const char*s=strrchr(p,'/'); return s?s+1:p; }
static int ends(const char*s,const char*e){ size_t a=strlen(s),b=strlen(e); return a>=b&&!strcasecmp(s+a-b,e); }
static void dirn(const char*p,char*o,int n){ snprintf(o,n,"%s",p); char*s=strrchr(o,'/'); if(s) *s=0; else o[0]=0; }
static void chop_ext(char*s){ char*d=strrchr(s,'.'); if(d&&d!=s) *d=0; }
static const char* shortp(const char*p){ return strncmp(p,"sdmc:",5)?p:p+5; }

// ------------------------------------------------------------------ RetroArch cores
static const struct { const char*id,*lib; } LIBS[]={ {"fceumm","FCEUmm"},{"mesen","Mesen"},{"nestopia","Nestopia"},{"quicknes","QuickNES"},{"snes9x","Snes9x"},{"snes9x2010","Snes9x 2010"},{"bsnes","bsnes"},
    {"gambatte","Gambatte"},{"gearboy","Gearboy"},{"sameboy","SameBoy"},{"mgba","mGBA"},{"vba_next","VBA Next"},{"genesis_plus_gx","Genesis Plus GX"},{"picodrive","PicoDrive"},{"gearsystem","Gearsystem"},
    {"mednafen_pce_fast","Beetle PCE Fast"},{"mednafen_supergrafx","Beetle SuperGrafx"},{"stella","Stella"},{"prosystem","ProSystem"},{"handy","Handy"},{"pcsx_rearmed","PCSX-ReARMed"},
    {"mupen64plus_next","Mupen64Plus-Next"},{"flycast","Flycast"},{"fbneo","FinalBurn Neo"},{"melonds","melonDS"} };
static const struct { const char*slug,*core; } CORES[]={
    {"nes","fceumm"},{"famicom","fceumm"},{"fds","fceumm"},{"snes","snes9x"},{"sfam","snes9x"},{"satellaview","snes9x"},{"snes-msu1","snes9x"},{"sufami-turbo","snes9x"},
    {"gb","gambatte"},{"gbc","gambatte"},{"sgb","sameboy"},{"gba","mgba"},{"n64","mupen64plus_next"},{"nds","melonds"},{"nintendo-dsi","melonds"},
    {"genesis","genesis_plus_gx"},{"genesis-slash-megadrive","genesis_plus_gx"},{"megadrive","genesis_plus_gx"},{"md","genesis_plus_gx"},{"segacd","genesis_plus_gx"},{"sega-cd","genesis_plus_gx"},
    {"sms","genesis_plus_gx"},{"mastersystem","genesis_plus_gx"},{"gamegear","genesis_plus_gx"},{"gg","genesis_plus_gx"},{"sg1000","genesis_plus_gx"},{"sg-1000","genesis_plus_gx"},{"sega32","picodrive"},{"32x","picodrive"},{"sega-32x","picodrive"},
    {"dc","flycast"},{"dreamcast","flycast"},{"naomi","flycast"},{"naomi2","flycast"},{"atomiswave","flycast"},{"psx","pcsx_rearmed"},{"ps","pcsx_rearmed"},{"ps1","pcsx_rearmed"},
    {"tg16","mednafen_pce_fast"},{"turbografx16--1","mednafen_pce_fast"},{"turbografx-16-slash-pc-engine","mednafen_pce_fast"},{"pcengine","mednafen_pce_fast"},{"pce","mednafen_pce_fast"},{"turbografx-cd","mednafen_pce_fast"},{"turbografx-16-slash-pc-engine-cd","mednafen_pce_fast"},{"supergrafx","mednafen_supergrafx"},{"sgfx","mednafen_supergrafx"},
    {"atari2600","stella"},{"atari7800","prosystem"},{"lynx","handy"},{"atari-lynx","handy"},
    {"arcade","fbneo"},{"neogeo","fbneo"},{"neogeoaes","fbneo"},{"neogeomvs","fbneo"},{"fbneo","fbneo"},{"cps1","fbneo"},{"cps2","fbneo"},{"cps3","fbneo"},{"neo-geo-pocket","fbneo"} };
const char* sv_core_for_slug(const char*s){ for(int i=0;i<N(CORES);i++) if(!strcasecmp(s,CORES[i].slug)) return CORES[i].core; return NULL; }
static const char* lib_of(const char*core){ for(int i=0;i<N(LIBS);i++) if(!strcasecmp(core,LIBS[i].id)) return LIBS[i].lib; return ""; }
static const char* core_of_lib(const char*lib){ for(int i=0;i<N(LIBS);i++) if(!strcasecmp(lib,LIBS[i].lib)) return LIBS[i].id; return NULL; }

// What retroarch.cfg says about saves; index 0 = saves, 1 = states.
typedef struct { char base[2][400]; int sort[2],bycontent[2],incontent[2]; } RaCfg;
static void ra_cfg_file(const char*path,const char*root,RaCfg*c){
    FILE*f=fopen(path,"r"); if(!f) return; char ln[1024];
    static const char*K[2][4]={{"savefile_directory","sort_savefiles_enable","sort_savefiles_by_content_enable","savefiles_in_content_dir"},{"savestate_directory","sort_savestates_enable","sort_savestates_by_content_enable","savestates_in_content_dir"}};
    while(fgets(ln,sizeof ln,f)){ char*e=strchr(ln,'='); if(!e||ln[0]=='#') continue; char*k=ln; while(isspace((unsigned char)*k)) k++; char*t=e; while(t>k&&isspace((unsigned char)t[-1])) t--; *t=0;
        char*v=e+1; while(isspace((unsigned char)*v)) v++; if(*v=='"'){ v++; char*q=strchr(v,'"'); if(q) *q=0; } else { v[strcspn(v,"\r\n")]=0; }
        for(int s=0;s<2;s++){ int on=!strcasecmp(v,"true")||!strcmp(v,"1"); if(!strcmp(k,K[s][1])) c->sort[s]=on; else if(!strcmp(k,K[s][2])) c->bycontent[s]=on; else if(!strcmp(k,K[s][3])) c->incontent[s]=on;
            else if(!strcmp(k,K[s][0])&&v[0]&&strcmp(v,"default")){ if(v[0]==':') snprintf(c->base[s],400,"%s/%s",root,v+1+strspn(v+1,"/\\")); else if(v[0]=='/') snprintf(c->base[s],400,"sdmc:%s",v); else snprintf(c->base[s],400,"%s",v);
                size_t L=strlen(c->base[s]); while(L>6&&c->base[s][L-1]=='/') c->base[s][--L]=0; } } }
    fclose(f);
}
static void ra_setup(SvGame*g){
    char d[300],t[400]; dirn(g->nro,d,sizeof d); g->root[0]=0;
    if(ends(d,"/cores")) *strrchr(d,'/')=0;                                   // pointed at a core .nro
    const char*C[]={d,"sdmc:/retroarch","sdmc:/switch/retroarch","sdmc:/switch/RetroArch-Switch2"};
    for(int i=0;i<N(C)&&!g->root[0];i++){ if(!C[i][0]) continue; snprintf(t,sizeof t,"%s/cores",C[i]); if(sv_isdir(t)) CP(g->root,C[i]); }
    if(!g->root[0]) CP(g->root,"sdmc:/retroarch");
    const char*core=sv_core_for_slug(g->slug); CP(g->core,core); CP(g->lib,core?lib_of(core):""); CP(g->tag,core?core:"retroarch");
    char cdir[256]="",rd[700]; dirn(g->rom,rd,sizeof rd); if(rd[0]) CP(cdir,basen(rd)); else CP(cdir,g->slug);
    RaCfg c; memset(&c,0,sizeof c); c.sort[0]=c.sort[1]=1; snprintf(c.base[0],400,"%s/cores/savefiles",g->root); snprintf(c.base[1],400,"%s/cores/savestates",g->root);
    char p[1200]; snprintf(p,sizeof p,"%s/retroarch.cfg",g->root); ra_cfg_file(p,g->root,&c);
    if(g->lib[0]){ const char*o[3]={g->lib,cdir,g->stem[0]}; for(int i=0;i<3;i++){ snprintf(p,sizeof p,"%s/config/%s/%s.cfg",g->root,g->lib,o[i]); ra_cfg_file(p,g->root,&c); } }   // core, folder and game overrides
    for(int s=0;s<2;s++){ char b[1200]; snprintf(b,sizeof b,"%s",c.incontent[s]&&rd[0]?rd:c.base[s]); size_t L=strlen(b);
        if(c.bycontent[s]&&cdir[0]) L+=snprintf(b+L,sizeof b-L,"/%s",cdir);
        if(c.sort[s]&&g->lib[0]) snprintf(b+L,sizeof b-L,"/%s",g->lib);
        CP(g->dir[s],b); }
    if(!core) snprintf(g->note,sizeof g->note,"No RetroArch core is set for \"%s\", so only existing saves can be found.",g->slug);
}

// ------------------------------------------------------------------ setup
static void add_stem(SvGame*g,const char*s){ if(!s[0]) return; for(int i=0;i<g->nstem;i++) if(!strcasecmp(g->stem[i],s)) return; if(g->nstem<4) CP(g->stem[g->nstem++],s); }
static void sw2_name(const char*s,char*o,int n){ int k=0; for(;*s&&k<80&&k<n-1;s++) o[k++]=(isalnum((unsigned char)*s)&&(unsigned char)*s<128)||*s=='.'||*s=='_'||*s==' '||*s=='-'?*s:'_'; o[k]=0; if(!k) snprintf(o,n,"game"); }
// The first of these that exists, else the last one offered.
static void pick_root(SvGame*g,const char*probe,const char*const*c,int n,const char*dflt){
    char t[800]; g->root[0]=0;
    for(int i=0;i<n&&!g->root[0];i++){ char w[300]; CP(w,c[i]); while(strlen(w)>6){ snprintf(t,sizeof t,"%s/%s",w,probe); if(sv_exists(t)){ CP(g->root,w); break; } char*s=strrchr(w,'/'); if(!s||s<=w+5) break; *s=0; } }   // also try each parent folder
    if(!g->root[0]) CP(g->root,dflt);
}
#define ROMX ".nes.unf.fds.sfc.smc.fig.swc.gb.gbc.gba.sgb.n64.z64.v64.nds.dsi.md.gen.smd.bin.sms.gg.sg.pce.sgx.a26.a78.lnx.32x.cue.iso.chd.cdi.gdi.pbp."
void sv_setup(SvGame*g){
    g->profile=SP_GENERIC; g->tag[0]=g->id[0]=g->note[0]=g->root[0]=g->lib[0]=g->core[0]=g->dir[0][0]=g->dir[1][0]=0; g->nstem=0;
    const char*b=basen(g->nro); char nm[120]; snprintf(nm,sizeof nm,"%s %s",b,g->emu_name); for(char*q=nm;*q;q++) *q=tolower((unsigned char)*q);
    if(g->is_ra||strstr(nm,"retroarch")||strstr(nm,"_libretro")) g->profile=SP_RETROARCH;
    else if(strstr(nm,"sw2snes")) g->profile=SP_SW2SNES; else if(strstr(nm,"sw2nes")) g->profile=SP_SW2NES; else if(strstr(nm,"sw2ps2")) g->profile=SP_SW2PS2;
    else if(strstr(nm,"ppsspp")) g->profile=SP_PPSSPP; else if(strstr(nm,"dolphin")) g->profile=SP_DOLPHIN; else if(strstr(nm,"melonds")) g->profile=SP_MELONDS;
    else if(strstr(nm,"n-launcher")||strstr(nm,"nlauncher")) g->profile=SP_NSWITCH;
    // the names an emulator could have built from this ROM
    const char*src=g->rom[0]?basen(g->rom):g->fsname; char st[256],in[256]="";
    CP(st,src); chop_ext(st); if(g->rom[0]&&ends(g->rom,".zip")&&zip_first_name(g->rom,ROMX,in,sizeof in)) chop_ext(in);
    if(g->profile==SP_MELONDS&&in[0]){ add_stem(g,in); add_stem(g,st); } else { add_stem(g,st); if(in[0]) add_stem(g,in); }
    CP(st,g->fsname); chop_ext(st); add_stem(g,st);
    if(!g->nstem) add_stem(g,"game");
    const char*udirs[]={g->nro,g->user_sav,g->user_sta,g->user_games}; char t[400];
    switch(g->profile){
    case SP_RETROARCH: ra_setup(g); break;
    case SP_SW2NES: case SP_SW2SNES: {
        int n=g->profile==SP_SW2NES; CP(g->tag,n?"sw2nes":"sw2snes"); CP(g->root,n?"sdmc:/switch/sw2nes":"sdmc:/switch/sw2snes"); CP(g->dir[0],g->root); CP(g->dir[1],g->root); break; }
    case SP_SW2PS2:
        CP(g->tag,"sw2ps2"); pick_root(g,"system/pcsx2",udirs,4,"sdmc:/switch/sw2ps2"); snprintf(g->dir[0],400,"%s/system/pcsx2/memcards",g->root); snprintf(g->dir[1],400,"%s/states",g->root);
        if(!(g->rom[0]&&ps2_disc_id(g->rom,g->id,sizeof g->id))) id_from_name(src,1,g->id,sizeof g->id);
        if(!g->id[0]) CP(g->note,g->rom[0]?"Couldn't read this disc's serial, so pick its save from the memory card yourself.":"Download the game first so its disc serial can be read.");
        break;
    case SP_PPSSPP:
        CP(g->tag,"ppsspp"); pick_root(g,"PSP/SAVEDATA",udirs,4,sv_isdir("sdmc:/switch/ppsspp-nx/PSP")||!sv_isdir("sdmc:/PSP/SAVEDATA")?"sdmc:/switch/ppsspp-nx":"sdmc:");
        snprintf(g->dir[0],400,"%s/PSP/SAVEDATA",g->root); snprintf(g->dir[1],400,"%s/PSP/PPSSPP_STATE",g->root);
        if(!(g->rom[0]&&psp_disc_id(g->rom,g->id,sizeof g->id))) id_from_name(src,0,g->id,sizeof g->id);
        if(!g->id[0]) CP(g->note,g->rom[0]?"Couldn't read this game's disc id (use .iso, .cso or .pbp), which PPSSPP names saves by.":"Download the game first so its disc id can be read.");
        break;
    case SP_DOLPHIN: {
        CP(g->tag,"dolphin"); const char*pr[]={"GC","Wii","StateSaves"}; for(int i=0;i<3&&!g->root[0];i++){ pick_root(g,pr[i],udirs,4,""); if(!g->root[0]){ snprintf(t,sizeof t,"sdmc:/switch/dolphin/%s",pr[i]); if(sv_isdir(t)) CP(g->root,"sdmc:/switch/dolphin"); } }
        if(!g->root[0]) CP(g->root,"sdmc:/switch/dolphin");
        if(g->rom[0]) gcwii_disc_id(g->rom,g->id,sizeof g->id);
        int wii=!strcasecmp(g->slug,"wii")||(g->id[0]&&strchr("RSHWXCEFLMNPQ",g->id[0])&&!(!strcasecmp(g->slug,"ngc")||!strcasecmp(g->slug,"gc")||!strcasecmp(g->slug,"gamecube")));
        snprintf(g->dir[1],400,"%s/StateSaves",g->root);
        if(g->id[0]&&wii) snprintf(g->dir[0],400,"%s/Wii/title/00010000/%02x%02x%02x%02x/data",g->root,g->id[0],g->id[1],g->id[2],g->id[3]);
        else if(g->id[0]) snprintf(g->dir[0],400,"%s/GC/%s/Card A",g->root,strchr("EN",g->id[3])?"USA":strchr("JWK",g->id[3])?"JAP":"EUR");
        CP(g->lib,wii?"wii":"gc");
        if(!g->id[0]) CP(g->note,g->rom[0]?"Couldn't read this disc's game id, which Dolphin names saves by.":"Download the game first so its game id can be read.");
        break; }
    case SP_MELONDS: CP(g->tag,"melonds"); if(g->rom[0]) dirn(g->rom,g->dir[0],400); else CP(g->dir[0],g->user_games); CP(g->dir[1],g->dir[0]); break;
    case SP_NSWITCH: CP(g->tag,"switch"); CP(g->note,"Switch and Switch 2 games keep saves inside the console's own storage. romM2NX doesn't touch that."); break;
    default: { int k=0; for(const char*p=g->emu_name;*p&&k<47;p++) if(isalnum((unsigned char)*p)) g->tag[k++]=tolower((unsigned char)*p); g->tag[k]=0; if(!k) CP(g->tag,"other"); CP(g->dir[0],g->user_sav); CP(g->dir[1],g->user_sta);
        if(!g->user_sav[0]||!g->user_sta[0]) snprintf(g->note,sizeof g->note,"romM2NX doesn't know where %.40s keeps its files. Set its save and state folders in Settings.",g->emu_name); }
    }
}

// ------------------------------------------------------------------ scanning
static const char*SAVX[]={".srm",".sav",".rtc",".eep",".sra",".fla",".mpk",".brm",".bkr",".bcr",".mcr",".mcd",".ldci",".dsv",".A1.bin",".A2.bin",".B1.bin",".C1.bin",".D1.bin"};
static const char*ARCX[]={".nv",".fs",".hi",".mem",".eeprom",".nvram"};
static int is_extra(const char*x){ return !strcasecmp(x,".rtc")||!strcasecmp(x,".ldci"); }
// ".state", ".state3", ".state.auto" at the end of a name -> where it starts, else -1
static int state_at(const char*n){ int L=strlen(n),hit=-1; for(int i=0;i+6<=L;i++) if(!strncasecmp(n+i,".state",6)) hit=i; if(hit<0) return -1; const char*r=n+hit+6; if(!*r||!strcasecmp(r,".auto")) return hit; if(!isdigit((unsigned char)*r)) return -1; while(isdigit((unsigned char)*r)) r++; return *r?-1:hit; }
static int sfx_num(const char*n,const char*pre,int digits){ int L=strlen(n),p=L; while(p>0&&isdigit((unsigned char)n[p-1])&&L-p<digits) p--; int k=strlen(pre); if(p==L||p<k||strncasecmp(n+p-k,pre,k)) return -1; return p-k; }   // ".ml3" ".s01"
static SvLocal* push(SvLocal*o,int*n,int max,int kind,const char*path,const SvGame*g){
    for(int i=0;i<*n;i++) if(!strcasecmp(o[i].path,path)&&(g->profile!=SP_SW2PS2||kind==SV_STATE)) return NULL; if(*n>=max) return NULL; SvLocal*l=&o[(*n)++]; memset(l,0,sizeof *l); l->kind=kind; l->files=1; CP(l->path,path); CP(l->tag,g->tag); CP(l->where,shortp(path)); CP(l->upname,basen(path));
    if(kind==SV_SAVE) CP(l->slot,"autosave"); struct stat st; if(stat(path,&st)==0){ l->size=S_ISREG(st.st_mode)?(long)st.st_size:0; l->mtime=(long)st.st_mtime; } return l; }
static int stem_of(const SvGame*g,const char*name){ for(int i=0;i<g->nstem;i++){ size_t L=strlen(g->stem[i]); if(!strncasecmp(name,g->stem[i],L)&&name[L]=='.') return (int)L; } return 0; }
static void state_label(char*o,int n,const char*sfx,int sw2){
    const char*d=sfx+6; if(!strcasecmp(d,".auto")) snprintf(o,n,"Auto state"); else if(!*d) snprintf(o,n,sw2?"State slot 1":"State slot 0"); else if(sw2&&atoi(d)==99) snprintf(o,n,"Quick resume state"); else snprintf(o,n,"State slot %d",atoi(d)); }
static void scan_stem(SvGame*g,const char*dir,int kind,int depth,const char*lib,SvLocal*o,int*n,int max){
    DIR*d=opendir(dir); if(!d) return; struct dirent*e; char p[1000]; int arc=!strcmp(g->core,"fbneo"),na=0; SvLocal*al=NULL;
    while((e=readdir(d))){ const char*nm=e->d_name; if(nm[0]=='.') continue; snprintf(p,sizeof p,"%s/%s",dir,nm);
        int L=stem_of(g,nm);
        if(!L){ if(depth>0&&sv_isdir(p)) scan_stem(g,p,kind,depth-1,core_of_lib(nm)?nm:lib,o,n,max); continue; }
        if(sv_isdir(p)) continue;
        const char*x=nm+L; const char*cid=lib&&lib[0]?core_of_lib(lib):NULL;
        if(kind==SV_STATE){ int at=state_at(nm); if(at!=L) continue; SvLocal*l=push(o,n,max,kind,p,g); if(!l) continue; state_label(l->label,sizeof l->label,x,0); if(cid) CP(l->tag,cid);
            snprintf(l->thumb,sizeof l->thumb,"%s.png",p); if(!sv_exists(l->thumb)) l->thumb[0]=0; snprintf(l->upname,sizeof l->upname,"%.200s [Switch 2]%s",g->stem[0],x); l->current=!strcasecmp(dir,g->dir[1]); }
        else { int ok=0; for(int i=0;i<N(SAVX);i++) if(!strcasecmp(x,SAVX[i])) ok=1;
            if(arc) for(int i=0;i<N(ARCX);i++) if(!strcasecmp(x,ARCX[i])){                                       // arcade: several small files, sent as one zip
                if(!al){ al=push(o,n,max,kind,dir,g); if(al){ CP(al->key,"arcade"); CP(al->label,"Arcade settings and scores"); snprintf(al->upname,sizeof al->upname,"%.240s.zip",g->stem[0]); al->current=!strncasecmp(dir,g->dir[0],strlen(g->dir[0])); al->size=0; al->files=0; if(cid) CP(al->tag,cid); } }
                if(al){ struct stat st; if(stat(p,&st)==0){ al->size+=st.st_size; if(st.st_mtime>al->mtime) al->mtime=st.st_mtime; } al->files=++na; } }
            if(!ok) continue; SvLocal*l=push(o,n,max,kind,p,g); if(!l) continue; if(cid) CP(l->tag,cid); snprintf(l->upname,sizeof l->upname,"%.240s%s",g->stem[0],x);
            if(is_extra(x)){ CP(l->label,"Clock data (rtc)"); snprintf(l->slot,sizeof l->slot,"autosave-rtc"); } else CP(l->label,"Game save"); l->current=!strcasecmp(dir,g->dir[0]); }
        }
    closedir(d);
}
static void tree(ZList*z,const char*dir,const char*pre,int depth,long*size,long*mt,int*files,int*ok){
    DIR*d=opendir(dir); if(!d) return; struct dirent*e; char p[1000],r[320]; while((e=readdir(d))){ if(e->d_name[0]=='.') continue; snprintf(p,sizeof p,"%s/%s",dir,e->d_name); snprintf(r,sizeof r,"%s%s%s",pre,pre[0]?"/":"",e->d_name); struct stat st; if(stat(p,&st)!=0) continue;
        if(S_ISDIR(st.st_mode)){ if(depth>0) tree(z,p,r,depth-1,size,mt,files,ok); continue; } if(ends(p,".rmtmp")) continue; *size+=st.st_size; (*files)++; if(st.st_mtime>*mt) *mt=st.st_mtime;
        if(z){ Buf b; if(sv_read(p,&b,(size_t)256<<20)){ if(!zl_add(z,r,b.d,b.n)) *ok=0; buf_free(&b); } else *ok=0; } }
    closedir(d);
}
// Folders of a PSP game: SAVEDATA/<disc id>...
static int psp_tree(SvGame*g,ZList*z,long*size,long*mt,int*files,int*dirs,int*ok){
    *size=*mt=0; *files=*dirs=0; if(strlen(g->id)<9) return 0; DIR*d=opendir(g->dir[0]); if(!d) return 0; struct dirent*e; char p[1000];
    while((e=readdir(d))) if(!strncasecmp(e->d_name,g->id,strlen(g->id))){ snprintf(p,sizeof p,"%s/%s",g->dir[0],e->d_name); if(!sv_isdir(p)) continue; int f=*files; tree(z,p,e->d_name,3,size,mt,files,ok); if(*files>f) (*dirs)++; }
    closedir(d); return *dirs; }
static int gci_is(const char*p,const char*id){ unsigned char h[6]; FILE*f=fopen(p,"rb"); if(!f) return 0; int r=fread(h,1,6,f)==6&&!memcmp(h,id,6); fclose(f); return r; }
static int gci_tree(SvGame*g,const char*dir,ZList*z,long*size,long*mt,int*files,int*ok){
    *size=*mt=0; *files=0; DIR*d=opendir(dir); if(!d) return 0; struct dirent*e; char p[1000]; while((e=readdir(d))){ if(!ends(e->d_name,".gci")) continue; snprintf(p,sizeof p,"%s/%s",dir,e->d_name); if(!gci_is(p,g->id)) continue; struct stat st; if(stat(p,&st)!=0) continue; *size+=st.st_size; if(st.st_mtime>*mt) *mt=st.st_mtime; (*files)++; if(z){ Buf b; if(sv_read(p,&b,64<<20)){ if(!zl_add(z,e->d_name,b.d,b.n)) *ok=0; buf_free(&b);} else *ok=0; } } closedir(d); return *files; }
static int ps2_mine(const SvGame*g,const char*folder){ return g->id[0]&&strstr(folder,g->id)!=NULL; }
static int cards(const SvGame*g,char out[8][700]){
    int n=0; const char*D[2]={g->dir[0],g->user_sav}; for(int k=0;k<2;k++){ if(!D[k][0]||(k&&!strcasecmp(D[0],D[1]))) continue; DIR*d=opendir(D[k]); if(!d) continue; struct dirent*e; int s=n; while((e=readdir(d))&&n<8) if(ends(e->d_name,".ps2")||ends(e->d_name,".mc2")) snprintf(out[n++],700,"%s/%s",D[k],e->d_name); closedir(d); qsort(out[s],n-s,700,(int(*)(const void*,const void*))strcasecmp); } return n; }
static int lcmp(const void*a,const void*b){ const SvLocal*x=a,*y=b; if(x->kind!=y->kind) return x->kind-y->kind; if(x->current!=y->current) return y->current-x->current; int xr=!strncmp(x->slot,"autosave-",9),yr=!strncmp(y->slot,"autosave-",9); if(xr!=yr) return xr-yr; return strcasecmp(x->path,y->path); }
int sv_scan(SvGame*g,SvLocal*o,int max){
    int n=0; char p[1200]; long sz,mt; int fs,ds,ok=1; DIR*d; struct dirent*e; SvLocal*l;
    switch(g->profile){
    case SP_RETROARCH: {
        char B[2][6][400]; for(int s=0;s<2;s++){ const char*x[6]={g->dir[s],"",s?g->user_sta:g->user_sav,"","",""}; char a[3][400]; snprintf(a[0],400,"%s/cores/%s",g->root,s?"savestates":"savefiles"); snprintf(a[1],400,"%s/%s",g->root,s?"states":"saves"); snprintf(a[2],400,"%s/%s",g->root,s?"savestates":"savefiles"); x[1]=a[0]; x[3]=a[1]; x[4]=a[2];
            char rd[700]; dirn(g->rom,rd,sizeof rd); x[5]=rd; for(int i=0;i<6;i++) CP(B[s][i],x[i]);
            for(int i=0;i<6;i++){ if(!B[s][i][0]) continue; int dup=0; for(int j=1;j<i;j++) if(!strcasecmp(B[s][i],B[s][j])) dup=1; if(!dup) scan_stem(g,B[s][i],s,i==5?0:3,i==0?g->lib:NULL,o,&n,max); } }
        break; }
    case SP_SW2NES: case SP_SW2SNES:
        for(int i=0;i<g->nstem;i++){ char w[96]; sw2_name(g->stem[i],w,sizeof w); size_t L=strlen(w); snprintf(p,sizeof p,"%s/%s.srm",g->root,w);
            if(sv_size(p)>=0&&(l=push(o,&n,max,SV_SAVE,p,g))){ CP(l->label,"Game save"); snprintf(l->upname,sizeof l->upname,"%.240s.srm",g->stem[0]); l->current=i==0; }
            if((d=opendir(g->root))){ while((e=readdir(d))){ const char*nm=e->d_name; if(strncasecmp(nm,w,L)||nm[L]!='.') continue; int at=state_at(nm); if(at<(int)L||at-(int)L>6) continue; snprintf(p,sizeof p,"%s/%s",g->root,nm);
                if((l=push(o,&n,max,SV_STATE,p,g))){ state_label(l->label,sizeof l->label,nm+at,1); if(at>(int)L) snprintf(l->label+strlen(l->label),sizeof l->label-strlen(l->label)," (Nestopia)"); snprintf(l->thumb,sizeof l->thumb,"%s.png",p); if(!sv_exists(l->thumb)) l->thumb[0]=0; snprintf(l->upname,sizeof l->upname,"%.200s [Switch 2]%s",g->stem[0],nm+L); l->current=i==0; } } closedir(d); } }
        break;
    case SP_SW2PS2: {
        char c[8][700]; int nc=cards(g,c),mine=0; Ps2Save s[128];
        for(int pass=0;pass<2;pass++) for(int i=0;i<nc&&(pass==0||!mine);i++){ Ps2Card k; if(!ps2_open(&k,c[i])) continue; int m=ps2_list(&k,s,128); ps2_close(&k); struct stat st; long cm=stat(c[i],&st)==0?(long)st.st_mtime:0; char cn[64]; CP(cn,basen(c[i])); chop_ext(cn);
            if(pass==0){ long b=0; int f=0; const char*t=""; for(int j=0;j<m;j++) if(ps2_mine(g,s[j].name)){ b+=s[j].bytes; f++; if(!t[0]) t=s[j].title; } if(!f) continue; mine++; if((l=push(o,&n,max,SV_SAVE,c[i],g))){ CP(l->key,"*"); snprintf(l->label,sizeof l->label,"%s%s",t[0]?t:"PS2 save",f>1?" (+more)":""); snprintf(l->where,sizeof l->where,"Memory card %s",cn); l->size=b; l->files=f; l->mtime=cm; snprintf(l->upname,sizeof l->upname,"%.240s.ps2",g->stem[0]); l->current=i==0; } }
            else for(int j=0;j<m;j++) if(s[j].files&&(l=push(o,&n,max,SV_SAVE,c[i],g))){ CP(l->key,s[j].name); snprintf(l->label,sizeof l->label,"? %s",s[j].title[0]?s[j].title:s[j].name); snprintf(l->where,sizeof l->where,"%s on %s - not matched to this game",s[j].name,cn); l->size=s[j].bytes; l->mtime=cm; snprintf(l->upname,sizeof l->upname,"%.240s.ps2",g->stem[0]); } }
        if((d=opendir(g->dir[1]))){ while((e=readdir(d))){ const char*nm=e->d_name; int at=state_at(nm); if(at<0) continue; for(int i=0;i<g->nstem;i++){ char w[96]; sw2_name(g->stem[i],w,sizeof w); size_t L=strlen(w); if(strncasecmp(nm,w,L)||nm[L]!='.'||at-(int)L>6) continue; snprintf(p,sizeof p,"%s/%s",g->dir[1],nm); if((l=push(o,&n,max,SV_STATE,p,g))){ state_label(l->label,sizeof l->label,nm+at,1); snprintf(l->thumb,sizeof l->thumb,"%s.png",p); if(!sv_exists(l->thumb)) l->thumb[0]=0; snprintf(l->upname,sizeof l->upname,"%.200s [Switch 2]%s",g->stem[0],nm+L); l->current=1; } break; } } closedir(d); }
        break; }
    case SP_PPSSPP:
        if(psp_tree(g,NULL,&sz,&mt,&fs,&ds,&ok)&&(l=push(o,&n,max,SV_SAVE,g->dir[0],g))){ CP(l->key,g->id); snprintf(l->label,sizeof l->label,ds==1?"Game save":"Game saves (%d)",ds); snprintf(l->where,sizeof l->where,"%s/%s...",shortp(g->dir[0]),g->id); l->size=sz; l->mtime=mt; l->files=ds; snprintf(l->upname,sizeof l->upname,"%.240s.zip",g->stem[0]); l->current=1; }
        if(g->id[0]&&(d=opendir(g->dir[1]))){ size_t L=strlen(g->id); while((e=readdir(d))){ const char*nm=e->d_name; if(strncasecmp(nm,g->id,L)||nm[L]!='_'||!ends(nm,".ppst")||ends(nm,".undo.ppst")) continue; snprintf(p,sizeof p,"%s/%s",g->dir[1],nm); if(!(l=push(o,&n,max,SV_STATE,p,g))) continue; char b[200]; CP(b,nm); chop_ext(b); const char*u=strrchr(b,'_'); snprintf(l->label,sizeof l->label,"State slot %d",u?atoi(u+1)+1:1); snprintf(l->thumb,sizeof l->thumb,"%s/%s.jpg",g->dir[1],b); if(!sv_exists(l->thumb)) l->thumb[0]=0; snprintf(l->upname,sizeof l->upname,"%s [Switch 2].ppst",b); l->current=1; } closedir(d); }
        break;
    case SP_DOLPHIN: if(!g->id[0]) break;
        if(!strcmp(g->lib,"wii")){ sz=mt=0; fs=0; tree(NULL,g->dir[0],"",4,&sz,&mt,&fs,&ok); if(fs&&(l=push(o,&n,max,SV_SAVE,g->dir[0],g))){ CP(l->key,"wii"); CP(l->label,"Wii save"); l->size=sz; l->mtime=mt; l->files=fs; snprintf(l->upname,sizeof l->upname,"%.240s.zip",g->stem[0]); l->current=1; } }
        else { static const char*R[]={"USA","EUR","JAP","JPN"}; for(int i=0;i<4;i++) for(int c=0;c<2;c++){ snprintf(p,sizeof p,"%s/GC/%s/Card %c",g->root,R[i],'A'+c); if(gci_tree(g,p,NULL,&sz,&mt,&fs,&ok)&&(l=push(o,&n,max,SV_SAVE,p,g))){ CP(l->key,"gci"); snprintf(l->label,sizeof l->label,"GameCube save"); l->size=sz; l->mtime=mt; l->files=fs; snprintf(l->upname,sizeof l->upname,"%.240s.zip",g->stem[0]); l->current=!strcasecmp(p,g->dir[0]); } }
            if(!n){ snprintf(p,sizeof p,"%s/GC/MemoryCardA.%s.raw",g->root,strstr(g->dir[0],"/USA/")?"USA":strstr(g->dir[0],"/JAP/")?"JAP":"EUR"); if(sv_exists(p)) CP(g->note,"Dolphin is using one shared memory card file. Set Slot A to \"GCI Folder\" in Dolphin so each game's save can be synced."); } }
        if((d=opendir(g->dir[1]))){ while((e=readdir(d))){ const char*nm=e->d_name; if(strncasecmp(nm,g->id,6)||nm[6]!='.'||sfx_num(nm,".s",2)!=6) continue; snprintf(p,sizeof p,"%s/%s",g->dir[1],nm); if((l=push(o,&n,max,SV_STATE,p,g))){ snprintf(l->label,sizeof l->label,"State slot %d",atoi(nm+8)); snprintf(l->upname,sizeof l->upname,"%s [Switch 2]%s",g->id,nm+6); l->current=1; } } closedir(d); }
        break;
    case SP_MELONDS: { char D[3][400]; CP(D[0],g->dir[0]); CP(D[1],g->user_sav); CP(D[2],g->user_sta); for(int k=0;k<3;k++){ if(!D[k][0]||(k&&!strcasecmp(D[k],D[0]))||(k==2&&!strcasecmp(D[2],D[1]))||!(d=opendir(D[k]))) continue;
            while((e=readdir(d))){ const char*nm=e->d_name; int L=stem_of(g,nm); if(!L) continue; int sv=!strcasecmp(nm+L,".sav"),st=sfx_num(nm,".ml",1)==L; if(!sv&&!st) continue; snprintf(p,sizeof p,"%s/%s",D[k],nm); if(!(l=push(o,&n,max,sv?SV_SAVE:SV_STATE,p,g))) continue; if(sv) CP(l->label,"Game save"); else { snprintf(l->label,sizeof l->label,"State slot %d",atoi(nm+L+3)); snprintf(l->upname,sizeof l->upname,"%.200s [Switch 2]%s",g->stem[0],nm+L); } l->current=!strncasecmp(nm,g->stem[0],strlen(g->stem[0])); } closedir(d); }
        break; }
    case SP_NSWITCH: break;
    default: if(g->user_sav[0]) scan_stem(g,g->user_sav,SV_SAVE,2,NULL,o,&n,max); if(g->user_sta[0]) scan_stem(g,g->user_sta,SV_STATE,2,NULL,o,&n,max);
    }
    qsort(o,n,sizeof *o,lcmp); return n;
}

// ------------------------------------------------------------------ export
void sv_clean_tmp(void){ DIR*d=opendir(SV_TMP); if(!d) return; struct dirent*e; char p[700]; while((e=readdir(d))) if(e->d_name[0]!='.'){ snprintf(p,sizeof p,"%s/%s",SV_TMP,e->d_name); remove(p); } closedir(d); }
static int export_ps2(SvGame*g,const char*card,const char*key,const char*out,char*err,int esz){
    Ps2Card a,b; if(!ps2_open(&a,card)){ snprintf(err,esz,"%s: %s",basen(card),a.err); return 0; } if(!ps2_check(&a)||!ps2_format(&b)){ snprintf(err,esz,"%s: %s",basen(card),a.err); ps2_close(&a); return 0; }
    static Ps2Save s[128]; int m=ps2_list(&a,s,128),k=0,ok=1; for(int i=0;i<m&&ok;i++) if(!strcmp(key,"*")?ps2_mine(g,s[i].name):!strcmp(key,s[i].name)){ ok=ps2_copy(&b,&a,s[i].name); k++; }
    if(!ok) snprintf(err,esz,"%s",b.err); else if(!k){ snprintf(err,esz,"That save is no longer on the card"); ok=0; } else if(!(ok=ps2_check(&b)&&ps2_store(&b,out))) snprintf(err,esz,"Couldn't write the temporary file (SD card full?)");
    ps2_close(&a); ps2_close(&b); return ok; }
int sv_export(SvGame*g,const SvLocal*l,char*out,int osz,char*err,int esz){
    err[0]=0; sv_mkdirs(SV_TMP); char t[400]; snprintf(t,sizeof t,"%s/upload.bin",SV_TMP);
    if(g->profile==SP_SW2PS2&&l->key[0]){ snprintf(out,osz,"%s",t); return export_ps2(g,l->path,l->key,t,err,esz); }
    if(l->key[0]){ ZList z={0}; long s=0,m=0; int f=0,ds=0,ok=1; char hex[16];
        if(!strcmp(l->key,"gci")) gci_tree(g,l->path,&z,&s,&m,&f,&ok);
        else if(!strcmp(l->key,"wii")){ snprintf(hex,sizeof hex,"%02x%02x%02x%02x",g->id[0],g->id[1],g->id[2],g->id[3]); tree(&z,l->path,hex,4,&s,&m,&f,&ok); }
        else if(!strcmp(l->key,"arcade")){ DIR*d=opendir(l->path); struct dirent*e; char p[1000]; while(d&&(e=readdir(d))){ int L=stem_of(g,e->d_name),hit=0; if(L) for(int i=0;i<N(ARCX);i++) if(!strcasecmp(e->d_name+L,ARCX[i])) hit=1; if(!hit) continue; snprintf(p,sizeof p,"%s/%s",l->path,e->d_name); Buf b; if(sv_read(p,&b,64<<20)){ ok=zl_add(&z,e->d_name,b.d,b.n); buf_free(&b); } else ok=0; } if(d) closedir(d); }
        else psp_tree(g,&z,&s,&m,&f,&ds,&ok);
        if(ok&&!z.n){ snprintf(err,esz,"There's nothing there to upload any more"); ok=0; } else if(!ok) snprintf(err,esz,"Couldn't read every file of the save"); else if(!(ok=zip_write(t,&z))) snprintf(err,esz,"Couldn't write the temporary file (SD card full?)");
        zl_free(&z); snprintf(out,osz,"%s",t); return ok; }
    Buf b; if(!sv_read(l->path,&b,(size_t)512<<20)){ snprintf(err,esz,"Couldn't read %s",shortp(l->path)); return 0; } if(!b.n){ buf_free(&b); snprintf(err,esz,"The file is empty"); return 0; }
    if(rzip_kind(b.d,b.n)==1){ Buf u; int ok=rzip_unpack(&b,&u); if(!ok) snprintf(err,esz,"The file is damaged (it won't decompress)"); else if(!(ok=sv_write_safe(t,u.d,u.n))) snprintf(err,esz,"Couldn't write the temporary file (SD card full?)"); buf_free(&u); buf_free(&b); snprintf(out,osz,"%s",t); return ok; }   // other clients and the web player need it plain
    buf_free(&b); snprintf(out,osz,"%s",l->path); return 1;
}

// ------------------------------------------------------------------ restore
// "Game [2026-01-02_03-04-05-678].srm" -> "Game.srm"
static void untag(const char*n,char*o,int sz){ snprintf(o,sz,"%s",n); for(char*p=o;(p=strstr(p," ["));){ static const char*F="dddd-dd-dd_dd-dd-dd"; int i=0; for(;F[i];i++) if(F[i]=='d'?!isdigit((unsigned char)p[2+i]):p[2+i]!=F[i]) break; if(F[i]){ p+=2; continue; } char*q=strchr(p+2,']'); if(!q||q-p>30) break; memmove(p,q+1,strlen(q+1)+1); } }
static const char* ext_of(const char*n){ int a=state_at(n); if(a>=0) return n+a; for(int i=N(SAVX)-5;i<N(SAVX);i++) if(ends(n,SAVX[i])) return n+strlen(n)-strlen(SAVX[i]); const char*d=strrchr(n,'.'); return d&&d!=n?d:""; }
static int foreign(const SvGame*g,const char*tag){ return tag&&tag[0]&&strcasecmp(tag,g->tag)&&!(g->profile==SP_RETROARCH&&!strcasecmp(tag,g->lib)); }
int sv_target(SvGame*g,int kind,const char*name,const char*tag,char*dst,int dsz,char*why,int wsz){
    char n[300]; untag(name,n,sizeof n); const char*x=ext_of(n); why[0]=dst[0]=0; int r=1;
    if(g->profile==SP_NSWITCH){ snprintf(why,wsz,"%s",g->note); return 0; }
    if(!g->dir[kind][0]&&g->profile!=SP_GENERIC){ snprintf(why,wsz,"%s",g->note[0]?g->note:"There's no folder to put it in"); return 0; }
    if(kind==SV_STATE){
        if(foreign(g,tag)){ snprintf(why,wsz,"This state was made by %.30s, not %.30s. It probably won't load.",tag,g->tag); r=2; }
        switch(g->profile){
        case SP_RETROARCH: case SP_GENERIC: case SP_SW2NES: case SP_SW2SNES: case SP_SW2PS2: {
            int a=state_at(n); if(a<0){ snprintf(why,wsz,"%.120s isn't a state this emulator can read",name); return 0; } const char*d=g->profile==SP_GENERIC?g->user_sta:g->dir[1]; if(!d[0]){ snprintf(why,wsz,"%s",g->note); return 0; }
            char s[96],sf[24],tg[8]=""; CP(sf,n+a); if(g->profile==SP_RETROARCH||g->profile==SP_GENERIC){ snprintf(dst,dsz,"%s/%s%s",d,g->stem[0],sf); break; }
            if(!strcasecmp(sf,".state.auto")||!strcasecmp(sf,".state0")||!strcasecmp(sf,".state1")) CP(sf,".state");
            if(g->profile==SP_SW2NES&&a>=4&&!strncasecmp(n+a-4,".nst",4)) CP(tg,".nst");
            sw2_name(g->stem[0],s,sizeof s); snprintf(dst,dsz,"%s/%s%s%s",d,s,tg,sf); break; }
        case SP_PPSSPP: { char b[200]; CP(b,n); char*c=strstr(b," ["); if(c) *c=0; else chop_ext(b); if(!ends(n,".ppst")){ snprintf(why,wsz,"%.120s isn't a PPSSPP state",name); return 0; } if(g->id[0]&&strncasecmp(b,g->id,strlen(g->id))){ snprintf(why,wsz,"This state is for %.20s, but this disc is %s",b,g->id); return 0; } if(!g->id[0]){ snprintf(why,wsz,"%s",g->note); return 0; } snprintf(dst,dsz,"%s/%s.ppst",g->dir[1],b); break; }
        case SP_DOLPHIN: if(!g->id[0]||sfx_num(n,".s",2)<0){ snprintf(why,wsz,g->id[0]?"%.120s isn't a Dolphin state":"Dolphin needs the game's id first%.0s",name); return 0; } snprintf(dst,dsz,"%s/%s%s",g->dir[1],g->id,n+sfx_num(n,".s",2)); break;
        case SP_MELONDS: if(sfx_num(n,".ml",1)<0){ snprintf(why,wsz,"%.120s isn't a melonDS state",name); return 0; } snprintf(dst,dsz,"%s/%s%s",g->dir[1],g->stem[0],n+sfx_num(n,".ml",1)); break; }
        return r;
    }
    SvLocal*l=malloc(64*sizeof *l); int k=l?sv_scan(g,l,64):0; const char*at=NULL;
    switch(g->profile){
    case SP_RETROARCH: case SP_GENERIC: {
        const char*d=g->profile==SP_GENERIC?g->user_sav:g->dir[0]; if(!d[0]){ snprintf(why,wsz,"%s",g->note); r=0; break; } int zip=!strcasecmp(x,".zip"),plain=!strcasecmp(x,".srm")||!strcasecmp(x,".sav")||!strcasecmp(x,".mcr")||!strcasecmp(x,".mcd")||!strcasecmp(x,".dsv")||zip||!x[0];
        if(zip&&!strcmp(g->core,"fbneo")){ for(int i=0;i<k&&!at;i++) if(!strcmp(l[i].key,"arcade")) at=l[i].path; if(at) snprintf(dst,dsz,"%s",at); else snprintf(dst,dsz,"%s/fbneo",d); break; }
        for(int i=0;i<k&&!at;i++) if(l[i].kind==SV_SAVE&&l[i].current&&!l[i].key[0]){ const char*y=ext_of(basen(l[i].path)); if(plain?(!strcasecmp(y,".srm")||!strcasecmp(y,".sav")):!strcasecmp(y,x)) at=l[i].path; }
        if(at) snprintf(dst,dsz,"%s",at); else snprintf(dst,dsz,"%s/%s%s",d,g->stem[0],plain?(!strcmp(g->core,"melonds")?".sav":".srm"):x);
        if(!strcmp(g->core,"mupen64plus_next")&&(!strcasecmp(x,".eep")||!strcasecmp(x,".sra")||!strcasecmp(x,".fla")||!strcasecmp(x,".mpk"))){ snprintf(why,wsz,"This is a separate N64 %s save. RetroArch keeps all of them in one .srm, so it won't pick this up.",x+1); r=2; }
        break; }
    case SP_SW2NES: case SP_SW2SNES: { char s[96]; sw2_name(g->stem[0],s,sizeof s); if(is_extra(x)){ snprintf(why,wsz,"This emulator doesn't use a separate clock file"); r=0; break; } snprintf(dst,dsz,"%s/%s.srm",g->root,s); break; }
    case SP_MELONDS: for(int i=0;i<k&&!at;i++) if(l[i].kind==SV_SAVE&&l[i].current) at=l[i].path; if(at) snprintf(dst,dsz,"%s",at); else snprintf(dst,dsz,"%s/%s.sav",g->dir[0],g->stem[0]); break;
    case SP_SW2PS2: for(int i=0;i<k&&!at;i++) if(!strcmp(l[i].key,"*")) at=l[i].path; if(at) snprintf(dst,dsz,"%s",at); else snprintf(dst,dsz,"%s/Mcd001.ps2",g->dir[0]);
        if(strcasecmp(x,".ps2")&&strcasecmp(x,".mc2")&&strcasecmp(x,".psu")&&strcasecmp(x,".zip")){ snprintf(why,wsz,"%.120s isn't a PS2 memory card or save",name); r=0; } break;
    case SP_PPSSPP: case SP_DOLPHIN: if(!g->id[0]){ snprintf(why,wsz,"%s",g->note); r=0; break; } if(strcasecmp(x,".zip")&&!(g->profile==SP_DOLPHIN&&!strcasecmp(x,".gci"))){ snprintf(why,wsz,"%.120s isn't in a format this emulator's saves use",name); r=0; break; } snprintf(dst,dsz,"%s",g->dir[0]); if(g->profile==SP_DOLPHIN) for(int i=0;i<k;i++) if(!strcmp(l[i].key,"gci")){ snprintf(dst,dsz,"%s",l[i].path); break; } break; }
    free(l); return r;
}
static void stamp(char*o,int n){ time_t t=time(NULL); struct tm m; localtime_r(&t,&m); strftime(o,n,"%Y%m%d-%H%M%S",&m); }
static int ncmp(const void*a,const void*b){ return strcmp((const char*)a,(const char*)b); }
static void prune(const char*dir,int keep){ static char nm[200][300]; int n=0; DIR*d=opendir(dir); if(!d) return; struct dirent*e; while((e=readdir(d))&&n<200) if(isdigit((unsigned char)e->d_name[0])) snprintf(nm[n++],300,"%s",e->d_name); closedir(d); qsort(nm,n,300,ncmp); char p[700]; for(int i=0;i<n-keep;i++){ snprintf(p,sizeof p,"%s/%s",dir,nm[i]); remove(p); } }
// Copies what is about to be replaced to backups/<rom id>/<time>_<s|t>_<name>. Fine if there's nothing there.
int sv_backup_current(SvGame*g,int kind,const char*dst,char*err,int esz){
    char dir[300],ts[32],out[900],src[700]; snprintf(dir,sizeof dir,"%s/%d",SV_BACKUP,g->rom_id); stamp(ts,sizeof ts); SvLocal*l=malloc(64*sizeof *l); int n=l?sv_scan(g,l,64):0,hit=-1,ok=1;
    for(int i=0;i<n&&hit<0;i++) if(l[i].kind==kind&&!strcasecmp(l[i].path,dst)&&strcmp(l[i].key,"*")*(l[i].key[0]&&g->profile==SP_SW2PS2)==0) hit=i;
    if(hit>=0){ SvLocal*k=&l[hit]; snprintf(out,sizeof out,"%s/%s_%c_%s",dir,ts,kind?'t':'s',k->upname); for(int c=2;sv_exists(out)&&c<100;c++) snprintf(out,sizeof out,"%s/%s-%d_%c_%s",dir,ts,c,kind?'t':'s',k->upname); ok=sv_export(g,k,src,sizeof src,err,esz)&&sv_mkdirs(dir)&&sv_copy(src,out); if(ok&&k->thumb[0]){ char t[960]; snprintf(t,sizeof t,"%s/%s_p_%s%s",dir,ts,k->upname,strrchr(k->thumb,'.')); sv_copy(k->thumb,t); } }
    if(ok&&g->profile==SP_SW2PS2&&kind==SV_SAVE&&sv_exists(dst)){ snprintf(dir,sizeof dir,"%s/ps2-cards",SV_BACKUP); snprintf(out,sizeof out,"%s/%s_%s",dir,ts,basen(dst)); ok=sv_mkdirs(dir)&&sv_copy(dst,out); prune(dir,5); }   // the whole shared card as well
    if(ok&&hit>=0){ snprintf(dir,sizeof dir,"%s/%d",SV_BACKUP,g->rom_id); prune(dir,20); } if(!ok&&!err[0]) snprintf(err,esz,"Couldn't make a backup first, so nothing was changed (SD card full?)"); free(l); return ok; }
void sv_thumb_target(SvGame*g,const char*dst,char*o,int n){ o[0]=0; if(g->profile==SP_PPSSPP){ snprintf(o,n,"%s",dst); char*d=strrchr(o,'.'); if(d) snprintf(d,n-(d-o),".jpg"); } else if(g->profile==SP_RETROARCH||g->profile==SP_SW2NES||g->profile==SP_SW2SNES||g->profile==SP_SW2PS2) snprintf(o,n,"%s.png",dst); }
static int write_tree(const ZList*z,const char*base,const char*strip){ char p[1200]; size_t s=strlen(strip); for(int i=0;i<z->n;i++){ const char*nm=z->e[i].name; if(s&&!strncasecmp(nm,strip,s)&&nm[s]=='/') nm+=s+1; snprintf(p,sizeof p,"%s/%s",base,nm); if(!sv_write_safe(p,z->e[i].data.d,z->e[i].data.n)) return 0; } return 1; }
static int restore_ps2(SvGame*g,const char*file,const char*dst,char*msg,int msz){
    Ps2Card t; memset(&t,0,sizeof t); static Ps2Save s[128],o[128]; char was[128][33]; int done=0,ok;
    if(sv_exists(dst)){ if(!ps2_open(&t,dst)){ snprintf(msg,msz,"%s: %s",basen(dst),t.err); return 0; } if(!ps2_check(&t)){ snprintf(msg,msz,"%s: %s. Nothing was changed.",basen(dst),t.err); ps2_close(&t); return 0; } } else if(!ps2_format(&t)) return 0;
    int nb=ps2_list(&t,o,128); for(int i=0;i<nb;i++) ps2_folder_hash(&t,o[i].name,was[i]);
    Buf b={0}; char touched[64][36]; ok=sv_read(file,&b,(size_t)80<<20); t.err[0]=0;
    if(ok&&b.n>28&&!memcmp(b.d,"Sony PS2 Memory Card",20)){ Ps2Card c; if((ok=ps2_open(&c,file)&&ps2_check(&c))){ int m=ps2_list(&c,s,128),mine=0; for(int i=0;i<m;i++) if(ps2_mine(g,s[i].name)) mine++;
            for(int i=0;i<m&&ok&&done<64;i++){ if(!s[i].files) continue; if(mine?!ps2_mine(g,s[i].name):(m>1&&ps2_has(&t,s[i].name))) continue; ok=ps2_copy(&t,&c,s[i].name); snprintf(touched[done++],36,"%s",s[i].name); } }   // an unmatched card with many games never replaces saves you already have
        else snprintf(t.err,sizeof t.err,"the downloaded card is damaged"); ps2_close(&c); }
    else if(ok&&is_zip(file)){ ZList z; if((ok=zip_read(file,&z,(size_t)64<<20))){ for(int i=0;i<z.n&&ok&&done<64;i++){ char f[320]; CP(f,z.e[i].name); char*sl=strchr(f,'/'); if(!sl||strchr(sl+1,'/')) continue; *sl=0; if(strlen(f)>32) continue; int seen=0; for(int j=0;j<done;j++) if(!strcmp(touched[j],f)) seen=1; if(seen) continue; ZList one={0}; for(int j=0;j<z.n;j++){ size_t L=strlen(f); if(!strncmp(z.e[j].name,f,L)&&z.e[j].name[L]=='/') zl_add(&one,z.e[j].name+L+1,z.e[j].data.d,z.e[j].data.n); } ok=ps2_put(&t,f,&one); zl_free(&one); snprintf(touched[done++],36,"%.35s",f); } zl_free(&z); } }
    else if(ok){ char f[40]; ok=ps2_from_psu(&t,&b,f,sizeof f); if(ok) snprintf(touched[done++],36,"%.35s",f); else snprintf(t.err,sizeof t.err,"not a PS2 save"); }
    buf_free(&b); if(ok&&!done){ snprintf(t.err,sizeof t.err,"it holds no save for this game"); ok=0; }
    for(int i=0;i<nb&&ok;i++){ int mine=0; for(int j=0;j<done;j++) if(!strcmp(touched[j],o[i].name)) mine=1; char h[33]; if(!mine&&(!ps2_folder_hash(&t,o[i].name,h)||strcmp(h,was[i]))){ ok=0; snprintf(t.err,sizeof t.err,"safety check failed, another game's save would have changed"); } }
    if(ok) ok=ps2_check(&t)&&ps2_store(&t,dst);
    if(ok) snprintf(msg,msz,"Restored to memory card %s",basen(dst)); else snprintf(msg,msz,"Not restored: %s. Your card is unchanged.",t.err[0]?t.err:"the file couldn't be read");
    ps2_close(&t); return ok; }
int sv_restore(SvGame*g,int kind,const char*name,const char*tag,const char*file,char*msg,int msz){
    char dst[700],why[256]; msg[0]=0; if(!sv_target(g,kind,name,tag,dst,sizeof dst,why,sizeof why)){ snprintf(msg,msz,"%s",why); return 0; } if(sv_size(file)<=0){ snprintf(msg,msz,"The downloaded file is empty"); return 0; }
    // work out and check everything first, so a bad file can't leave things half done
    if(kind==SV_SAVE&&g->profile==SP_SW2PS2) return sv_backup_current(g,kind,dst,msg,msz)&&restore_ps2(g,file,dst,msg,msz);
    int zip=is_zip(file); int folder=kind==SV_SAVE&&(g->profile==SP_PPSSPP||g->profile==SP_DOLPHIN||(zip&&!strcmp(g->core,"fbneo")));
    if(folder&&zip){ ZList z; if(!zip_read(file,&z,(size_t)512<<20)){ snprintf(msg,msz,"The downloaded zip is damaged or unsafe. Nothing was changed."); return 0; } int ok=z.n>0; char strip[16]="";
        if(g->profile==SP_PPSSPP){ for(int i=0;i<z.n;i++) if(strncasecmp(z.e[i].name,g->id,strlen(g->id))||!strchr(z.e[i].name,'/')) ok=0; if(!ok) snprintf(msg,msz,"This save is for a different PSP disc than %s. Nothing was changed.",g->id); }
        else if(g->profile==SP_DOLPHIN&&!strcmp(g->lib,"gc")){ for(int i=0;i<z.n;i++) if(!ends(z.e[i].name,".gci")||z.e[i].data.n<64||memcmp(z.e[i].data.d,g->id,6)) ok=0; else { char b[320]; CP(b,basen(z.e[i].name)); CP(z.e[i].name,b); } if(!ok) snprintf(msg,msz,"This save is for a different GameCube disc than %s. Nothing was changed.",g->id); }
        else if(g->profile==SP_DOLPHIN) snprintf(strip,sizeof strip,"%02x%02x%02x%02x",g->id[0],g->id[1],g->id[2],g->id[3]);
        else for(int i=0;i<z.n;i++) if(!stem_of(g,basen(z.e[i].name))) ok=0;
        if(ok) ok=sv_backup_current(g,kind,dst,msg,msz); if(ok&&!(ok=write_tree(&z,dst,strip))) snprintf(msg,msz,"Writing the save failed (SD card full?). The previous one is in %s/%d",shortp(SV_BACKUP),g->rom_id);
        if(!ok&&!msg[0]) snprintf(msg,msz,"This file doesn't match the game. Nothing was changed."); if(ok) snprintf(msg,msz,"Restored %d file%s to %s",z.n,z.n==1?"":"s",shortp(dst)); zl_free(&z); return ok; }
    if(folder&&g->profile==SP_DOLPHIN){ Buf b; if(!sv_read(file,&b,64<<20)||b.n<64||memcmp(b.d,g->id,6)){ buf_free(&b); snprintf(msg,msz,"This isn't a save for %s. Nothing was changed.",g->id); return 0; } char nm[300],p[1100]; untag(name,nm,sizeof nm); char fn[40]; memcpy(fn,b.d+8,32); fn[32]=0; for(char*q=fn;*q;q++) if(strchr("/\\:*?\"<>|",*q)||(unsigned char)*q<32||(unsigned char)*q>126) *q='_'; snprintf(p,sizeof p,"%s/%.2s-%.4s-%s.gci",dst,g->id+4,g->id,fn[0]?fn:nm); int ok=sv_backup_current(g,kind,dst,msg,msz)&&sv_write_safe(p,b.d,b.n); buf_free(&b); if(ok) snprintf(msg,msz,"Restored to %s",shortp(dst)); else if(!msg[0]) snprintf(msg,msz,"Writing the save failed (SD card full?)"); return ok; }
    Buf b; memset(&b,0,sizeof b);
    if(zip){ ZList z; if(!zip_read(file,&z,(size_t)512<<20)){ snprintf(msg,msz,"The downloaded zip is damaged. Nothing was changed."); return 0; } int pick=-1,c=0; for(int i=0;i<z.n;i++){ const char*x=ext_of(z.e[i].name); if(!is_extra(x)&&!ends(x,".png")&&!ends(x,".json")){ pick=i; c++; } } if(c==1) buf_add(&b,z.e[pick].data.d,z.e[pick].data.n); zl_free(&z); if(c!=1){ snprintf(msg,msz,"This zip holds several files and this emulator needs just one. Nothing was changed."); return 0; } }
    else if(!sv_read(file,&b,(size_t)512<<20)){ snprintf(msg,msz,"Couldn't read the downloaded file"); return 0; }
    if(rzip_kind(b.d,b.n)==1){ Buf u; if(!rzip_unpack(&b,&u)){ buf_free(&b); snprintf(msg,msz,"The downloaded file is damaged. Nothing was changed."); return 0; } buf_free(&b); b=u; }
    if(b.n>122&&!memcmp(b.d+b.n-16,"|-DESMUME SAVE-|",16)) b.n-=122;                    // a DeSmuME .dsv is a plain save with a footer
    int ok=sv_backup_current(g,kind,dst,msg,msz); if(ok&&!(ok=sv_write_safe(dst,b.d,b.n))) snprintf(msg,msz,"Writing the file failed (SD card full?). The previous one is in %s/%d",shortp(SV_BACKUP),g->rom_id);
    buf_free(&b); if(ok) snprintf(msg,msz,"Restored to %s",shortp(dst)); return ok;
}
long sv_file_size(const char*p){ return sv_size(p); }
int sv_copy_file(const char*a,const char*b){ return sv_copy(a,b); }
int sv_hash_file(const char*p,char o[33]){ return sv_content_hash(p,o); }
