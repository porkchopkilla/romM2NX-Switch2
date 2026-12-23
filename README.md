# romM2NX

A native [RomM](https://github.com/rommapp/romm) client for the jailbroken **Nintendo Switch 2** (kaiHEN / Ounce homebrew). Browse your self-hosted RomM library on the console, download games straight to the SD card, and hand them off to your emulators from one place and yes, this works with your own switch 2 .nup files stored on your server.

> **Status:** stable — **v1.06**.

---

## ⚠️ What this is (and isn't)

romM2NX is **only a client for your own RomM server**. It ships **no games and no copyrighted content**. To use it you bring:

- your own [RomM](https://github.com/rommapp/romm) server, on your own network, and
- your own legally obtained game files, that you added to that server.

Please don't use it, or open issues/requests, for piracy. This project won't add anything that distributes games.

---

## Features

- **Browse your RomM library** on the console — grid view with cover art, or a compact text list with a cover thumbnail and a scrolling cover-art backdrop. Long titles scroll on hover.
- **Game descriptions** pulled from RomM, shown on the detail screen and auto-scrolling if they're long.
- **Fast downloads** straight to the SD card — multi-stream chunked transfers, a download queue that skips duplicates and games you already have, live progress and file size, and an installed ✓ badge. Files are written as `.part` and renamed only when complete, so an interrupted download is never mistaken for an installed game. On the **Downloads** tab, *Minus* deletes a file and *Y* clears the queue.
- **Launch straight into a game** — press **RS** in the library (or *Open in emulator*) and the game boots directly: RetroArch chain-loads the matching core (including the FBNeo core for arcade / Neo Geo romsets), SW2PS2 boots through its `launch.json`, and anything else is handed the ROM. Each emulator has a **Launch into** setting (the game, or the emulator's own menu) for launchers that can't boot a title directly. Routing follows the **assigned consoles** you've given each emulator (see below).
- **Find what's missing** — *Settings → Missing downloads* scans every system for games on the server that aren't on your SD card yet, with per-system counts, sizes and free space, and queues one, a whole system, or everything.
- **SD free space, always in view** — shown in the corner of the library, systems, Downloads and Missing-downloads screens. Deleting a download (Minus on the Downloads tab, or Delete on the game screen) always needs a second press to confirm, so nothing is erased by accident.
- **Search, filter & sort** — in a system press **X** to search it (or *Search all systems* from the systems list); **ZL** filters by installed state and **ZR** sorts. Search runs on the server, so it's fast on big libraries, and accented titles match their plain spelling.
- **Add your own emulators** — a fresh install comes with RetroArch; add any other homebrew emulator yourself (Dolphin, PPSSPP, SW2PS2, a Switch `.nup` launcher, etc.) through *Settings → Emulator settings → Add a new emulator*. Each gets its own launch path, folders, and assigned consoles.
- **Automatic file routing** — when an emulator has a Games/ISO folder set, downloads for its assigned consoles are moved there automatically (e.g. PSP ISOs into PPSSPP's folder) so the emulator can see them.
- **Works offline as a launcher** — if the RomM server can't be reached, romM2NX still opens straight to an **Installed (offline)** library of the games you've already downloaded, so you can browse and launch them with no connection. (Cover art and descriptions need the server, so they're skipped offline.) It reconnects automatically the next time the server is reachable.
- **Built-in updater** — *Settings → Check for updates* downloads the latest `.nro` from GitHub with a progress window and prompts you to restart into it. No more plugging the console in to move files by hand. An opt-in **beta channel** (in *Server setup*) pulls pre-release builds for testing.
- **Guided first-run setup** — on first launch romM2NX asks for your server address, checks it's reachable, then your username and password; it's remembered afterward. *Clear saved login* in *Server setup* brings the setup screen back.
- **Quality of life** — theme colors, touch + L/R tab navigation (works inside every sub-menu), hold-to-repeat on the d-pad/stick, smooth scrolling for long lists, hover tooltips on settings, SD caching of cover art, a safe-guarded delete button, and a first-boot changelog (full history under *Settings → Change logs*).

## ⚙️ Important: assign consoles, or nothing launches

Routing, auto-move, and *Open in emulator* all work off the **consoles you assign to each emulator**. An emulator with no assigned consoles will not receive downloads or launch any game.

For every emulator you set up, open its sub-menu and:

1. Set its **launch `.nro` path** (file browser, no typing).
2. Set its **Games / ISO folder** if the emulator loads games from a specific folder (PPSSPP, Switch `.nup` launchers, etc.) — downloads for its consoles are moved here.
3. **Assign the consoles** it should handle (PS2 → SW2PS2, PSP → PPSSPP, GameCube/Wii → Dolphin, and so on).

Until a console is assigned to an emulator, games for that console have nowhere to go.

## Requirements

- A Nintendo Switch 2 running the kaiHEN / Ounce homebrew stack, able to launch `.nro` homebrew.
- A reachable RomM server (note its address, e.g. `192.168.1.50:9024`, and your login).
- The emulators you want to launch into, installed on the console.

## Install

1. Download `romM2NX.nro` from the [latest release](../../releases/latest).
2. Copy it onto the SD card, e.g. to `/switch/romM2NX/romM2NX.nro`.
3. Launch it from the homebrew menu.

After this first manual copy, you can update from inside the app: *Settings → Check for updates*.

## First-time setup

On the **first launch**, romM2NX walks you through it: enter your RomM **server address** (`host:port`), it checks the server is reachable, then asks for your **username** and **password**. After that it remembers everything and goes straight to your library.

Then finish emulator setup:

1. Open **Settings → Emulator settings**. RetroArch is there by default — set its `.nro` and assign its consoles. Use **Add a new emulator** for anything else, then set each one's `.nro`, Games/ISO folder, and **assigned consoles** (see the section above — this step is required).
2. Head to the **Library** tab and start downloading.

Everything server/login related lives under **Settings → Server setup**, including a **Test server connection** button, the **download folder**, the **beta updates** toggle, and **Clear saved login** (which brings the first-run setup screen back on the next launch). Your settings are saved to `sdmc:/switch/romm/config.ini` and persist across updates.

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

This produces `romM2NX.nro`.

> **Note on CI:** this repo includes a GitHub Actions workflow (`.github/workflows/build.yml`) that builds the `.nro` and attaches it to each tagged release. Because the Ounce / Switch 2 toolchain is **not** part of the public devkitPro Docker image, the workflow has a clearly-marked step where that toolchain must be installed into `$DEVKITPRO`. Until that step is filled in, CI builds will fail by design and releases are built locally and the `.nro` uploaded to the tag by hand.

## Roadmap

- [ ] Save / save-state sync — currently being tested on the **beta channel**, not in the stable release yet while per-emulator naming is worked out.
- [ ] Parse `.cso` / `.chd` images (currently `.iso` / `.bin` only).
- [ ] Handle PSP in-game folder saves.
- [ ] Harden the updater's TLS (verify the certificate against a bundled CA store).
- [ ] Screenshots and a short usage guide.

## Contributing

Issues and pull requests are welcome — see [CONTRIBUTING.md](CONTRIBUTING.md). Please keep requests within the "your own server, your own games" line above.

## Credits

- Built by **porkchopkiller**.
- Developed with **Claude** (Anthropic) as a coding collaborator.
- Thanks to the [RomM](https://github.com/rommapp/romm) project and the devkitPro / libnx and Ounce homebrew communities.

## License

[GPLv3](LICENSE). You may use, study, share, and modify romM2NX; derivative works must stay open under the same license.
