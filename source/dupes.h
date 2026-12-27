// Finds versions of the same game in a library and picks the one to show for a preferred region.
// Only decides what is listed: nothing here touches a file.
#pragma once
#include <stdint.h>
typedef struct {
    uint64_t sys, title;                 // the system, and the file's own title without tags
    int meta;                            // the server's match (0 = none)
    int family;                          // built-in list of regional titles (0 = not in it)
    uint32_t regions;                    // bit per region named in the file
    int disc, rev, tags;                 // disc number, revision, number of other tags
    uint8_t meta_ok, junk, english;      // the match fits the file's title; a demo, beta or bad dump; has English
} DupInfo;
// names[0] is the title the server shows, the rest are other names it knows the game by.
void dup_parse(DupInfo*d,const char*slug,const char*fsname,const char*const*names,int nnames,const char*const*regions,int nregions,int meta,const char*crc);
// crc: the server's checksum of the file, finds renamed files (may be NULL).
// pref[i]: region option for item i (0 = leave alone). hide[i] becomes 1 for the versions to leave out,
// shown[i] the item listed in its place (itself if it is listed).
int  dup_mark(const DupInfo*const*it,const uint8_t*pref,int n,uint8_t*hide,int*shown);
int  dup_options(void);                  // number of options, option 0 is "off"
const char* dup_code(int opt);           // saved in the settings file
const char* dup_label(int opt);          // shown on screen
int  dup_option(const char*code);        // 0 if unknown
