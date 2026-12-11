# LightPlay architecture

Decisions come from the 2026-12-11 deep research (11 areas + libmpv DSP
insertion study). This document maps them to code.

## Layers

```
┌────────────────────────────────────────────────────────────┐
│ Qt 6 Widgets UI (custom-painted, no QSS chrome, RTL-ready) │
│  MainWindow · WaveformWidget · AudioSettingsPanel          │
├────────────────────────────────────────────────────────────┤
│ Player backend: stock libmpv, runtime-loaded DLL           │
│  HWND embed · hwdec=d3d11va · vo=gpu-next · profile=fast   │
│  lavfi chain: EQ → dialogue → @ride volume → alimiter last │
├────────────────────────────────────────────────────────────┤
│ lightplay_core (engine-independent, zero Qt/libmpv deps)   │
│  audio: RBJ EQ · loudness rider · true-peak ceiling        │
│         downmix/dialogue · audio chain (ceiling always     │
│         last)                                              │
│  analysis: event map (scream/gunshot/fight) + ducking      │
│  waveform: 50 buckets/s peaks + compact cache format       │
└────────────────────────────────────────────────────────────┘
```

## Why stock libmpv (and where the DSP lives)

Researched verdict: own C++ DSP cannot be inserted into stock libmpv
(no audio-frame callback, no custom-filter registration; request open
since 2017). The user's two modes make stock libmpv sufficient for v1:

- **Pre-analysis mode**: we decode/analyse the file ourselves with
  `lightplay_core`, build a gain envelope (levelling ∩ ducking), ride a
  labelled lavfi `volume` filter from the client pre-shifted early, and
  keep `alimiter=level=false:latency=1` last as the ceiling.
- **Realtime mode**: progressive pre-analysis a few seconds ahead of the
  playhead, same envelope machinery.
- **Phase 2** (only if a formally provable in-chain ceiling is demanded):
  fork mpv with a native filter hosting `lightplay_core` unchanged —
  which is why the core has zero engine dependencies.

The core's own `TruePeakLimiter` is already the provable implementation
(look-ahead, 4x inter-sample detection, 0.7 dB internal margin,
sample-by-sample unit test). In v1 it runs in the analysis/verification
path and in tests; the in-mpv ceiling is alimiter.

## Audio chain order (invariant)

EQ → dialogue/downmix → levelling/ducking gain → **ceiling limiter last**.
Nothing may follow the limiter. Each stage has a separate toggle; a
disabled stage costs one branch per block.

Gunshots (3–12 ms) are invisible to loudness-only control (−19 dB
dilution in momentary LUFS), so detection is layered: 1 ms peak envelope
+ short-term loudness are the guarantee; an optional semantic classifier
(YAMNet) may only deepen ducking, never gate safety.

## Lightness rules

- No resident process/service/driver/autostart; per-user install.
- Waveform, subtitles, AI translation, yt-dlp: lazy, off/download-on-use.
- Custom-painted Widgets UI; no QML/WebEngine; no embedded Python.
- Budgets: installer ≤90 MB, idle RAM ≤45 MB, warm startup ≤400 ms,
  DSP chain <1% of one core (estimate, to be measured on target PC).
- Known size risk: stock libmpv-2.dll is ~100 MB unpacked. The portable
  ZIP will exceed the installer budget until a trimmed LGPL build is
  produced; this is tracked openly in BUILD_REPORT.md, not hidden.
