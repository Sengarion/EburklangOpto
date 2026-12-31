# From LustreOpto to Eburklang Opto

On 31 December 2026 the Lustre plugins were renamed to **Eburklang**, by Holtackers Audio. Eburklang Opto is the plugin that was
published as LustreOpto, with the same controls and the same saved settings. Version 0.2.4 was released for a few hours as
Orlume Opto; its files must be removed too before you install.

| | First name | For a few hours | Now |
|---|---|---|---|
| Name | LustreOpto | Orlume Opto | Eburklang Opto |
| Versions | up to 0.2.2 | 0.2.4 | from 0.2.5 |
| Files | `LustreOpto.vst3`, `LustreOpto.clap` | `Orlume Opto.vst3`, `Orlume Opto.clap` | `Eburklang Opto.vst3`, `Eburklang Opto.clap` |
| Repository | Sengarion/LustreOpto | Sengarion/OrlumeOpto | [Sengarion/EburklangOpto](https://github.com/Sengarion/EburklangOpto) |

The maker shown by hosts changed from "Holtackers" to "Holtackers Audio" with 0.2.4. It is a label; no ID is made from it.

## What keeps the former name, and why

Hosts store these in every project. If one changed, projects saved with an earlier name would no longer find the plugin or its settings.
They stay for good (`CMakeLists.txt`, `Source/PluginProcessor.h`).

| Identifier | Value | Used for |
|---|---|---|
| VST3 processor ID | `ABCDEF01 9182FAEB 486C746B 4C6F7074` | finding the plugin in VST3 projects |
| VST3 controller ID | `ABCDEF01 1234ABCD 486C746B 4C6F7074` | its settings and interface |
| Manufacturer and plugin code | `Hltk`, `Lopt` | JUCE makes both VST3 IDs from them |
| CLAP ID | `com.holtackers.lustreopto` | finding the plugin in CLAP projects |
| Bundle ID | `com.holtackers.lustreopto` | macOS |
| Root tag of the saved state | `LustreOptoState` | recognising saved settings |

Parameter IDs, their order, ranges, choices and automation are unchanged, and none of them contains the name.
The CMake options are now `EBURKLANGOPTO_...` instead of `LUSTREOPTO_...` or `ORLUMEOPTO_...`. A build doesn't install the plugins unless `-DEBURKLANGOPTO_INSTALL=ON` is given.

## Saved projects

- Projects saved with LustreOpto or Orlume Opto open with Eburklang Opto, with the same settings and automation. The identifiers above are the same, so it
  works in both directions: LustreOpto 0.2.2 and Orlume Opto 0.2.4 also read what Eburklang Opto 0.2.5 saves.
- The plugin keeps nothing outside the project: no settings folder, no preset folder, no registry entries. There is nothing to move.
  Presets saved by your host belong to the plugin's ID and stay with it. Some hosts file them under the plugin's *name*
  instead; there, load them once from the old name's list.

## Upgrading

Don't keep two of them installed. They have the same IDs, so a host may load any of them.

1. Close your host.
2. From the folders below, delete these, whichever you have, and nothing else: `LustreOpto.vst3`, `LustreOpto.clap`,
   `Orlume Opto.vst3` and `Orlume Opto.clap`.
3. Copy `Eburklang Opto.vst3` or `Eburklang Opto.clap` there.
4. Start your host. If it shows an old name or misses the plugin, let it scan everything again (REAPER: Preferences > Plug-ins >
   VST or CLAP > Clear cache and re-scan).

| | VST3 | CLAP |
|---|---|---|
| macOS | `~/Library/Audio/Plug-Ins/VST3` | `~/Library/Audio/Plug-Ins/CLAP` |
| Windows | `C:\Program Files\Common Files\VST3` | `C:\Program Files\Common Files\CLAP` |
| Linux | `~/.vst3` | `~/.clap` |

The downloads are plain archives without an installer, so nothing is removed for you.

## What was checked (macOS, Apple silicon, 31 December 2026)

| Check | Result |
|---|---|
| Unit tests | 213 of 213 passed |
| pluginval, strictness 10 | passed |
| clap-validator | 33 passed, 0 failed, 0 warnings |
| Compiled identifiers | read from the built plugins: VST3 processor and controller IDs, CLAP ID and bundle ID are the same as in the released versions |
| Sound, before and after the rename | bit-identical in 96 renders (44.1 to 192 kHz, mono and stereo, automation, bypass), compared with the released Orlume Opto 0.2.4 |
| Saved states | settings saved by the last LustreOpto build (0.2.3, not published) load with every parameter as it was, and the other way round; five states saved by LustreOpto 0.2.2 are a permanent test |
| Projects | REAPER 7.86 projects with automation and a bypassed plugin, saved with that LustreOpto build and with Orlume Opto 0.2.4, opened with only the renamed plugins available: VST3 and CLAP load, with the same parameters, automation, bypass and latency as with the old plugin |
| Panel | the name, the space it takes in the header, and the version changed; nothing overlaps or is cut off |

## Known limitations

- A plugin slot saved in REAPER keeps the label it was saved with, so an old project may go on showing the former name there. The plugin's own panel shows the new one.
- Old projects were opened in REAPER on macOS only. Windows and Linux builds are compiled, tested and validated by GitHub Actions, not opened in a DAW.
- Compared with LustreOpto 0.2.2, Eburklang Opto also has the changes made in 0.2.4: the release of FIX/2A sounds different, and changing Timing fades. The other settings sound as they did. The sound is the same as in 0.2.4.
