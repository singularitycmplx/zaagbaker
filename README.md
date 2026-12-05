<div align="center">
  <img src="docs/website-logo.svg" alt="ZAAGBAKER" width="280">

  # ZAAGBAKER

  **Bake some tasty zaags, no ketamine required.**

  A modular synthesizer for hard dance kick drums — focused on zaags, but built to be versatile.

  [![Format: VST3](https://img.shields.io/badge/format-VST3-ff416c?style=for-the-badge)](#build-from-source)
  [![Platforms: Windows and Linux](https://img.shields.io/badge/platforms-Windows%20%7C%20Linux-7c3aed?style=for-the-badge)](#build-from-source)
  [![Releases](https://img.shields.io/badge/releases-coming%20soon-00bfa6?style=for-the-badge)](https://github.com/singularitycmplx/zaagbaker/releases)

  [**Releases**](https://github.com/singularitycmplx/zaagbaker/releases) · [**Features**](#the-rack) · [**Build from source**](#build-from-source)
</div>

---

## Make it hit different

ZAAGBAKER puts kick design in your hands. Shape everything the way you want. Don't get K-holed into one workflow. Add as many modules as you want and rearrange its guts to your hearts content. 

### The rack

| | |
|:--|:--|
| **Generate** | Start with oscillators or samples and make the sound your own. |
| **Shape** | Draw pitch and amplitude movement, then fine-tune the details. |
| **Destroy** | Build a processing chain and bring on the distortion. |
| **Explore** | Save and browse presets, preview sounds, and experiment with modulation. |

The project builds both **ZAAGBAKER**, a VST3 instrument, and **ZAAGBAKER FX**, a VST3 effect.

## Get ZAAGBAKER

Prebuilt downloads are planned. When available, you'll find them on the [GitHub releases page](https://github.com/singularitycmplx/zaagbaker/releases). Until then, you can build from source below.

## Build from source

### What you'll need

- Git, CMake 3.20 or newer, Python 3, and a C++20-capable compiler.
- A checkout of the [Steinberg VST3 SDK](https://github.com/steinbergmedia/vst3sdk), including its submodules. The SDK is not included in this repository.
- Cairo and libcurl development libraries; platform-specific dependencies are listed below.

Clone the project and SDK, including the SDK's submodules:

```sh
git clone https://github.com/singularitycmplx/zaagbaker.git
git clone --recursive https://github.com/steinbergmedia/vst3sdk.git
```

The commands below assume the two checkouts are side by side. Run them from the `zaagbaker` directory. You can instead set `VST3SDK_DIR` in your environment or in a local `.env` file; see [`.env.example`](.env.example).

> **Source-build assets:** The optional factory preset and wavetable data are not included in this repository. Without them, the build has an Init-only factory library and the wavetable oscillator uses sine waves. See [`.env.example`](.env.example) for the optional paths.

### Linux

On Debian or Ubuntu, install the build dependencies:

```sh
sudo apt install build-essential cmake git python3 pkg-config libcairo2-dev libcurl4-openssl-dev libx11-dev libxtst-dev
```

Configure and build both plugins:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DVST3SDK_DIR="$(pwd)/../vst3sdk"
cmake --build build --target zaagbaker-plugin zaagbaker-effects --parallel
```

The VST3 bundles are in `build/bundles/`. Copy the desired `.vst3` folders to `~/.vst3/` and rescan plugins in your DAW.

### Windows

Install Visual Studio with the **Desktop development with C++** workload, CMake, Git, Python 3, and [vcpkg](https://learn.microsoft.com/vcpkg/get_started/get-started). From PowerShell, install the dependencies with your vcpkg checkout:

```powershell
& "$env:VCPKG_ROOT\vcpkg.exe" install cairo:x64-windows curl:x64-windows
```

Set `VCPKG_ROOT` to your vcpkg directory if it is not already set. From the project directory, configure and build:

```powershell
cmake -S . -B build -A x64 `
  "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT\scripts\buildsystems\vcpkg.cmake" `
  "-DVST3SDK_DIR=$PWD\..\vst3sdk"
cmake --build build --config Release --target zaagbaker-plugin zaagbaker-effects --parallel
```

The VST3 bundles are in `build\bundles\`. Copy the desired `.vst3` folders to a VST3 location scanned by your DAW, such as `%LOCALAPPDATA%\Programs\Common\VST3`, and rescan. Builds using dynamic vcpkg dependencies also need their runtime DLLs available to the host.

---

<div align="center">
  <strong>30€ for Ketamine? What a shit deal. 🦄💩</strong>
</div>
