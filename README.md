# romM2NX

A native [RomM](https://github.com/rommapp/romm) client for the jailbroken **Nintendo Switch 2** (kaiHEN / Ounce homebrew). Browse your self-hosted RomM library on the console, download games straight to the SD card, hand them off to your emulators, and keep your saves in sync with your server, all from one place. And yes, this works with your own switch 2 .nup files stored on your server.

> **Status:** stable — **v2.2.0**. [Download the latest release](../../releases/latest)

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

- **Unzip games** on the console: `.zip`, `.7z` and `.rar`. [How it works](#8-unzip-games-optional)
- **Play away from home** with your server's `https://` address. [How to set it up](#7-play-away-from-home-optional)
- **Open a game's page from the Downloads tab** with **A** or a tap.
- **Test server connection** also checks your login, and says what's wrong.

## New in 2.1.0

> [!IMPORTANT]
> **Coming from 2.0.0 or older? Please update.** Those versions could damage downloads over 32 MB. If a game doesn't load, delete it and download it again.

- **Big libraries load completely**, and covers no longer go blank.
- **Hide duplicate titles**, by region.
- **Cover arts for your emulators.**
- **Delete an emulator** you no longer use.
- **Faster, sturdier downloads** that survive short Wi-Fi drops.

The full list is in the app, under *Settings → What's new*.

---

## Features

- **Saves & save states** — copy them to and from your server, with backups. [How it works](#saves--states)
- **Your library in 1080p** — covers or lists, any number of games.
- **Nine looks and 20 accent colors.**
- **Fast downloads** — with a queue, progress and time left.
- **Unzip games** — `.zip`, `.7z` and `.rar`, by hand or after every download. [How it works](#8-unzip-games-optional)
- **Launch straight into a game** — press **RS**, or *Play* on its page.
- **Find what's missing** — and download one game, a system or everything.
- **Search, filter & sort.**
- **Add your own emulators** — Dolphin, PPSSPP, SW2PS2, SW2SNES, melonDS, a `.nup` launcher and more.
- **Automatic file routing** — downloads go to the right emulator's folder.
- **Hide duplicate titles** — list each game once, in your region. [How it chooses](#6-hide-duplicate-titles-optional)
- **Cover arts for your emulators** — download covers into their own folders. [How to set it up](#5-cover-arts-for-your-emulators-optional)
- **Works away from home** — over `https://`. [How to set it up](#7-play-away-from-home-optional)
- **Works offline** — play what you've already downloaded without a connection.
- **SD free space always in view**, and every delete asks first.
- **Built-in updater, touch and a changelog.**

## Setup guide

### What you need

- A Nintendo Switch 2 running the kaiHEN / Ounce homebrew stack, able to launch `.nro` homebrew.
- A [RomM](https://github.com/rommapp/romm) server the console can reach, and your login.
- The emulators you want to play with, already on the console.

### 1. Install

1. Download `romM2NX.nro` from the [latest release](../../releases/latest).
2. Copy it onto the SD card, e.g. to `/switch/romM2NX/romM2NX.nro`.
3. Start it from the homebrew menu.

After that, the app updates itself.

### 2. Connect to your server

Enter your **server address** (`http://192.168.1.50:9024` or `https://romm.example.com`), then your **username** and **password**. You land in your library:

<p align="center"><img src="docs/screenshots/systems.jpg" width="760" alt="The systems screen: a card for each console with its controller icon, how many games the server has and how many are on this console"></p>

You can change these later in **Settings → Server setup**. Your login is stored in `sdmc:/switch/romm/config.ini`, so don't share that file.

### 3. Tell it which emulator plays what

Open **Settings → Emulator settings**. **RetroArch** is already there and plays every system you don't give to another emulator. For anything else, choose **Add a new emulator**, then:

1. Set its **.nro path**.
2. Set its **Games / ISO folder** if it only loads games from one folder, such as PPSSPP's `PSP/GAME`.
3. Open **Associated consoles** and tick its systems: PS2 for SW2PS2, PSP for PPSSPP, GameCube and Wii for Dolphin.

> [!IMPORTANT]
> Step 3 is the one people miss. Until a system is ticked, its games go to RetroArch, which can't run systems like PS2, PSP or Switch 2.

If a system was renamed on your server, press **X** in that list to clear the old name, then tick the new one. **Delete this emulator** only removes it from romM2NX; the emulator, your games and your saves stay on the SD card.

### 4. Make it yours

<p align="center"><img src="docs/screenshots/settings.jpg" width="760" alt="The settings screen, with the look and accent color pickers"></p>

Under **Settings**, press left and right on **Look** and **Accent color**. **Save backup** can send a game's save to your server after you've played it.

### 5. Cover arts for your emulators (optional)

In an emulator's settings, tick its systems under **Associated consoles**, set its **Cover arts folder**, then press **Download cover arts**.

Only games on the console get a cover. For **RetroArch**, choose its thumbnails folder; the covers are named the way its playlists expect.

### 6. Hide duplicate titles (optional)

In an emulator's settings, press left or right on **Hide duplicate titles** to choose a region. Its systems then list each game once.

- Your region comes first, then a World version or the closest match.
- Games that only came out elsewhere stay, and so does everything already on your console.
- Translated titles count as the same game: *Ab durch die Hecke* is *Over the Hedge*.

It only changes the list. Nothing is deleted. File names like `Game (USA).nds` work best.

### 7. Play away from home (optional)

Your RomM server has to be reachable over `https://` already, for example through a reverse proxy or a Cloudflare Tunnel ([RomM's guide](https://docs.romm.app/5.1.0/install/reverse-proxy/)).

1. In **Settings → Server setup**, set **Server address** to your `https://` address.
2. Press **Test server connection**.

Good to know:

- For the fastest downloads at home, enter the local address instead. Your games and saves stay the same.
- If you made your own certificate, the test asks whether you trust it.
- An extra login page in front of RomM (Authelia, Cloudflare Access) has to let romM2NX through.
- `http://` works over the internet too, but your password and games aren't encrypted.

### 8. Unzip games (optional)

- **One game:** press **Unzip** on its page, next to *Play*.
- **After every download:** in an emulator's settings, open **Unzip after download** and tick the systems you want.

Archives with **one game inside** are unzipped. Arcade games, archives with several files (`.cue` and `.bin`), and ones with a password or split into parts stay zipped, and the game's page says why.

The SD card needs room for the archive and the game at the same time. The archive is only deleted once the unzipped game has been checked.

## Everyday use

Pick a system, then a game, and press **A** to open its page:

<p align="center"><img src="docs/screenshots/game.jpg" width="760" alt="A downloaded game's page with Play, Saves and states, and Delete download"></p>

- **Download** fetches the game. Keep browsing and queue more; progress is on the **Downloads** tab.
- **Play** starts it in the emulator you chose.
- **Unzip** is there when the game came as an archive.
- **Saves & states** copies saves to and from your server.
- **Delete download** only removes the game file. Your saves stay, and you can download it again:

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

On the **Downloads** tab, **A** opens the game's page, **Minus** deletes the file and **Y** clears the queue. Touch works everywhere.

## Saves & states

Open a game and choose **Saves & states**. The console is on the left, your server on the right; **A** copies the selected item across. **ZL/ZR** switches between saves, states and backups.

| Emulator | Game saves | Save states |
|---|---|---|
| RetroArch | `.srm`, `.rtc` and friends, and FBNeo's arcade files | every slot and the auto state |
| SW2NES, SW2SNES | `.srm` | every slot and the quick-resume state |
| SW2PS2 | this game's saves from the shared memory card | every slot and the quick-resume state |
| PPSSPP | this game's `SAVEDATA` folders | every slot |
| Dolphin | GameCube (Slot A set to *GCI Folder*) and Wii saves | every slot |
| melonDS | `.sav` | every slot |
| anything else | files named after the game, in the folders you set | same |

- **Nothing is lost.** romM2NX backs up what it replaces to `sdmc:/switch/romm/backups`, and the **Backups** list can put it back.
- **States only load in the emulator that made them.** You get a warning when they don't match.
- **PS2, PSP, GameCube and Wii saves** are found by the id on the disc. For `.chd` files, put the id in the name: `Game [SLUS-20552].chd`.
- **Switch and Switch 2 games** keep saves in the console's own storage, and romM2NX leaves those alone.

## Troubleshooting

- **A game opens RetroArch's menu, or the wrong emulator.** Tick its system under the right emulator's **Associated consoles**.
- **It works at home but not outside.** Use the `https://` address, and check that it opens on a phone with Wi-Fi off.
- **The certificate has expired or the date is wrong.** Check the console's date first, then the server's certificate.
- **A game stayed zipped.** Its page says why. If the button says **Unzip**, its system isn't ticked under *Unzip after download*.
- **An archive is damaged.** Delete it and download it again. If that doesn't help, the file on your server is damaged.
- **RetroArch crashes on a zipped game.** Press **Unzip** on its page and try again.
- **A save isn't listed.** Save once inside the game first. PS2, PSP, GameCube and Wii games also have to be downloaded.
- **A restored save doesn't show up.** The emulator resumed from a state. Reset the game from the emulator's menu.
- **GameCube saves aren't found.** Set Slot A to *GCI Folder* in Dolphin.
- **Space is missing after a cancelled download.** Delete the `.part` file on the **Downloads** tab with **Minus**.
- **The app stops at launch with error 2345-0001.** Use the `.nro` from the release page, or rebuild and look for `launch check: ok`.
- **A game has no cover.** Your server has none for it, or one in a format that can't be shown.
- **Anything else:** open an issue and attach `sdmc:/switch/romm/log.txt`. It has game titles and folder paths in it, but not your password.

## Updating

- **In-app:** *Settings → Check for updates*.
- **Manual:** download `romM2NX.nro` from the [latest release](../../releases/latest) and replace the one on your SD card.

## Build it yourself

You need devkitPro and the **Ounce devkit** (`libounce` / `switch2_rules`).

```sh
dkp-pacman -S switch-curl switch-mbedtls switch-zlib
export DEVKITPRO=/opt/devkitpro
make clean && make
```

This makes `romM2NX.nro` and should end with `launch check: ok`. The scripts in `tools/` refresh the icons, game titles and certificates that are already in the repo.

> **Note on CI:** the GitHub Actions workflow can't build the app yet, because the Ounce toolchain isn't in the public devkitPro image. Releases are built locally and uploaded by hand.

## Versions

romM2NX uses [semantic versioning](https://semver.org): `2.2.1` for fixes, `2.3.0` for new features. Tags look like `V2.2.0`.

## Roadmap

Done:

- [x] **2.2.0:** unzip games, play away from home, open a game's page from the Downloads tab.
- [x] **2.1.0:** libraries of any size, hide duplicate titles, cover arts for each emulator, delete an emulator.
- [x] **2.0.0:** save and save-state sync with backups, new interface, setup guide.

Still to do:

- [ ] Resume interrupted downloads, and keep the queue after closing the app.
- [ ] Say at startup when an update is available.
- [ ] Sort by size.
- [ ] Unzip disc sets with several files (`.cue` and `.bin`).
- [ ] Read `.chd` images.
- [ ] Dolphin's single-file GameCube memory cards (`.raw`).
- [ ] Verify GitHub's certificate when updating.

## Contributing

Issues and pull requests are welcome — see [CONTRIBUTING.md](CONTRIBUTING.md). Please keep requests within the "your own server, your own games" line above.

## Credits

- Built by **porkchopkiller**.
- Developed with **Claude** (Anthropic) as a coding collaborator.
- Icons from [RomM](https://github.com/rommapp/romm) and Libretro, titles from [libretro-database](https://github.com/libretro/libretro-database) and [Retool](https://github.com/unexpectedpanda/retool-clonelists-metadata), certificates from [Mozilla](https://wiki.mozilla.org/CA) via [certifi](https://github.com/certifi/python-certifi).
- Unzipping with the [LZMA SDK](https://www.7-zip.org/sdk.html) and [dmc_unrar](https://github.com/DrMcCoy/dmc_unrar).
- Licenses for all of these are in [assets/ATTRIBUTION.md](assets/ATTRIBUTION.md).
- Thanks to the [RomM](https://github.com/rommapp/romm) project and the devkitPro / libnx and Ounce homebrew communities.

## License

[GPLv3](LICENSE). You may use, study, share, and modify romM2NX; derivative works must stay open under the same license.
