// SPDX-License-Identifier: GPL-3.0-or-later
// Author: porkchopkiller
// .7z, with Igor Pavlov's decoder (lzma/, public domain). That decoder unpacks everything into memory; games can be
// bigger than that, so the usual kinds (LZMA, LZMA2, stored) are streamed here instead.
#include "unpack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lzma/7z.h"
#include "lzma/7zCrc.h"
#include "lzma/LzmaDec.h"
#include "lzma/Lzma2Dec.h"
#define MEM_MAX (384u<<20)      // other kinds need the whole game in memory: up to this size
unsigned long crc32(unsigned long crc,const unsigned char*buf,unsigned int len);      // zlib's; its header and 7-Zip's don't go together
UInt32 Z7_FASTCALL CrcCalc(const void*data,size_t size){ return (UInt32)crc32(0,data,(unsigned)size); }
static void*al(ISzAllocPtr p,size_t n){ (void)p; return n?malloc(n):NULL; } static void fr(ISzAllocPtr p,void*a){ (void)p; free(a); }
static const ISzAlloc A={al,fr};
typedef struct { ISeekInStream vt; FILE*f; volatile int*stop; } In;
static SRes in_read(ISeekInStreamPtr p,void*b,size_t*n){ In*i=(In*)(void*)(size_t)p; if(i->stop&&*i->stop) return SZ_ERROR_READ; size_t w=*n; *n=fread(b,1,w,i->f); return *n==w||!ferror(i->f)?SZ_OK:SZ_ERROR_READ; }
static SRes in_seek(ISeekInStreamPtr p,Int64*pos,ESzSeek o){ In*i=(In*)(void*)(size_t)p; if(fseek(i->f,(long)*pos,o==SZ_SEEK_SET?SEEK_SET:o==SZ_SEEK_CUR?SEEK_CUR:SEEK_END)) return SZ_ERROR_READ; *pos=ftell(i->f); return SZ_OK; }
typedef struct { In in; CLookToRead2 look; CSzArEx db; } Arc;
static const char* open_arc(Arc*a,const char*path){
    memset(a,0,sizeof*a); SzArEx_Init(&a->db); if(!(a->in.f=fopen(path,"rb"))) return "It can't be opened"; a->in.vt.Read=in_read; a->in.vt.Seek=in_seek;
    LookToRead2_CreateVTable(&a->look,False); if(!(a->look.buf=malloc(1<<18))) return "Not enough memory"; a->look.bufSize=1<<18; a->look.realStream=&a->in.vt; LookToRead2_INIT(&a->look)
    SRes r=SzArEx_Open(&a->db,&a->look.vt,&A,&A); return r==SZ_OK?NULL:r==SZ_ERROR_UNSUPPORTED?"It is protected with a password, or uses a kind of compression romM2NX can't read":r==SZ_ERROR_MEM?"Not enough memory":"It is damaged or incomplete"; }
static void close_arc(Arc*a){ SzArEx_Free(&a->db,&A); free(a->look.buf); if(a->in.f) fclose(a->in.f); }
#define M_COPY 0
#define M_LZMA 0x30101
#define M_LZMA2 0x21
#define M_AES 0x6F10701
static int folder_of(const CSzArEx*db,UInt32 fo,CSzFolder*f){ CSzData sd; sd.Data=db->db.CodersData+db->db.FoCodersOffsets[fo]; sd.Size=db->db.FoCodersOffsets[(size_t)fo+1]-db->db.FoCodersOffsets[fo]; return SzGetNextFolderItem(f,&sd)==SZ_OK; }
static const char* kind_problem(const CSzArEx*db,UInt32 fo,UInt64 unpacked){
    CSzFolder f; if(!folder_of(db,fo,&f)) return "It uses a kind of compression romM2NX can't read"; for(UInt32 i=0;i<f.NumCoders;i++) if(f.Coders[i].MethodID==M_AES) return "It is protected with a password";
    static const UInt32 KNOWN[]={M_COPY,M_LZMA,M_LZMA2,3,4,5,6,7,8,9,0xA,0xB,0x3030103,0x303011B,0x3030205,0x3030401,0x3030501,0x3030701,0x3030805,0x30401}; for(UInt32 i=0;i<f.NumCoders;i++){ int k=0; for(unsigned j=0;j<sizeof KNOWN/sizeof*KNOWN;j++) k|=KNOWN[j]==f.Coders[i].MethodID; if(!k) return "It uses a kind of compression romM2NX can't read"; }
    if(f.NumCoders==1&&(f.Coders[0].MethodID==M_COPY||f.Coders[0].MethodID==M_LZMA||f.Coders[0].MethodID==M_LZMA2)) return NULL;
    return unpacked>MEM_MAX?"This kind of compression only works for games up to 384 MB":NULL; }
int unp_7z_look(const char*path,UnpList*l){
    Arc a; const char*w=open_arc(&a,path); if(w) snprintf(l->u->why,sizeof l->u->why,"%s",w);
    else for(UInt32 i=0;i<a.db.NumFiles;i++){ if(SzArEx_IsDir(&a.db,i)) continue; size_t n=SzArEx_GetFileNameUtf16(&a.db,i,NULL); UInt16*u=malloc(n*2+2); char nm[512]; int o=0; if(!u) break; SzArEx_GetFileNameUtf16(&a.db,i,u);
        for(size_t k=n>300?n-300:0;k<n&&u[k]&&o<505;k++){ UInt16 c=u[k]; if(c<0x80) nm[o++]=(char)c; else if(c<0x800){ nm[o++]=(char)(0xC0|c>>6); nm[o++]=(char)(0x80|(c&63)); } else if((c&0xF800)==0xD800) nm[o++]='_'; else { nm[o++]=(char)(0xE0|c>>12); nm[o++]=(char)(0x80|((c>>6)&63)); nm[o++]=(char)(0x80|(c&63)); } } nm[o]=0; free(u);
        UInt32 fo=a.db.FileToFolder[i]; unp_entry(l,(int)i,nm,(long long)SzArEx_GetFileSize(&a.db,i),SzBitWithVals_Check(&a.db.CRCs,i)?1:0,SzBitWithVals_Check(&a.db.CRCs,i)?a.db.CRCs.Vals[i]:0,fo==(UInt32)-1?NULL:kind_problem(&a.db,fo,SzAr_GetFolderUnpackSize(&a.db.db,fo))); }
    close_arc(&a); return !w; }
static int stream(Arc*a,UInt32 fo,const CSzFolder*f,UInt64 skip,UInt64 want,UnpOut*o,char*why,int wn){
    const CSzArEx*db=&a->db; const CSzCoderInfo*c=&f->Coders[0]; const Byte*props=db->db.CodersData+db->db.FoCodersOffsets[fo]+c->PropsOffset;
    UInt32 ps=db->db.FoStartPackStreamIndex[fo]; UInt64 at=db->dataPos+db->db.PackPositions[ps], left=db->db.PackPositions[(size_t)ps+1]-db->db.PackPositions[ps];
    if(fseek(a->in.f,(long)at,SEEK_SET)) return 0; enum { IB=1<<18, OB=1<<18 }; Byte*in=malloc(IB),*ob=malloc(OB); int ok=0; CLzmaDec z; CLzma2Dec z2; LzmaDec_CONSTRUCT(&z) Lzma2Dec_CONSTRUCT(&z2) SRes r=in&&ob?SZ_OK:SZ_ERROR_MEM; int m=(int)c->MethodID;
    if(r==SZ_OK&&m==M_LZMA){ r=LzmaDec_Allocate(&z,props,c->PropsSize,&A); if(r==SZ_OK) LzmaDec_Init(&z); }
    if(r==SZ_OK&&m==M_LZMA2){ if(c->PropsSize!=1) r=SZ_ERROR_UNSUPPORTED; else { r=Lzma2Dec_Allocate(&z2,props[0],&A); if(r==SZ_OK) Lzma2Dec_Init(&z2); } }
    if(r==SZ_ERROR_MEM) snprintf(why,wn,"The console doesn't have enough free memory for this one");
    size_t ip=0,il=0; UInt64 pos=0,end=skip+want;
    while(r==SZ_OK&&pos<end){ if(ip==il&&left){ il=left<IB?(size_t)left:IB; if(fread(in,1,il,a->in.f)!=il) break; left-=il; ip=0; }
        SizeT dn=OB,sn=il-ip; ELzmaStatus st; if(end-pos<dn) dn=(SizeT)(end-pos); if(m==M_COPY){ if(dn>sn) dn=sn; memcpy(ob,in+ip,dn); sn=dn; } else r=m==M_LZMA?LzmaDec_DecodeToBuf(&z,ob,&dn,in+ip,&sn,LZMA_FINISH_ANY,&st):Lzma2Dec_DecodeToBuf(&z2,ob,&dn,in+ip,&sn,LZMA_FINISH_ANY,&st);
        if(r!=SZ_OK||(!dn&&!sn)) break; ip+=sn; UInt64 from=pos<skip?skip-pos:0; if(from<dn){ if(!unp_put(o,ob+from,dn-(size_t)from)) break; } else if(*o->stop) break; pos+=dn; }
    ok=r==SZ_OK&&pos==end; LzmaDec_Free(&z,&A); Lzma2Dec_Free(&z2,&A); free(in); free(ob); return ok; }
int unp_7z_run(const char*path,const UnpInfo*u,UnpOut*o,char*why,int wn){
    Arc a; const char*w=open_arc(&a,path); int ok=0; CSzFolder f; a.in.stop=o->stop; if(w){ snprintf(why,wn,"%s",w); close_arc(&a); return 0; }
    UInt32 i=(UInt32)u->index,fo=i<a.db.NumFiles?a.db.FileToFolder[i]:(UInt32)-1; if(fo==(UInt32)-1||!folder_of(&a.db,fo,&f)){ close_arc(&a); return 0; }
    UInt64 skip=a.db.UnpackPositions[i]-a.db.UnpackPositions[a.db.FolderToFile[fo]], want=SzArEx_GetFileSize(&a.db,i); UInt32 m=f.Coders[0].MethodID;
    if(f.NumCoders==1&&(m==M_COPY||m==M_LZMA||m==M_LZMA2)) ok=stream(&a,fo,&f,skip,want,o,why,wn);
    else { UInt64 all=SzAr_GetFolderUnpackSize(&a.db.db,fo); Byte*b=all&&all<=MEM_MAX?malloc((size_t)all):NULL; if(!b) snprintf(why,wn,"The console doesn't have enough free memory for this one");
        else { SRes r=SzAr_DecodeFolder(&a.db.db,fo,&a.look.vt,a.db.dataPos,b,(size_t)all,&A); if(r==SZ_OK&&skip+want<=all){ ok=1; for(UInt64 p=0;p<want;){ size_t k=want-p<(1u<<20)?(size_t)(want-p):(1u<<20); if(!unp_put(o,b+skip+p,k)){ ok=0; break; } p+=k; } }
            else if(r==SZ_ERROR_UNSUPPORTED) snprintf(why,wn,"It uses a kind of compression romM2NX can't read"); else if(r==SZ_ERROR_MEM) snprintf(why,wn,"The console doesn't have enough free memory for this one"); free(b); } }
    close_arc(&a); return ok; }
