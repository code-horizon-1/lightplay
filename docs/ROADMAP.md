# Roadmap — user features → modules → phases

Binding scope (user, 2026-12-11): **ALL QQ Player features without
exception** in the new clean-room program, latest stable technologies
only (no downgrades), modern design, lightness/smoothness/speed.
Full checklist with honest done/partial/todo status:
[FEATURE_PARITY.md](FEATURE_PARITY.md). Existing files are edited in
place; new files are added only when a feature genuinely needs one.

| User feature | Module(s) | Phase | Status |
|---|---|---|---|
| QQ-Player-like modern fast design, ALL features | `src/ui`, `src/player` | 1–3 | Playlist/recent/resume/tracks/screenshot/aspect/rotate/flip/speed/fullscreen/mini/stats/opacity/borderless/single-instance done (2026-12-11 batches); see FEATURE_PARITY.md |
| Anti-shouting levelling (screams/fights) | `audio/loudness`, `analysis/event_map` | 1 | Core done + tested |
| Fixed sound ceiling, separate toggle | `audio/limiter`, panel toggle | 1 | Core done + tested; alimiter in mpv chain |
| Pre-analysis mode (whole file first, zero screams) | `analysis` + envelope cache + riding | 1 | Wired 2026-12-11: segmented libmpv ao=pcm scan (no ffmpeg.exe), streaming analyser, cache, Arabic progress, riding, real waveform; Windows/target-PC verification pending |
| Realtime mode (2 s analysis-ahead) | `analysis/realtime` planner + progressive scan | 2 | Wired 2026-12-11: 10 s segments ahead of playhead (throttled +60 s), 30 s bounded ring (~48 KB), duck ramp 2 s→250 ms, pure gain; live streams ceiling-only (stated); Windows verification pending |
| Optional waveform, loud peaks coloured | `waveform/peaks`, `WaveformWidget` | 1 | Real peaks from pre-analysis scan wired; Windows verification pending |
| EQ / dialogue boost / downmix | `audio/equalizer`, `audio/downmix` | 1 | Core done; panel wired |
| Subtitles incl. dual, delay, styling (optional/off) | libmpv/libass via `MpvPlayer` | 1–2 | Tracks/dual/delay/visibility/size + styling UI (colour/outline/position/bold/font/ASS-override) done; online search wired (OpenSubtitles, user's own API key) |
| Tools: transcode / merge / trim / GIF | core `tools/encode_job` + second libmpv handle | 2 | Wired 2026-12-11: MP4/MKV/WebM/MP3/GIF/copy-trim/merge, progress+cancel, Arabic 216/216; Windows verification pending |
| Web player servers in-program | yt-dlp resolver tier + direct HLS/DASH | 2 | Wired 2026-12-11: yt-dlp 2026.12.06 pinned+SHA-256, download-on-first-use only, 1080p cap, JS-runtime detection; DRM honestly excluded |
| Arabic UI + RTL | `src/ui/arabic_translator.*`, Language menu | 1 | Done 2026-12-11: 264/264 unique strings, embedded translator, media controls stay LTR by design |
| Speech → Arabic text translation (API) | Gemini client, chunking, timing repair | 3 | Wired 2026-12-11 (core+UI, user key, .ar.srt); real-key Windows verification pending |
| Learn burned-in subtitle style | OCR extraction + few-shot style/glossary | 3 | Few-shot from OCR/SRT file wired; OCR engine download-on-first-use design only |
| Shell: associations, context menu, protocol | `packaging/lightplay.iss` | 2 | Script written (30 ext, Default Apps UX, no hash hacking); ISCC CI build todo |
| Installer + updates, no resident process | Inno Setup per-user + WinSparkle | 2 | Portable ZIP in CI; .iss written; check-only update flow wired, WinSparkle EdDSA + SignPath pending maintainer keys/approval |
| Code signing | SignPath (OSS) | 2 | Repo is public OSS |
| Provable in-chain ceiling | fork-mpv native filter hosting core | 4 | Only if demanded |

Phase 1 exit criteria: CI green on windows-2025 + Linux core, portable
ZIP plays a local file with ceiling + pre-analysis ducking on the target
Windows 10 PC, budgets measured on that PC (not estimated).
- **Voice timbre untouched (user rule, 2026-12-11):** volume/levelling/ceiling are pure gain only - never alter a person's voice character, not even slightly. Colouring effects (EQ/exciter/reverb) optional and off by default.
- **CPU < 1% (user top priority, 2026-12-11):** idle/background zero work; audio chain <1% of one core; video via D3D11VA hardware decode. Software-decoded heavy codecs (AV1/4K on 6th-gen Intel) are the documented exception - no fake claims.

## Hard budgets + harsh-test measurements (2026-12-11)

Guarantee path: the harsh tests run by default in CI ctest (Linux +
Windows) - deterministic, no ffmpeg needed there. Experiment path: a real
1080p H.264/AAC video generated locally by
`tests/make_real_video_fixture.sh` (ffmpeg 8.1.2), decoded and measured
with the same code (`lightplay_core_tests file.f32 [channels]`).

Measured on the dev VM (AMD EPYC, shared/throttled ~1.5 GHz), real file,
ceiling -12 dB: decoded peak +0.77 dBFS -> after chain -14.00 dBFS,
0 samples above ceiling, inter-sample peak -13.99 dBFS; scream peak
-2.02 -> -14.00 dBFS (RMS -20.9 vs dialogue RMS -22.2); gunshots
+0.77 -> -14.00; fight -10.14 -> -14.00; silence exact; loudness
stddev 7.14 -> 3.51 dB; voice harmonic shape deviation <= 0.001 dB
(gain-only, timbre untouched). Pre-analysis 60 s in ~0.03 s
(~2000x realtime; a 45-min episode extrapolates to ~1-2 s of core math,
decode time excluded). Audio chain worst case (all 10 EQ bands active +
levelling + ceiling) ~200x realtime = ~0.5% of one core here; default
(EQ off) ~800x = ~0.12%. Derating 2x for the user's 6th-gen Intel
2 GHz (estimate, to be measured on his PC): worst ~1.0%, default ~0.25%
of one core. Video decode is D3D11VA hardware, not counted here.

Bugs the harsh tests caught and fixed: inter-sample (cubic) peaks broke
the ceiling on full-scale noise (exact segment detection + per-frame
stored required gain); NaN/Inf leaked and could poison EQ state
(sanitised in limiter/biquad/downmix/loudness/event-map); >8 channels
were not limited (any channel count now); ducking curve cancelled
levelling boost (upper-bound baseline); gain curve used pow() per frame
(now per hop); flat EQ bands ran full filter passes (exact identity,
O(channels)); coefficient glide never settled (snap threshold).

RAM budgets (hard caps): idle app <= 45 MB (target, unverified on target
PC yet); stream cache <= 40 MiB total (mpv demuxer 32+8 MiB, vs 225 MiB
default); 2 h film data: gain curve 2.75 MB, event bins 27.5 MB
(transient, freed after analysis), waveform 2.06 MB; playlist 100k
entries ~16-25 MB (QStringList, estimate). Pre-analysis MUST stream
decode in chunks: whole-file float PCM is ~2.8 GB for 2 h stereo, so the
pipeline budget is <= 64 MB extra RAM regardless of file length - a gate
for that implementation, asserted as a model in CI
(`harsh_memory_budget_model`).

Internet budget (web streams): pull only the chosen quality (ytdl-format
capped at 1080p H.264 + best audio), cache look-ahead 20 s, no playlist
prefetch, no disk cache, no background downloads. Expected use =
bitrate x 450 MB/hour per Mbps: 480p ~1 Mbps ~450 MB/h, 720p ~2.5 Mbps
~1.1 GB/h, 1080p ~5 Mbps ~2.25 GB/h, audio-only 128 kbps ~58 MB/h.
Abandoning a stream wastes at most the 20 s look-ahead (~12 MB at
1080p). No parallel segment prefetch storms: single demuxer cache,
bounded above.

Pre-analysis scan design (researched before building, 2026-12-11): the
bundle ships only libmpv-2.dll, so decoding uses a second libmpv
handle (`vid=no`, `vo=null`, `ao=pcm`, `ao-pcm-file`, `untimed`,
normalised `audio-channels=stereo` + `audio-samplerate=48000`, selected
`aid`, `start`/`end` absolute per mpv manual). 60 s segments keep temp
disk ~11 MB (whole-file WAV would be ~1.4 GB/2 h) and each segment is
streamed into `StreamingAnalyser` in <=1 MB reads then deleted.
Analyser state is 10 ms bins (peak+energy): 720k bins/2 h ~5.8 MB,
inside the 64 MB gate; gunshot peaks survive exactly (max, not mean).
Cache: CacheLocation/lightplay-analysis/<sha1(path|size|mtime|track|
ceilingOn|ceiling|levelling)>.bin (v2, bounds/finiteness-checked on load). Playback pauses
during first scan and resumes after; cache hits apply instantly.

## Security + resource intelligence (2026-12-11)
- Core `security` module: media-target scheme allow-list (lavfi/fd/file/
  avdevice/option injection rejected), protocol unwrap, proxy/API-key
  header validation, bounded playlist parse, archive-entry traversal
  rejection, subtitle HTML/ASS/ANSI sanitisation, cache-count
  consistency gate, constant-time SHA compare, secret redaction.
- Fixes: libmpv loaded by absolute exe-dir path only (DLL hijack),
  yt-dlp hook OFF until SHA-verified binary set (no PATH/cwd exec),
  mpv config=no, subtitle/appcast download links HTTPS-only + size
  caps, encode overwrite same-path (case/slash/dotdot) rejection.
- Tests: `tests/test_security.cpp` deterministic fuzz (zip, playlist,
  cues/SRT, appcast, WAV, Gemini, all parsers) in CI ctest Linux+
  Windows; Linux core+tests now ASan+UBSan via CMake (workflow
  untouched). 43 cases / 98,560 checks locally, 0 failures.
- Resource budgets (`resource/budgets.hpp`, test-asserted): stream
  cache 30 MiB/15 s, disk analysis cache <=64 MiB total + <=32 files
  LRU-evicted, per-file <=16 MiB, downloads capped (subtitle 5 MiB,
  appcast 1 MiB, yt-dlp 64 MiB), playlist/folder caps, polling
  250 ms playing / 1 s paused / 5 s minimised, no timer before init,
  no background downloads/processes, lazy yt-dlp/shader/subtitles.
  Measured (dev VM): worst chain 196x realtime = 0.51% of a core
  native (49x under ASan+UBSan), pre-analysis 2438x realtime;
  2 h resident: gain 2.75 MB + waveform 2.06 MB (+ transient bins).
