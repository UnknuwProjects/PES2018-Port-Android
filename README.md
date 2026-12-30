# PES 2018 — Android Port

An Android port of **Pro Evolution Soccer 2018** (Xbox 360, Europe) that runs
natively on ARM64 phones. The game's PowerPC code is recompiled ahead of time
to C++ with XenonRecomp; a host runtime covers the console's kernel, GPU
(Vulkan) and audio, and a Kotlin app handles setup, settings and launch.

This repository is the public home of the port by
[UnknuwProjects](https://github.com/UnknuwProjects). It builds on the work of
others, and the credit matters:

- The recompilation and runtime come from the PES 2017 Android recomp by
  PaulCombal, GuruMachanica and contributors, maintained as
  [dzakyraf/pes2017-recomp](https://github.com/dzakyraf/pes2017-recomp).
- The PES 2018 port of that work is by
  [sharifhidayatulloh](https://github.com/sharifhidayatulloh/pes2018-recomp).
- This Android release — direct disc-image play, the in-game pause panel, the
  Indonesian translation of the game itself, Mali support and the rest of the
  list below — is by UnknuwProjects.

The downloadable GPU drivers are other people's work too: **MaliSX2** by
[bmdhacks](https://github.com/bmdhacks/malisx2) for Mali GPUs, and the
**Turnip** builds by [K11MCH1](https://github.com/K11MCH1/AdrenoToolsDrivers)
and [StevenMXZ](https://github.com/StevenMXZ/freedreno_turnip-CI), from
Mesa's Freedreno driver, for Adreno GPUs.

**No game data is included or distributed here.** You need your own copy of
the game; see *What you need*.

## What's different from the original port

- **Play straight from the disc image.** Point the app at your ISO and play —
  no 7.3 GB install. Game files, saves and logs live in a shared folder you
  pick, outside `Android/data`, so uninstalling the app loses nothing.
- **The game speaks Indonesian.** 11,364 of the game's own strings — menus,
  Master League, Become a Legend, gameplay tips, system messages — are
  translated and bundled in the APK. The ISO is never modified; the
  translation loads as an overlay and can be switched off.
- **Four app languages.** The launcher and the pause panel speak Indonesian,
  English, Spanish and Portuguese, chosen in one place: a single language
  setting in the launcher and in the panel drives the interface and the game
  text together.
- **A pause panel in the game's own style.** Dark navy and cyan, like the
  game's menus, with tabs for graphics, performance, controls, drivers and
  cheats (ball size, crowd) — replacing the stock dialog.
- **Mali support that works out of the box.** MaliSX2 can be downloaded from
  inside the app, multisampling is kept off while it is active (it does not
  support it), and Mali phones get tuned defaults: a 30 FPS limit with frame
  generation and a one-tap **performance saver** preset in the panel.
- **Touch controls with L3 and R3 shown**, in both Xbox and PlayStation
  layouts, plus a fill-screen option for displays narrower than 16:9 ([#17](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/17), [#25](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/25)).
- **Fixes for reported issues** from the original project: DLC imports
  failing on large STFS packages ([#10](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/10)), CPU feature detection misreading
  some phones ([#16](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/16)), and dialog labels that rendered invisibly.

## How it runs on real phones (10 December 2026)

Every number here comes from a device log we have actually read, with the
settings that log recorded — not from screenshots or guesses. Settings
differ between entries and phones heat up over a long match, so read each
result together with its setup. A phone reported without a log is not
listed yet: send one through the in-game **Bug Report** menu and it can be
added here with real numbers.

<table>
<thead><tr><th>⚽ Phone</th><th>Driver &amp; setup</th><th>Match</th><th>Feel</th></tr></thead>
<tbody>
<tr><td><strong>Tester phone · Adreno 830</strong></td><td>Turnip · custom: 2x internal, scene 100%, MSAA on</td><td align="center"><img alt="60-61 FPS" src="https://img.shields.io/badge/FPS-60--61-1faa59?style=flat-square&labelColor=0b1e3a"></td><td align="center">🟢 Smooth</td></tr>
<tr><td><strong>Xiaomi 14T Pro · Mali-G720</strong></td><td>Exhibition · driver and settings not recorded</td><td align="center"><img alt="60 FPS" src="https://img.shields.io/badge/FPS-60-1faa59?style=flat-square&labelColor=0b1e3a"></td><td align="center">🟢 Smooth</td></tr>
<tr><td rowspan="3"><strong>Xiaomi 22101316G · Mali-G68</strong><br><sub>developer's own phone — one phone, three setups</sub></td><td>System driver · scene 50% fixed, long match</td><td align="center"><img alt="53-61 FPS" src="https://img.shields.io/badge/FPS-53--61-7fb069?style=flat-square&labelColor=0b1e3a"></td><td align="center">🟢 Smooth</td></tr>
<tr><td>MaliSX2 · Medium preset, 30 limit + frame generation</td><td align="center"><img alt="25-30 FPS" src="https://img.shields.io/badge/FPS-25--30-c9a227?style=flat-square&labelColor=0b1e3a"></td><td align="center">🟡 Playable</td></tr>
<tr><td>System driver · scene 63% + dynamic resolution, 30 limit + frame generation, crowd off</td><td align="center"><img alt="27 FPS median, real frames" src="https://img.shields.io/badge/FPS-27_median-e07b24?style=flat-square&labelColor=0b1e3a"><br><sub>real frames</sub></td><td align="center">🟡 Playable</td></tr>
</tbody>
</table>

Frame generation inserts made frames between the real ones, so a capped
30 with frame generation feels smoother than the real-frame count alone.
Entries above say which number is which.

### Quality presets, from lightest to heaviest

One preset sets every performance and graphics setting at once; changing
any of them afterwards makes it Custom.

- `█████░░░░░` **Potato** — scene 50%, crowd off, target 30 FPS + frame generation
- `██████░░░░` **Low** — scene 60%, crowd off, target 30 FPS + frame generation
- `███████░░░` **Medium** — scene 75% (60% on Mali), crowd reduced, target 60 FPS (30 + frame generation on Mali)
- `████████░░` **High** — scene 85% (70% on Mali), crowd full, target 60 FPS
- `██████████` **Maxed** — scene 100%, internal resolution up to 4x, crowd full, target 60 FPS

### Known problems

- On wide phones the 3D view widens to the screen shape, but the 16:9 HUD
  still stretches with it — the radar and bars look wider than the original.
- Master League auto-save must be switched on in the game's Detailed
  Settings and bound with one manual save first; replays in Master League
  cannot be skipped yet.
- Licensed club logos are not bundled. Install a logo or edit patch from
  the Patch menu if you want them.
- With MaliSX2 active, MSAA stays off — that driver does not support it.
- Some patch components only get their category name after installing;
  before that they honestly read as unrecognized.
- Older phones without ARMv8.2 need the `-compat` APK from the release.

## What you need

- An **arm64 Android** phone, Android 10 or newer recommended, with Vulkan
  and roughly 10 GB of free storage.
- Your own copy of **PES 2018 for Xbox 360, Europe** (XEX version 16). Other
  regions and versions will not work — the app checks the executable's
  SHA-256 and tells you if yours is a different one. A disc image (ISO) or an
  extracted folder both work.

## Install

1. Download `PES2018.apk` from the
   [latest release](https://github.com/UnknuwProjects/PES2018-Port-Android/releases/latest)
   and install it. Android may ask you to allow installs from your file
   manager; Play Protect may offer to scan the app — that is normal for an
   app installed outside the Play Store.
2. Open the app and choose the folder where your game lives, or the ISO file
   itself.
3. Open **Graphics driver** to see what’s available and choose a driver.
   - **Mali-G57, G68, G77, G78** — if **MaliSX2** isn’t listed yet, tap **Download a driver**.
   - **Adreno** — if you have a compatible Turnip ZIP from a trusted source, tap **Import a driver (.zip)** and pick the ZIP without unpacking it. If you saved it with [Driver Driver](https://github.com/chosen-man/driver-driver/blob/main/docs/start/en.md), look in the creator’s folder.
   - Importing a driver selects it. To switch back, tap the first row, **The phone's own driver**.
4. Tap **KICK OFF** to start. The pause panel opens during a match; the
   performance saver preset is on its Performance tab.

## Verify your download

Release APKs are signed with the project's own key. If the fingerprint of
the APK you downloaded is anything else, it is not from here:

```
SHA-256: 8F:D1:4C:92:1C:12:F6:54:99:42:74:A3:87:84:E4:1C:78:EF:FD:1A:0D:3A:F9:CF:D7:8A:87:B4:FB:AF:82:1E
```

## Support

Bug reports go through [GitHub Issues](https://github.com/UnknuwProjects/PES2018-Port-Android/issues) — a report
with your phone model, Android version and the game's log (in the `logs`
folder beside your game) is one that can actually be fixed.

If the port is worth something to you:
[Saweria](https://saweria.co/Unknuw) ·
[Sociabuzz](https://sociabuzz.com/unknuw/tribe)

## License

GPL-3.0 — see [LICENSE](LICENSE). The game itself belongs to its respective
owners; nothing from it is in this repository.
