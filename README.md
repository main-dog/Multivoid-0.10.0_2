# Multivoid 0.10.0_2 — Unofficial Co-op Mod for Voices of the Void (EN / RU / UK)

[![Latest Release](https://img.shields.io/github/v/release/main-dog/Multivoid-0.10.0_2?label=Download%20Latest&style=for-the-badge&color=2ea043)](https://github.com/main-dog/Multivoid-0.10.0_2/releases/latest)
[![Thunderstore](https://img.shields.io/badge/Thunderstore-Install%20via%20r2modman-23a6f0?style=for-the-badge)](https://thunderstore.io/c/voices-of-the-void/p/main_dog/Multivoid_0_10_0_2/)
[![Game Target](https://img.shields.io/badge/VotV-Alpha%200.10.0__2-blue?style=for-the-badge)](https://github.com/main-dog/Multivoid-0.10.0_2/releases/latest)
[![License](https://img.shields.io/badge/License-MIT-yellow?style=for-the-badge)](LICENSE)

> **Unofficial Community Port & Bugfix Edition (`b306`)** of **Multivoid** for **Voices of the Void Alpha `0.10.0_2`** — maintained by **[main-dog](https://github.com/main-dog/Multivoid-0.10.0_2)**.
>
> **Thunderstore (r2modman):** **[main_dog / Multivoid_0_10_0_2](https://thunderstore.io/c/voices-of-the-void/p/main_dog/Multivoid_0_10_0_2/)** · **Website:** **[main-dog.github.io/Multivoid-0.10.0_2](https://main-dog.github.io/Multivoid-0.10.0_2/)** · **Releases:** **[GitHub Releases](https://github.com/main-dog/Multivoid-0.10.0_2/releases)**

Multivoid adds drop-in multiplayer co-op (up to **8 players**, LAN / Direct IP / Radmin VPN / Hamachi) to **Voices of the Void Alpha `0.10.0_2`** without modifying original game files. This build (`b306`, protocol `306`) ships extensive co-op sync fixes across **17 audit blocks (`B01`–`B17`)**, frame-rate and network optimizations, and built-in **Russian (`ru`)** & **Ukrainian (`uk`)** UI translations (727/727 strings each).

---

## Quick Info

| | |
|---|---|
| **Thunderstore (r2modman)** | [**Multivoid_0_10_0_2 on Thunderstore**](https://thunderstore.io/c/voices-of-the-void/p/main_dog/Multivoid_0_10_0_2/) (recommended — auto-installs `unreal_shimloader`) |
| **Download (Standalone)** | [**Multivoid-0.10.0_2-b306-win64.zip**](https://github.com/main-dog/Multivoid-0.10.0_2/releases/latest) |
| **Game version** | Voices of the Void Alpha **0.10.0_2** (`exe 0x6af4b3e1`) |
| **Current build** | **`b306`** (host and all clients must match `b306`) |
| **Players** | Up to **8** (host + 7 clients) |
| **Connection** | Direct IP / LAN / VPN (default port **UDP `47621`**) |
| **Built-in UI languages** | English (`en`), Русский (`ru`), Українська (`uk`), 中文 (`zh_CN`) |
| **Platform** | Windows x64 · UE4.27 · UE4SS / r2modman (`unreal_shimloader`) |

---

## Installation / Установка

### English
1. Download the latest `Multivoid-0.10.0_2-b306-win64.zip` from **[Releases](https://github.com/main-dog/Multivoid-0.10.0_2/releases/latest)** and extract it to any folder.
2. Run PowerShell in the extracted folder:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\install.ps1
   ```
3. Enter the path to your `WindowsNoEditor` folder (where `VotV.exe` is located).
4. Launch `VotV.exe` — a **Multiplayer** button appears in the main menu.
5. **Back up `%LOCALAPPDATA%\VotV\Saved`** before playing. Host and all joining friends must run the exact same build (`b306`).

*(Alternative manual install & troubleshooting: [docs/install.md](docs/install.md).)*

### Русский / Українська
1. Скачайте свежий архив `Multivoid-0.10.0_2-b306-win64.zip` со страницы **[Релизов](https://github.com/main-dog/Multivoid-0.10.0_2/releases/latest)** и распакуйте в любую папку.
2. Откройте PowerShell в распакованной папке и выполните:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\install.ps1
   ```
3. Укажите путь к папке `WindowsNoEditor` (где лежит `VotV.exe`).
4. Запустите `VotV.exe` — в главном меню появится кнопка **Multiplayer / Мультиплеер**. Язык интерфейса мода (`ru` / `uk` / `en`) встроен и переключается в настройках мода.
5. Перед игрой сделайте резервную копию `%LOCALAPPDATA%\VotV\Saved`. У хоста и всех друзей должна быть одинаковая сборка **`b306`**. Порт прямого подключения (LAN / Radmin VPN / Hamachi): **UDP `47621`**.

---

## What Is Fixed & Added in This Edition (`b292` → `b306`)

Built on top of **[petmav/Multivoid](https://github.com/petmav/Multivoid)** (`0.10-combined`, commit `615e7f44`) and **[VOTV-MP/Multivoid](https://github.com/VOTV-MP/Multivoid)** (MIT License):

- **VOTV `a0.10.0_2` compatibility & 16-bit protocol (`B06`, `b292`–`b306`):** updated build identity, input actions, `fingerprints_0.10.0_2.inc` (1,002 verified fact rows, `0` problem rows), and widened `ReliableKind` to `uint16_t`.
- **Saves, profiles & caves (`B01`, `B05`, `B06`):** atomic `coop_backup` without key leaks (`#446`), corrupt profile quarantine (`#447`), Cyrillic/UTF-8 slot names, 2,269-item & nested backpack rejoin, `5 mm` keyless twin matching, synchronized co-op caves (`untitled_1 <-> sl_caves`) with safe ground placement for cave-exit inventory overflow, Backrooms recovery, `#380` boundary/puppet/Insomniac guards, instant `HostStopped` (`MV-H25`) flush, and mid-`flesh rain` join/rejoin.
- **Drives, containers, drone & physics (`B02`, `B07`):** drive rack pocket preservation (`#192`), simultaneous drive pickup anti-dupe (`#210`), transparent deflate up to 512 KB (`#377`), atomic drone freeze & cargo/sack sync (`#160`), pinned-prop grab rejection, 49+ simultaneous physics bodies, `#404` shovel/rake across all 4 trash pile subclasses, `prop_garbageClump_C`, 16-bucket pile resync, and cleaning tools (`garbageGun`, `vacuum2`, `Roomba` / `Roomba MX`, `physgun`, `gravitygun`).
- **Hand items, crypto miner & economy (`B08`):** identical-class hand switching + pre-intent `HandItem` flush, crypto miner GPU-loss & overheat `extinguishfire` sync with refunds, coin-gun refusal return, ATM deposit/withdrawal, persisted one-time achievement payouts, derived vending machines & hand coins, and zero-timeout hand-held fuse/transformer upgrades with refunds.
- **Base devices, signals & power (`B09`):** text-input PTT gating, stale occupancy cleanup, per-dish SAT routing, stable `DeviceKeyHash` across 54 serverboxes/floppies, `discbox`, `radar_mods`, `poster`, `laptop_parts`, `desk_short`, `power_devices` (chargers/portable generator/jumper cables/sockets), microwave/oven/mini-oven/BBQ sync, generator doors/covers, cameras, switches, and cremator/woodchipper fuel sync.
- **ATV & passengers (`B10`):** 228-byte ATV state with 3 suspension bodies & zero-warp `teleportVehicleAdvanced` correction, anti-dupe wheels/parts/spare tire, seat race & 4-seat passenger sync (`jump` keybind), and optional temporary 2nd ATV (`net.second_atv_players`, `ignoreSave`) for 5+ players.
- **NPCs, Kerfur & Living Erie (`B11`):** Krampus first-hit target & visibility fix, Insomniac `alpha` late-join sync, Living Erie Plush pre-spawn hand attachment & save exclusion (`#435`), Erie quest/burial/forms, regular Kerfur petting/hints, Gamer/custom-color Kerfur (`#185`) rainbow across cave travel, Wolfgang brood, multi-viewer mannequin gaze freeze, incremental roach/burger swarm, `Poolwalker` pose sync, and `kerfusPossessor_C` authority.
- **Player, sleep, vitals & seats (`B12`):** client/host death & revive camera fade, crouch state/footsteps, `net.sleep_all` collective sleep speedup + nightmares, `hunger_share` fix, shower sync, isolated burger hallucinations, movable chair carry (`ChairSeatState`), and cargo lift intent routing.
- **World, weather & events (`B13`):** 117-event schedule audit, 12-egg Easter hunt hand-in, Halloween pumpkins, `dreamer_dreambase_C` + 96-leaf queue, 1,024-prop anti-gravity + ship cloak/light/audio, Boar War / Day-44 tank / story events (Soltomia, Picnic, Grays, Obelisk, Rozital Hole, Tower ship), Black Fog eye rejoin & clock sync, `alienJump` prank, fog phase & negative-time sync, basement flood & 9-pipe repair (toolbox + duct tape), and salt rocket launches.
- **Voice, UI, media & RU/UK localization (`B14`):** spatial voice silence without valid body/world, 7-component desk audio attenuation & 3D remote device audio, non-stealing TV channels & TV remote range, non-destructive console color repair (`panel_color_fix`), chat burst hold queue, PTT keybind capture, live mid-session nickname updates, DPI/Vulkan nameplate mapping, server browser filters, and embedded **Russian (`ru`)** & **Ukrainian (`uk`)** UI packs (727/727 entries each).
- **Performance & new sync systems (`B15`–`B17`):** ISO-8601 logs with background flusher, 4 MB `actions.jsonl` rotation, compact `SnapshotCensus`, fast `object_index` queries, NPC rest suppression & distance-based mirror pacing (30 m / 80 m), 30 ms pose batching, 100 ms nameplate trace cache; plus unified prop verbs, monotonic fire-extinguisher & `bucket_sync`, `grime_sync` guard, `waspSwarm_C`, `BuildingIntent/State`, `LinkSyncIntent/State` (hook release + 2-hop cluster claims), `ContentSyncIntent/State` (path-traversal guard + laptop canonical-first fix), mound digging & ore veins (`bury_sync`), 15-class projectile `shot_sync` (`>= 45 cm` muzzle clearance), and RC drone/sled leases.

---

## Architecture & Building from Source

Multivoid ships as a standalone UE4.27 C++ DLL (`Mods\Multivoid\dlls\main.dll` + `enabled.txt`) with **zero runtime imports from UE4SS**. Transport is GameNetworkingSockets: 13 unreliable pose and state streams, a voice stream beside them, and one reliable ordered channel whose payloads are 286 message kinds.

- **Docs index:** [`docs/README.md`](docs/README.md) · **Architecture:** [`docs/architecture.md`](docs/architecture.md) · **Code map:** [`docs/code-map.md`](docs/code-map.md)
- **Build guide:** [`BUILDING.md`](BUILDING.md) · **Contributing:** [`CONTRIBUTING.md`](CONTRIBUTING.md)

```powershell
cmake -B build/votv-coop -S src/votv-coop -G "Visual Studio 16 2019" -A x64
cmake --build build/votv-coop --config Release
```

---

## Credits & License

- **Original project:** **[VOTV-MP/Multivoid](https://github.com/VOTV-MP/Multivoid)** by **Pelmentor** and Multivoid contributors (full ledger in [`docs/credits.md`](docs/credits.md)).
- **`0.10` port base:** **[petmav/Multivoid](https://github.com/petmav/Multivoid)** (branch `0.10-combined`, commit `615e7f44`).
- **This unofficial `0.10.0_2` fork:** **[main-dog/Multivoid-0.10.0_2](https://github.com/main-dog/Multivoid-0.10.0_2)**.

This is a **hook-only mod** containing **no Voices of the Void code or assets**. Licensed under the **MIT License** (see [`LICENSE`](LICENSE) and [`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md)). The optional starter-skin pak (`scientists.pak`) is a community conversion of third-party assets and is not covered by the MIT license. Unaffiliated with the VOTV or original Multivoid authors.

<sub>Alpha software — back up your saves before playing.</sub>
