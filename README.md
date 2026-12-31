# romM2NX

A native [RomM](https://github.com/rommapp/romm) client for the jailbroken **Nintendo Switch 2** (kaiHEN / Ounce homebrew). Browse your self-hosted RomM library on the console, download games straight to the SD card, hand them off to your emulators, and keep your saves in sync with your server, all from one place. And yes, this works with your own switch 2 .nup files stored on your server.

> **Status:** beta — **v2.2.0-beta.2**, a test build. For everyday use, get the [latest stable release](../../releases/latest). To test this one, turn on **Beta updates** in *Settings → Server setup*, or download it from the [releases page](../../releases).

<p align="center">
  <img src="docs/screenshots/slideshow.gif" width="860" alt="Slideshow of romM2NX on a Switch 2: the systems screen, a game's page and the settings">
</p>

**Jump to:** [New in 2.2.0](#new-in-220) · [Features](#features) · [Setup guide](#setup-guide) · [Everyday use](#everyday-use) · [Saves & states](#saves--states) · [Troubleshooting](#troubleshooting) · [Build it yourself](#build-it-yourself) · [Roadmap](#roadmap)

---

## ⚠️ What this is (and isn't)

romM2NX is **only a client for your own RomM server**. The app contains **no games and no game artwork**; covers come from your server. To use it you bring:

- your own [RomM](https://github.com/rommapp/romm) server, at home or reachable over `https://`, and
- your own legally obtained game files, that you added to that server.

Please don't use it, or open issues/requests, for piracy. This project won't add anything that distributes games.

---

## New in 2.2.0

- **Play away from home.** The server address takes `https://` now, for browsing, covers, downloads and saves. [How to set it up](#7-play-away-from-home-optional)
- **Unzip games** on the console: `.zip`, `.7z` and `.rar`, by hand or after every download. [How it works](#8-unzip-games-optional)
- **Open a game's page from the Downloads tab** with **A** or a tap.
- **Test server connection** also checks your login, and says what is wrong when something is.
- **Your login stays saved** when a proxy answers with an error page or a redirect.

## New in 2.1.0

> [!IMPORTANT]
> **Coming from 2.0.0 or older? Please update.** In those versions a download over 32 MB could finish with part of the file in the wrong place and still say it was complete. If a game doesn't load or its zip is damaged, delete it and download it again with this version.

- **Big libraries load completely.** Lists stopped at 1,000 games or fewer and then lagged. Now there is no limit.
- **Covers no longer go blank** after the first 256, and ones that fail are tried again.
- **Hide duplicate titles** lists each game once, in the region you prefer, even when its title was translated. [How it chooses](#6-hide-duplicate-titles-optional)
- **Cover arts for your emulators:** download the covers of your installed games straight into an emulator's own folder. [How to set it up](#5-cover-arts-for-your-emulators-optional)
- **Delete an emulator** you no longer use, and unticked consoles are now really unassigned.
- **Missing downloads checks every game.** It only looked at the first 50 of each system.
- **Faster, sturdier downloads:** stalled connections are reopened after a second, and a download survives Wi-Fi dropping out for up to a minute and a half.

The full list is in the app, under *Settings → What's new*.

---

## Features

- **Save & save-state sync** — every game has a **Saves & states** screen showing what's on the console next to what's on your RomM server, and copies either way. See [how it works](#saves--states).
- **Browse your RomM library** in native 1080p — systems as cards or a list with RomM's own controller icons, games as a cover grid or a clean title list with the cover, size and description beside it (**Y** switches views).
- **Nine looks and 20 accent colors** — RomM, Cover Colors (the app takes its colors from the selected game), Acrylic, Brutal, Midnight, Daylight, Synthwave, Terminal and Pocket, under *Settings → Look*.
- **Fast downloads** straight to the SD card — multi-stream chunked transfers, a download queue that skips duplicates and games you already have, live progress, speed and time left. Files are written as `.part` and renamed only when complete, so an interrupted download is never mistaken for an installed game. On the **Downloads** tab, *A* opens the game's page, *Minus* deletes a file and *Y* clears the queue.
- **Launch straight into a game** — press **RS** in the library (or *Play* on the game screen) and the game boots directly: RetroArch chain-loads the matching core, SW2PS2 boots through its `launch.json`, and anything else is handed the ROM. Each emulator has a **Launch into** setting (the game, or the emulator's own menu) for launchers that can't boot a title directly.
- **Find what's missing** — *Settings → Missing downloads* checks every game of every system against your SD card, with counts, sizes and free space, and queues one, a whole system, or everything. Bulk downloads ask first, skip what doesn't fit on the card, and wait if the server stops answering.
- **SD free space, always in view**, and every delete needs a second press to confirm.
- **Search, filter & sort** — **X** searches a system (or everything, from the systems screen); **ZL** filters by installed state and **ZR** sorts. Accented titles match their plain spelling.
- **Add your own emulators** — a fresh install comes with RetroArch; add any other homebrew emulator (Dolphin, PPSSPP, SW2PS2, SW2SNES, melonDS, a Switch `.nup` launcher, etc.) through *Settings → Emulator settings → Add a new emulator*. Each gets its own launch path, folders, and assigned consoles, and can be deleted again from the same screen.
- **Automatic file routing** — when an emulator has a Games/ISO folder set, downloads for its assigned consoles are moved there automatically (e.g. PSP ISOs into PPSSPP's folder).
- **Any size of library** — long lists and covers load in the background while you scroll, with no limit on the number of games. Covers are kept on the SD card for next time.
- **Hide duplicate titles** — per emulator, list each game once in the region you prefer. See [how it chooses](#6-hide-duplicate-titles-optional).
- **Cover arts for your emulators** — each emulator can have a cover arts folder. *Download cover arts* then gets the covers of the games on your console, only for the systems that emulator runs. See [how to set it up](#5-cover-arts-for-your-emulators-optional).
- **Unzip games** — turn a `.zip`, `.7z` or `.rar` into the game itself, with a button on its page or automatically for the systems you choose. See [how it works](#8-unzip-games-optional).
- **Works away from home** — enter your server's `https://` address to browse, download and sync from anywhere. See [how to set it up](#7-play-away-from-home-optional).
- **Works offline as a launcher** — if the RomM server can't be reached, romM2NX opens straight to the games you've already downloaded, with their covers, and launches them with no connection.
- **Built-in updater** — *Settings → Check for updates* downloads the latest `.nro` from GitHub and restarts into it. An opt-in **beta channel** (in *Server setup*) includes pre-release builds.
- **Quality of life** — touch and L/R tab navigation, hold-to-repeat, smooth scrolling, hints on settings, cover caching, and a changelog (*Settings → What's new*).

## Setup guide

### What you need

- A Nintendo Switch 2 running the kaiHEN / Ounce homebrew stack, able to launch `.nro` homebrew.
- A [RomM](https://github.com/rommapp/romm) server the console can reach. Note its address (e.g. `http://192.168.1.50:9024`, or `https://romm.example.com`) and your login.
- The emulators you want to play with, already on the console.

### 1. Install

1. Download `romM2NX.nro` from the [latest release](../../releases/latest).
2. Copy it onto the SD card, e.g. to `/switch/romM2NX/romM2NX.nro`.
3. Start it from the homebrew menu.

You only do this once. After that, the app updates itself.

### 2. Connect to your server

The first launch asks for your RomM **server address** (`http://192.168.1.50:9024` or `https://romm.example.com`), checks that it answers, then asks for your **username** and **password**. You land in your library:

<p align="center"><img src="docs/screenshots/systems.jpg" width="760" alt="The systems screen: a card for each console with its controller icon, how many games the server has and how many are on this console"></p>

To change any of it later, or to test the connection, go to **Settings → Server setup**. Settings, including your login, are stored on the SD card in `sdmc:/switch/romm/config.ini`, so be careful who you share that file with.

### 3. Tell it which emulator plays what

Open **Settings → Emulator settings**.

- **RetroArch** is already there. romM2NX looks for it in the usual places and picks the core for each system by itself. It handles every system you don't give to another emulator. If it isn't found, set **RetroArch .nro path**.
- For anything else (PPSSPP, SW2PS2, Dolphin, SW2SNES, melonDS, a Switch `.nup` launcher...), choose **Add a new emulator**, give it a name, and then:
  1. Set its **.nro path** with the file browser.
  2. Set its **Games / ISO folder** if it only loads games from one folder, such as PPSSPP's `PSP/GAME`. Finished downloads are moved there.
  3. Open **Associated consoles** and tick the systems it should run: PS2 for SW2PS2, PSP for PPSSPP, GameCube and Wii for Dolphin.

> [!IMPORTANT]
> Step 3 is the one people miss. Until a system is ticked for an emulator, its games go to RetroArch, which can't run systems like PS2, PSP or Switch 2.

Unticking a system unassigns it. If you or RomM renamed a system, its old name is listed at the top as *not in your library any more*: untick it, or press **X** to clear all of those at once, then tick the new name.

**Delete this emulator** removes it from romM2NX after asking. The emulator, your games and your saves stay on the SD card, and its systems go back to RetroArch. RetroArch itself can't be deleted, because it plays everything that isn't assigned.

### 4. Make it yours

<p align="center"><img src="docs/screenshots/settings.jpg" width="760" alt="The settings screen, with the look and accent color pickers"></p>

Under **Settings**, press left and right on **Look** and **Accent color** to try the styles; the app changes right away. **Save backup** can send a game's save to your server after you've played it.

### 5. Cover arts for your emulators (optional)

For emulators that can show your own cover pictures. In that emulator's settings:

1. Tick its systems under **Associated consoles**.
2. Set **Cover arts folder** to the folder it reads covers from.
3. Press **Download cover arts**. It tells you how many covers it found and asks before downloading.

Only games that are on the console get a cover, and nothing is downloaded until both the systems and the folder are set.

Each picture is downloaded to `sdmc:/switch/romm/downloads/covers/<system name>/<game title>.png` and then moved to the emulator's folder, the same way games are, so there is only one copy of it. If it can't be moved, it stays in `covers`. Pictures can also be `.jpg`, depending on what your server has.

For **RetroArch**, choose its thumbnails folder. Covers are moved into `<playlist name>/Named_Boxarts/` there and renamed to what RetroArch looks for, so they show up in the playlists romM2NX makes.

### 6. Hide duplicate titles (optional)

If your library has the same games from several regions, open an emulator's settings and press left or right on **Hide duplicate titles** to choose a region, such as **USA (NTSC)**, **Europe (PAL)** or **Japan (NTSC-J)**. Its systems then list each game once.

- Your region comes first. If a game doesn't have it, a World version or the closest match is shown.
- Games that only came out in another region stay in the list.
- Everything already on your console stays in the list, whatever its region.
- Full games win over demos and betas, and newer revisions over older ones. The discs of a multi-disc game are kept apart.
- Translated and renamed titles count as the same game: *Ab durch die Hecke* (Germany) is *Over the Hedge* (USA). romM2NX has a built-in list of over 6,000 such games on 24 consoles, from the DS and PlayStation to the NES. For anything else it goes by your server's IGDB match, if the server knows both titles.
- *Missing downloads* skips hidden versions, and games you already have in another version.

It only changes what is listed. Nothing is deleted from the console or the server. It reads regions and titles from file names, so names like `Game (USA).nds` work best. For DS, 3DS, GBA and N64 games it also uses the checksums RomM calculated, so renamed files are often recognised too.

### 7. Play away from home (optional)

This needs a RomM server that you can already open over `https://` from outside, for example through a reverse proxy (nginx, Caddy, Traefik) or a Cloudflare Tunnel. RomM's own guide is [here](https://docs.romm.app/5.1.0/install/reverse-proxy/). romM2NX doesn't open your network up for you.

1. In **Settings → Server setup**, open **Server address** and enter it with `https://` in front, e.g. `https://romm.example.com`.
2. Press **Test server connection**. It checks the address and your login.

There is one address at a time. If the `https://` one also opens at home, you can leave it in all the time. For the fastest downloads at home, enter the local one instead, e.g. `http://192.168.1.50:9024`. Your games, saves and settings stay the same either way.

- **The certificate is checked** before your login is sent. Let's Encrypt, Cloudflare and other usual ones work right away. If you made your own, *Test server connection* shows its fingerprint and asks whether you trust it.
- **Use `https://`.** An `http://` address over the internet works after a warning, but your password and games travel unencrypted.
- **Extra login pages can't be used.** If something in front of RomM asks for its own login (Authelia, Cloudflare Access), it has to let romM2NX through to RomM's own login. The same goes for Cloudflare's browser checks.
- The server has to allow TLS 1.2, which nearly all do.

### 8. Unzip games (optional)

Some emulators run zipped games as they are, others need the game itself. There are two ways to unzip:

- **One game:** open its page and press **Unzip**, next to *Play*. If an archive can't be unzipped, the button says **Stays zipped** and why.
- **After every download:** in an emulator's settings, open **Unzip after download** and tick the systems you want. It is off for every system until you do. Games that are already on the console aren't touched, use the button for those.

`.zip`, `.7z` and `.rar` files with **one game inside** are unzipped. Everything else stays exactly as it is:

- **Files that aren't archives**, such as `.iso`, `.nds` or `.chd`. You can tick a system that has both.
- **Arcade games** (FBNeo, MAME, Neo Geo and so on). Their zip *is* the game, so arcade systems aren't in the list.
- **Archives with several files**, such as a `.cue` with its `.bin` files, because all of them are needed together.
- **Archives with a password**, or split into parts.

**It needs room for both for a moment.** The unzipped game is written next to the archive, its checksum is compared, and only then is the archive deleted. A 700 MB zip that holds a 1.2 GB game needs 1.2 GB free. If there isn't enough room, or anything goes wrong, the archive stays and romM2NX tells you why. The next download in the queue waits until unzipping is done.

You can carry on browsing meanwhile. Press the button again to stop. Closing romM2NX or starting another game stops it too, and leaves you with the archive. `.rar` and `.7z` files take longer than `.zip`.

## Everyday use

Pick a system, then a game, and press **A** to open its page:

<p align="center"><img src="docs/screenshots/game.jpg" width="760" alt="A downloaded game's page with Play, Saves and states, and Delete download"></p>

- **Download** fetches the game. You can keep browsing, and queue more. Progress is on the **Downloads** tab.
- **Play** starts it in the emulator you chose. **RS** does the same straight from the list.
- **Saves & states** copies saves to and from your server ([more below](#saves--states)).
- **Unzip** is there for a game that came as an archive ([more here](#8-unzip-games-optional)).
- **Delete download** asks for a second press, and only removes the game file. Your saves stay on the console, and the game stays on your server, ready to download again:

<p align="center"><img src="docs/screenshots/not-downloaded.jpg" width="760" alt="The same page after deleting the download: the save is still on the console and the game can be downloaded again"></p>

| Button | In the library |
|---|---|
| **A** / **B** | open / back |
| **RS** | play the selected game |
| **X** | search this system, or everything from the systems screen |
| **Y** | switch between covers or cards and a list |
| **ZL** / **ZR** | filter by installed / sort |
| **L** / **R** | switch tabs |
| **+** | exit |

You can also tap games, buttons and tabs, and drag to scroll.

## Saves & states

Open a game and choose **Saves & states**. The left side is this console, the right side is your server; **A** copies the selected item to the other side. **ZL/ZR** switches between game saves, save states and backups.

romM2NX finds the files the way each emulator really stores them, so there is normally nothing to set up:

| Emulator | Game saves | Save states |
|---|---|---|
| RetroArch | `.srm`, `.rtc` and friends, following `retroarch.cfg` and its per-core overrides; FBNeo's arcade files as one zip | every slot and the auto state, with pictures. Uploaded unpacked, so other clients and RomM's web player can use them |
| SW2NES, SW2SNES | `.srm` | every slot and the quick-resume state |
| SW2PS2 | this game's folders, taken out of the shared memory card and sent as their own `.ps2` card. Restoring puts them back without touching other games' saves | every slot and the quick-resume state |
| PPSSPP | this game's `SAVEDATA` folders, as one zip | every slot |
| Dolphin | GameCube saves (Slot A set to *GCI Folder*, Dolphin's default) and Wii saves, as a zip | every slot |
| melonDS | `.sav` | every slot |
| anything else | files named after the ROM in the folders you set for that emulator | same |

- **Nothing is lost.** Before a download replaces anything, romM2NX copies what was there to `sdmc:/switch/romm/backups` (the last 20 per game), and the **Backups** list can put it back. PS2 cards are checked before and after, and the last five whole cards are kept too, in `backups/ps2-cards`.
- **On the server**, saves go into RomM's `autosave` slot, which keeps older versions. States are named `Game [Switch 2].state1`, so they never replace another device's.
- States only load in the emulator that made them. romM2NX warns when they don't match.
- **Save backup** (*Settings*, off by default) sends a game's save to RomM after you've played it: start the game from romM2NX, and the next time romM2NX opens it uploads the save if it changed.
- PS2, PSP, GameCube and Wii saves are found by the id on the disc, read from `.iso`, `.cso`, `.bin`, `.pbp`, `.rvz`, `.wbfs`, `.gcz` and `.ciso` files, or from an id in the file name (`Game [SLUS-20552].chd`).
- **Switch and Switch 2 games** (`.nup` and the like) keep saves inside the console's own storage. romM2NX leaves those alone.

## Troubleshooting

- **A game opens RetroArch's menu, or the wrong emulator.** Its system isn't ticked under the right emulator's **Associated consoles**. If you rename a system on your server, tick it again.
- **It works at home but not outside.** An address like `192.168.1.50` only works on your home network; outside it has to be the `https://` one. Check that it opens in a phone's browser with Wi-Fi off, then press *Test server connection* to see what's wrong.
- **It says the certificate has expired or the date is wrong.** Check the console's date and time in System Settings. If it's right, renew the certificate on the server.
- **A save isn't listed.** Save once inside the game first. PS2, PSP, GameCube and Wii saves are matched by the id on the disc, so the game has to be downloaded. The screen shows the folder it looked in.
- **A restored save doesn't show up in the game.** The emulator probably resumed from an auto state. Reset the game from the emulator's menu.
- **GameCube saves aren't found.** Set Slot A to *GCI Folder* in Dolphin.
- **Space is missing after a cancelled download.** Look for a file ending in `.part` on the **Downloads** tab and delete it with **Minus**.
- **A game stayed zipped.** Its page says why. If the button does say **Unzip**, its system isn't ticked under *Unzip after download*. A second folder on your server for the same console is a system of its own, so tick that one too. If romM2NX says the archive is damaged, delete it and download it again; if it still is, the file on your server is damaged.
- **RetroArch crashes on a zipped game.** Unzip it with the button and try again.
- **The app stops at launch with error 2345-0001.** That build wasn't linked properly. Use the `.nro` from the release page, or run `make clean && make` again and look for `launch check: ok`.
- **A game shows its console instead of a cover.** Your server has no cover for it, or only one in a format that can't be shown. Check the game in RomM.
- **The same title is still listed twice.** Both may be on your console, or the file names say they are different games, which usually means RomM matched one of them wrongly.
- **Anything else:** open an issue and attach `sdmc:/switch/romm/log.txt`. It has your game titles and folder paths in it, but not your password.

## Updating

- **In-app:** *Settings → Check for updates*. romM2NX checks this repo's latest release; if a newer `.nro` is attached it downloads it with a progress window and then prompts you to restart straight into the new version — no manual file copying.
- **Beta channel:** turn on **Beta updates** under *Settings → Server setup* to also receive **pre-release** builds. Stable users never see pre-releases, so this is the safe way to test early builds. The *Check for updates* row shows when you're on the beta channel.
- **Manual:** download `romM2NX.nro` from the [latest release](../../releases/latest) and overwrite the one on your SD card.

## Build it yourself

romM2NX builds against the **Ounce devkit** (the Switch 2 homebrew toolchain: `libounce` / `switch2_rules`) on top of devkitPro's libnx.

Install the dependencies the app links against (mbedTLS for `https://` servers, curl for the updater, and zlib):

```sh
dkp-pacman -S switch-curl switch-mbedtls switch-zlib
```

Then build from the repo root:

```sh
export DEVKITPRO=/opt/devkitpro
make clean && make
```

This produces `romM2NX.nro` and should end with `launch check: ok`. `assets/icons.pak` (the platform icons) is linked in from the repo; `tools/make_icons.py` rebuilds it from a RomM checkout. `source/titles_db.h` (the regional titles behind *Hide duplicate titles*) is in the repo too; `python3 tools/make_titles.py` refreshes it from the latest lists. `assets/ca.pak` holds the certificate authorities for `https://`; `tools/make_ca.py` refreshes it.

> **Note on CI:** this repo includes a GitHub Actions workflow (`.github/workflows/build.yml`) that builds the `.nro` and attaches it to each tagged release. Because the Ounce / Switch 2 toolchain is **not** part of the public devkitPro Docker image, the workflow has a clearly-marked step where that toolchain must be installed into `$DEVKITPRO`. Until that step is filled in, CI builds will fail by design and releases are built locally and the `.nro` uploaded to the tag by hand.

## Versions

From 2.0.0 on, romM2NX uses [semantic versioning](https://semver.org): `2.0.1` for fixes, `2.1.0` for new features, and `2.1.0-beta.1` for test builds. Tag releases `V2.0.0`, like the earlier ones; the updater compares versions properly, so it never offers an older build, whatever order the releases are listed in.

## Roadmap

Done in 2.2.0:

- [x] Connect from outside your home network, over `https://`.
- [x] Unzip games on the console.
- [x] Open a game's page from the Downloads tab.

Done in 2.1.0:

- [x] Libraries of any size, with covers loading in the background.
- [x] Hide duplicate titles, by region.
- [x] Cover arts for each emulator.
- [x] Delete an emulator.

Done in 2.0.0:

- [x] Save and save-state sync, both ways, with backups.
- [x] PSP in-game folder saves.
- [x] Read `.cso` images (as well as `.iso`, `.bin`, `.pbp`, `.rvz`, `.wbfs`, `.gcz` and `.ciso`).
- [x] Screenshots and a setup guide.

Still to do:

- [ ] Resume interrupted downloads, and keep the queue after closing the app.
- [ ] Say at startup when an update is available.
- [ ] Sort by size.
- [ ] Unzip disc sets with several files (`.cue` and `.bin`).
- [ ] Read `.chd` images. For now, put the id in the file name: `Game [SLUS-20552].chd`.
- [ ] Dolphin's single-file GameCube memory cards (`.raw`).
- [ ] Harden the updater's TLS (verify the certificate against a bundled CA store).

## Contributing

Issues and pull requests are welcome — see [CONTRIBUTING.md](CONTRIBUTING.md). Please keep requests within the "your own server, your own games" line above.

## Credits

- Built by **porkchopkiller**.
- Developed with **Claude** (Anthropic) as a coding collaborator.
- Console and controller icons from the [RomM](https://github.com/rommapp/romm) project (AGPL-3.0) and Libretro (CC BY 4.0); see [assets/ATTRIBUTION.md](assets/ATTRIBUTION.md).
- Regional titles from [libretro-database](https://github.com/libretro/libretro-database) (CC BY-SA 4.0) and the [Retool](https://github.com/unexpectedpanda/retool-clonelists-metadata) clone lists (BSD-3-Clause); see [assets/ATTRIBUTION.md](assets/ATTRIBUTION.md).
- The list of certificate authorities from [Mozilla](https://wiki.mozilla.org/CA), via [certifi](https://github.com/certifi/python-certifi) (MPL 2.0).
- `.7z` files are read with Igor Pavlov's [LZMA SDK](https://www.7-zip.org/sdk.html) (public domain) and `.rar` files with [dmc_unrar](https://github.com/DrMcCoy/dmc_unrar) by Sven Hesse (GPL 2.0 or later); see [assets/ATTRIBUTION.md](assets/ATTRIBUTION.md).
- Thanks to the [RomM](https://github.com/rommapp/romm) project and the devkitPro / libnx and Ounce homebrew communities.

## License

[GPLv3](LICENSE). You may use, study, share, and modify romM2NX; derivative works must stay open under the same license.
