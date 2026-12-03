# Multispy Revived

*[Leggi in italiano](README.it.md)*

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/xsauroxplayer)

![The detectives' menu, full screen at 1920x1440](docs/screenshot.png)

**Multispy** (1998), the promotional CD-ROM game of the Fiat Multipla, a Macromedia Director 6 adventure with six
parody detectives, running on Windows 10 and 11. On today's Windows it stops at the start with
*Problem opening "...\Temp". -34*, asks you to install QuickTime 2 for its movies, and plays in a 640x480 box in
the middle of a black screen. This project fixes all of that with a DLL next to the original files.

The original files are unchanged. The fix is a DLL, a small launcher and two settings files.

## Play

1. Download `Multispy-Revived.zip` from the [Releases](../../releases) page and unzip it.
2. Run `Multispy\Multispy.exe`.

You don't need to install anything (not even QuickTime), mount an image or have the CD. The game runs in a
borderless full-screen window, scaled to your monitor with its original 4:3 shape and sharp pixels; Alt+Enter
switches to a window and back. The language (Italian, English, French, German, Spanish) is chosen in the game, with
the flags at the start; the intro pages wait for a click.

## What it fixes

- **The start.** The game computes free disk space in a 32-bit number, which overflows on today's disks and reads
  as "disk full" (Mac error -34). `msvfw32.dll` reports at most 1 GB, and the game's temporary files go to the
  game folder.
- **QuickTime without installing it.** `tools\build.py` unpacks the QuickTime 2.1.1 runtime from the installer on
  the disc into `DATA\`, next to the game: the movies play, nothing is installed in Windows, and QuickTime's
  `QTW.INI` is kept in `DATA\` too.
- **High resolutions.** The game sees a 640x480 screen; its picture is drawn into memory and shown with
  Direct3D 11, scaled with a sharp-bilinear filter (GDI as a fallback). The mouse is mapped back to 640x480.
- **Sound late on the pictures.** Director's mixer kept 0.75 s of sound queued; `DATA\SPY32.INI`, read by the game
  itself, brings it down to 0.19 s.
- **CPU.** The game waits by polling without pause, a whole processor core at 100%; a 1 ms rest now and then
  brings it from 60 s to 9 s of CPU per minute.
- **The launcher.** The disc's `multispy.exe` is a 16-bit program that 64-bit Windows cannot run; `Multispy.exe`
  starts the game from its folder.

## Settings

`multispy.ini`, next to the game:

| Section | Key | Values (default first) | Effect |
| --- | --- | --- | --- |
| `[display]` | `mode` | `fullscreen`, `window` | fullscreen is a borderless window covering the monitor |
| `[display]` | `filter` | `sharp`, `smooth`, `nearest` | scaling: crisp even pixels, bilinear, or plain pixel repetition |
| `[display]` | `integer_scale` | `0`, `1` | scale by whole numbers only (black borders) |
| `[display]` | `renderer` | `gpu`, `gdi` | Direct3D 11, or GDI if the graphics card gives trouble |
| `[mouse]` | `capture` | `1`, `0` | in full screen, keep the cursor inside the picture while the game is in front |
| `[performance]` | `idle_sleep` | `1`, `0` | rest 1 ms now and then while the game waits |
| `[debug]` | `log` | `1`, `0`, `2`, `3` | `multispy_log.txt`: 0 none, 1 setup and problems, 2 everything, 3 also every file opened |

## Building

Needs Python 3, 7-Zip and Visual Studio 2022 with C++. The disc image is not in this repository: put
`Multispy.iso` in the repository folder, or pass its path.

```
powershell -ExecutionPolicy Bypass -File tools/make_dist.ps1 [-Iso Multispy.iso]
```

It runs `build.bat` (the DLL and the launcher), `tools\build.py` (the game folder, read straight from the CD image:
no mounting, no installer), then writes `dist\Multispy\` and `dist\Multispy-Revived.zip`. `python tools/build.py`
alone makes the test folder `game\`; files already there that are not on the disc (settings, logs) are kept.

| Path | Contents |
| --- | --- |
| `wrapper\src\` | the `msvfw32.dll` sources (C): `main.c` setup and hooking, `hooks.c` disk space, temp folder, ini files, `present.c` the virtual 640x480 screen and the Direct3D 11 / GDI presentation, `audio.c` sound diagnostics, `forward.c` the forwarded system exports |
| `wrapper\multispy.ini`, `wrapper\SPY32.INI` | the default settings: ours, and the game's own sound settings |
| `launcher\` | `Multispy.exe`, starts `DATA\spy32.exe` |
| `tools\` | `build.py`, `make_dist.ps1`, `run_test.ps1` (automated test runs), `gen_forward.py`, `ghidra\` export script |
| `NOTES.md` | how the game and the port work, and the findings behind each fix |

## Testing

`tools\run_test.ps1` starts the game, clicks and presses keys at given seconds (clicks in the game's 640x480
coordinates), takes screenshots, closes it and prints the log and the CPU time:

```
pwsh -File tools/run_test.ps1 -Seconds 60 -Shots "50" -Clicks "6:396,221 16:320,240 26:320,240" -Keys "40:altenter" -Front
```

It refuses to start while `spy32.exe` is running. Environment variables read by `msvfw32.dll`:

| Variable | Effect |
| --- | --- |
| `MSW_LOG_LEVEL=n` | log level, overrides `[debug] log` |
| `MSW_LOG=path` | log file instead of `multispy_log.txt` |
| `MSW_SHOTS=n` | save the shown picture every n seconds in `shots\` (32-bit BMP) |

## License

The code in this repository is under the [MIT License](LICENSE). Multispy and its data belong to their rights
holders.

## Support

This project is free. If it is useful to you, you can [buy me a coffee on Ko-fi](https://ko-fi.com/xsauroxplayer).
