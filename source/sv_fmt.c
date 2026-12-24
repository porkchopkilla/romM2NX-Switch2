// SPDX-License-Identifier: GPL-3.0-or-later
// Author: porkchopkiller
#include "sv_fmt.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

static uint32_t le32(const unsigned char*p){ return p[0]|(p[1]<<8)|(p[2]<<16)|((uint32_t)p[3]<<24); }
static uint32_t le16(const unsigned char*p){ return p[0]|(p[1]<<8); }
static void     w32(unsigned char*p,uint32_t v){ p[0]=v; p[1]=v>>8; p[2]=v>>16; p[3]=v>>24; }
static void     w16(unsigned char*p,uint32_t v){ p[0]=v; p[1]=v>>8; }

// ------------------------------------------------------------------ buffers and files
void buf_free(Buf*b){ free(b->d); b->d=NULL; b->n=b->cap=0; }
int buf_add(Buf*b,const void*p,size_t n){
    if(b->n+n>b->cap){ size_t c=b->cap?b->cap:4096; while(c<b->n+n) c*=2;
        unsigned char*d=realloc(b->d,c); if(!d) return 0; b->d=d; b->cap=c; }
    if(n&&p) memcpy(b->d+b->n,p,n);
    b->n+=n; return 1;
}
int sv_exists(const char*p){ struct stat st; return p&&p[0]&&stat(p,&st)==0; }
int sv_isdir(const char*p){ struct stat st; return p&&p[0]&&stat(p,&st)==0&&S_ISDIR(st.st_mode); }
long sv_size(const char*p){ struct stat st; return (stat(p,&st)==0&&S_ISREG(st.st_mode))?(long)st.st_size:-1; }
int sv_mkdirs(const char*path){
    char t[768]; snprintf(t,sizeof t,"%s",path); size_t L=strlen(t); while(L>1&&t[L-1]=='/') t[--L]=0;
    char*s=strstr(t,":/"); s=s?s+2:(t[0]=='/'?t+1:t);
    for(;*s;s++) if(*s=='/'){ *s=0; if(!sv_isdir(t)) mkdir(t,0777); *s='/'; }
    if(!sv_isdir(t)) mkdir(t,0777);
    return sv_isdir(t);
}
int sv_read(const char*path,Buf*out,size_t max){
    memset(out,0,sizeof *out); long sz=sv_size(path); if(sz<0||(size_t)sz>max) return 0;
    FILE*f=fopen(path,"rb"); if(!f) return 0;
    out->d=malloc(sz?sz:1); if(!out->d){ fclose(f); return 0; }
    out->cap=sz?sz:1; out->n=fread(out->d,1,sz,f); fclose(f);
    if(out->n!=(size_t)sz){ buf_free(out); return 0; }
    return 1;
}
static int same_bytes(const char*path,const void*d,size_t n){
    if(sv_size(path)!=(long)n) return 0;
    FILE*f=fopen(path,"rb"); if(!f) return 0;
    size_t cap=1<<20, off=0; unsigned char*b=malloc(cap); int ok=b!=NULL;
    while(ok&&off<n){ size_t r=fread(b,1,cap,f); if(!r||off+r>n||memcmp(b,(const char*)d+off,r)) ok=0; off+=r; }
    free(b); fclose(f); return ok;
}
int sv_write_safe(const char*path,const void*d,size_t n){
    char tmp[800]; snprintf(tmp,sizeof tmp,"%s.rmtmp",path);
    char dir[768]; snprintf(dir,sizeof dir,"%s",path); char*s=strrchr(dir,'/'); if(s){ *s=0; if(!sv_mkdirs(dir)) return 0; }
    FILE*f=fopen(tmp,"wb"); if(!f) return 0;
    int ok=fwrite(d,1,n,f)==n; if(fflush(f)!=0) ok=0; if(fsync(fileno(f))!=0&&errno!=EINVAL&&errno!=ENOSYS) ok=0;
    if(fclose(f)!=0) ok=0;
    if(!ok||!same_bytes(tmp,d,n)){ remove(tmp); return 0; }         // SD full or a bad write: the old file is untouched
    if(sv_exists(path)&&remove(path)!=0){ remove(tmp); return 0; }  // the console's rename() won't replace a file
    if(rename(tmp,path)!=0) return 0;                               // keep the temp file: it holds the only copy
    return 1;
}
int sv_copy(const char*src,const char*dst){ Buf b; if(!sv_read(src,&b,(size_t)1<<30)) return 0; int r=sv_write_safe(dst,b.d,b.n); buf_free(&b); return r; }

// ------------------------------------------------------------------ md5
static void md5_block(uint32_t s[4],const unsigned char*p){
    static const uint32_t K[64]={
    0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
    0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
    0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
    0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
    static const unsigned char R[4][4]={{7,12,17,22},{5,9,14,20},{4,11,16,23},{6,10,15,21}};
    uint32_t w[16],a=s[0],b=s[1],c=s[2],d=s[3]; for(int i=0;i<16;i++) w[i]=le32(p+i*4);
    for(int i=0;i<64;i++){ uint32_t f; int g;
        if(i<16){ f=(b&c)|(~b&d); g=i; } else if(i<32){ f=(d&b)|(~d&c); g=(5*i+1)&15; }
        else if(i<48){ f=b^c^d; g=(3*i+5)&15; } else { f=c^(b|~d); g=(7*i)&15; }
        f+=a+K[i]+w[g]; a=d; d=c; c=b; int r=R[i/16][i&3]; b+=(f<<r)|(f>>(32-r)); }
    s[0]+=a; s[1]+=b; s[2]+=c; s[3]+=d;
}
void md5_hex(const void*dv,size_t n,char out[33]){
    const unsigned char*d=dv; uint32_t s[4]={0x67452301,0xefcdab89,0x98badcfe,0x10325476}; size_t i=0;
    for(;i+64<=n;i+=64) md5_block(s,d+i);
    unsigned char t[128]={0}; size_t r=n-i; if(r) memcpy(t,d+i,r); t[r]=0x80; size_t L=r<56?64:128;
    uint64_t bits=(uint64_t)n*8; for(int k=0;k<8;k++) t[L-8+k]=(unsigned char)(bits>>(8*k));
    md5_block(s,t); if(L==128) md5_block(s,t+64);
    for(int k=0;k<16;k++) sprintf(out+k*2,"%02x",(unsigned)((s[k/4]>>(8*(k&3)))&255));
}
static int zcmp(const void*a,const void*b){ return strcmp(((const ZEnt*)a)->name,((const ZEnt*)b)->name); }
int sv_content_hash(const char*path,char out[33]){
    out[0]=0;
    if(is_zip(path)){                                   // RomM hashes a zip by what's inside, not by its bytes
        ZList z; if(zip_read(path,&z,(size_t)1<<29)){ qsort(z.e,z.n,sizeof(ZEnt),zcmp);
            Buf b={0}; for(int i=0;i<z.n;i++){ char h[33]; md5_hex(z.e[i].data.d,z.e[i].data.n,h);
                if(i) buf_add(&b,"\n",1); buf_add(&b,z.e[i].name,strlen(z.e[i].name)); buf_add(&b,":",1); buf_add(&b,h,32); }
            md5_hex(b.d,b.n,out); buf_free(&b); zl_free(&z); return 1; }
    }
    Buf b; if(!sv_read(path,&b,(size_t)1<<30)) return 0; md5_hex(b.d,b.n,out); buf_free(&b); return 1;
}

// ------------------------------------------------------------------ zip
void zl_free(ZList*z){ for(int i=0;i<z->n;i++) buf_free(&z->e[i].data); free(z->e); memset(z,0,sizeof *z); }
int zl_add(ZList*z,const char*name,const void*d,size_t n){
    if(z->n==z->cap){ int c=z->cap?z->cap*2:16; ZEnt*e=realloc(z->e,c*sizeof(ZEnt)); if(!e) return 0; z->e=e; z->cap=c; }
    ZEnt*e=&z->e[z->n]; memset(e,0,sizeof *e); snprintf(e->name,sizeof e->name,"%s",name);
    if(!buf_add(&e->data,d,n)) return 0; z->n++; return 1;
}
int is_zip(const char*path){ unsigned char m[4]; FILE*f=fopen(path,"rb"); if(!f) return 0; size_t r=fread(m,1,4,f); fclose(f);
    return r==4&&m[0]=='P'&&m[1]=='K'&&((m[2]==3&&m[3]==4)||(m[2]==5&&m[3]==6)); }
int zip_write(const char*path,const ZList*z){
    Buf o={0}, cd={0}; int ok=1;
    for(int i=0;i<z->n&&ok;i++){ const ZEnt*e=&z->e[i]; uLong crc=crc32(0,e->data.d,e->data.n);
        uLong bound=compressBound(e->data.n)+64; unsigned char*c=malloc(bound); if(!c){ ok=0; break; }
        z_stream s={0}; ok=deflateInit2(&s,6,Z_DEFLATED,-15,8,Z_DEFAULT_STRATEGY)==Z_OK;
        s.next_in=e->data.d; s.avail_in=e->data.n; s.next_out=c; s.avail_out=bound;
        if(ok&&deflate(&s,Z_FINISH)!=Z_STREAM_END) ok=0;
        size_t cl=s.total_out; deflateEnd(&s);
        int store=cl>=e->data.n; if(store) cl=e->data.n;
        unsigned char h[46]={0}; uint32_t off=o.n, nl=strlen(e->name);
        w32(h,0x04034b50); w16(h+4,20); w16(h+6,0x0800); w16(h+8,store?0:8); w16(h+10,0); w16(h+12,0x5421);  // fixed 2022-01-01 date
        w32(h+14,crc); w32(h+18,cl); w32(h+22,e->data.n); w16(h+26,nl);
        ok=ok&&buf_add(&o,h,30)&&buf_add(&o,e->name,nl)&&buf_add(&o,store?e->data.d:c,cl); free(c);
        unsigned char g[46]={0}; w32(g,0x02014b50); w16(g+4,20); w16(g+6,20); w16(g+8,0x0800); w16(g+10,store?0:8); w16(g+14,0x5421);
        w32(g+16,crc); w32(g+20,cl); w32(g+24,e->data.n); w16(g+28,nl); w32(g+42,off);
        ok=ok&&buf_add(&cd,g,46)&&buf_add(&cd,e->name,nl); }
    unsigned char t[22]={0}; w32(t,0x06054b50); w16(t+8,z->n); w16(t+10,z->n); w32(t+12,cd.n); w32(t+16,o.n);
    ok=ok&&buf_add(&o,cd.d,cd.n)&&buf_add(&o,t,22)&&sv_write_safe(path,o.d,o.n);
    buf_free(&o); buf_free(&cd); return ok;
}
// Reads the central directory from the end of the file. Returns the entry count or -1.
static int zip_dir(FILE*f,unsigned char**cd,uint32_t*cdn){
    fseek(f,0,SEEK_END); long sz=ftell(f); if(sz<22) return -1;
    long t=sz<65557?sz:65557; unsigned char*b=malloc(t); if(!b) return -1;
    fseek(f,sz-t,SEEK_SET); if(fread(b,1,t,f)!=(size_t)t){ free(b); return -1; }
    long p=-1; for(long i=t-22;i>=0;i--) if(le32(b+i)==0x06054b50){ p=i; break; }
    if(p<0){ free(b); return -1; }
    int n=le16(b+p+10); uint32_t len=le32(b+p+12), off=le32(b+p+16); free(b);
    if((uint64_t)off+len>(uint64_t)sz) return -1;
    *cd=malloc(len?len:1); *cdn=len; if(!*cd) return -1;
    fseek(f,off,SEEK_SET); if(fread(*cd,1,len,f)!=len){ free(*cd); return -1; }
    return n;
}
static int safe_name(const char*n){
    if(!n[0]||n[0]=='/'||strchr(n,'\\')||strchr(n,':')) return 0;
    for(const char*p=n;*p;){ const char*e=strchr(p,'/'); size_t l=e?(size_t)(e-p):strlen(p);
        if((l==2&&p[0]=='.'&&p[1]=='.')||(l==1&&p[0]=='.')||(l==0&&e)) return 0; if(!e) break; p=e+1; }
    return 1;
}
int zip_read(const char*path,ZList*z,size_t max_total){
    memset(z,0,sizeof *z); FILE*f=fopen(path,"rb"); if(!f) return 0;
    unsigned char*cd; uint32_t cdn; int n=zip_dir(f,&cd,&cdn); if(n<0){ fclose(f); return 0; }
    size_t total=0; int ok=1; uint32_t p=0;
    for(int i=0;i<n&&ok;i++){ if(p+46>cdn||le32(cd+p)!=0x02014b50){ ok=0; break; }
        uint32_t m=le16(cd+p+10),crc=le32(cd+p+16),cl=le32(cd+p+20),ul=le32(cd+p+24),nl=le16(cd+p+28),xl=le16(cd+p+30),kl=le16(cd+p+32),off=le32(cd+p+42);
        char nm[320]; if(p+46+nl>cdn||nl>=sizeof nm){ ok=0; break; } memcpy(nm,cd+p+46,nl); nm[nl]=0; p+=46+nl+xl+kl;
        if(nl&&nm[nl-1]=='/') continue;
        if(!safe_name(nm)||(total+=ul)>max_total||(m!=0&&m!=8)){ ok=0; break; }
        unsigned char h[30]; fseek(f,off,SEEK_SET); if(fread(h,1,30,f)!=30||le32(h)!=0x04034b50){ ok=0; break; }
        fseek(f,off+30+le16(h+26)+le16(h+28),SEEK_SET);
        unsigned char*c=malloc(cl?cl:1),*u=malloc(ul?ul:1); ok=c&&u&&fread(c,1,cl,f)==cl;
        if(ok&&m==8){ z_stream s={0}; ok=inflateInit2(&s,-15)==Z_OK; s.next_in=c; s.avail_in=cl; s.next_out=u; s.avail_out=ul;
            if(ok){ int r=inflate(&s,Z_FINISH); ok=(r==Z_STREAM_END||(ul==0&&r==Z_BUF_ERROR))&&s.total_out==ul; } inflateEnd(&s); }
        else if(ok){ ok=cl==ul; if(ok) memcpy(u,c,ul); }
        if(ok&&crc32(0,u,ul)!=crc) ok=0;
        if(ok) ok=zl_add(z,nm,u,ul);
        free(c); free(u); }
    free(cd); fclose(f); if(!ok) zl_free(z); return ok;
}
int zip_first_name(const char*path,const char*exts,char*out,int osz){
    FILE*f=fopen(path,"rb"); if(!f) return 0; unsigned char*cd; uint32_t cdn; int n=zip_dir(f,&cd,&cdn); fclose(f); if(n<0) return 0;
    uint32_t p=0; int hit=0;
    for(int i=0;i<n&&!hit&&p+46<=cdn;i++){ uint32_t nl=le16(cd+p+28); char nm[320]; if(p+46+nl>cdn) break;
        uint32_t c=nl<sizeof nm?nl:sizeof nm-1; memcpy(nm,cd+p+46,c); nm[c]=0; p+=46+nl+le16(cd+p+30)+le16(cd+p+32);
        const char*b=strrchr(nm,'/'); b=b?b+1:nm; const char*d=strrchr(b,'.'); if(!d||!d[1]) continue;
        char e[24]; snprintf(e,sizeof e,"%s.",d); for(char*q=e;*q;q++) *q=tolower((unsigned char)*q);
        if(strstr(exts,e)){ snprintf(out,osz,"%s",b); hit=1; } }
    free(cd); return hit;
}

// ------------------------------------------------------------------ RZIP
int rzip_kind(const unsigned char*d,size_t n){ if(n<20||memcmp(d,"#RZIPv",6)||d[7]!='#') return 0; return d[6]==1?1:2; }
int rzip_unpack(const Buf*in,Buf*out){
    memset(out,0,sizeof *out); if(rzip_kind(in->d,in->n)!=1) return 0;
    uint32_t chunk=le32(in->d+8); uint64_t total=le32(in->d+12)|((uint64_t)le32(in->d+16)<<32);
    if(!chunk||chunk>64u<<20||total>(1ull<<30)) return 0;
    out->d=malloc(total?total:1); if(!out->d) return 0; out->cap=total;
    size_t p=20; while(out->n<total){ if(p+4>in->n) break; uint32_t c=le32(in->d+p); p+=4; if(!c||p+c>in->n) break;
        uLongf u=total-out->n; if(uncompress(out->d+out->n,&u,in->d+p,c)!=Z_OK) break; out->n+=u; p+=c; }
    if(out->n!=total){ buf_free(out); return 0; } return 1;
}

// ------------------------------------------------------------------ disc images
// A reader that presents 2048-byte sectors from a plain .iso, a .cso, or a raw 2352-byte .bin.
typedef struct { FILE*f; int kind; uint64_t base,size; uint32_t block; int shift; int raw_hdr; } Disc;
static int rd_at(FILE*f,uint64_t off,void*b,size_t n){ return fseeko(f,(off_t)off,SEEK_SET)==0&&fread(b,1,n,f)==n; }
static int disc_open(Disc*d,const char*path){
    memset(d,0,sizeof *d); d->f=fopen(path,"rb"); if(!d->f) return 0; unsigned char h[32];
    if(!rd_at(d->f,0,h,32)){ fclose(d->f); return 0; }
    if(!memcmp(h,"CISO",4)&&le32(h+16)>=2048&&le32(h+16)<=65536){ d->kind=1; d->size=le32(h+8)|((uint64_t)le32(h+12)<<32); d->block=le32(h+16); d->shift=h[21]; return 1; }
    static const unsigned char sync[12]={0,255,255,255,255,255,255,255,255,255,255,0};
    if(!memcmp(h,sync,12)){ d->kind=2; d->raw_hdr=h[15]==2?24:16; return 1; }
    return 1;
}
static int disc_sector(Disc*d,uint32_t lba,unsigned char*out){
    if(d->kind==0) return rd_at(d->f,(uint64_t)lba*2048,out,2048);
    if(d->kind==2) return rd_at(d->f,(uint64_t)lba*2352+d->raw_hdr,out,2048);
    uint64_t pos=(uint64_t)lba*2048; if(pos+2048>d->size) return 0; uint32_t bi=pos/d->block; unsigned char ix[8];
    if(!rd_at(d->f,24+(uint64_t)bi*4,ix,8)) return 0;
    uint32_t a=le32(ix),b=le32(ix+4); uint64_t o=(uint64_t)(a&0x7fffffff)<<d->shift,e=(uint64_t)(b&0x7fffffff)<<d->shift;
    if(e<=o||e-o>d->block*2u) return 0; size_t cl=e-o; unsigned char*c=malloc(cl),*u=malloc(d->block); int ok=c&&u&&rd_at(d->f,o,c,cl);
    if(ok){ if(a&0x80000000u){ ok=cl>=d->block; if(ok) memcpy(u,c,d->block); }
        else { z_stream s={0}; ok=inflateInit2(&s,-15)==Z_OK; s.next_in=c; s.avail_in=cl; s.next_out=u; s.avail_out=d->block; if(ok){ inflate(&s,Z_FINISH); ok=s.total_out==d->block; } inflateEnd(&s); }
        if(ok) memcpy(out,u+pos%d->block,2048); }
    free(c); free(u); return ok;
}
static int disc_find(Disc*d,uint32_t lba,uint32_t size,const char*name,uint32_t*ol,uint32_t*os){
    unsigned char s[2048]; size_t nl=strlen(name); if(size>4u<<20) return 0;
    for(uint32_t k=0;k<(size+2047)/2048;k++){ if(!disc_sector(d,lba+k,s)) return 0;
        for(uint32_t p=0;p+33<2048;){ unsigned rl=s[p]; if(!rl) break; unsigned fl=s[p+32]; if(p+rl>2048||p+33+fl>2048) break; const char*fn=(char*)s+p+33;
            if(fl>=nl&&!strncasecmp(fn,name,nl)&&(fl==nl||fn[nl]==';')){ *ol=le32(s+p+2); *os=le32(s+p+10); return 1; } p+=rl; } }
    return 0;
}
static int disc_file(const char*path,const char*folder,const char*file,Buf*out){
    memset(out,0,sizeof *out); Disc d; if(!disc_open(&d,path)) return 0; unsigned char s[2048]; int ok=0; uint32_t l,z;
    if(disc_sector(&d,16,s)&&!memcmp(s+1,"CD001",5)){ l=le32(s+158); z=le32(s+166);
        if((!folder||disc_find(&d,l,z,folder,&l,&z))&&disc_find(&d,l,z,file,&l,&z)&&z&&z<=(1u<<20)){ ok=1;
            for(uint32_t k=0;k<(z+2047)/2048&&ok;k++){ ok=disc_sector(&d,l+k,s); if(ok) ok=buf_add(out,s,z-k*2048<2048?z-k*2048:2048); } } }
    fclose(d.f); if(!ok) buf_free(out); return ok;
}
static int sfo_str(const unsigned char*s,size_t len,const char*key,char*out,int n){
    if(len<20||memcmp(s,"\0PSF",4)) return 0; uint32_t k=le32(s+8),v=le32(s+12),c=le32(s+16);
    for(uint32_t i=0;i<c&&20+(size_t)i*16+16<=len;i++){ const unsigned char*e=s+20+i*16; uint64_t ko=(uint64_t)k+le16(e),dl=le32(e+4),o=(uint64_t)v+le32(e+12);
        if(ko+strlen(key)+1>len||o+dl>len||strcmp((const char*)s+ko,key)) continue;
        while(dl&&!s[o+dl-1]) dl--; if((int)dl>=n) dl=n-1; memcpy(out,s+o,dl); out[dl]=0; return dl>0; }
    return 0;
}
int psp_disc_id(const char*rom,char*out,int n){
    unsigned char h[40]; FILE*f=fopen(rom,"rb"); if(!f) return 0; int r=fread(h,1,40,f)==40;
    if(r&&!memcmp(h,"\0PBP",4)){ uint32_t a=le32(h+8),b=le32(h+12); unsigned char*s=(b>a&&b-a<1<<20)?malloc(b-a):NULL; r=0;
        if(s&&rd_at(f,a,s,b-a)) r=sfo_str(s,b-a,"DISC_ID",out,n); free(s); fclose(f); return r; }
    fclose(f); Buf b; if(!disc_file(rom,"PSP_GAME","PARAM.SFO",&b)) return 0; r=sfo_str(b.d,b.n,"DISC_ID",out,n); buf_free(&b); return r;
}
int ps2_disc_id(const char*rom,char*out,int n){
    Buf b; if(!disc_file(rom,NULL,"SYSTEM.CNF",&b)) return 0; buf_add(&b,"",1); const char*s=strstr((char*)b.d,"BOOT"); int ok=0;
    if(s){ const char*e=s+strcspn(s,"\r\n;"),*q=s; for(const char*p=s;p<e;p++) if(*p=='\\'||*p==':'||*p=='/') q=p+1;
        char l[8]="",d[12]=""; int a=0,c=0; for(const char*p=q;p<e;p++){ if(isalpha((unsigned char)*p)&&!c&&a<6) l[a++]=toupper((unsigned char)*p); else if(isdigit((unsigned char)*p)&&c<10) d[c++]=*p; }
        l[a]=0; d[c]=0; if(a>=3&&c>=4){ snprintf(out,n,"%s-%s",l,d); ok=1; } }
    buf_free(&b); return ok;
}
static int gc_id_ok(const unsigned char*p){ for(int i=0;i<6;i++) if(!isupper(p[i])&&!isdigit(p[i])) return 0; return 1; }
int gcwii_disc_id(const char*rom,char*out,int n){
    FILE*f=fopen(rom,"rb"); if(!f) return 0; unsigned char h[0x60],i[16]; int ok=0; const unsigned char*id=NULL;
    if(rd_at(f,0,h,sizeof h)){
        if(!memcmp(h,"RVZ\1",4)||!memcmp(h,"WIA\1",4)) id=h+0x58;
        else if(!memcmp(h,"WBFS",4)){ if(rd_at(f,(uint64_t)1<<h[8],i,16)) id=i; }          // first disc header sits after one HD sector
        else if(!memcmp(h,"CISO",4)){ if(rd_at(f,0x8000,i,16)) id=i; }
        else if(le32(h)==0xB10BC001u){ uint32_t nb=le32(h+28); uint64_t data=32+(uint64_t)nb*8+(uint64_t)nb*4,ptr; unsigned char p[8];    // GCZ
            if(rd_at(f,32,p,8)){ ptr=le32(p)|((uint64_t)le32(p+4)<<32); unsigned char c[4096]; int raw=(ptr>>63)&1; ptr&=~(1ull<<63); fseeko(f,data+ptr,SEEK_SET); size_t r=fread(c,1,sizeof c,f);
                if(raw){ if(r>=16){ memcpy(i,c,16); id=i; } } else { z_stream s={0}; if(inflateInit(&s)==Z_OK){ s.next_in=c; s.avail_in=r; s.next_out=i; s.avail_out=16; inflate(&s,Z_SYNC_FLUSH); if(s.total_out==16) id=i; inflateEnd(&s); } } } }
        else id=h;
        if(id&&gc_id_ok(id)&&n>6){ memcpy(out,id,6); out[6]=0; ok=1; } }
    fclose(f); return ok;
}
int id_from_name(const char*s,int dash,char*out,int n){                    // SLUS-20552, SLUS_205.52, ULUS10041 ...
    for(const char*p=s;*p;p++){ if(p!=s&&isalnum((unsigned char)p[-1])) continue; int a=0; while(isupper((unsigned char)p[a])) a++; if(a!=4) continue;
        const char*q=p+4; if(*q=='-'||*q=='_') q++; char d[8]; int c=0; while(c<5&&(isdigit((unsigned char)*q)||(*q=='.'&&c==3))){ if(*q!='.') d[c++]=*q; q++; }
        if(c==5&&!isdigit((unsigned char)*q)){ snprintf(out,n,dash?"%.4s-%.5s":"%.4s%.5s",p,d); return 1; } }
    return 0;
}

// ------------------------------------------------------------------ PS2 memory cards
#define FAT_USED 0x80000000u
#define FAT_END  0xFFFFFFFFu
#define M_FILE   0x0010
#define M_DIR    0x0020
#define M_EXISTS 0x8000
#define DENT     512
static void ecc128(const unsigned char*p,unsigned char*o){
    static const unsigned char M[7]={0x55,0x33,0x0F,0x00,0xAA,0xCC,0xF0}; static unsigned char col[256],par[256]; static int init=0;
    if(!init){ for(int b=0;b<256;b++){ int c=0; for(int i=0;i<7;i++) c|=__builtin_parity(b&M[i])<<i; col[b]=c; par[b]=__builtin_parity(b); } init=1; }
    unsigned c=0x77,l0=0x7F,l1=0x7F; for(int i=0;i<128;i++){ c^=col[p[i]]; if(par[p[i]]){ l0^=~i; l1^=i; } }
    o[0]=c; o[1]=l0&0x7F; o[2]=l1;
}
static unsigned char* clus(Ps2Card*c,uint32_t n,int wr){                    // absolute cluster -> bytes
    uint32_t p=n*c->ppc; if(p+c->ppc>c->npages) return NULL; if(wr) for(uint32_t i=0;i<c->ppc;i++) c->dirty[p+i]=1; return c->pg+(size_t)p*c->page; }
static unsigned char* fat_slot(Ps2Card*c,uint32_t n,int wr){
    uint32_t cs=c->page*c->ppc,epc=cs/4,fi=n/epc,ii=fi/epc; if(ii>=32||n>=c->alloc_end) return NULL;
    unsigned char*ic=clus(c,c->ifc[ii],0); if(!ic) return NULL; unsigned char*fc=clus(c,le32(ic+(fi%epc)*4),wr); return fc?fc+(n%epc)*4:NULL; }
static uint32_t fat_get(Ps2Card*c,uint32_t n){ unsigned char*s=fat_slot(c,n,0); return s?le32(s):FAT_END; }
static void     fat_set(Ps2Card*c,uint32_t n,uint32_t v){ unsigned char*s=fat_slot(c,n,1); if(s) w32(s,v); }
static uint32_t fat_next(Ps2Card*c,uint32_t n){ uint32_t v=fat_get(c,n); if(v==FAT_END||!(v&FAT_USED)) return FAT_END; return v&~FAT_USED; }
static uint32_t fat_alloc(Ps2Card*c){ for(uint32_t i=1;i<c->alloc_end;i++) if(!(fat_get(c,i)&FAT_USED)){ fat_set(c,i,FAT_END); unsigned char*p=clus(c,c->alloc_off+i,1); if(p){ memset(p,0,c->page*c->ppc); return i; } } return FAT_END; }
long ps2_free_bytes(Ps2Card*c){ long n=0; uint32_t lim=c->alloc_end; for(uint32_t i=1;i<lim;i++) if(!(fat_get(c,i)&FAT_USED)) n++; return n*(long)(c->page*c->ppc); }
static void fat_free(Ps2Card*c,uint32_t n){ for(uint32_t g=0;n!=FAT_END&&n<c->alloc_end&&g<=c->alloc_end;g++){ uint32_t x=fat_next(c,n); fat_set(c,n,0x7FFFFFFF); n=x; } }
static uint32_t chain_at(Ps2Card*c,uint32_t n,uint32_t idx){ while(idx--&&n!=FAT_END) n=fat_next(c,n); return n; }
static unsigned char* dent(Ps2Card*c,uint32_t first,uint32_t i,int wr){
    uint32_t per=c->page*c->ppc/DENT; uint32_t n=chain_at(c,first,i/per); if(n==FAT_END||n>=c->alloc_end) return NULL; unsigned char*p=clus(c,c->alloc_off+n,wr); return p?p+(i%per)*DENT:NULL; }
static uint32_t root_len(Ps2Card*c){ unsigned char*d=dent(c,c->root,0,0); return d?le32(d+4):0; }
static void dname(const unsigned char*d,char*o){ memcpy(o,d+0x40,32); o[32]=0; }
static void tod(unsigned char*p){ time_t t=time(NULL)+9*3600; struct tm m; gmtime_r(&t,&m); p[0]=0; p[1]=m.tm_sec; p[2]=m.tm_min; p[3]=m.tm_hour; p[4]=m.tm_mday; p[5]=m.tm_mon+1; w16(p+6,m.tm_year+1900); }  // cards keep Japan time
static void mkdent(unsigned char*d,uint32_t mode,uint32_t len,uint32_t cl,uint32_t di,const char*nm){ memset(d,0,DENT); w16(d,mode); w32(d+4,len); tod(d+8); w32(d+16,cl); w32(d+20,di); tod(d+24); strncpy((char*)d+0x40,nm,32); }
static int find_dir(Ps2Card*c,const char*name){ uint32_t n=root_len(c); for(uint32_t i=2;i<n;i++){ unsigned char*d=dent(c,c->root,i,0); if(!d) return -1; char nm[33]; dname(d,nm); if((le16(d)&M_EXISTS)&&(le16(d)&M_DIR)&&le16(d)!=0xFFFF&&!strcmp(nm,name)) return i; } return -1; }
void ps2_close(Ps2Card*c){ free(c->pg); free(c->raw); free(c->dirty); memset(c,0,sizeof *c); }
int ps2_open(Ps2Card*c,const char*path){
    memset(c,0,sizeof *c); Buf b; if(!sv_read(path,&b,(size_t)80<<20)){ snprintf(c->err,sizeof c->err,"can't read the card"); return 0; }
    if(b.n<1024||memcmp(b.d,"Sony PS2 Memory Card Format ",28)){ buf_free(&b); snprintf(c->err,sizeof c->err,"not a formatted PS2 memory card"); return 0; }
    c->page=le16(b.d+40); c->ppc=le16(b.d+42); c->ppb=le16(b.d+44); c->clusters=le32(b.d+48); c->alloc_off=le32(b.d+52); c->alloc_end=le32(b.d+56); c->root=le32(b.d+60);
    for(int i=0;i<32;i++) c->ifc[i]=le32(b.d+80+i*4);
    c->npages=c->clusters*c->ppc; uint64_t pl=(uint64_t)c->npages*c->page, el=(uint64_t)c->npages*(c->page+16);
    if(c->page!=512||c->ppc!=2||c->clusters>65536||(b.n!=pl&&b.n!=el)||c->alloc_off+c->alloc_end>c->clusters){ buf_free(&b); snprintf(c->err,sizeof c->err,"unexpected card layout"); return 0; }
    c->ecc=b.n==el; c->raw=b.d; c->pg=malloc(pl); c->dirty=calloc(1,c->npages); if(!c->pg||!c->dirty){ ps2_close(c); return 0; }
    size_t st=c->page+(c->ecc?16:0); for(uint32_t i=0;i<c->npages;i++) memcpy(c->pg+(size_t)i*c->page,b.d+i*st,c->page);
    return 1;
}
int ps2_format(Ps2Card*c){
    memset(c,0,sizeof *c); c->page=512; c->ppc=2; c->ppb=16; c->clusters=8192; c->npages=16384; c->ecc=1; c->alloc_off=41; c->alloc_end=8135; c->ifc[0]=8;
    c->pg=calloc(c->npages,512); c->dirty=malloc(c->npages); if(!c->pg||!c->dirty){ ps2_close(c); return 0; } memset(c->dirty,1,c->npages);
    unsigned char*s=c->pg; memcpy(s,"Sony PS2 Memory Card Format 1.2.0.0",35); w16(s+40,512); w16(s+42,2); w16(s+44,16); w16(s+46,0xFF00); w32(s+48,8192); w32(s+52,41); w32(s+56,8135); w32(s+60,0); w32(s+64,1023); w32(s+68,1022); w32(s+80,8);
    memset(s+208,0xFF,128); s[336]=2; s[337]=0x2B;
    unsigned char*ic=clus(c,8,1); memset(ic,0xFF,1024); for(int i=0;i<32;i++) w32(ic+i*4,9+i);
    for(uint32_t i=0;i<32*256;i++){ unsigned char*f=clus(c,9+i/256,1); w32(f+(i%256)*4,i<8135?0x7FFFFFFF:FAT_END); }
    fat_set(c,0,FAT_END); mkdent(dent(c,0,0,1),0x8427,2,0,0,"."); mkdent(dent(c,0,1,1),0xA426,0,0,0,"..");
    static const unsigned char D[8]={0,0,0,0,1,1,0xD0,7}; for(int i=0;i<2;i++){ unsigned char*d=dent(c,0,i,1); memcpy(d+8,D,8); memcpy(d+24,D,8); }   // fixed date: the same save always makes the same card
    memset(c->pg+1022*16*512,0xFF,16*512); return 1;
}
int ps2_store(Ps2Card*c,const char*path){
    size_t st=c->page+(c->ecc?16:0); unsigned char*o=malloc((size_t)c->npages*st); if(!o) return 0;
    for(uint32_t i=0;i<c->npages;i++){ unsigned char*q=o+i*st; const unsigned char*p=c->pg+(size_t)i*c->page;
        if(c->raw&&!c->dirty[i]){ memcpy(q,c->raw+i*st,st); continue; }        // untouched page: exactly as it was
        memcpy(q,p,c->page); if(c->ecc){ memset(q+c->page,0,16); for(int k=0;k<4;k++) ecc128(p+k*128,q+c->page+k*3); } }
    if(c->raw==NULL&&c->ecc) for(int i=0;i<16;i++) memset(o+(1022*16+i)*st,0xFF,st);
    int r=sv_write_safe(path,o,(size_t)c->npages*st); free(o); if(!r) snprintf(c->err,sizeof c->err,"couldn't write the card (SD full?)"); return r;
}
static int read_file(Ps2Card*c,const unsigned char*d,Buf*out){
    memset(out,0,sizeof *out); uint32_t len=le32(d+4),n=le32(d+16),cs=c->page*c->ppc; if(len>c->alloc_end*cs) return 0;
    while(len){ if(n==FAT_END||n>=c->alloc_end){ buf_free(out); return 0; } unsigned char*p=clus(c,c->alloc_off+n,0); uint32_t k=len<cs?len:cs; if(!p||!buf_add(out,p,k)){ buf_free(out); return 0; } len-=k; if(len) n=fat_next(c,n); }
    return 1;
}
// Shift-JIS titles in icon.sys are mostly full-width ASCII; fold those and drop the rest.
static void sjis_title(const unsigned char*s,char*o,int osz){ int n=0; for(int i=0;i<68&&s[i]&&n<osz-1;){ unsigned a=s[i],b=i+1<68?s[i+1]:0; char c=0;
        if(a<0x80){ c=a; i++; } else if(a>=0xA1&&a<=0xDF){ i++; } else { i+=2; if(a==0x82){ if(b>=0x4F&&b<=0x58) c='0'+b-0x4F; else if(b>=0x60&&b<=0x79) c='A'+b-0x60; else if(b>=0x81&&b<=0x9A) c='a'+b-0x81; } else if(a==0x81){ static const struct{unsigned char b;char c;} P[]={{0x40,' '},{0x43,','},{0x44,'.'},{0x46,':'},{0x49,'!'},{0x48,'?'},{0x5E,'/'},{0x69,'('},{0x6A,')'},{0x7C,'-'},{0x95,'&'},{0x66,'\''}}; for(size_t k=0;k<sizeof P/sizeof*P;k++) if(P[k].b==b) c=P[k].c; } }
        if(c&&!(c==' '&&(n==0||o[n-1]==' '))) o[n++]=c; } while(n&&o[n-1]==' ') n--; o[n]=0; }
int ps2_list(Ps2Card*c,Ps2Save*out,int max){
    uint32_t n=root_len(c); int k=0; if(n>4096) return 0;
    for(uint32_t i=2;i<n&&k<max;i++){ unsigned char*d=dent(c,c->root,i,0); if(!d) break; uint32_t m=le16(d); if(m==0xFFFF||!(m&M_EXISTS)||!(m&M_DIR)) continue;
        Ps2Save*s=&out[k++]; memset(s,0,sizeof *s); dname(d,s->name); uint32_t L=le32(d+4),fc=le32(d+16);
        for(uint32_t j=2;j<L&&j<4096;j++){ unsigned char*e=dent(c,fc,j,0); if(!e) break; if(!(le16(e)&M_EXISTS)||!(le16(e)&M_FILE)||le16(e)==0xFFFF) continue; s->files++; s->bytes+=le32(e+4);
            char nm[33]; dname(e,nm); if(!strcmp(nm,"icon.sys")){ Buf b; if(read_file(c,e,&b)){ if(b.n>=260&&!memcmp(b.d,"PS2D",4)) sjis_title(b.d+192,s->title,sizeof s->title); buf_free(&b); } } } }
    return k;
}
int ps2_has(Ps2Card*c,const char*f){ return find_dir(c,f)>=0; }
int ps2_remove(Ps2Card*c,const char*f){
    int i=find_dir(c,f); if(i<0) return 1; unsigned char*d=dent(c,c->root,i,1); uint32_t L=le32(d+4),fc=le32(d+16);
    for(uint32_t j=2;j<L&&j<4096;j++){ unsigned char*e=dent(c,fc,j,1); if(!e) break; if(le16(e)!=0xFFFF&&(le16(e)&M_EXISTS)){ if(le16(e)&M_DIR){ snprintf(c->err,sizeof c->err,"save has a nested folder"); return 0; } if(le32(e+4)) fat_free(c,le32(e+16)); w16(e,le16(e)&~M_EXISTS); } }
    fat_free(c,fc); w16(d,le16(d)&~M_EXISTS); return 1;
}
// Appends (or reuses a deleted slot for) an entry in a directory. Returns its index or -1.
static int add_dent(Ps2Card*c,uint32_t first,uint32_t*len,const unsigned char*src,int reuse){
    uint32_t per=c->page*c->ppc/DENT, i=*len; if(reuse) for(uint32_t j=2;j<*len;j++){ unsigned char*d=dent(c,first,j,0); if(d&&!(le16(d)&M_EXISTS)){ i=j; break; } }
    if(i==*len){ if(i%per==0){ uint32_t last=chain_at(c,first,i/per-1),n=fat_alloc(c); if(n==FAT_END||last==FAT_END) return -1; fat_set(c,last,n|FAT_USED); } (*len)++; }
    unsigned char*d=dent(c,first,i,1); if(!d) return -1; memcpy(d,src,DENT); return i;
}
// folder entry (512 bytes) + file entries with their data -> a new folder in the root
static int put_folder(Ps2Card*c,const unsigned char*dh,const ZList*f,const unsigned char(*fh)[DENT]){
    char nm[33]; dname(dh,nm); uint32_t cs=c->page*c->ppc; long need=cs*2; for(int i=0;i<f->n;i++) need+=(f->e[i].data.n+cs-1)/cs*cs; need+=((f->n+2)/2+1)*cs;
    if(ps2_free_bytes(c)<need){ snprintf(c->err,sizeof c->err,"not enough room on the memory card"); return 0; }
    uint32_t fc=fat_alloc(c),rl=root_len(c),len=2; if(fc==FAT_END) return 0; unsigned char e[DENT]; memcpy(e,dh,DENT); w16(e,(le16(e)|M_EXISTS|M_DIR)&~M_FILE); w32(e+4,f->n+2); w32(e+16,fc); w32(e+20,0);
    int ix=add_dent(c,c->root,&rl,e,1); if(ix<0){ snprintf(c->err,sizeof c->err,"memory card directory is full"); return 0; } w32(dent(c,c->root,0,1)+4,rl);
    unsigned char dd[DENT]; mkdent(dd,0x8427,0,c->root,ix,"."); memcpy(dd+8,dh+8,8); memcpy(dd+24,dh+24,8); memcpy(dent(c,fc,0,1),dd,DENT); mkdent(dd,0x8427,0,0,0,".."); memcpy(dd+8,dh+8,8); memcpy(dd+24,dh+24,8); memcpy(dent(c,fc,1,1),dd,DENT);
    for(int i=0;i<f->n;i++){ const Buf*b=&f->e[i].data; uint32_t first=FAT_END,prev=FAT_END; for(size_t o=0;o<b->n;o+=cs){ uint32_t k=fat_alloc(c); if(k==FAT_END) return 0; memcpy(clus(c,c->alloc_off+k,1),b->d+o,b->n-o<cs?b->n-o:cs); if(prev==FAT_END) first=k; else fat_set(c,prev,k|FAT_USED); prev=k; }
        unsigned char g[DENT]; if(fh) memcpy(g,fh[i],DENT); else mkdent(g,0x8497,0,0,0,f->e[i].name); w16(g,(le16(g)|M_EXISTS|M_FILE)&~M_DIR); w32(g+4,b->n); w32(g+16,first); w32(g+20,0);
        if(add_dent(c,fc,&len,g,0)<0) return 0; }
    return find_dir(c,nm)==ix;
}
static int take_folder(Ps2Card*c,const char*folder,unsigned char*dh,ZList*f,unsigned char(**fh)[DENT]){
    memset(f,0,sizeof *f); *fh=NULL; int i=find_dir(c,folder); if(i<0) return 0; memcpy(dh,dent(c,c->root,i,0),DENT); uint32_t L=le32(dh+4),fc=le32(dh+16); if(L>2048) return 0;
    *fh=malloc((size_t)(L?L:1)*DENT); if(!*fh) return 0;
    for(uint32_t j=2;j<L;j++){ unsigned char*e=dent(c,fc,j,0); if(!e) return 0; uint32_t m=le16(e); if(m==0xFFFF||!(m&M_EXISTS)||!(m&M_FILE)) continue; Buf b; char nm[33]; dname(e,nm); memcpy((*fh)[f->n],e,DENT); if(!read_file(c,e,&b)) return 0; int ok=zl_add(f,nm,b.d,b.n); buf_free(&b); if(!ok) return 0; }
    return 1;
}
int ps2_copy(Ps2Card*dst,Ps2Card*src,const char*folder){ unsigned char dh[DENT]; ZList f; unsigned char(*fh)[DENT]; int ok=take_folder(src,folder,dh,&f,&fh); if(!ok) snprintf(dst->err,sizeof dst->err,"the save \"%s\" is damaged",folder);
    if(ok) ok=ps2_remove(dst,folder)&&put_folder(dst,dh,&f,(const unsigned char(*)[DENT])fh); zl_free(&f); free(fh); return ok; }
int ps2_put(Ps2Card*dst,const char*folder,const ZList*files){ unsigned char dh[DENT]; mkdent(dh,0x8427,0,0,0,folder); return ps2_remove(dst,folder)&&put_folder(dst,dh,files,NULL); }
int ps2_folder_hash(Ps2Card*c,const char*folder,char out[33]){ unsigned char dh[DENT]; ZList f; unsigned char(*fh)[DENT]; int ok=take_folder(c,folder,dh,&f,&fh);
    if(ok){ qsort(f.e,f.n,sizeof(ZEnt),zcmp); Buf b={0}; for(int i=0;i<f.n;i++){ char h[33]; md5_hex(f.e[i].data.d,f.e[i].data.n,h); buf_add(&b,f.e[i].name,strlen(f.e[i].name)+1); buf_add(&b,h,32); } md5_hex(b.d,b.n,out); buf_free(&b); } zl_free(&f); free(fh); return ok; }
static int mark_chain(Ps2Card*c,uint32_t n,uint32_t want,unsigned char*seen){ uint32_t k=0; while(n!=FAT_END){ if(n>=c->alloc_end||seen[n]||!(fat_get(c,n)&FAT_USED)) return 0; seen[n]=1; k++; n=fat_next(c,n); } return k>=want; }
int ps2_check(Ps2Card*c){
    unsigned char*seen=calloc(1,c->alloc_end); if(!seen) return 0; uint32_t per=c->page*c->ppc/DENT,cs=c->page*c->ppc,n=root_len(c); int ok=n>=2&&n<4096&&mark_chain(c,c->root,(n+per-1)/per,seen);
    for(uint32_t i=2;i<n&&ok;i++){ unsigned char*d=dent(c,c->root,i,0); if(!d){ ok=0; break; } if(le16(d)==0xFFFF||!(le16(d)&M_EXISTS)||!(le16(d)&M_DIR)) continue; uint32_t L=le32(d+4),fc=le32(d+16); ok=L>=2&&L<4096&&mark_chain(c,fc,(L+per-1)/per,seen);
        for(uint32_t j=2;j<L&&ok;j++){ unsigned char*e=dent(c,fc,j,0); if(!e){ ok=0; break; } if(le16(e)==0xFFFF||!(le16(e)&M_EXISTS)||!le32(e+4)) continue; ok=mark_chain(c,le32(e+16),(le32(e+4)+cs-1)/cs,seen); } }
    free(seen); if(!ok) snprintf(c->err,sizeof c->err,"the memory card's file table is damaged"); return ok;
}
int ps2_from_psu(Ps2Card*dst,const Buf*p,char*folder,int fsz){
    if(p->n<DENT*3||!(le16(p->d)&M_DIR)) return 0; uint32_t L=le32(p->d+4); if(L<2||L>2048) return 0; dname(p->d,folder); (void)fsz; ZList f={0}; unsigned char(*fh)[DENT]=malloc((size_t)L*DENT); size_t o=DENT; int ok=fh!=NULL;
    for(uint32_t i=0;i<L&&ok;i++){ if(o+DENT>p->n){ ok=0; break; } const unsigned char*e=p->d+o; o+=DENT; if(!(le16(e)&M_FILE)) continue; uint32_t n=le32(e+4); if(o+n>p->n){ ok=0; break; } char nm[33]; dname(e,nm); memcpy(fh[f.n],e,DENT); ok=zl_add(&f,nm,p->d+o,n); o+=(n+1023)/1024*1024; }
    if(ok) ok=ps2_remove(dst,folder)&&put_folder(dst,p->d,&f,(const unsigned char(*)[DENT])fh); zl_free(&f); free(fh); return ok;
}
