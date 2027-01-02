# Platform icons

`icons.pak` holds the console and controller icons from the [RomM](https://github.com/rommapp/romm)
project (`frontend/assets/platforms`), scaled down and packed by `tools/make_icons.py`.

- RomM's icons: Copyright The RomM Project, [AGPL-3.0](https://github.com/rommapp/romm/blob/master/LICENSE).
- Some of them come from the Libretro / RetroArch project, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/):
  appleii, arcadia-2001, astrocade, atari-st, atari8bit, atomiswave, bbcmicro, c-plus-4, chihiro, colecovision,
  creativision, e-reader, fairchild-channel-f, gizmondo, hyperscan, leappad, loopy, new-nintendo-3ds, nuon, pc-fx,
  pocket-challenge-v2, pocket-challenge-w, sg1000, sharp-x68000, study-box, turbografx-cd, vic-20, vsmile, wasm-4,
  supervision, zod, zxs.
- `ps5` by Zacksly, [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/).

Changes: trimmed, resized to 176 px and reduced to 192 colours.

## Regional titles

`source/titles_db.h` says which titles are the same game under another name. `tools/make_titles.py` makes it from:

- [libretro-database](https://github.com/libretro/libretro-database), No-Intro and Redump lists,
  [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/). Changes: only the titles that differ between
  regions are kept, as checksums, grouped by cartridge or disc code.
- [Retool clone lists](https://github.com/unexpectedpanda/retool-clonelists-metadata), under this license:

```
BSD 3-Clause License

Copyright (c) 2022, unexpectedpanda
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## Certificate authorities

`assets/ca.pak` holds the authorities trusted for `https://` servers. It is Mozilla's list as packaged by
[certifi](https://github.com/certifi/python-certifi) 2026.11.20, under the
[Mozilla Public License 2.0](https://www.mozilla.org/MPL/2.0/), stored as plain DER certificates by `tools/make_ca.py`.

## Archives

- `source/lzma` is part of the [LZMA SDK](https://www.7-zip.org/sdk.html) by Igor Pavlov, which is in the public domain.
  Unchanged; checksums come from zlib instead of the SDK's own code.
- `source/unrar/dmc_unrar.c` is [dmc_unrar](https://github.com/DrMcCoy/dmc_unrar) 1.8.0, Copyright (c) 2017, 2019-2020, 2026 by Sven Hesse,
  under the [GNU General Public License](../source/unrar/COPYING), version 2 or any later version. The RAR formats belong
  to Alexander Roshal. Changes: a file with a blank date no longer reads outside a table. The size limits are set in
  `source/unpack_rar.c`.
