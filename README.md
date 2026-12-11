# LightPlay

A fast, lightweight Windows 10 video player with precise audio control —
built for weak hardware (6th-generation Intel, 16 GB RAM, small SSD) and
for viewers who never want a scream, shout or gunshot to reach them.

**Status: early development (0.1.0).** The audio DSP core is implemented
and unit-tested; the Qt/libmpv application skeleton builds in CI. Features
below are marked honestly: ✅ done, 🚧 in progress, 📋 planned.

## Why

Series and films mix quiet dialogue with sudden screaming, shouting,
fights and gunshots. Reactive volume levellers hear the blast at the same
moment you do. LightPlay is a player, so it can look ahead:

- **Pre-analysis mode** ✅ (core): the whole file's audio is analysed first
  (tens of seconds for an episode), every loud event is mapped, and gain
  is ducked *before* each event during playback. Zero screams heard.
- **Realtime mode** 🚧: same engine with a 2-second analysis-ahead buffer.
- **Fixed sound ceiling** ✅ (core, unit-tested sample-by-sample): a
  look-ahead true-peak brickwall limiter, separate toggle, that loud
  audio can never exceed.
- **Levelling / anti-shouting** ✅ (core): look-ahead loudness gain riding.
- **Equalizer** ✅ (core + UI): 10-band RBJ biquad EQ, click-free sliders.
- **Dialogue boost + 5.1/7.1 downmix** ✅ (core).
- **Waveform view** ✅ (core + widget, optional/off by default): loud
  peaks coloured orange/red, click to seek, zero cost when off.
- **Playback** 🚧: stock libmpv (LGPL) + FFmpeg 8.x, D3D11VA hardware
  decode, Qt 6 Widgets custom-painted UI, Arabic RTL ready. Playlist
  (files/folder/m3u/pls), recent files, resume position, track
  selection (audio/subtitle/dual subtitle), speed, screenshot, aspect
  ratio, rotate, fullscreen/mini mode are implemented; the full
  QQ Player parity checklist is in
  [docs/FEATURE_PARITY.md](docs/FEATURE_PARITY.md).
- **Web streams** 📋: direct HLS/DASH plus yt-dlp resolution for most
  player servers. DRM services (Netflix etc.) cannot work in a custom
  pipeline — stated plainly, never promised.
- **Speech → Arabic subtitles** 📋: Gemini audio API primary (NVIDIA ASR
  does not support Hindi/Arabic), burned-in subtitle style learning via OCR.
- **Subtitles** 🚧: libass via libmpv, optional and off by default;
  track/dual/delay/visibility implemented, styling UI planned.

## Performance budgets (target machine)

Installer ≤ 90 MB · idle RAM ≤ 45 MB · warm startup ≤ 400 ms ·
no resident process, service, driver or autostart · per-user install,
no admin rights. Honest hardware ceiling: H.264/HEVC-8 hardware decode on
Skylake; AV1 720p guaranteed, 1080p best-effort; heavy 4K is not realtime
on a 6th-gen CPU in any player.

## Build

Core library + tests (any platform, no downloads):

```sh
cmake -S . -B build -DLIGHTPLAY_BUILD_UI=OFF
cmake --build build
ctest --test-dir build --output-on-failure
```

Full application: Qt 6.12.x Widgets + `libmpv-2.dll` next to the
executable. See `.github/workflows/build.yml` for the exact pinned CI
recipe (windows-2025 runner, Windows 10 target).

## Architecture

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and
[docs/ROADMAP.md](docs/ROADMAP.md). Licence notes for Qt/libmpv/FFmpeg
(LGPL, dynamic) are in [docs/THIRD_PARTY.md](docs/THIRD_PARTY.md).
LightPlay's own code is MIT-licensed and clean-room: no QQ Player or
FxSound code or assets are used.

## Arabic

واجهة البرنامج جاهزة للعربي (اتجاه يمين-لشمال)، والترجمة العربية
للكلام ضمن الخطة. ملخص البحث والتصميم موجود في وثائق المشروع.
