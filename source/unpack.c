// SPDX-License-Identifier: GPL-3.0-or-later
// Author: porkchopkiller
#define _GNU_SOURCE
#include "unpack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <unistd.h>
#include <zlib.h>
#define OUT_BUF (1u<<20)

static int in_list(const char*l,const char*x){ char q[24]; if(!x[0]||snprintf(q,sizeof q," %s ",x)>=(int)sizeof q) return 0; for(char*p=q;*p;p++) *p=(char)tolower((unsigned char)*p); return strstr(l,q)!=NULL; }
static const char* ext_of(const char*n){ const char*s=strrchr(n,'/'),*b=strrchr(n,'\\'); if(b&&(!s||b>s)) s=b; const char*d=strrchr(s?s+1:n,'.'); return d&&d[1]?d+1:""; }
// What comes along with a game but isn't one
static int is_extra(const char*name){
    static const char DOC[]=" txt nfo diz url htm html jpg jpeg png gif bmp webp pdf sfv md5 sha1 rtf doc docx lnk xml db ds_store ini website torrent ";
    const char*s=strrchr(name,'/'),*b=strrchr(name,'\\'); if(b&&(!s||b>s)) s=b; s=s?s+1:name; return !s[0]||s[0]=='.'||!strncmp(name,"__MACOSX",8)||in_list(DOC,ext_of(name)); }
static const char GAMES[]=
    " nes fds unf unif sfc smc fig swc bs st n64 z64 v64 ndd gb gbc sgb gba nds dsi srl 3ds cia cci cxi 3dsx vb min pce sgx"
    " md gen smd 32x sms gg sg sc mv 68k iso cso zso dax pbp chd bin img mdf nrg gcm gcz rvz wbfs ciso wia wad tgc elf dol wux wud wua rpx xex xiso"
    " a26 a52 a78 j64 jag lnx ws wsc ngp ngc ngpc npc col int itv vec rom mx1 mx2 cas dsk d64 d81 g64 t64 tap tzx prg crt adf adz hdf ipf stx msa z80 sna szx"
    " nsp xci nsz xcz nup vpk pkg p8 sv sup o2 uze wasm cdi xbe ";
void unp_entry(UnpList*l,int index,const char*name,long long size,int has_crc,uint32_t crc,const char*problem){
    if(is_extra(name)){ l->docs++; return; } if(++l->n>1) return;
    UnpInfo*u=l->u; const char*s=strrchr(name,'/'),*b=strrchr(name,'\\'); if(b&&(!s||b>s)) s=b; snprintf(u->inner,sizeof u->inner,"%s",s?s+1:name); snprintf(u->ext,sizeof u->ext,"%s",ext_of(u->inner));
    u->index=index; u->size=size; u->crc=crc; u->why[0]=0;
    if(problem) snprintf(u->why,sizeof u->why,"%s",problem);
    else if(!in_list(GAMES,ext_of(u->inner))) snprintf(u->why,sizeof u->why,"The file inside (.%.12s) isn't a game file romM2NX knows",ext_of(u->inner)[0]?ext_of(u->inner):"no type");
    else if(size<=0) snprintf(u->why,sizeof u->why,"The file inside is empty");
    else if(!has_crc) snprintf(u->why,sizeof u->why,"It has no checksum, so the result couldn't be checked"); }

int unp_type(const char*path){
    const char*x=ext_of(path); int want=!strcasecmp(x,"zip")?UNP_ZIP:!strcasecmp(x,"7z")?UNP_7Z:!strcasecmp(x,"rar")?UNP_RAR:UNP_NONE; if(!want) return UNP_NONE;
    FILE*f=fopen(path,"rb"); if(!f) return UNP_NONE; unsigned char b[8]={0}; size_t n=fread(b,1,8,f); fclose(f); if(n<8) return UNP_NONE;
    int is=!memcmp(b,"PK\3\4",4)?UNP_ZIP:!memcmp(b,"7z\xBC\xAF\x27\x1C",6)?UNP_7Z:!memcmp(b,"Rar!\x1A\7",6)?UNP_RAR:UNP_NONE; return is; }

// ---- output: buffered, counted and checksummed
static int flush_out(UnpOut*o){ size_t at=0; while(at<o->n){ ssize_t w=write(o->fd,o->buf+at,o->n-at); if(w<=0){ if(w<0&&errno==EINTR) continue; o->err=errno?errno:EIO; return 0; } at+=(size_t)w; } o->n=0; return 1; }
int unp_put(UnpOut*o,const void*p,size_t n){
    if(*o->stop||o->err) return 0; if(o->total+(long long)n>o->limit){ o->err=EFBIG; return 0; }     // more than it promised: not to be trusted
    o->crc=(uint32_t)crc32(o->crc,p,(uInt)n); o->total+=(long long)n; const uint8_t*s=p;
    while(n){ size_t k=OUT_BUF-o->n; if(k>n) k=n; memcpy(o->buf+o->n,s,k); o->n+=k; s+=k; n-=k; if(o->n==OUT_BUF){ if(!flush_out(o)) return 0; *o->done=o->total; } } return 1; }

// ---- Deflate64: what Windows itself uses to zip anything over 2 GB. zlib can't read it. Deflate with a 64 KB window and longer matches.
#define D64_FAST 10
typedef struct { uint16_t fast[1<<D64_FAST], count[16], sym[288]; } D64Huff;      // fast: symbol<<4|length, 0 = longer than D64_FAST
typedef struct { FILE*f; uint64_t left; uint8_t*in; size_t ip,il; uint64_t bits; int nb, bad; } D64;
static void d64_fill(D64*d){ while(d->nb<=56){ if(d->ip==d->il){ size_t k=d->left<(1<<18)?(size_t)d->left:(1<<18); d->ip=0; d->il=k?fread(d->in,1,k,d->f):0; d->left-=d->il; if(!d->il) return; } d->bits|=(uint64_t)d->in[d->ip++]<<d->nb; d->nb+=8; } }
static unsigned d64_get(D64*d,int n){ if(!n) return 0; if(d->nb<n) d64_fill(d); if(d->nb<n){ d->bad=1; return 0; } unsigned v=(unsigned)(d->bits&((1u<<n)-1)); d->bits>>=n; d->nb-=n; return v; }
static int d64_build(D64Huff*h,const uint8_t*len,int n){
    memset(h,0,sizeof*h); int left=1; uint16_t at[16]={0}; for(int i=0;i<n;i++) h->count[len[i]]++; h->count[0]=0; for(int i=1;i<16;i++){ left=(left<<1)-h->count[i]; if(left<0) return 0; } for(int i=1;i<15;i++) at[i+1]=(uint16_t)(at[i]+h->count[i]);
    int code=0,next[16]={0}; for(int i=1;i<16;i++){ code=(code+h->count[i-1])<<1; next[i]=code; }
    for(int i=0;i<n;i++) if(len[i]){ int l=len[i],c=next[l]++; h->sym[at[l]++]=(uint16_t)i; if(l<=D64_FAST){ int r=0; for(int b=0;b<l;b++) r|=((c>>b)&1)<<(l-1-b); for(;r<(1<<D64_FAST);r+=1<<l) h->fast[r]=(uint16_t)(i<<4|l); } } return 1; }
static int d64_sym(D64*d,const D64Huff*h){
    if(d->nb<15) d64_fill(d); int e=h->fast[d->bits&((1<<D64_FAST)-1)]; if(e&&(e&15)<=d->nb){ d->bits>>=e&15; d->nb-=e&15; return e>>4; }
    int code=0,first=0,idx=0; uint64_t b=d->bits; for(int l=1;l<16&&l<=d->nb;l++){ code|=(int)(b&1); b>>=1; int c=h->count[l]; if(code-c<first){ d->bits=b; d->nb-=l; return h->sym[idx+(code-first)]; } idx+=c; first=(first+c)<<1; code<<=1; } d->bad=1; return -1; }
static int inflate64(FILE*f,uint64_t packed,UnpOut*o){
    static const uint16_t LB[29]={3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,3}; static const uint8_t LX[29]={0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,16};
    static const uint8_t ORD[19]={16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    D64 d; memset(&d,0,sizeof d); d.f=f; d.left=packed; d.in=malloc(1<<18); uint8_t*w=malloc(1<<17); D64Huff*L=malloc(sizeof*L),*D=malloc(sizeof*D); size_t p=0; uint64_t all=0; int ok=0,last=0;      // w: two halves of 64 KB, written out whenever one is full
    if(d.in&&w&&L&&D){ ok=1;
        #define OUT64(c) do{ w[p++]=(uint8_t)(c); all++; if(!(p&0xFFFF)){ if(!unp_put(o,w+p-0x10000,0x10000)){ ok=0; goto end; } p&=0x1FFFF; } }while(0)
        while(!last){ last=(int)d64_get(&d,1); int t=(int)d64_get(&d,2); if(d.bad||t==3){ ok=0; break; }
            if(t==0){ d64_get(&d,d.nb&7); unsigned n=d64_get(&d,16),m=d64_get(&d,16); if(d.bad||(n^m)!=0xFFFF){ ok=0; break; } while(n--){ unsigned c=d64_get(&d,8); if(d.bad){ ok=0; goto end; } OUT64(c); } continue; }
            uint8_t len[320]; memset(len,0,sizeof len); int nl=288,nd=32;
            if(t==1){ for(int i=0;i<288;i++) len[i]=i<144?8:i<256?9:i<280?7:8; memset(len+288,5,32); }
            else { nl=(int)d64_get(&d,5)+257; nd=(int)d64_get(&d,5)+1; int nc=(int)d64_get(&d,4)+4; uint8_t cl[19]={0}; for(int i=0;i<nc;i++) cl[ORD[i]]=(uint8_t)d64_get(&d,3); if(d.bad||nl>286||!d64_build(L,cl,19)){ ok=0; break; }
                for(int i=0;i<nl+nd;){ int s=d64_sym(&d,L); if(s<0){ ok=0; goto end; } if(s<16){ len[i++]=(uint8_t)s; continue; } int v=0,r; if(s==16){ if(!i){ ok=0; goto end; } v=len[i-1]; r=3+(int)d64_get(&d,2); } else r=s==17?3+(int)d64_get(&d,3):11+(int)d64_get(&d,7); if(i+r>nl+nd){ ok=0; goto end; } while(r--) len[i++]=(uint8_t)v; } }
            if(!d64_build(L,len,nl)||!d64_build(D,len+nl,nd)){ ok=0; break; }
            for(;;){ int s=d64_sym(&d,L); if(s<0||d.bad){ ok=0; goto end; } if(s<256){ OUT64(s); continue; } if(s==256) break; s-=257; if(s>=29){ ok=0; goto end; } unsigned n=LB[s]+d64_get(&d,LX[s]); int q=d64_sym(&d,D); if(q<0){ ok=0; goto end; }
                uint32_t dist=q<2?(uint32_t)q+1:((2u|(uint32_t)(q&1))<<((q>>1)-1))+1; if(q>=2) dist+=d64_get(&d,(q>>1)-1); if(d.bad||dist>all||dist>0x10000){ ok=0; goto end; }
                while(n--){ uint8_t c=w[(p-dist)&0x1FFFF]; OUT64(c); } } }
        if(ok&&(p&0xFFFF)&&!unp_put(o,w+(p&~(size_t)0xFFFF),p&0xFFFF)) ok=0; }
end: free(d.in); free(w); free(L); free(D); return ok; }

// ---- .zip
static uint32_t r16(const unsigned char*p){ return p[0]|p[1]<<8; } static uint32_t r32(const unsigned char*p){ return r16(p)|r16(p+2)<<16; } static uint64_t r64(const unsigned char*p){ return r32(p)|(uint64_t)r32(p+4)<<32; }
typedef struct { uint64_t cs, us, at; uint32_t crc; int method, flags; } ZipEnt;
// Reads the table of contents. each(): called per entry; NULL = only find entry number `want`.
static int zip_scan(FILE*f,UnpList*l,int want,ZipEnt*out,char*why,int wn){
    if(fseek(f,0,SEEK_END)) return 0; long end=ftell(f); if(end<22) return 0; int tn=end<65557?(int)end:65557; unsigned char*t=malloc((size_t)tn); if(!t) return 0; int e=-1;
    fseek(f,end-tn,SEEK_SET); if(fread(t,1,(size_t)tn,f)==(size_t)tn) for(int i=tn-22;i>=0;i--) if(!memcmp(t+i,"PK\5\6",4)&&i+22+(int)r16(t+i+20)<=tn){ e=i; break; }
    if(e<0){ free(t); snprintf(why,wn,"It is damaged or incomplete"); return 0; }
    uint64_t n=r16(t+e+10), size=r32(t+e+12), off=r32(t+e+16), eo=(uint64_t)(end-tn+e); int disks=(int)r16(t+e+4);
    if((n==0xFFFF||size==0xFFFFFFFFu||off==0xFFFFFFFFu)&&e>=20&&!memcmp(t+e-20,"PK\6\7",4)){ unsigned char z[56]; uint64_t zo=r64(t+e-12); if(!fseek(f,(long)zo,SEEK_SET)&&fread(z,1,56,f)==56&&!memcmp(z,"PK\6\6",4)){ n=r64(z+32); size=r64(z+40); off=r64(z+48); eo=zo; disks=0; } }
    free(t); if(disks){ snprintf(why,wn,"It is one part of a split archive"); return 0; }
    if(size>eo||size>64u<<20||n>200000){ snprintf(why,wn,"It is damaged or incomplete"); return 0; } uint64_t base=eo-size-off; if(eo-size<off) base=0;     // something in front of the zip
    unsigned char*d=malloc(size?size:1); if(!d) return 0; if(fseek(f,(long)(off+base),SEEK_SET)||fread(d,1,size,f)!=size){ free(d); snprintf(why,wn,"It is damaged or incomplete"); return 0; }
    size_t p=0; int ok=1; for(uint64_t i=0;i<n;i++){ if(p+46>size||memcmp(d+p,"PK\1\2",4)){ ok=0; break; } unsigned nl=r16(d+p+28),xl=r16(d+p+30),cl=r16(d+p+32); if(p+46+nl+xl+cl>size){ ok=0; break; }
        ZipEnt z={r32(d+p+20),r32(d+p+24),r32(d+p+42),r32(d+p+16),(int)r16(d+p+10),(int)r16(d+p+8)}; const unsigned char*x=d+p+46+nl,*xe=x+xl;
        while(x+4<=xe){ unsigned id=r16(x),xs=r16(x+2); x+=4; if(x+xs>xe) break; if(id==1){ const unsigned char*q=x,*qe=x+xs; if(z.us==0xFFFFFFFFu&&q+8<=qe){ z.us=r64(q); q+=8; } if(z.cs==0xFFFFFFFFu&&q+8<=qe){ z.cs=r64(q); q+=8; } if(z.at==0xFFFFFFFFu&&q+8<=qe) z.at=r64(q); } x+=xs; }
        z.at+=base; if(out&&(int)i==want){ *out=z; free(d); return 1; }
        if(l&&!(nl&&(d[p+46+nl-1]=='/'||d[p+46+nl-1]=='\\'))){ char nm[512]; int k=nl<511?(int)nl:511; memcpy(nm,d+p+46+(nl-k),(size_t)k); nm[k]=0;
            unp_entry(l,(int)i,nm,(long long)z.us,1,z.crc,z.flags&1?"It is protected with a password":z.method!=0&&z.method!=8&&z.method!=9?"It uses a kind of compression romM2NX can't read":NULL); }
        p+=46+nl+xl+cl; }
    free(d); if(!ok) snprintf(why,wn,"It is damaged or incomplete"); return ok&&!out; }
static int zip_run(const char*path,const UnpInfo*u,UnpOut*o,char*why,int wn){
    FILE*f=fopen(path,"rb"); if(!f){ snprintf(why,wn,"It can't be opened"); return 0; } ZipEnt z; unsigned char h[30],*in=NULL,*ob=NULL; int ok=0; snprintf(why,wn,"It is damaged or incomplete");
    if(zip_scan(f,NULL,u->index,&z,why,wn)&&(long long)z.us==u->size&&!fseek(f,(long)z.at,SEEK_SET)&&fread(h,1,30,f)==30&&!memcmp(h,"PK\3\4",4)&&!fseek(f,(long)(z.at+30+r16(h+26)+r16(h+28)),SEEK_SET)&&(in=malloc(1<<18))&&(ob=malloc(1<<18))){
        uint64_t left=z.cs;
        if(z.method==9) ok=inflate64(f,z.cs,o);
        else if(z.method==0){ ok=1; while(left){ size_t k=left<(1<<18)?(size_t)left:(1<<18); if(fread(in,1,k,f)!=k||!unp_put(o,in,k)){ ok=0; break; } left-=k; } }
        else { z_stream s; memset(&s,0,sizeof s); if(inflateInit2(&s,-15)==Z_OK){ int r=Z_OK; while(r==Z_OK){ if(!s.avail_in&&left){ size_t k=left<(1<<18)?(size_t)left:(1<<18); if(fread(in,1,k,f)!=k) break; left-=k; s.next_in=in; s.avail_in=(uInt)k; }
                s.next_out=ob; s.avail_out=1<<18; r=inflate(&s,Z_NO_FLUSH); if(r!=Z_OK&&r!=Z_STREAM_END) break; if((1u<<18)-s.avail_out&&!unp_put(o,ob,(1u<<18)-s.avail_out)) break; } ok=r==Z_STREAM_END; inflateEnd(&s); } } }
    free(in); free(ob); fclose(f); return ok; }

int unp_look(const char*path,UnpInfo*u){
    memset(u,0,sizeof*u); u->type=unp_type(path); if(!u->type){ unsigned char b[8]={0}; FILE*f=fopen(path,"rb"); if(!f){ snprintf(u->why,sizeof u->why,"It can't be opened (%s)",strerror(errno)); return 0; } size_t n=fread(b,1,8,f); fclose(f);
        snprintf(u->head,sizeof u->head," (%d: %02x %02x %02x %02x %02x %02x)",(int)n,b[0],b[1],b[2],b[3],b[4],b[5]);      // for the log
        snprintf(u->why,sizeof u->why,"It is called .%.8s but the file isn't one. It may be damaged, on the server or here",ext_of(path)); return 0; }
    if(u->type==UNP_RAR){ const char*p=strcasestr(path,".part"); if(p){ p+=5; const char*q=p; while(isdigit((unsigned char)*q)) q++; if(q>p&&!strcasecmp(q,".rar")){ snprintf(u->why,sizeof u->why,"It is one part of a split archive"); return 0; } } }
    UnpList l; memset(&l,0,sizeof l); l.u=u; int ok=0;
    if(u->type==UNP_ZIP){ FILE*f=fopen(path,"rb"); if(f){ ok=zip_scan(f,&l,-1,NULL,u->why,sizeof u->why); fclose(f); } } else ok=u->type==UNP_7Z?unp_7z_look(path,&l):unp_rar_look(path,&l);
    if(!ok){ if(!u->why[0]) snprintf(u->why,sizeof u->why,"It is damaged or incomplete"); return 0; }
    u->files=l.n; if(l.n==0){ snprintf(u->why,sizeof u->why,"There is no game file inside"); return 0; }
    if(l.n>1){ snprintf(u->why,sizeof u->why,"It holds %d files. Only archives with a single game file are unzipped",l.n); return 0; }
    return !u->why[0]; }
int unp_run(const char*path,const UnpInfo*u,int fd,volatile long long*done,volatile int*stop,char*why,int wn){
    UnpOut o; memset(&o,0,sizeof o); o.fd=fd; o.limit=u->size; o.done=done; o.stop=stop; o.buf=malloc(OUT_BUF); *done=0; why[0]=0; if(!o.buf){ snprintf(why,wn,"Not enough memory"); return 0; }
    int ok=u->type==UNP_ZIP?zip_run(path,u,&o,why,wn):u->type==UNP_7Z?unp_7z_run(path,u,&o,why,wn):unp_rar_run(path,u,&o,why,wn);
    if(ok&&!flush_out(&o)) ok=0; if(ok&&fsync(fd)!=0&&errno!=EINVAL&&errno!=ENOSYS&&errno!=EOPNOTSUPP&&errno!=ENOTSUP){ o.err=errno; ok=0; } free(o.buf); *done=o.total;
    if(*stop){ snprintf(why,wn,"Stopped"); return 0; }
    if(o.err){ if(o.err==ENOSPC) snprintf(why,wn,"The SD card is full"); else if(o.err==EFBIG) snprintf(why,wn,o.total>=0xFFFF0000LL-(1<<20)&&u->size>0xFFFFFFFFLL?"The SD card can't hold files over 4 GB (FAT32)":"It is damaged or incomplete"); else snprintf(why,wn,"The SD card couldn't be written to (%s)",strerror(o.err)); return 0; }
    if(ok&&(o.total!=u->size||o.crc!=u->crc)){ snprintf(why,wn,"It is damaged: the game inside doesn't match its checksum"); return 0; }
    if(ok) why[0]=0; else if(!why[0]) snprintf(why,wn,"It is damaged or incomplete"); return ok; }
