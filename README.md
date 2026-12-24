# romM2NX

A native [RomM](https://github.com/rommapp/romm) client for the jailbroken **Nintendo Switch 2** (kaiHEN / Ounce homebrew). Browse your self-hosted RomM library on the console, download games straight to the SD card, hand them off to your emulators, and keep your saves in sync with your server, all from one place. And yes, this works with your own switch 2 .nup files stored on your server.

> **Status:** stable — **v2.0.0**. [Download the latest release](../../releases/latest)

<p align="center">
  <img src="docs/screenshots/slideshow.gif" width="860" alt="Slideshow of romM2NX on a Switch 2: the systems screen, a game's page and the settings">
</p>

**Jump to:** [Features](#features) · [Setup guide](#setup-guide) · [Everyday use](#everyday-use) · [Saves & states](#saves--states) · [Troubleshooting](#troubleshooting) · [Build it yourself](#build-it-yourself) · [Roadmap](#roadmap)

---

## ⚠️ What this is (and isn't)

romM2NX is **only a client for your own RomM server**. The app contains **no games and no game artwork**; covers come from your server. To use it you bring:

- your own [RomM](https://github.com/rommapp/romm) server, on your own network, and
- your own legally obtained game files, that you added to that server.

Please don't use it, or open issues/requests, for piracy. This project won't add anything that distributes games.

---

## Features

- **Save & save-state sync** — every game has a **Saves & states** screen showing what's on the console next to what's on your RomM server, and copies either way. See [how it works](#saves--states).
- **Browse your RomM library** in native 1080p — systems as cards or a list with RomM's own controller icons, games as a cover grid or a clean title list with the cover, size and description beside it (**Y** switches views).
- **Nine looks and 20 accent colors** — RomM, Cover Colors (the app takes its colors from the selected game), Acrylic, Brutal, Midnight, Daylight, Synthwave, Terminal and Pocket, under *Settings → Look*.
- **Fast downloads** straight to the SD card — multi-stream chunked transfers, a download queue that skips duplicates and games you already have, live progress, speed and time left. Files are written as `.part` and renamed only when complete, so an interrupted download is never mistaken for an installed game. On the **Downloads** tab, *Minus* deletes a file and *Y* clears the queue.
- **Launch straight into a game** — press **RS** in the library (or *Play* on the game screen) and the game boots directly: RetroArch chain-loads the matching core, SW2PS2 boots through its `launch.json`, and anything else is handed the ROM. Each emulator has a **Launch into** setting (the game, or the emulator's own menu) for launchers that can't boot a title directly.
- **Find what's missing** — *Settings → Missing downloads* scans every system for games on the server that aren't on your SD card yet, with per-system counts, sizes and free space, and queues one, a whole system, or everything.
- **SD free space, always in view**, and every delete needs a second press to confirm.
- **Search, filter & sort** — **X** searches a system (or everything, from the systems screen); **ZL** filters by installed state and **ZR** sorts. Accented titles match their plain spelling.
- **Add your own emulators** — a fresh install comes with RetroArch; add any other homebrew emulator (Dolphin, PPSSPP, SW2PS2, SW2SNES, melonDS, a Switch `.nup` launcher, etc.) through *Settings → Emulator settings → Add a new emulator*. Each gets its own launch path, folders, and assigned consoles.
- **Automatic file routing** — when an emulator has a Games/ISO folder set, downloads for its assigned consoles are moved there automatically (e.g. PSP ISOs into PPSSPP's folder).
- **Works offline as a launcher** — if the RomM server can't be reached, romM2NX opens straight to the games you've already downloaded, with their covers, and launches them with no connection.
- **Built-in updater** — *Settings → Check for updates* downloads the latest `.nro` from GitHub and restarts into it. An opt-in **beta channel** (in *Server setup*) includes pre-release builds.
- **Quality of life** — touch and L/R tab navigation, hold-to-repeat, smooth scrolling, hints on settings, cover caching, and a changelog (*Settings → What's new*).

## Setup guide

### What you need

- A Nintendo Switch 2 running the kaiHEN / Ounce homebrew stack, able to launch `.nro` homebrew.
- A [RomM](https://github.com/rommapp/romm) server the console can reach on your network. Note its address (e.g. `192.168.1.50:9024`) and your login.
- The emulators you want to play with, already on the console.

### 1. Install

1. Download `romM2NX.nro` from the [latest release](../../releases/latest).
2. Copy it onto the SD card, e.g. to `/switch/romM2NX/romM2NX.nro`.
3. Start it from the homebrew menu.

You only do this once. After that, the app updates itself.

### 2. Connect to your server

The first launch asks for your RomM **server address** (`host:port`), checks that it answers, then asks for your **username** and **password**. You land in your library:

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

### 4. Make it yours

<p align="center"><img src="docs/screenshots/settings.jpg" width="760" alt="The settings screen, with the look and accent color pickers"></p>

Under **Settings**, press left and right on **Look** and **Accent color** to try the styles; the app changes right away. **Save backup** can send a game's save to your server after you've played it.

## Everyday use

Pick a system, then a game, and press **A** to open its page:

<p align="center"><img src="docs/screenshots/game.jpg" width="760" alt="A downloaded game's page with Play, Saves and states, and Delete download"></p>

- **Download** fetches the game. You can keep browsing, and queue more. Progress is on the **Downloads** tab.
- **Play** starts it in the emulator you chose. **RS** does the same straight from the list.
- **Saves & states** copies saves to and from your server ([more below](#saves--states)).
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
- **A save isn't listed.** Save once inside the game first. PS2, PSP, GameCube and Wii saves are matched by the id on the disc, so the game has to be downloaded. The screen shows the folder it looked in.
- **A restored save doesn't show up in the game.** The emulator probably resumed from an auto state. Reset the game from the emulator's menu.
- **GameCube saves aren't found.** Set Slot A to *GCI Folder* in Dolphin.
- **Space is missing after a cancelled download.** Look for a file ending in `.part` on the **Downloads** tab and delete it with **Minus**.
- **The app stops at launch with error 2345-0001.** That build wasn't linked properly. Use the `.nro` from the release page, or run `make clean && make` again and look for `launch check: ok`.
- **Anything else:** open an issue and attach `sdmc:/switch/romm/log.txt`. It has your game titles and folder paths in it, but not your password.

## Updating

- **In-app:** *Settings → Check for updates*. romM2NX checks this repo's latest release; if a newer `.nro` is attached it downloads it with a progress window and then prompts you to restart straight into the new version — no manual file copying.
- **Beta channel:** turn on **Beta updates** under *Settings → Server setup* to also receive **pre-release** builds. Stable users never see pre-releases, so this is the safe way to test early builds. The *Check for updates* row shows when you're on the beta channel.
- **Manual:** download `romM2NX.nro` from the [latest release](../../releases/latest) and overwrite the one on your SD card.

## Build it yourself

romM2NX builds against the **Ounce devkit** (the Switch 2 homebrew toolchain: `libounce` / `switch2_rules`) on top of devkitPro's libnx.

Install the dependencies the app links against (HTTPS for the updater needs curl + mbedTLS + zlib):

```sh
dkp-pacman -S switch-curl switch-mbedtls switch-zlib
```

Then build from the repo root:

```sh
export DEVKITPRO=/opt/devkitpro
make clean && make
```

This produces `romM2NX.nro` and should end with `launch check: ok`. `assets/icons.pak` (the platform icons) is linked in from the repo; `tools/make_icons.py` rebuilds it from a RomM checkout.

> **Note on CI:** this repo includes a GitHub Actions workflow (`.github/workflows/build.yml`) that builds the `.nro` and attaches it to each tagged release. Because the Ounce / Switch 2 toolchain is **not** part of the public devkitPro Docker image, the workflow has a clearly-marked step where that toolchain must be installed into `$DEVKITPRO`. Until that step is filled in, CI builds will fail by design and releases are built locally and the `.nro` uploaded to the tag by hand.

## Versions

From 2.0.0 on, romM2NX uses [semantic versioning](https://semver.org): `2.0.1` for fixes, `2.1.0` for new features, and `2.1.0-beta.1` for test builds. Tag releases `V2.0.0`, like the earlier ones; the updater compares versions properly, so it never offers an older build, whatever order the releases are listed in.

## Roadmap

Done in 2.0.0:

- [x] Save and save-state sync, both ways, with backups.
- [x] PSP in-game folder saves.
- [x] Read `.cso` images (as well as `.iso`, `.bin`, `.pbp`, `.rvz`, `.wbfs`, `.gcz` and `.ciso`).
- [x] Screenshots and a setup guide.

Still to do:

- [ ] Read `.chd` images. For now, put the id in the file name: `Game [SLUS-20552].chd`.
- [ ] Dolphin's single-file GameCube memory cards (`.raw`).
- [ ] Harden the updater's TLS (verify the certificate against a bundled CA store).

## Contributing

Issues and pull requests are welcome — see [CONTRIBUTING.md](CONTRIBUTING.md). Please keep requests within the "your own server, your own games" line above.

## Credits

- Built by **porkchopkiller**.
- Developed with **Claude** (Anthropic) as a coding collaborator.
- Console and controller icons from the [RomM](https://github.com/rommapp/romm) project (AGPL-3.0) and Libretro (CC BY 4.0); see [assets/ATTRIBUTION.md](assets/ATTRIBUTION.md).
- Thanks to the [RomM](https://github.com/rommapp/romm) project and the devkitPro / libnx and Ounce homebrew communities.

## License

[GPLv3](LICENSE). You may use, study, share, and modify romM2NX; derivative works must stay open under the same license.
