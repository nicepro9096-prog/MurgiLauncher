🇬🇧 English | 🇷🇺 [Русский](README_RU.md)

<p align="center">
  <img src="clauncher.png" alt="CLauncher" width="128" />
</p>

<h1 align="center">CLauncher</h1>

<p align="center">
  A lightweight native Minecraft launcher for Linux and Windows built in C++20 with Dear ImGui and OpenGL.<br />
  No ads, no telemetry, no store, and no account login required for local or offline profile-based play.
</p>

---

<p align="center">
  <img width="49%" alt="CLauncher v1.0.4 Main Window" src="[https://github.com/user-attachments/assets/9f4d0f31-8481-49d7-a79b-ddcbfe9de0f3](https://github.com/user-attachments/assets/9f4d0f31-8481-49d7-a79b-ddcbfe9de0f3)" />
  <img width="49%" alt="CLauncher v1.0.4 Settings Modal" src="[https://github.com/user-attachments/assets/d1585d76-1e45-430b-a374-f9c4e5ea5c58](https://github.com/user-attachments/assets/d1585d76-1e45-430b-a374-f9c4e5ea5c58)" />
</p>

---

## Features

- **Modloaders:** Supports **Vanilla**, **Fabric**, **Forge** (Legacy `< 1.13.0` and Modern `>= 1.13.0`), **Quilt**, and **NeoForge** with automatic vanilla installation and loader setup.
- **Isolated Instances:** Each instance keeps its own game directory, mods, and resource packs while sharing common libraries, assets, and runtimes.
- **Performance Mods:** One-checkbox installation of **Fabric API**, **Sodium**, **Lithium**, and **FerriteCore** via Modrinth on supported Minecraft versions (`1.16.4+` and `26.x`).
- **Automatic Java & Bundled ZIP Extraction:** Downloads required Adoptium JRE runtimes and extracts archives directly with `miniz` (with path-traversal checks and POSIX permission preservation), without relying on external archive tools.
- **Smart Downloads & Fast Launches:** Parallel downloads with SHA1 verification, size checks on cached files, and fast launching when a version is already installed and marked complete.
- **Adaptive ImGui UI & Settings Modal:** Resizable window (`480x380` minimum) with content-aware height auto-fitting, a centered **Settings** modal (language and `512 MB`–`4096 MB` RAM allocation) opened from the gear icon, and **English / Russian** localization.
- **Safe Game Launch & Logging:** Launches via `CreateProcessW` on Windows and `fork`/`execv` on POSIX with classpath deduplication, `@argfile` support on Java 9+, Log4Shell protection (`-Dlog4j2.formatMsgNoLookups=true` for `< 1.18.1`), and logs in `clauncher.log`.

## Compatibility

| Target | Supported Scope | Details |
| :--- | :--- | :--- |
| **Vanilla** | `1.x` & `26.x` | Downloaded from Mojang manifest with SHA1 and native checks |
| **Fabric** | `1.14.x`+ & `26.x` | Loader resolved via Fabric Meta API with fallback table |
| **Forge** | `1.x` & `26.x` | Legacy (`< 1.13.0`) via Prism metadata; Modern (`>= 1.13.0`) via installer |
| **Quilt** | `1.14.4+` & `26.x` | Profiles resolved via Quilt Meta v3 API |
| **NeoForge** | `1.20.x`, `1.21` / `1.21.x` & `26.x` | Resolved from NeoForge Maven repository (`1.20.1` via `forge` artifact) |
| **Performance Mods** | `1.16.4+` & `26.x` (Fabric) | Fabric API, Sodium, Lithium, FerriteCore |

**System requirements:**
- **Linux (`x86_64`):** glibc 2.35+ and **OpenGL 3.3 Core** or newer.
- **Windows (`x64`):** Windows 10 or newer and **OpenGL 3.3 Core** or newer.

## Downloads

Prebuilt builds and release notes are available on the [Releases page](https://github.com/nur-cpp/CLauncher/releases):

- **Linux (`x86_64`):** Self-contained `CLauncher-x86_64.AppImage`.
- **Windows (`x64`):** UCRT64 build with `CLauncher.exe`, required runtime DLLs, and `cacert.pem`.

## Building

CLauncher requires **C++20** and **CMake 3.20+** (fetches `miniz` automatically via `FetchContent`).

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
git clone https://github.com/nur-cpp/CLauncher.git
cd CLauncher
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
./build/CLauncher
```

### Windows (MSYS2 UCRT64)

In the **MSYS2 UCRT64** terminal:
```bash
pacman -Syu
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake \
  mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-curl \
  mingw-w64-ucrt-x86_64-openssl mingw-w64-ucrt-x86_64-glfw \
  mingw-w64-ucrt-x86_64-nlohmann-json
```

Build:
```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

## How It Works Under the Hood

1. **MinecraftInstaller & Downloader:** Syncs with the Mojang manifest, verifies SHA1 checksums, checks cached file sizes, and downloads missing client, library, asset, and native files in parallel.
2. **ModLoaders & ProcessRunner:** Installs **Fabric**, **Forge** (Legacy and Modern), **Quilt**, or **NeoForge** and runs external installers via `ProcessRunner` with log capture and timeouts.
3. **JavaManager:** Resolves and downloads portable Adoptium JRE runtimes and extracts ZIP archives with `miniz`.
4. **JavaLauncher:** Deduplicates classpath entries by `group/artifact:classifier` using version comparison, builds JVM and game arguments, and starts Minecraft.

## File Locations

- **Linux:** `~/.clauncher/` (instances, shared cache, runtimes, settings) and `~/.clauncher/logs/clauncher.log`.
- **Windows:** `%APPDATA%\CLauncher\` (instances, shared cache, runtimes, settings) and `%APPDATA%\CLauncher\logs\clauncher.log`.

## Known Limitations

- Unsigned Windows binaries may trigger a SmartScreen or antivirus warning on first launch (**More info** -> **Run anyway**).
- First-time installation of a version downloads thousands of asset files; subsequent launches are much faster due to local caching.
- Nicknames are sanitized to safe ASCII characters (`A-Z`, `a-z`, `0-9`, `_`) for server and world file compatibility.

## Community & Support

- **GitHub repository:** [https://github.com/nur-cpp/CLauncher](https://github.com/nur-cpp/CLauncher)
- **Discord (DM / Friend Request):** `9815900423`
