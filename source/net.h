// SPDX-License-Identifier: GPL-3.0-or-later
// Author: porkchopkiller
// Connections to the RomM server: plain http, or https with the certificate checked.
#pragma once
#include <stddef.h>
#include <sys/types.h>
typedef struct { char host[128], port[8]; int tls; char pin[65]; } NetAddr;     // pin: SHA-256 of a certificate the user chose to trust ("" = none)
enum { NE_OK, NE_DNS, NE_CONN, NE_TLS, NE_CERT, NE_QUIT };
typedef struct { int code; int clock; char text[200]; char fp[65]; char name[100]; } NetErr;   // text: why, for people. For NE_CERT: the certificate's fingerprint and name, and whether the console's clock is the cause
// Opens a connection. Returns a socket for the calls below, or -1 with *e filled in (e may be NULL). Safe on any thread.
int     net_open(const NetAddr*a,int connect_ms,int wait_sec,NetErr*e);
ssize_t net_recv(int s,void*b,size_t n);          // like recv()/send()/close(), encrypted if the connection is
ssize_t net_send(int s,const void*b,size_t n);
void    net_close(int s);
void    net_wait(int s,int ms);                   // how long net_recv() waits before giving up with EAGAIN
extern volatile int net_quit;                     // set it to make connections being opened stop early
// "romm.example.com", "https://romm.example.com:8443/", "192.168.1.50:9024"... 1 = understood.
int     net_parse(const char*in,NetAddr*o);
void    net_text(const NetAddr*a,char*o,int n);   // the other way round, as short as it can be
void    net_hosthdr(const NetAddr*a,char*o,int n);
int     net_private(const char*host);             // an address inside a home network
