# Contributing to romM2NX

Thanks for your interest! A few notes to keep things smooth.

## Scope

romM2NX is a client for your **own** RomM server. Please keep issues and pull
requests within that line — nothing that distributes games or other
copyrighted content.

## Building

See **Build it yourself** in the [README](README.md). You'll need the
devkitPro toolchain plus the Ounce / Switch 2 devkit (`libounce` /
`switch2_rules`), then:

```sh
export DEVKITPRO=/opt/devkitpro
make clean && make
```

The code is plain C, using libnx, EGL/GLES, stb and cJSON:

- `source/main.c`: the app itself (screens, networking, downloads, launching).
- `source/sv_emu.c`: where each emulator keeps saves and states, and how they travel.
- `source/sv_fmt.c`: the file formats behind that (zip, RZIP, disc ids, PS2 memory cards).
- `source/unpack*.c`: reading `.zip`, `.7z` and `.rar`. `source/lzma` and `source/unrar` are other people's libraries, see [ATTRIBUTION](assets/ATTRIBUTION.md).
- `source/icons.c` + `assets/icons.pak`: the platform icons.

`sv_emu.c` and `sv_fmt.c` use no console APIs, so they can be compiled and tested on a PC.

## Pull requests

- Keep changes focused and describe what you tested on-device.
- Match the existing style of the file you're editing.
- If you touch saves, never overwrite a file without going through `sv_restore()`, which backs it up first.
- If you touch saving/loading of settings, remember `config.ini` is read by
  older builds too — add new keys, don't repurpose old ones.

## Reporting bugs

Open an issue with your console/firmware, the romM2NX version (shown in the
bottom-right of the Settings tab), what you did, and what happened. Logs from
`sdmc:/switch/romm/` help a lot.
