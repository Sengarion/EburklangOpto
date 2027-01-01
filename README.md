# Eburklang Opto

A free, open-source optical compressor for macOS, Windows and Linux (VST3 and CLAP), inspired by a classic Danish
tube opto compressor.

**[Download](https://github.com/Sengarion/EburklangOpto/releases)** for macOS, Windows and Linux. The
[wiki](https://github.com/Sengarion/EburklangOpto/wiki) explains the whole signal path, with the equations.

- **Opto compression fitted to measurements.** The threshold curve and the timing are fitted to public recordings of a real unit.
- **Tube and transformer colour** from circuit models, with 2x, 4x or 8x oversampling.
- **Four timing modes:** Fixed, Manual, Fix/Man (your timing plus fast peak catching) and Fix/2A (fast peaks plus the two-stage
  release of a classic opto leveller, fitted to recordings of one).
- **Four stereo modes:** Linked, Dual Mono, Mid/Side and Mono. External sidechain and a sidechain low cut.
- **Every instance is slightly different.** Each one draws two of 25 modelled units, one per channel. Tolerance at 0 % makes them all
  identical.
- **Input Drive, Heat, Mix and Level Match**, a VU meter, and harmonics and gain reduction displays that open beneath the panel.

## Requirements

- **macOS:** 12 or later, Apple Silicon or Intel
- **Windows:** 64-bit Windows 10 or later. On an ARM computer, Windows 11: the ARM64 version is for hosts that run as native ARM64
  apps; for all other hosts, use the x64 version there too
- **Linux:** x86-64 or ARM64, with glibc 2.35 or later, as in Ubuntu 22.04
- A host that loads VST3 or CLAP plugins (developed for REAPER)

Eburklang Opto is developed and used on an Apple Silicon Mac. The other versions are built and tested
automatically, but have had little or no use in real projects. Reports are welcome under Issues.

## Formerly LustreOpto

Eburklang Opto was called LustreOpto, and Orlume Opto in version 0.2.4 only. It is the same plugin under a new name: projects saved with either
open with Eburklang Opto, with their settings. Remove the old files when you upgrade. [Details and steps](docs/BRAND_MIGRATION.md).

## Build and install

You need CMake 3.22 or later, Ninja and Clang (macOS: Xcode; Windows: Visual Studio with clang-cl). The first configure downloads JUCE,
the CLAP wrapper and Catch2. On Linux, first install the packages listed in
[.github/workflows/build.yml](.github/workflows/build.yml).

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
```

```bash
cmake --build build
```

- **macOS:** builds for your own Mac's processor and macOS 15 or later. For a build like the download, add `"-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64"
  -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0`. `-DEBURKLANGOPTO_INSTALL=ON` also copies the plugins to
  `~/Library/Audio/Plug-Ins/VST3` and `~/Library/Audio/Plug-Ins/CLAP`, replacing any Eburklang Opto already there.
- **Windows:** configure in an x64 or, on an ARM computer, an ARM64 developer prompt, and add `-DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl`.
- **Linux:** add `-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++`.
- Otherwise nothing is installed: the plugins are in `build/EburklangOpto_artefacts/Release`.

Run the tests with:

```bash
ctest --test-dir build -j8
```

The Mac plugins are signed ad hoc, not notarized by Apple. A copy you build yourself just works; macOS may block a copy downloaded from
elsewhere until you allow it in System Settings > Privacy & Security.

## How it works

See [docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md) for the model, what is fitted to data and what isn't, and
[docs/VALIDATION.md](docs/VALIDATION.md) for how accurate it is and how that was measured. If you want
to change the code, start with [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): the rules it follows, and why.

## The name

*Ebur* comes from the Eburones, the ancient people of the region around Tongeren in Belgium, where the developer has his roots. *Klang* is German for
sound: he now lives near Mount Rigi, in German-speaking Switzerland. **Belgian roots. Swiss precision.**

## Licence and credits

Eburklang Opto is free software under the [GNU Affero General Public License, version 3](LICENSE.md), without any warranty. If you
distribute it or a modified version, you must offer the source under the same licence.

[CREDITS.md](CREDITS.md) lists the measurements and libraries it builds on.

## Trademarks

Eburklang Opto is an independent project. It is not affiliated with, endorsed by or sponsored by any hardware or plugin manufacturer.
Product names mentioned in the documentation and the source code are trademarks of their owners and only identify the equipment that
was studied. TUBE-TECH is a registered trademark of Lydkraft ApS. VST is a trademark of Steinberg Media Technologies GmbH.
