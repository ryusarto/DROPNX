# DropNX

**Native Nintendo Switch (Atmosphère) homebrew client for Dropbox** with an on-console **QR Code OAuth 2.0 PKCE** setup and a **Universal Smart Installer** for ports, homebrews, overlays, themes, Switch packages, and emulator ROMs — no PC, USB cable, or external server required.

---

## Features

- **100% On-Console Setup (No PC, No 500-User Limit):**
  - On first launch (or by pressing `-`), DropNX displays a step-by-step guide to create your own free Dropbox app in 1 minute.
  - Enter only your **App Key** via the native Switch keyboard (`swkbd`) — **no `app_secret` required**.
  - DropNX generates an **OAuth 2.0 PKCE QR Code** right on your Switch screen. Scan it with your phone, tap **Allow**, enter the short code on the Switch, and a permanent `refresh_token` is saved locally to `sdmc:/config/dropnx/config.json`.
- **Direct Streaming Downloads to SD:**
  - Streams files directly to `sdmc:/switch/dropnx/tmp/` using a 256 KB write buffer so large ports never exhaust the Switch's 4 GB RAM.
  - Automatic FAT32 4 GiB single-file limit check before downloading.
- **Universal Smart Installer:**
  - Automatically recognizes file types and routes them to the right directory on your SD card (and previews the destination before downloading).
- **Config & Save Protection (`Y` to toggle):**
  - Enabled by default when extracting `.zip` archives: skips overwriting existing `.sav`, `.toml`, `.ini`, `.cfg`, and `.json` files so updates never wipe your saves or tweaks.
  - Automatically ignores `__MACOSX/` and `._*` macOS metadata files and deletes the temporary `.zip` after extraction.

---

## Universal Smart Installer — Auto-Routing Table

| File Type | Automatic Destination on SD | Behavior |
| :--- | :--- | :--- |
| **`.zip`** (ports, mods, SD packs) | `sdmc:/`, `sdmc:/switch/`, or `sdmc:/switch/<zip_name>/` | Inspects the ZIP structure: extracts to `sdmc:/` if it contains `switch/`, `atmosphere/`, `config/`, `SaltySD/`, `bootloader/`, `roms/`, or `themes/`; extracts to `sdmc:/switch/` if it contains a single port folder with a `.nro`; otherwise creates `sdmc:/switch/<zip_name>/`. |
| **`.nro`** (homebrews, stores, port updates) | Existing folder in `sdmc:/switch/*/` or `sdmc:/switch/<name>/` | Scans `sdmc:/switch/*/` for an existing `.nro` with the same filename and **updates it in place**; creates a new folder if it doesn't exist yet. |
| **`.ovl`** (Tesla / Ultrahand overlays) | `sdmc:/switch/.overlays/` | Ready immediately in your overlay menu. |
| **`.nxtheme`** (Switch themes) | `sdmc:/themes/` | Ready to apply in NXThemesInstaller. |
| **`.nsp` / `.xci` / `.nsz` / `.xcz`** | `sdmc:/nsp/` | Saved cleanly for 1-click installation via DBI, Sphaira, or Tinfoil. |
| **PS2 / PSP** (`.iso`, `.chd`, `.cso`, `.pnach`) | `sdmc:/switch/nethersx2/games/` (`.chd` or `.iso` ≥ 900 MB) · `sdmc:/roms/psp/` (`.cso` or `.iso` < 900 MB) · `sdmc:/switch/nethersx2/cheats/` (`.pnach`) | Auto-sorted by emulator & size. |
| **Nintendo & Retro ROMs** | `sdmc:/roms/<system>/` | Supports `.rvz`/`.wbfs` (`wii`), `.gcm`/`.gcz` (`gc`), `.3ds`/`.cci` (`3ds`), `.nds` (`nds`), `.n64`/`.z64`/`.v64` (`n64`), `.gba` (`gba`), `.gb`/`.gbc` (`gbc`), `.sfc`/`.smc` (`snes`), `.nes` (`nes`), `.md`/`.gen` (`megadrive`). |
| **Zelda Recomp Mods** (`.o2r`, `.otr`) | `sdmc:/switch/mmask/mods/` or `sdmc:/switch/soh/mods/` | Routes *Majora's Mask* packs (`mm`/`majora`) to 2Ship and *OoT* packs to Ship of Harkinian. |
| **Other files** | `sdmc:/downloads/` | Safe fallback folder. |

---

## Installation & Setup

1. Copy `DropNX.nro` to `sdmc:/switch/dropnx/DropNX.nro`.
2. Launch **DropNX** from the Homebrew Menu using **Title Override** (hold `R` while launching any game for full RAM access).
3. Follow the on-screen guide:
   - Open `https://www.dropbox.com/developers/apps/create` on your phone or PC.
   - Choose **Scoped access** → **Full Dropbox** → name it `DropNX`.
   - Under **Permissions** (*Individual Scopes* only — leave *Team Scopes* unchecked!), enable:
     - `files.metadata.read`
     - `files.content.read`
   - Click **Submit / Save**.
   - Copy your **App key** from the **Settings** tab.
   - Press `A` in DropNX, type your **App key**, scan the **QR Code** shown on the Switch, tap **Allow**, and enter the authorization code.
4. Done! DropNX saves your session to `sdmc:/config/dropnx/config.json` and refreshes tokens automatically.

*(Optional: you can also pre-generate `config.json` from a PC using `setup_dropnx_auth.py` or `config.example.json`.)*

---

## Controls

| Button | Action |
| :--- | :--- |
| `Up / Down` | Navigate folders and files |
| `A` | Open folder / Download & Smart Install selected file |
| `B` | Go to parent folder |
| `X` | Refresh current Dropbox folder |
| `Y` | Toggle config/save protection (`.ini`, `.toml`, `.sav`, `.cfg`, `.json`) |
| `-` (Minus) | Re-run QR Code setup / switch Dropbox account |
| `+` (Plus) | Exit |

---

## Privacy & Security

- `DropNX.nro` contains **no hardcoded tokens, keys, or personal paths**.
- Each user authenticates with their own Dropbox app and stores credentials locally on their own SD card (`sdmc:/config/dropnx/config.json`).
- Only read permissions (`files.metadata.read`, `files.content.read`) are requested — DropNX never modifies or deletes files in your Dropbox.

---

## Building from Source

Requires **devkitPro** (`devkitA64`, `libnx`, `switch-tools`, `switch-curl`, `switch-jansson`, `switch-zlib`, `switch-mbedtls`):

```bash
make -j$(nproc)
```

Also check out the sister project for Google Drive: **[DriveNX](https://github.com/ryusarto/DRIVENX)**.
