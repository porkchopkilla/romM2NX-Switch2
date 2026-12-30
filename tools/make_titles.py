#!/usr/bin/env python3
"""Builds source/titles_db.h: which titles are the same game under another name in another region
("Ab durch die Hecke" = "Over the Hedge"). Used by "Hide duplicate titles". Only needed to refresh it:

    python3 tools/make_titles.py            (downloads the lists to tools/cache first)

Sources: libretro-database (CC BY-SA 4.0), for the cartridge codes, which differ only in their last letter
between regions, and unexpectedpanda's Retool clone lists (BSD-3-Clause), for titles matched by hand.
"""
import collections, json, os, re, sys, unicodedata, urllib.parse, urllib.request
HERE = os.path.dirname(os.path.abspath(__file__)); CACHE = os.path.join(HERE, 'cache'); OUT = os.path.join(HERE, '..', 'source', 'titles_db.h')
LIBRETRO = 'https://raw.githubusercontent.com/libretro/libretro-database/master/metadat/'
RETOOL = 'https://raw.githubusercontent.com/unexpectedpanda/retool-clonelists-metadata/main/clonelists/'
# table name, RomM slugs, Retool lists, libretro list + kind of code in it
SYS = [
 ('nds', 'nds ds nintendo-ds nintendo-dsi', ['Nintendo - Nintendo DS (No-Intro)', 'Nintendo - Nintendo DSi (No-Intro)'], [('no-intro/Nintendo - Nintendo DS', 'cart'), ('no-intro/Nintendo - Nintendo DSi', 'cart')]),
 ('gba', 'gba', ['Nintendo - Game Boy Advance (No-Intro)'], [('no-intro/Nintendo - Game Boy Advance', 'cart')]),
 ('n3ds', '3ds n3ds new-nintendo-3ds nintendo-3ds', ['Nintendo - Nintendo 3DS (No-Intro)', 'Nintendo - New Nintendo 3DS (No-Intro)', 'Nintendo - Nintendo 3DS (Digital) (No-Intro)'], [('no-intro/Nintendo - Nintendo 3DS', 'ctr')]),
 ('n64', 'n64', ['Nintendo - Nintendo 64 (No-Intro)'], [('no-intro/Nintendo - Nintendo 64', 'cart')]),
 ('ngc', 'ngc gc gamecube', ['Nintendo - GameCube (Redump)'], [('redump/Nintendo - GameCube', 'disc')]),
 ('wii', 'wii', ['Nintendo - Wii (Redump)'], [('redump/Nintendo - Wii', 'disc')]),
 ('wiiu', 'wiiu', ['Nintendo - Wii U (Redump)'], []),
 ('gbc', 'gb gbc', ['Nintendo - Game Boy (No-Intro)', 'Nintendo - Game Boy Color (No-Intro)'], []),
 ('nes', 'nes famicom fds', ['Nintendo - Nintendo Entertainment System (No-Intro)', 'Nintendo - Family Computer Disk System (No-Intro)'], []),
 ('snes', 'snes sfam', ['Nintendo - Super Nintendo Entertainment System (No-Intro)'], []),
 ('psx', 'psx ps ps1', ['Sony - PlayStation (Redump)'], []),
 ('ps2', 'ps2', ['Sony - PlayStation 2 (Redump)'], []),
 ('ps3', 'ps3', ['Sony - PlayStation 3 (Redump)'], []),
 ('psp', 'psp', ['Sony - PlayStation Portable (Redump)', 'Non-Redump - Sony - PlayStation Portable (No-Intro)'], []),
 ('vita', 'psvita vita', ['Sony - PlayStation Vita (PSN) (Content) (No-Intro)', 'Unofficial - Sony - PlayStation Vita (No-Intro)'], []),
 ('genesis', 'genesis genesis-slash-megadrive megadrive md', ['Sega - Mega Drive - Genesis (No-Intro)'], []),
 ('sms', 'sms mastersystem', ['Sega - Master System - Mark III (No-Intro)'], []),
 ('gg', 'gamegear gg', ['Sega - Game Gear (No-Intro)'], []),
 ('segacd', 'segacd sega-cd', ['Sega - Mega CD & Sega CD (Redump)'], []),
 ('saturn', 'saturn', ['Sega - Saturn (Redump)'], []),
 ('dc', 'dc dreamcast', ['Sega - Dreamcast (Redump)'], []),
 ('pce', 'tg16 turbografx16--1 turbografx16 pcengine pce', ['NEC - PC Engine - TurboGrafx-16 (No-Intro)'], []),
 ('xbox', 'xbox', ['Microsoft - Xbox (Redump)'], []),
 ('x360', 'xbox360', ['Microsoft - Xbox 360 (Redump)'], []),
]
JUNK = re.compile(r'\((Video|[^)]*Broadcast[^)]*|[^)]*Proto[^)]*|Beta[^)]*|[^)]*Demo[^)]*|Unl|Pirate|Aftermarket|Homebrew|[^)]*Program|Sample|Kiosk[^)]*|Alt[^)]*|Hack|Debug[^)]*|Addon)\)|\[BIOS\]')

def squash(s):                         # must do what squash() in dupes.c does
    s = s.strip()
    if s[:4].lower() == 'the ': s = s[4:]
    s = re.sub(r', the(?![a-z0-9])', '', s, flags=re.I); out = ''
    for ch in s:
        if ch == '&': out += 'and'
        elif ord(ch) < 128: out += ch.lower() if ch.isalnum() else ''
        elif ord(ch) < 0x180: out += {'ß': 's', 'æ': 'a', 'Æ': 'a', 'ø': 'o', 'Ø': 'o', 'đ': 'd', 'ł': 'l', 'Ł': 'l', 'œ': 'o', 'Œ': 'o'}.get(ch) or ''.join(c.lower() for c in unicodedata.normalize('NFD', ch) if ord(c) < 128 and c.isalnum())
        else: out += ch
    return out
def h32(s):
    h = 1469598103934665603
    for b in s.encode(): h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return (h ^ (h >> 32)) & 0xFFFFFFFF
def get(url, name):
    p = os.path.join(CACHE, name.replace('/', '_'))
    if not os.path.exists(p):
        os.makedirs(CACHE, exist_ok=True); data = urllib.request.urlopen(url).read(); open(p, 'wb').write(data)
    return open(p, encoding='utf-8', errors='replace').read()
base = lambda n: re.split(r' [(\[]', n, maxsplit=1)[0]
def regions(n):
    m = re.search(r' \(([^)]*)\)', n); return {x.strip() for x in m[1].split(',')} & {'USA', 'Europe', 'Japan', 'Germany', 'France', 'Spain', 'Italy', 'Korea', 'World'} if m else set()
def code(serial, kind):
    for x in re.split(r'[,\s]+', serial):
        m = re.fullmatch({'cart': r'([A-Z0-9]{3})[A-Z0-9]', 'ctr': r'(?:CTR|KTR)-[A-Z0-9]-([A-Z0-9]{3})[A-Z0-9](?:-.*)?', 'disc': r'(?:DL-)?(?:DOL|RVL)-([A-Z0-9]{3})[A-Z0-9](?:-.*)?'}[kind], x)
        if m and m[1] not in ('NTR', '000', 'XXX'): yield m[1]
class Sets:
    def __init__(s): s.p = {}
    def f(s, x):
        s.p.setdefault(x, x)
        while s.p[x] != x: s.p[x] = s.p[s.p[x]]; x = s.p[x]
        return x
    def join(s, a, b): s.p[s.f(a)] = s.f(b)
    def all(s):
        d = collections.defaultdict(set)
        for x in list(s.p): d[s.f(x)].add(x)
        return [v for v in d.values() if len(v) > 1]

COMMON = {'game', 'games', 'with', 'edition', 'version', 'disc', 'disk', 'demo', 'collection', 'nintendo', 'sports', 'super', 'pack', 'deluxe', 'special', 'your', 'world', 'party', 'kids', 'adventure', 'adventures', 'official', 'from', 'interactive', 'multi'}
# checked by hand: these codes are right although the names share no word
SURE = {'nds': 'YBN TMT B38 ABJ AOS YJG KSL KDX K59 KZ6 KUM KWC KA2 KSR KP6 KSP KNR KHD KTB KTP KPN KTR K5K KGU KZO KRG KAM KSU KNA KDZ Z2A KMZ KUW',
        'gba': 'BLP BWB', 'n3ds': 'AKM', 'n64': 'NJP', 'ngc': 'GBI G4B G3A GKL GLO GAB GYA', 'wii': 'ROW RL2 RYL SJF SPM'}
# and these share a code but not their songs or contents
OTHER = re.compile(r'^(U-Sing|We Sing|Voice|Karaoke|Interactive Multi-Game|Gekkan Nintendo|Arceus Distribution)')
def words(n):
    t = ''.join(c for c in unicodedata.normalize('NFD', base(n)).lower() if ord(c) < 128)
    return {w for w in re.findall(r'[a-z]{4,}|[0-9]{2,}', t)} - COMMON
def alike(v, names, hand):             # split what one code holds into titles that share a word
    s = Sets(); w = {q: set().union(*(words(n) for n in names[q])) for q in v}; v = sorted(v)
    for i, a in enumerate(v):
        s.f(a)
        for b in v[i + 1:]:
            if w[a] & w[b] or (a in hand.p and b in hand.p and hand.f(a) == hand.f(b)): s.join(a, b)
    return s.all()

def build(name, lists, dats, talk):
    hand = Sets(); group = {}; crc = {}; skipped = 0
    for l in lists:
        for v in json.loads(get(RETOOL + urllib.parse.quote(l + '.json'), l + '.json')).get('variants', []):
            t = []
            for x in v.get('titles', []):
                if x.get('nameType', 'short') != 'short' or x.get('filters') or '(' in x['searchTerm']: skipped += 1; continue
                q = squash(x['searchTerm'])
                if q: t.append(q)
            # a title in two groups stands for two games: then the name alone says nothing
            for q in t: group.setdefault(q, set()).add((l, v['group'])); hand.p.setdefault(q, q)
    amb = {q for q, g in group.items() if len({squash(x[1]) for x in g}) > 1}
    for l in lists:
        by = collections.defaultdict(list)
        for q, g in group.items():
            if q in amb: continue
            for a, b in g: by[squash(b)].append(q)
        for v in by.values():
            for q in v: hand.join(q, v[0])
    # cartridge codes
    link = Sets(); names = collections.defaultdict(set); crcs = collections.defaultdict(set); entries = []
    for path, kind in dats:
        fam = collections.defaultdict(set)
        for g in re.split(r'\ngame \(', get(LIBRETRO + urllib.parse.quote(path) + '.dat', path + '.dat'))[1:]:
            n = re.search(r'name "(.*?)"\n', g)[1]; s = re.search(r'\tserial "(.*?)"', g); c = re.search(r' crc ([0-9A-Fa-f]{8})', g); q = squash(base(n)); entries.append((n, q))
            if c and kind != 'disc': crcs[q].add(int(c[1], 16))
            if JUNK.search(n) or OTHER.search(n) or not s or not q: continue
            names[q].add(n)
            for k in code(s[1], kind): fam[k].add(q)
        for k, v in fam.items():
            ok = [v] if k in SURE.get(name, '').split() and len(v) > 1 else alike(v, names, hand)
            if talk and len(v) > 1 and (len(ok) != 1 or ok[0] != v): print('  unlike', name, k, [sorted(names[q])[0] for q in sorted(v)])
            for g in ok:
                g = sorted(g)
                for q in g: link.join(q, g[0])
    dropped = 0; new = []
    for v in link.all():
        known = {hand.f(q) for q in v if q in hand.p and q not in amb}; where = collections.defaultdict(set)
        if len(known) == 1 and all(q in hand.p for q in v): continue
        for q in v:
            for n in names[q]:
                for r in regions(n): where[r].add(hand.f(q) if q in hand.p else q)
        # the same region under two names, or two games in the hand-made list: don't believe the code
        if len(known) > 1 or any(len(x) > 1 for x in where.values()):
            dropped += 1
            if talk: print('  dropped', name, [sorted(names[q])[0] for q in v])
            continue
        new.append(v)
        if talk: print('  code only', name, [sorted(names[q])[0] for q in v])
    for v in new:
        v = sorted(v)
        for q in v: hand.join(q, v[0])
    fams = [sorted(v) for v in hand.all()]; fams.sort()
    T = {}
    for i, v in enumerate(fams, 1):
        for q in v:
            k = h32(q); assert T.get(k, i) == i, 'hash clash ' + q; T[k] = i
    clash = {h32(q) for _, q in entries if q not in hand.p} & set(T); assert not clash, clash
    C = {}
    for i, v in enumerate(fams, 1):
        for q in v:
            for c in crcs.get(q, ()): C[c] = 0 if C.get(c, i) != i else i
    C = {k: v for k, v in C.items() if v}
    print('%-8s %4d games with other names, %5d titles, %5d checksums, %2d codes not believed, %3d list entries skipped, %d ambiguous' % (name, len(fams), len(T), len(C), dropped, skipped, len(amb)))
    return T, C

def main():
    talk = '-v' in sys.argv; o = ['// Made by tools/make_titles.py, do not edit. Titles that are the same game under another name.',
         '// Data: libretro-database (CC BY-SA 4.0) and the Retool clone lists, Copyright (c) 2022, unexpectedpanda (BSD-3-Clause, see assets/ATTRIBUTION.md).']
    rows = []
    for name, slugs, lists, dats in SYS:
        T, C = build(name, lists, dats, talk)
        for tag, D in (('t', T), ('c', C)):
            if not D: continue
            k = sorted(D)
            for ty, nm, vals in (('uint32_t', 'k', ['0x%X' % x for x in k]), ('uint16_t', 'f', [str(D[x]) for x in k])):
                o.append('static const %s %s%s_%s[]={' % (ty, tag, nm, name))
                for i in range(0, len(vals), 24): o.append(','.join(vals[i:i + 24]) + ',')
                o.append('};')
        rows.append('    {" %s ",tk_%s,tf_%s,%d,%s,%s,%d},' % (slugs, name, name, len(T), 'ck_' + name if C else '0', 'cf_' + name if C else '0', len(C)))
    o += ['static const struct { const char*slugs; const uint32_t*tk; const uint16_t*tf; int nt; const uint32_t*ck; const uint16_t*cf; int nc; } TDB[]={'] + rows + ['};', '']
    open(OUT, 'w', encoding='utf-8').write('\n'.join(o))
main()
