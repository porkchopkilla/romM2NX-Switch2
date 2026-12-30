#include "dupes.h"
#include "titles_db.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>

// ---- regions ------------------------------------------------------------------
enum { G_NONE, G_US, G_PAL, G_ASIA, G_WORLD };
typedef struct { const char*name,*alt,*code; int group; } Region;       // code: the one-letter style, "(U)"
static const Region R[]={ {"","","",G_NONE},
    {"USA","US","U",G_US},{"Europe","EU","E",G_PAL},{"Japan","JP","J",G_ASIA},{"UK","United Kingdom","England",G_PAL},{"Germany","DE","G",G_PAL},{"France","FR","F",G_PAL},
    {"Spain","ES","S",G_PAL},{"Italy","IT","I",G_PAL},{"Netherlands","NL","Holland",G_PAL},{"Sweden","SE","SW",G_PAL},{"Australia","AU","A",G_PAL},{"Canada","CA","C",G_US},
    {"Brazil","BR","B",G_US},{"Korea","KR","K",G_ASIA},{"China","CN","CH",G_ASIA},{"Taiwan","TW","T",G_ASIA},{"Russia","RU","R",G_PAL},
    // not offered as a choice, only recognised
    {"World","WORLD","W",G_WORLD},{"Asia","AS","As",G_ASIA},{"Hong Kong","HK","HK",G_ASIA},{"Latin America","Mexico","LATAM",G_US},{"Scandinavia","SCN","Nordic",G_PAL},
    {"Norway","NO","NO",G_PAL},{"Denmark","DK","DK",G_PAL},{"Finland","FN","FI",G_PAL},{"Poland","PL","PL",G_PAL},{"Portugal","PT","PT",G_PAL},{"Greece","GR","GR",G_PAL},
    {"New Zealand","NZ","NZ",G_PAL},{"Austria","AT","AT",G_PAL},{"Belgium","BE","BE",G_PAL} };
#define NR ((int)(sizeof R/sizeof R[0]))
#define NOPT 18
#define R_WORLD 18
#define R_ASIA 19
#define BIT(i) (1u<<(i))
int dup_options(void){ return NOPT; }
const char* dup_code(int o){ return o>0&&o<NOPT?R[o].name:""; }
int dup_option(const char*c){ for(int i=1;i<NOPT;i++) if(!strcasecmp(R[i].name,c)) return i; return 0; }
const char* dup_label(int o){ return o==1?"USA (NTSC)":o==2?"Europe (PAL)":o==3?"Japan (NTSC-J)":o>0&&o<NOPT?R[o].name:"Off"; }

static int region_of(const char*t,int tag){                 // tag: from the file name, where one-letter codes are capitals
    for(int i=1;i<NR;i++){ if(!strcasecmp(t,R[i].name)||!strcmp(t,R[i].alt)) return i; if(tag&&!strcmp(t,R[i].code)) return i; } return 0; }

// ---- titles -------------------------------------------------------------------
static uint64_t h64(const char*s){ uint64_t h=1469598103934665603ull; for(;*s;s++){ h^=(unsigned char)*s; h*=1099511628211ull; } return h; }
static char plain(unsigned c){                              // accented Latin letter -> plain one, 0 = not one
    static const char L1[]="aaaaaaaceeeeiiiidnooooo-ouuuuytsaaaaaaaceeeeiiiidnooooo-ouuuuyty";
    static const char XA[]="aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    if(c>=0xC0&&c<=0xFF){ char r=L1[c-0xC0]; return r=='-'?0:r; } if(c>=0x100&&c<=0x17F) return XA[c-0x100]; return 0; }
// Lower case letters and digits only, no article: "Legend of Zelda, The - Oracle" == "The Legend of Zelda: Oracle".
static void squash2(const char*in,size_t n,char*out,size_t osz,int german){
    char b[300]; if(n>=sizeof b) n=sizeof b-1; memcpy(b,in,n); b[n]=0; char*s=b; while(*s==' ') s++;
    if(!strncasecmp(s,"the ",4)) s+=4;
    size_t o=0; for(const unsigned char*p=(const unsigned char*)s;*p&&o+5<osz;){
        if(*p==','&&(!strncasecmp((const char*)p,", the",5))&&!isalnum(p[5])){ p+=5; continue; }
        if(*p<0x80){ if(isalnum(*p)) out[o++]=(char)tolower(*p); else if(*p=='&'){ memcpy(out+o,"and",3); o+=3; } p++; continue; }
        int len=(*p&0xE0)==0xC0?2:(*p&0xF0)==0xE0?3:(*p&0xF8)==0xF0?4:1; unsigned c=0; for(int i=1;i<len;i++) if((p[i]&0xC0)!=0x80) len=1;
        if(len==2) c=((*p&0x1Fu)<<6)|(p[1]&0x3Fu); char f=c?plain(c):0;
        if(f){ out[o++]=f; if(german){ unsigned l=c|0x20; if(l==0xE4||l==0xF6||l==0xFC) out[o++]='e'; else if(c==0xDF) out[o++]='s'; } } else if(len>2) for(int i=0;i<len;i++) out[o++]=(char)p[i];        // other scripts: keep as they are
        p+=len; }
    out[o]=0; }
static void squash(const char*in,size_t n,char*out,size_t osz){ squash2(in,n,out,osz,0); }
// The built-in list: which titles are one game under different names. Made by tools/make_titles.py.
static int find(const uint32_t*k,const uint16_t*f,int n,uint32_t v){ int a=0,b=n-1; while(a<=b){ int m=(a+b)/2; if(k[m]==v) return f[m]; if(k[m]<v) a=m+1; else b=m-1; } return 0; }
static uint32_t fold(uint64_t h){ return (uint32_t)(h^(h>>32)); }
static int family_of(const char*slug,const char*fs,size_t n,uint64_t title,const char*crc){
    char q[80]; int L=snprintf(q,sizeof q," %s ",slug); if(L<3||L>=(int)sizeof q) return 0; for(char*p=q;*p;p++) *p=(char)tolower((unsigned char)*p);
    for(size_t i=0;i<sizeof TDB/sizeof*TDB;i++) if(strstr(TDB[i].slugs,q)){
        int f=find(TDB[i].tk,TDB[i].tf,TDB[i].nt,fold(title)); if(f) return f;
        char g[320]; squash2(fs,n,g,sizeof g,1); f=find(TDB[i].tk,TDB[i].tf,TDB[i].nt,fold(h64(g))); if(f) return f;       // "Körper" is "Koerper" in the list
        // "Die Simpsons - Das Spiel" is "Simpsons, Die - Das Spiel" in the list
        static const char*A[]={"Der ","Die ","Das ","Le ","La ","Les ","L'","El ","Los ","Las ","Il ","Lo ","Gli ","I ","De ","Het "};
        if(n<280) for(size_t j=0;j<sizeof A/sizeof*A;j++){ size_t w=strlen(A[j]); if(n<=w||strncasecmp(fs,A[j],w)) continue;
            char t[300]; memcpy(t,fs,n); t[n]=0; char*d=strstr(t+w," - "); size_t cut=d?(size_t)(d-t):n; while(cut>w&&fs[cut-1]==' ') cut--;
            char m[320]; int ml=snprintf(m,sizeof m,"%.*s, %.*s%s",(int)(cut-w),fs+w,(int)w,A[j],d?d:""); if(ml<=0||ml>=(int)sizeof m) break;
            for(int e=0;e<2;e++){ squash2(m,(size_t)ml,g,sizeof g,e); f=find(TDB[i].tk,TDB[i].tf,TDB[i].nt,fold(h64(g))); if(f) return f; } }
        if(crc&&strlen(crc)==8&&TDB[i].nc){ char*e; unsigned long v=strtoul(crc,&e,16); if(!*e) return find(TDB[i].ck,TDB[i].cf,TDB[i].nc,(uint32_t)v); }
        return 0; }
    return 0; }
// Is the server's name for it the title in the file name? Allows an extra word or two ("Disney's ..."),
// but not a number: that would be the sequel.
static int same_title(const char*file,const char*name){
    if(!strcmp(file,name)) return 1; const char*a=file,*b=name; if(strlen(a)>strlen(b)){ const char*t=a; a=b; b=t; }
    size_t la=strlen(a),lb=strlen(b); if(la<6||la*10<lb*6) return 0; const char*p=strstr(b,a); if(!p) return 0;
    for(const char*q=b;*q;q++) if((q<p||q>=p+la)&&isdigit((unsigned char)*q)) return 0; return 1; }
static int starts(const char*s,const char*w){ return !strncasecmp(s,w,strlen(w)); }

static void one_tag(DupInfo*d,const char*t,int square){
    if(!*t) return;
    if(square){ if(!strcmp(t,"!")) return; char c=(char)tolower((unsigned char)*t); int nx=(unsigned char)t[1];
        if((c=='b'||c=='o'||c=='h'||c=='p'||c=='f')&&(!nx||isdigit(nx))){ if(c!='f') d->junk=1; return; }     // bad, over, hacked, pirate dumps
        if(starts(t,"T-En")||starts(t,"T+En")) d->english=1; d->tags++; return; }
    int r=region_of(t,1); if(r){ d->regions|=BIT(r); return; }
    if(!strcmp(t,"JU")||!strcmp(t,"UJ")){ d->regions|=BIT(1)|BIT(3); return; } if(!strcmp(t,"UE")||!strcmp(t,"EU")){ d->regions|=BIT(1)|BIT(2); return; } if(!strcmp(t,"JUE")){ d->regions|=BIT(R_WORLD); return; }
    if(isupper((unsigned char)t[0])&&islower((unsigned char)t[1])&&(!t[2]||t[2]=='-'||t[2]=='+')){ if(t[0]=='E'&&t[1]=='n') d->english=1; return; }   // a language: En, Fr, Zh-Hans
    static const char*W[]={"disc ","disk ","cd ","cd","side ","part ","tape "}; for(int i=0;i<7;i++) if(starts(t,W[i])){ const char*v=t+strlen(W[i]); if(isdigit((unsigned char)*v)) d->disc=atoi(v)+(i>3?100*i:0); else if(isalpha((unsigned char)*v)&&!isalpha((unsigned char)v[1])&&i!=3) d->disc=toupper((unsigned char)*v)-'A'+1+(i>3?100*i:0); else continue; return; }
    static const char*J[]={"beta","proto","demo","sample","kiosk","preview","trial","debug","pirate","bad","test program","taikenban","hack","possible proto","alpha"}; for(size_t i=0;i<sizeof J/sizeof*J;i++) if(starts(t,J[i])){ d->junk=1; return; }
    size_t L=strlen(t); if(L>5&&!strcasecmp(t+L-5," demo")){ d->junk=1; return; }
    if(starts(t,"rev ")){ d->rev=isdigit((unsigned char)t[4])?atoi(t+4):toupper((unsigned char)t[4])-'A'+1; return; }
    if((t[0]=='v'||t[0]=='V')&&isdigit((unsigned char)t[1])){ const char*dot=strchr(t,'.'); d->rev=atoi(t+1)*100+(dot?atoi(dot+1):0); return; }
    d->tags++;
}
void dup_parse(DupInfo*d,const char*slug,const char*fs,const char*const*names,int nn,const char*const*regs,int nr,int meta,const char*crc){
    memset(d,0,sizeof*d); d->sys=h64(slug);
    // "0168 - Mario Kart DS (U).nds": release-list numbers are not part of the title
    static const char*HH[]={"nds","ds","gba","psp","3ds","nintendo-ds","nintendo-dsi"}; for(size_t i=0;i<sizeof HH/sizeof*HH;i++) if(!strcasecmp(slug,HH[i])){ int k=0; while(isdigit((unsigned char)fs[k])||fs[k]=='x') k++; if(k==4&&!strncmp(fs+4," - ",3)) fs+=7; break; }
    size_t n=0; while(fs[n]&&!((fs[n]=='('||fs[n]=='[')&&n>0)) n++;
    if(fs[n]){ const char*p=fs+n; while(*p){ if(*p!='('&&*p!='['){ p++; continue; } int sq=*p=='['; char cl=sq?']':')'; const char*e=strchr(p,cl); if(!e) break;
            char g[160]; size_t gl=(size_t)(e-p-1); if(gl>=sizeof g) gl=sizeof g-1; memcpy(g,p+1,gl); g[gl]=0;
            for(char*q=g;q;){ char*c=strchr(q,','); if(c) *c=0; while(*q==' ') q++; char*z=q+strlen(q); while(z>q&&z[-1]==' ') *--z=0; one_tag(d,q,sq); q=c?c+1:NULL; }
            p=e+1; } }
    else { const char*dot=strrchr(fs,'.'); if(dot&&dot!=fs) n=(size_t)(dot-fs); }
    if(!d->regions) for(int i=0;i<nr;i++){ int r=region_of(regs[i],0); if(r) d->regions|=BIT(r); }
    char ft[320]; squash(fs,n,ft,sizeof ft); d->title=ft[0]?h64(ft):0; if(ft[0]) d->family=family_of(slug,fs,n,d->title,crc);
    if(meta>0&&ft[0]){ d->meta=meta; for(int i=0;i<nn&&!d->meta_ok;i++){ char nm[320]; squash(names[i],strlen(names[i]),nm,sizeof nm); if(nm[0]&&(i?!strcmp(ft,nm):same_title(ft,nm))) d->meta_ok=1; } }
}

// ---- choosing -----------------------------------------------------------------
static int region_score(int p,uint32_t m,int english){      // lower is better
    if(m&BIT(p)) return 0; if(m&BIT(R_WORLD)) return 1; int g=R[p].group;
    uint32_t us=BIT(1)|BIT(12),pal=0,asia=0; for(int i=1;i<NR;i++){ if(R[i].group==G_PAL) pal|=BIT(i); if(R[i].group==G_ASIA) asia|=BIT(i); }
    if(g==G_PAL){ if(p!=2&&(m&BIT(2))) return 1; if(m&(BIT(4)|BIT(11))) return p==2||p==4||p==11?2:4; if(p==2&&(m&pal)) return 3; }
    if(g==G_US&&(m&us)) return 1;
    if(g==G_ASIA){ if(m&BIT(R_ASIA)) return 1; if(p!=3&&(m&BIT(3))) return 2; }
    if(m&us) return 5; if(m&(BIT(4)|BIT(11))) return 5; if(m&BIT(2)) return 6; if(english) return 7; if(!m) return 7; return g==G_ASIA&&(m&asia)?4:(m&pal)?8:9; }
static int better(const DupInfo*a,const DupInfo*b,int p){   // is a the one to show rather than b?
    if(a->junk!=b->junk) return a->junk<b->junk; int x=region_score(p,a->regions,a->english),y=region_score(p,b->regions,b->english); if(x!=y) return x<y;
    if(x&&a->english!=b->english) return a->english>b->english; if(a->rev!=b->rev) return a->rev>b->rev; return a->tags<b->tags; }
static const DupInfo*const*S; typedef struct { uint64_t sys; int meta,family,disc,best,first; uint32_t regions; } Grp;
static int by_title(const void*a,const void*b){ int i=*(const int*)a,j=*(const int*)b; const DupInfo*x=S[i],*y=S[j];
    if(x->sys!=y->sys) return x->sys<y->sys?-1:1; if(x->title!=y->title) return x->title<y->title?-1:1; if(x->disc!=y->disc) return x->disc-y->disc; return i-j; }
static int by_meta(const void*a,const void*b){ const Grp*x=a,*y=b; if(x->sys!=y->sys) return x->sys<y->sys?-1:1; if(x->meta!=y->meta) return x->meta<y->meta?-1:1; if(x->disc!=y->disc) return x->disc-y->disc; return x->first-y->first; }
static int by_family(const void*a,const void*b){ const Grp*x=a,*y=b; if(x->sys!=y->sys) return x->sys<y->sys?-1:1; if(x->family!=y->family) return x->family<y->family?-1:1; if(x->disc!=y->disc) return x->disc-y->disc; return x->first-y->first; }
static int join(const Grp*g,int a,int b,const DupInfo*const*it,const uint8_t*pref,uint8_t*hide,int*shown,int*hid){   // g[a..b) are one game: keep the best of them
    int best=g[a].best; for(int k=a+1;k<b;k++) if(better(it[g[k].best],it[best],pref[best])) best=g[k].best;
    for(int k=a;k<b;k++) if(g[k].best!=best){ hide[g[k].best]=1; shown[g[k].best]=best; (*hid)++; } return best; }
int dup_mark(const DupInfo*const*it,const uint8_t*pref,int n,uint8_t*hide,int*shown){
    memset(hide,0,(size_t)n); for(int i=0;i<n;i++) shown[i]=i; int m=0,ng=0,hid=0; int*ix=malloc(((size_t)n+1)*sizeof*ix); Grp*g=malloc(((size_t)n+1)*sizeof*g); if(!ix||!g){ free(ix); free(g); return 0; }
    for(int i=0;i<n;i++) if(pref[i]&&it[i]->title) ix[m++]=i;
    S=it; qsort(ix,(size_t)m,sizeof*ix,by_title);
    // 1) the same title in the file name, whatever the region
    for(int a=0;a<m;){ const DupInfo*x=it[ix[a]]; int b=a,best=ix[a],meta=0,mixed=0,fam=0; uint32_t rg=0;
        for(;b<m;b++){ const DupInfo*y=it[ix[b]]; if(y->sys!=x->sys||y->title!=x->title||y->disc!=x->disc) break; rg|=y->regions?y->regions:BIT(R_WORLD); if(!fam) fam=y->family; if(y->meta_ok){ if(meta&&meta!=y->meta) mixed=1; meta=y->meta; } if(better(y,it[best],pref[ix[b]])) best=ix[b]; }
        for(int k=a;k<b;k++) if(ix[k]!=best){ hide[ix[k]]=1; shown[ix[k]]=best; hid++; }
        g[ng++]=(Grp){x->sys,mixed?0:meta,fam,x->disc,best,ix[a],rg}; a=b; }
    // 2) titles the built-in list knows to be the same game: "Ab durch die Hecke" is "Over the Hedge"
    qsort(g,(size_t)ng,sizeof*g,by_family); int o=0;
    for(int a=0;a<ng;){ int b=a+1; if(g[a].family) while(b<ng&&g[b].sys==g[a].sys&&g[b].family==g[a].family&&g[b].disc==g[a].disc) b++;
        Grp z=g[a]; if(b-a>1){ z.best=join(g,a,b,it,pref,hide,shown,&hid); int mixed=0; for(int k=a+1;k<b;k++){ z.regions|=g[k].regions; if(g[k].meta){ if(z.meta&&z.meta!=g[k].meta) mixed=1; z.meta=g[k].meta; } } if(mixed) z.meta=0; }
        g[o++]=z; a=b; }
    ng=o;
    // 3) another title in another region, when the server says it's the same game and that match can be
    //    trusted. Two titles from one region are two games (Nintendogs), so then nothing is merged.
    qsort(g,(size_t)ng,sizeof*g,by_meta);
    for(int a=0;a<ng;){ int b=a+1; while(b<ng&&g[b].sys==g[a].sys&&g[b].meta==g[a].meta&&g[b].disc==g[a].disc) b++;
        if(g[a].meta&&b-a>1){ uint32_t seen=0; int ok=1; for(int k=a;k<b;k++){ if((seen&g[k].regions)||(g[k].regions&BIT(R_WORLD))) ok=0; seen|=g[k].regions; }
            if(ok) join(g,a,b,it,pref,hide,shown,&hid); }
        a=b; }
    for(int i=0;i<n;i++) while(shown[i]!=shown[shown[i]]) shown[i]=shown[shown[i]];     // to the one the last step chose
    free(ix); free(g); return hid; }
