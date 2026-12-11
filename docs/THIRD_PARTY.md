# Third-party components and licence obligations

LightPlay's own code is MIT-licensed (see `LICENSE`). It is a clean-room
implementation: no code or assets from QQ Player (Tencent) or FxSound were
copied. Standard DSP formulas (RBJ Audio EQ Cookbook) are used with
attribution in the source.

## Runtime dependencies (dynamically linked / loaded)

| Component | Version pinned | Licence | How we comply |
|---|---|---|---|
| Qt Widgets | 6.12.1 (2026-09-30) | LGPL-3.0 (open-source edition) | Dynamic linking via official Qt DLLs deployed by `windeployqt`; users can replace the Qt DLLs. No static Qt linking. |
| libmpv | v0.41.0-1048-g13a4bfbc1, zhongfly LGPL dev build 2026-09-13, archive SHA-256 `152188dd…fb640` | LGPL-2.1-or-later build of mpv | `libmpv-2.dll` is loaded at runtime as a separate DLL and shipped unmodified next to the executable; users can replace it with their own LGPL build. Source: https://github.com/mpv-player/mpv and build scripts https://github.com/zhongfly/mpv-winbuild |
| FFmpeg | inside the libmpv build above (8.x line; exact build string recorded at packaging time) | LGPL-2.1-or-later in this build variant | Same as libmpv: separate DLL, unmodified, replaceable. The `lgpl` archive variant is chosen deliberately; never ship a `gpl` variant without re-licensing LightPlay. |

Rules that keep us compliant:

1. Never statically link Qt, libmpv or FFmpeg into `LightPlay.exe`.
2. Never ship GPL variants of FFmpeg/libmpv builds.
3. Keep this file and the component licence texts in every distribution.
4. Record the exact pinned version + SHA-256 of every binary dependency in
   `.github/workflows/build.yml` comments when bumping.

## Planned optional components (not yet dependencies)

| Component | Licence | Note |
|---|---|---|
| libass | ISC | Subtitle rendering, lazy-loaded, optional/off by default |
| Signalsmith Stretch | MIT | Tempo/pitch; replaces SoundTouch (LGPL) / Rubber Band (GPL) |
| yt-dlp | Unlicense (public domain) + its own deps | Downloaded on first use, self-updating, separate process |
| YAMNet | Apache-2.0 | Optional semantic layer; never in the safety path |

## Explicitly rejected on licence grounds

FxSound code (AGPL-3.0), JUCE DSP (AGPL/commercial), Rubber Band (GPL),
BBC audiowaveform (GPL-3.0), any Tencent QQ Player code/assets.
