// SPDX-License-Identifier: GPL-3.0-or-later
// Author: porkchopkiller
// Connections to the RomM server. https uses mbedTLS directly, on the same sockets as plain http, so downloads
// keep their parallel parts and their short waits. An encrypted socket is told apart by its number, see g_t.
#include "net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <switch.h>
#include <mbedtls/version.h>
#include <mbedtls/ssl.h>
#include <mbedtls/ssl_ciphersuites.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/sha256.h>
#if MBEDTLS_VERSION_MAJOR>=3
#include <psa/crypto.h>
#endif

#ifndef CA_PAK
#define CA_PAK "../assets/ca.pak"
#endif
__asm__(
    ".pushsection .rodata.ca_pak,\"a\"\n.balign 16\n.global ca_pak\nca_pak:\n.incbin \"" CA_PAK "\"\n"
    ".global ca_pak_end\nca_pak_end:\n.byte 0\n.popsection\n");
extern const unsigned char ca_pak[], ca_pak_end[];

volatile int net_quit=0;
#define NFD 1024
typedef struct { mbedtls_ssl_context ssl; int fd; } Tls;
static Tls*g_t[NFD];
static Mutex g_m;                                  // everything mbedTLS shares between connections; zero = unlocked
static mbedtls_ssl_config g_conf; static mbedtls_x509_crt g_ca; static int g_ready=0;
// The last session of each server: the next connections pick it up and skip most of the handshake
static struct { char key[210]; mbedtls_ssl_session s; int have; } g_ses[3];

static double secs(void){ return (double)armTicksToNs(armGetSystemTick())/1e9; }
// The console's own generator. Not mbedTLS's: in devkitPro's build that one needs a service that has to be started first,
// and when it isn't, it hands out numbers that aren't random, without an error.
static int rng(void*c,unsigned char*b,size_t n){ (void)c; randomGet(b,n); return 0; }
static int bio_send(void*c,const unsigned char*b,size_t n){ ssize_t r=send(((Tls*)c)->fd,b,n,0); if(r>=0) return (int)r; return errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR?MBEDTLS_ERR_SSL_WANT_WRITE:MBEDTLS_ERR_NET_CONN_RESET; }
static int bio_recv(void*c,unsigned char*b,size_t n){ ssize_t r=recv(((Tls*)c)->fd,b,n,0); if(r>=0) return (int)r; return errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR?MBEDTLS_ERR_SSL_WANT_READ:MBEDTLS_ERR_NET_CONN_RESET; }
static int tls_setup(void){                        // once, with g_m held
    if(g_ready) return 1;
#if MBEDTLS_VERSION_MAJOR>=3
    psa_crypto_init();
#endif
    // ChaCha20 first: this mbedTLS doesn't use the processor's AES instructions here, and without them AES is the slower one
    static const int suites[]={ MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256, MBEDTLS_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256, MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384, MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
        MBEDTLS_TLS_DHE_RSA_WITH_CHACHA20_POLY1305_SHA256, MBEDTLS_TLS_DHE_RSA_WITH_AES_128_GCM_SHA256, MBEDTLS_TLS_DHE_RSA_WITH_AES_256_GCM_SHA384, 0 };
    static const char*alpn[]={"http/1.1",NULL};
    mbedtls_x509_crt_init(&g_ca); const unsigned char*p=ca_pak+4; uint32_t n; memcpy(&n,p,4); p+=4; int ok=0;
    while(n-->0&&p+4<=ca_pak_end){ uint32_t l; memcpy(&l,p,4); p+=4; if(l>(size_t)(ca_pak_end-p)) break; if(mbedtls_x509_crt_parse_der(&g_ca,p,l)==0) ok++; p+=l; }
    mbedtls_ssl_config_init(&g_conf);
    if(!ok||mbedtls_ssl_config_defaults(&g_conf,MBEDTLS_SSL_IS_CLIENT,MBEDTLS_SSL_TRANSPORT_STREAM,MBEDTLS_SSL_PRESET_DEFAULT)!=0) return 0;
    mbedtls_ssl_conf_rng(&g_conf,rng,NULL); mbedtls_ssl_conf_ca_chain(&g_conf,&g_ca,NULL);
    mbedtls_ssl_conf_authmode(&g_conf,MBEDTLS_SSL_VERIFY_OPTIONAL);      // the result is looked at in net_open(), before anything is sent
#if MBEDTLS_VERSION_MAJOR>=3
    mbedtls_ssl_conf_min_tls_version(&g_conf,MBEDTLS_SSL_VERSION_TLS1_2); mbedtls_ssl_conf_max_tls_version(&g_conf,MBEDTLS_SSL_VERSION_TLS1_2);
#else
    mbedtls_ssl_conf_min_version(&g_conf,MBEDTLS_SSL_MAJOR_VERSION_3,MBEDTLS_SSL_MINOR_VERSION_3);
#endif
    mbedtls_ssl_conf_ciphersuites(&g_conf,suites); mbedtls_ssl_conf_alpn_protocols(&g_conf,alpn); g_ready=1; return 1; }

static int fail(NetErr*e,int code,const char*text){ if(e){ e->code=code; snprintf(e->text,sizeof e->text,"%s",text); } return -1; }
static void ses_key(const NetAddr*a,char*k,int n){ snprintf(k,n,"%s:%s %s",a->host,a->port,a->pin); }
static void tls_free(Tls*t){ if(!t) return; mbedtls_ssl_free(&t->ssl); free(t); }
// The handshake. The calculating is done by one thread at a time (parts of mbedTLS that connections share aren't
// made for more), the waiting for the network by all of them side by side.
static Tls*tls_open(int fd,const NetAddr*a,double until,NetErr*e){
    char key[210]; ses_key(a,key,sizeof key); mutexLock(&g_m);
    if(!tls_setup()){ mutexUnlock(&g_m); fail(e,NE_TLS,"https isn't available in this build"); return NULL; }
    Tls*t=calloc(1,sizeof*t); int r=t?0:-1; if(t){ t->fd=fd; mbedtls_ssl_init(&t->ssl); r=mbedtls_ssl_setup(&t->ssl,&g_conf); if(!r) r=mbedtls_ssl_set_hostname(&t->ssl,a->host); }
    if(!r){ mbedtls_ssl_set_bio(&t->ssl,t,bio_send,bio_recv,NULL); for(int i=0;i<3;i++) if(g_ses[i].have&&!strcmp(g_ses[i].key,key)) mbedtls_ssl_set_session(&t->ssl,&g_ses[i].s); }
    mutexUnlock(&g_m); if(r){ tls_free(t); fail(e,NE_TLS,"not enough memory for https"); return NULL; }
    for(;;){ mutexLock(&g_m); r=mbedtls_ssl_handshake(&t->ssl); mutexUnlock(&g_m); if(r!=MBEDTLS_ERR_SSL_WANT_READ&&r!=MBEDTLS_ERR_SSL_WANT_WRITE) break;
        for(;;){ if(net_quit){ fail(e,NE_QUIT,"stopped"); goto bad; } if(secs()>until){ fail(e,NE_TLS,"it stopped answering while https was being set up"); goto bad; }
            struct pollfd p={.fd=fd,.events=r==MBEDTLS_ERR_SSL_WANT_READ?POLLIN:POLLOUT}; if(poll(&p,1,100)!=0) break; } }
    if(r){ char m[200]; if(r==MBEDTLS_ERR_SSL_INVALID_RECORD) snprintf(m,sizeof m,"there is no https on port %s",a->port);
        else if(r==MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE) snprintf(m,sizeof m,"it refused the https connection. It may not know this name, or not allow TLS 1.2");
        else if(r==MBEDTLS_ERR_SSL_CONN_EOF||r==MBEDTLS_ERR_NET_CONN_RESET) snprintf(m,sizeof m,"it closed the https connection while it was being set up");
        else snprintf(m,sizeof m,"https couldn't be set up (error -0x%04X)",(unsigned)-r);
        fail(e,NE_TLS,m); goto bad; }
    // Who is it? Before the login or anything else is sent.
    { mutexLock(&g_m); const mbedtls_x509_crt*c=mbedtls_ssl_get_peer_cert(&t->ssl); uint32_t fl=mbedtls_ssl_get_verify_result(&t->ssl); char fp[65]="",nm[100]="";
        if(c){ unsigned char h[32];
#if MBEDTLS_VERSION_MAJOR>=3
            mbedtls_sha256(c->raw.p,c->raw.len,h,0);
#else
            mbedtls_sha256_ret(c->raw.p,c->raw.len,h,0);
#endif
            for(int i=0;i<32;i++) snprintf(fp+i*2,3,"%02x",h[i]);
            for(const mbedtls_x509_name*n=&c->subject;n;n=n->next) if(n->oid.len==3&&!memcmp(n->oid.p,"\x55\x04\x03",3)){ int l=(int)n->val.len; if(l>99) l=99; memcpy(nm,n->val.p,l); nm[l]=0; for(char*q=nm;*q;q++) if((unsigned char)*q<32||(unsigned char)*q>126) *q='?'; } }
        int ok=c&&(fl==0||(a->pin[0]&&!strcasecmp(a->pin,fp)));
        if(ok){ int i,free_=-1; for(i=0;i<3;i++){ if(!strcmp(g_ses[i].key,key)) break; if(free_<0&&!g_ses[i].have) free_=i; } if(i==3) i=free_>=0?free_:0;
            if(g_ses[i].have) mbedtls_ssl_session_free(&g_ses[i].s);
            mbedtls_ssl_session_init(&g_ses[i].s); g_ses[i].have=mbedtls_ssl_get_session(&t->ssl,&g_ses[i].s)==0; snprintf(g_ses[i].key,sizeof g_ses[i].key,"%s",key); }
        mutexUnlock(&g_m); if(ok) return t;
        const char*w="there is no certificate"; time_t now=time(NULL); int clock=now<1796083200L;      // before this version was made: the console's date is wrong
        if(c){ if((fl&(MBEDTLS_X509_BADCERT_EXPIRED|MBEDTLS_X509_BADCERT_FUTURE))&&clock) w="the console's date is wrong, so its certificate can't be checked. Set the date in the console's System Settings";
            else if(fl&MBEDTLS_X509_BADCERT_EXPIRED) w="its certificate has expired"; else if(fl&MBEDTLS_X509_BADCERT_FUTURE) w="its certificate isn't valid yet. Check the console's date";
            else if(fl&MBEDTLS_X509_BADCERT_CN_MISMATCH) w="its certificate is for another address"; else if(a->pin[0]) w="its certificate isn't the one you trusted before";
            else if(fl&MBEDTLS_X509_BADCERT_NOT_TRUSTED) w="its certificate isn't from a known authority (self-signed, or the chain is incomplete)"; else w="its certificate isn't secure enough"; }
        fail(e,NE_CERT,w); if(e){ snprintf(e->fp,sizeof e->fp,"%s",fp); snprintf(e->name,sizeof e->name,"%s",nm); e->clock=clock&&(fl&(MBEDTLS_X509_BADCERT_EXPIRED|MBEDTLS_X509_BADCERT_FUTURE)); } }
bad: mutexLock(&g_m); tls_free(t); mutexUnlock(&g_m); return NULL; }

// Names are looked up once a minute at most: every part of a download opens its own connection.
static struct { char host[128]; struct in_addr a[4]; int n; double t; } g_dns[3]; static Mutex g_dm;
static int lookup(const char*host,const char*port,struct in_addr*o,char*why,int wn){
    if(inet_pton(AF_INET,host,o)==1) return 1;
    mutexLock(&g_dm); for(int i=0;i<3;i++) if(g_dns[i].n&&!strcmp(g_dns[i].host,host)&&secs()-g_dns[i].t<60){ int n=g_dns[i].n; memcpy(o,g_dns[i].a,sizeof g_dns[i].a); mutexUnlock(&g_dm); return n; } mutexUnlock(&g_dm);
    struct addrinfo h,*r=NULL; memset(&h,0,sizeof h); h.ai_family=AF_INET; h.ai_socktype=SOCK_STREAM; int n=0;
    for(int t=0;t<2&&!n&&!net_quit;t++){ if(t) svcSleepThread(300000000LL); errno=0; int g=getaddrinfo(host,port,&h,&r);      // once more after a moment: just after waking up the console isn't always ready
        if(g==0&&r){ for(struct addrinfo*q=r;q&&n<4;q=q->ai_next) if(q->ai_family==AF_INET&&q->ai_addr) o[n++]=((struct sockaddr_in*)q->ai_addr)->sin_addr; freeaddrinfo(r); r=NULL; }
        if(!n){ snprintf(why,wn,"%s, %d/%d",g?gai_strerror(g):"no IPv4 address",g,errno); struct hostent*e=gethostbyname(host); if(e&&e->h_addrtype==AF_INET) for(int i=0;i<4&&e->h_addr_list[i];i++) memcpy(&o[n++],e->h_addr_list[i],sizeof*o); } }
    if(!n) return 0;
    mutexLock(&g_dm); int k=0; for(int i=0;i<3;i++){ if(!strcmp(g_dns[i].host,host)){ k=i; break; } if(g_dns[i].t<g_dns[k].t) k=i; }
    snprintf(g_dns[k].host,sizeof g_dns[k].host,"%s",host); memcpy(g_dns[k].a,o,sizeof g_dns[k].a); g_dns[k].n=n; g_dns[k].t=secs(); mutexUnlock(&g_dm); return n; }
static void forget(const char*host){ mutexLock(&g_dm); for(int i=0;i<3;i++) if(!strcmp(g_dns[i].host,host)) g_dns[i].n=0; mutexUnlock(&g_dm); }

int net_open(const NetAddr*a,int connect_ms,int wait_sec,NetErr*e){
    if(e) memset(e,0,sizeof*e); struct in_addr ip[4]; memset(ip,0,sizeof ip); char why[90]=""; int n=lookup(a->host,a->port,ip,why,sizeof why);
    if(!n){ char m[200]; snprintf(m,sizeof m,"that name can't be found. Check the spelling, and that the console is online (%s)",why); return fail(e,NE_DNS,m); }
    double until=secs()+connect_ms/1000.0; int fd=-1, err=ETIMEDOUT, port=atoi(a->port);
    for(int i=0;i<n&&fd<0;i++){ struct sockaddr_in sa; memset(&sa,0,sizeof sa); sa.sin_family=AF_INET; sa.sin_port=htons((uint16_t)port); sa.sin_addr=ip[i];
        int s=socket(AF_INET,SOCK_STREAM,0); if(s<0) return fail(e,NE_CONN,"no free connection"); if(s>=NFD){ close(s); return fail(e,NE_CONN,"no free connection"); }
        int rb=1<<21; setsockopt(s,SOL_SOCKET,SO_RCVBUF,&rb,sizeof rb); int one=1; setsockopt(s,IPPROTO_TCP,TCP_NODELAY,&one,sizeof one);
        fcntl(s,F_SETFL,O_NONBLOCK); int ok=connect(s,(struct sockaddr*)&sa,sizeof sa)==0; double to=n>1&&i<n-1?secs()+(until-secs())/(n-i):until;
        if(!ok&&errno!=EINPROGRESS) err=errno;
        else while(!ok){ if(net_quit){ close(s); return fail(e,NE_QUIT,"stopped"); } if(secs()>to){ err=ETIMEDOUT; break; }
            struct pollfd p={.fd=s,.events=POLLOUT}; int r=poll(&p,1,100); if(r==0) continue; int se=0; socklen_t sl=sizeof se; if(r<0||getsockopt(s,SOL_SOCKET,SO_ERROR,&se,&sl)<0) se=se?se:EIO; if(se){ err=se; break; } ok=1; }
        if(ok) fd=s; else close(s); }
    if(fd<0){ forget(a->host); char m[120]; if(err==ECONNREFUSED) snprintf(m,sizeof m,"nothing is listening on port %s",a->port); else if(err==ETIMEDOUT) snprintf(m,sizeof m,"no answer on port %s",a->port); else snprintf(m,sizeof m,"%s",strerror(err)); return fail(e,NE_CONN,m); }
    if(a->tls){ Tls*t=tls_open(fd,a,secs()+(connect_ms>8000?connect_ms:8000)/1000.0,e); if(!t){ close(fd); return -1; } g_t[fd]=t; }
    fcntl(fd,F_SETFL,0);                                  // waiting is fine again. Set outright: asking for the old flags first can fail on the console
    struct timeval tv={.tv_sec=wait_sec,.tv_usec=0}; setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv); if(wait_sec<20) tv.tv_sec=20; setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof tv);
    return fd; }
ssize_t net_recv(int s,void*b,size_t n){
    Tls*t=s>=0&&s<NFD?g_t[s]:NULL; if(!t) return recv(s,b,n,0); if(!n) return 0;
    int r=mbedtls_ssl_read(&t->ssl,b,n); if(r>0) return r; if(r==0||r==MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY||r==MBEDTLS_ERR_SSL_CONN_EOF) return 0;
    errno=r==MBEDTLS_ERR_SSL_WANT_READ||r==MBEDTLS_ERR_SSL_WANT_WRITE?EAGAIN:r==MBEDTLS_ERR_NET_CONN_RESET?ECONNRESET:EIO; return -1; }
ssize_t net_send(int s,const void*b,size_t n){
    Tls*t=s>=0&&s<NFD?g_t[s]:NULL; if(!t) return send(s,b,n,0); if(!n) return 0;
    int r=mbedtls_ssl_write(&t->ssl,b,n); if(r>=0) return r; errno=r==MBEDTLS_ERR_SSL_WANT_READ||r==MBEDTLS_ERR_SSL_WANT_WRITE?EAGAIN:ECONNRESET; return -1; }
void net_close(int s){
    if(s<0) return; Tls*t=s<NFD?g_t[s]:NULL; if(t){ g_t[s]=NULL; mutexLock(&g_m); tls_free(t); mutexUnlock(&g_m); } close(s); }    // no goodbye message: it could wait for a slow network, and every request ends its connection anyway
void net_wait(int s,int ms){ struct timeval tv={.tv_sec=ms/1000,.tv_usec=(ms%1000)*1000}; setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv); }

int net_private(const char*h){
    struct in_addr a; if(inet_pton(AF_INET,h,&a)==1){ uint32_t v=ntohl(a.s_addr); return (v>>24)==10||(v>>24)==127||(v>>20)==0xAC1||(v>>16)==0xC0A8||(v>>16)==0xA9FE||(v>>22)==(100u<<2|1); }
    const char*d=strrchr(h,'.'); if(!d) return 1; static const char*L[]={".local",".lan",".home",".internal",".arpa",".localdomain"}; for(int i=0;i<6;i++) if(!strcasecmp(d,L[i])) return 1; return 0; }
int net_parse(const char*in,NetAddr*o){
    memset(o,0,sizeof*o); while(isspace((unsigned char)*in)) in++; int scheme=0; struct in_addr ip;
    if(!strncasecmp(in,"https:",6)){ scheme=2; in+=6; } else if(!strncasecmp(in,"http:",5)){ scheme=1; in+=5; } if(scheme) while(*in=='/'||*in==' ') in++;
    char h[200]; int n=0; while(*in&&!strchr("/?# \t\r\n",*in)&&n<199) h[n++]=*in++; h[n]=0; if(!strncmp(in,"//",2)) return 0; if(isspace((unsigned char)*in)){ while(isspace((unsigned char)*in)) in++; if(*in) return 0; } char*c=strrchr(h,'@'); if(c) memmove(h,c+1,strlen(c+1)+1);     // the page's path isn't needed
    int port=0; c=strchr(h,':'); if(c){ *c=0; char*e; long p=strtol(c+1,&e,10); if(e!=c+1){ if(*e||p<1||p>65535) return 0; port=(int)p; } else if(*e) return 0; }
    n=(int)strlen(h); while(n&&h[n-1]=='.') h[--n]=0; if(!n||n>126||h[0]=='-'||h[0]=='.') return 0; for(int i=0;i<n;i++) if(!isalnum((unsigned char)h[i])&&h[i]!='.'&&h[i]!='-'&&h[i]!='_') return 0;
    if(scheme) o->tls=scheme==2; else o->tls=port==443||(!port&&!net_private(h)&&inet_pton(AF_INET,h,&ip)!=1);        // a public name without a port: https
    if(!port) port=o->tls?443:scheme==1?80:8080; for(int i=0;i<=n;i++) o->host[i]=(char)tolower((unsigned char)h[i]); snprintf(o->port,sizeof o->port,"%d",port); return 1; }
void net_text(const NetAddr*a,char*o,int n){
    if(!a->host[0]) snprintf(o,n,"(not set)"); else if(a->tls) snprintf(o,n,!strcmp(a->port,"443")?"https://%s":"https://%s:%s",a->host,a->port);
    else if(!strcmp(a->port,"80")) snprintf(o,n,"http://%s",a->host); else snprintf(o,n,"http://%s:%s",a->host,a->port); }
void net_hosthdr(const NetAddr*a,char*o,int n){ snprintf(o,n,!strcmp(a->port,a->tls?"443":"80")?"%s":"%s:%s",a->host,a->port); }
