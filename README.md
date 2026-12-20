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
3. On a Mali phone, open the **Driver** screen and download **MaliSX2** —
   on most Mali GPUs it is noticeably smoother than the built-in driver.
4. Tap **Kick Off** and play. The pause panel opens during a match; the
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
