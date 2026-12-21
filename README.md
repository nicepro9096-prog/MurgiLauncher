<p align="center">
  <img src="creatorss.png" alt="[CreatorSS]" width="128" />
</p>

<h1 align="center">[CreatorSS]</h1>

<p align="center">
  A lightweight personal Minecraft launcher based on the open-source CLauncher, tuned for low-spec
  laptops (dual-core CPU, integrated Intel HD graphics, 8 GB RAM).<br />
  Offline/local accounts by default, optional Microsoft login, zero RAM usage
  while the game runs, no ads, no telemetry, no store.
</p>

---

## What's different in this fork

- **`[CreatorSS]` branding:** the window title, in-game launcher brand
  (`-Dminecraft.launcher.brand=[CreatorSS]`), executable (`CreatorSS.exe`), log file
  (`creatorss.log`) and data directory (`%APPDATA%\CreatorSS` / `~/.creatorss`) are all
  renamed. The landing site, Discord button and other upstream promo bloat are
  removed — there is no telemetry of any kind.
- **Offline-first accounts:** local/offline account (nickname) is the default
  and works with no internet login. An optional **Microsoft sign-in**
  (device-code flow → Xbox Live → Minecraft Services) can be enabled per
  profile in Settings; the launcher stores the session in
  `launcher_settings.json` and renews the token automatically at launch.
- **0 MB RAM while playing:** as soon as the Minecraft Java process starts
  (and is confirmed alive), the launcher exits completely — the game keeps
  running on its own. Relaunch the launcher whenever you need it.
- **Default RAM: 3072 MB (3 GB)** — fits an 8 GB machine with room for the
  OS and voice chat. Adjustable in Settings (512 MB – 4096 MB).
- **Low-overhead G1GC JVM flags** injected by default, tuned for dual-core
  CPUs and integrated graphics:

  ```
  -XX:+UseG1GC -XX:+ParallelRefProcEnabled -XX:MaxGCPauseMillis=50
  -XX:+UnlockExperimentalVMOptions -XX:+DisableExplicitGC
  -XX:G1NewSizePercent=20 -XX:G1ReservePercent=20
  -XX:InitiatingHeapOccupancyPercent=15
  ```

- **Ultra FPS Profile (one-click):** a single checkbox for Fabric instances
  fetches **Sodium, Lithium, FerriteCore, ImmediatelyFast, Entity Culling**
  (plus Fabric API) from Modrinth — mods with no build for the selected
  Minecraft version are skipped instead of failing — and rewrites
  `options.txt` for maximum FPS on Intel HD graphics:
  render distance **6**, simulation distance **5**, **VSync off**,
  smooth lighting **off**, particles **minimal**, entity shadows **off**.
- **Fast startup & fast installs:** parallel file verification runs across a
  thread pool, cached files are matched by size (no re-hashing), and a
  verified-asset-index marker skips redundant asset checks entirely once the
  cache is known good.

## Compatibility

| Target | Supported Scope | Details |
| :--- | :--- | :--- |
| **Vanilla** | `1.x` & `26.x` | Downloaded from Mojang manifest with SHA1 and native checks |
| **Fabric** | `1.14.x`+ & `26.x` | Loader resolved via Fabric Meta API with fallback table |
| **Forge** | `1.x` & `26.x` | Legacy (`< 1.13.0`) via Prism metadata; Modern (`>= 1.13.0`) via installer |
| **Quilt** | `1.14.4+` & `26.x` | Profiles resolved via Quilt Meta v3 API |
| **NeoForge** | `1.20.x`, `1.21` / `1.21.x` & `26.x` | Resolved from NeoForge Maven repository (`1.20.1` via `forge` artifact) |
| **Ultra FPS pack** | `1.16.4+` & `26.x` (Fabric) | Sodium, Lithium, FerriteCore, ImmediatelyFast, Entity Culling |

**System requirements:**
- **Windows (`x64`):** Windows 10 or newer and **OpenGL 3.3 Core** or newer
  (Intel HD Graphics 520 and similar iGPUs are supported).
- **Linux (`x86_64`):** glibc 2.35+ and **OpenGL 3.3 Core** or newer.

## Downloads

Every push builds Windows binaries automatically. Open the repository's
**Actions → Build Windows (CreatorSS)** tab and download the latest artifact:

- **`CreatorSS-Windows-x64-standalone`** — a single self-contained `CreatorSS.exe`
  (static build, no DLLs needed; falls back to the portable zip if the
  static link ever fails).
- **`CreatorSS-Windows-x64`** — portable zip with `CreatorSS.exe`, the required
  runtime DLLs and `cacert.pem`.

Unsigned binaries may trigger a SmartScreen warning on first launch
(**More info** → **Run anyway**).

## Building

Requires **C++20** and **CMake 3.20+** (fetches `miniz` automatically via `FetchContent`).

### Windows (MSYS2 UCRT64)

In the **MSYS2 UCRT64** terminal:
```bash
pacman -Syu
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake \
  mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-curl \
  mingw-w64-ucrt-x86_64-openssl mingw-w64-ucrt-x86_64-glfw \
  mingw-w64-ucrt-x86_64-nlohmann-json mingw-w64-ucrt-x86_64-pkgconf \
  mingw-w64-ucrt-x86_64-ca-certificates
```

Build:
```bash
# Portable build (CreatorSS.exe + DLLs):
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Standalone single-file build (fully static):
cmake -B build-static -G Ninja -DCMAKE_BUILD_TYPE=Release -DCREATORSS_STATIC_EXE=ON
cmake --build build-static
```

### Linux

Install dependencies for your distribution:

**Debian / Ubuntu / Mint / Kali / Pop!_OS:**
```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake git pkg-config unzip \
  libglfw3-dev libgl1-mesa-dev libcurl4-openssl-dev libssl-dev \
  nlohmann-json3-dev libx11-dev libxrandr-dev libxinerama-dev \
  libxcursor-dev fonts-dejavu-core
```

**Fedora / RHEL / CentOS Stream:**
```bash
sudo dnf install -y gcc-c++ cmake git pkg-config unzip \
  glfw-devel mesa-libGL-devel libcurl-devel openssl-devel \
  nlohmann-json-devel libX11-devel libXrandr-devel \
  libXinerama-devel libXcursor-devel dejavu-sans-fonts
```

**Arch / Manjaro / EndeavourOS:**
```bash
sudo pacman -S --needed base-devel cmake git pkg-config unzip \
  glfw mesa curl openssl nlohmann-json libx11 libxrandr \
  libxinerama libxcursor ttf-dejavu
```

Build and run:
```bash
git clone https://github.com/nicepro9096-prog/MurgiLauncher.git
cd CreatorSSLauncher
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
./build/CreatorSS
```

## How It Works Under the Hood

1. **MinecraftInstaller & Downloader:** syncs with the Mojang manifest,
   verifies SHA1 checksums in parallel, matches cached files by size, skips
   already-verified asset indexes, and downloads missing client, library,
   asset and native files with a worker pool.
2. **ModLoaders & ProcessRunner:** installs **Fabric**, **Forge** (Legacy and
   Modern), **Quilt**, or **NeoForge** and runs external installers via
   `ProcessRunner` with log capture and timeouts.
3. **Ultra FPS profile:** downloads the Modrinth pack and merges the FPS
   settings into the instance's `options.txt` on every launch.
4. **JavaManager:** resolves and downloads portable Adoptium JRE runtimes and
   extracts ZIP archives with `miniz`.
5. **JavaLauncher:** deduplicates classpath entries, builds the JVM and game
   arguments (G1GC profile, offline or Microsoft auth), starts Minecraft
   detached, and the launcher process exits so the game gets the whole
   machine.

## File Locations

- **Windows:** `%APPDATA%\CreatorSS\` (instances, shared cache, runtimes,
  settings) and `%APPDATA%\CreatorSS\logs\creatorss.log`.
- **Linux:** `~/.creatorss/` and `~/.creatorss/logs/creatorss.log`.
- **Game output:** `<data dir>\game.log` (written by the Java process).

## Known Limitations

- Unsigned Windows binaries may trigger a SmartScreen or antivirus warning on
  first launch (**More info** → **Run anyway**).
- First-time installation of a version downloads thousands of asset files;
  subsequent launches are much faster due to local caching.
- Nicknames are sanitized to safe ASCII characters (`A-Z`, `a-z`, `0-9`, `_`)
  for server and world file compatibility.
- The Microsoft session is stored in plain text in `launcher_settings.json`
  (acceptable for a personal machine; delete the file to sign out everywhere).

## License [![License](https://img.shields.io/static/v1?label=License&message=GPL-3.0-or-later&logo=gnu&color=C4282D)](LICENSE)

Based on CLauncher, licensed under `GPL-3.0-or-later`. See the
[LICENSE](LICENSE) file for the full text.
