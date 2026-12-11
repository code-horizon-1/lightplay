# Feature parity — QQ Player → LightPlay (clean-room)

Binding user scope (2026-12-11): **ALL QQ Player features without
exception** in the new program, with the latest stable technologies,
modern design, lightness/smoothness/speed. Latest stable versions only,
no downgrades. Existing files are edited in place rather than adding
many new files.

Source of the feature list: static analysis evidence only —
`CLONE_BLUEPRINT.md` §4–5 and `QQPLAYER_MASTER_REPORT.md` (module,
string and resource inventories of QQ Player 4.6.3.1104). No Tencent
code, artwork, skins, icons or proprietary formats are used; every
feature below is reimplemented clean-room on Qt 6.12.x + libmpv
(LGPL, runtime-loaded) + FFmpeg 8.x, or in the engine-independent
`lightplay_core`.

Status key: **done** = implemented and wired in the UI ·
**partial** = implemented in core/engine or UI but not yet verified
end-to-end on Windows / missing a piece · **todo** = not implemented.
"Done" here means code-complete in this repo; Windows runtime
verification happens in CI and on the target PC (see ROADMAP).

## Playback core

| QQ Player feature | Status | Where |
|---|---|---|
| Local file playback, all common containers/codecs | done | libmpv/FFmpeg 8 (`src/player/mpv_player.cpp`) |
| Modern codecs beyond the original (AV1/VP9/Opus/FLAC…) | done | FFmpeg 8 via libmpv; Skylake HW limits stated in README |
| Hardware decode D3D11VA + software fallback | partial | `hwdec=d3d11va`, `vo=gpu-next`, `profile=fast`; Skylake verification pending on target PC |
| 10-bit / HDR10 tone-mapping | partial | libmpv gpu-next default tone-mapping; not yet verified/tuned |
| Open URL / HLS / DASH / HTTP(S) stream | done | File → Open URL; libmpv + yt-dlp hook (`ytdl=yes`) |
| Web player servers in-program (user addition) | partial | Direct HLS/DASH/HTTP in libmpv; page URLs via resolver tier wired 2026-12-11: yt-dlp pinned stable 2026.12.06 downloaded ON FIRST USE only from official GitHub release, SHA-256 verified against pin before first run (mismatch = deleted, never run), AppData/tools, quality capped 1080p H.264 (bandwidth budget, core-tested classification/format/MB-per-hour), JS runtime deno/node/quickjs detected on PATH for full YouTube EJS (no unpinned runtime download); DRM honestly impossible; Windows verification pending |
| Proxy support | done | File → Proxy settings (http/https/socks5, validated, persisted `network/httpProxy`, mpv `http-proxy`, applies to newly opened streams) |
| Resume position per file | done | QSettings `resume/<sha1>`; saved every 5 s, on switch/close; cleared at end |
| Recent files | done | File → Recent files (15), persisted, clearable |
| Playlists: add files/folder, next/prev, double-click play | done | Playlist dock in `src/ui/main_window.cpp` |
| Playlist load/save m3u/m3u8 (+ pls load) | done | `loadPlaylistFile` / `savePlaylistFile`; relative paths resolved |
| Playlist loop / shuffle / remove / clear | done | Playback menu + dock buttons |
| Last playlist restored on startup | done | QSettings `playlist/last` (no autoplay) |
| Playback rate 0.25×–4× with pitch correction | done | Playback → speed menu, `[`/`]` keys; `audio-pitch-correction=yes`; persisted |
| Frame step / frame step back | done | `.` / `,` keys, Playback menu |
| A-B loop | done | `L` sets points, menu clear (`ab-loop-a/b`) |
| Loop current file | done | Playback menu (`loop-file=inf`) |
| Chapters next/previous | done | Playback menu (`add chapter ±1`) |
| Seek bar, ±10 s, arrow-key seek, time display | done | Transport bar |
| Volume 0–130 %, mute, persistence | done | Transport + `M`; QSettings |
| Drag-and-drop files/folders/subtitles | done | `dropEvent` → playlist / subtitle add |
| Single-instance + command-line file open | done | QLocalServer gate in `src/app/main.cpp`: 2nd launch forwards file/URL to running window and exits; `--new-instance` bypass |

## Audio (QQ Player + FxSound merge + user additions)

| Feature | Status | Where |
|---|---|---|
| Audio track selection | done | Audio → Audio track (dynamic from `track-list`) |
| Audio delay offset ± | done | Audio menu ±0.1 s (`audio-delay`) |
| Normalisation / levelling (anti-shouting) | partial | Core + pre-analysis scan pipeline wired (below); realtime 2 s mode wired (below) |
| Fixed sound ceiling, separate toggle, never exceeded | partial | Core brickwall done + harsh-tested sample-by-sample incl. inter-sample peaks, NaN/Inf, >8ch, real AAC file (`audio/limiter`, CI ctest); in-mpv `alimiter` last in chain; provable in-chain hosting is Phase 4 |
| Pre-analysis mode (whole file first, zero screams) | partial | Wired 2026-12-11: panel toggle (persisted), playback pauses, segmented decode via second libmpv handle (`vo=null`, `ao=pcm`, 60 s WAV segments ~11 MB temp, normalised 48 kHz stereo, no ffmpeg.exe shipped), streaming analyser (10 ms bins, ~5.8 MB state/2 h, chunk-boundary invisible, CI-tested), disk cache keyed path+size+mtime+ceiling+levelling, Arabic progress %, riding gain applied live (pure gain), real waveform peaks. Partial until verified end-to-end on Windows/target PC; curve reflects ceiling/levelling at scan time (toggle off/on to rescan); local files only |
| Realtime mode (2 s analysis-ahead) | partial | Wired 2026-12-11: panel toggle (persisted), progressive 10 s segment scan ahead of playhead (throttled to +60 s, second libmpv handle, same ao=pcm pipeline), core RealtimePlanner (10 ms peak bins, 30 s bounded ring ~48 KB state measured, smoothstep duck ramp from 2 s ahead to full duck 250 ms before event, pure gain never boosts, seek-reset, NaN-safe; CI-tested scream+gunshot). Research honesty: libmpv cannot delay only audio 2 s in sync / no frame callback, so progressive scan is the proven approach; live streams cannot be analysed ahead (future does not exist, second pull doubles bandwidth) — ceiling limiter protects there, stated in UI. Partial until Windows/target-PC verification |
| 10-band EQ, fine-grained | done | `AudioSettingsPanel` + lavfi EQ; core RBJ EQ tested |
| Dialogue boost / 5.1-7.1 downmix | partial | Core downmix tested; UI presence lift wired; multichannel matrix in pre-analysis pipeline todo |
| WASAPI output | done | Via libmpv audio output |
| Optional waveform, loud peaks coloured, click-seek | partial | Core + widget done, off by default; real peaks now generated by pre-analysis scan (50/s from 10 ms bins, symmetric magnitude) and shown after scan/cache; partial until Windows-verified |
| Bass / widener / exciter / reverb (FxSound extras) | partial | Bass (±12 dB lavfi `bass`) + stereo widener (lavfi `extrastereo`, stereo-only guard so 5.1 chain never breaks) in Optional sound effects panel, OFF by default (timbre rule); exciter (lavfi `aexciter`) + reverb/ambience (lavfi `aecho`, syntax validated on FFmpeg 8.1.2) wired 2026-12-11 in same panel, OFF by default, before ride+ceiling so ceiling caps them; Windows verification pending |

## Subtitles (optional, OFF by default per user spec)

| Feature | Status | Where |
|---|---|---|
| Embedded subtitle track selection | done | Subtitles → Subtitle track (`sid`); selecting enables visibility |
| External SRT/ASS/SSA/WebVTT/SMI loading | done | Load subtitle file + drag-and-drop (`sub-add`); rendering by libmpv/libass |
| Dual subtitles (second track) | done | Subtitles → Second subtitle track (`secondary-sid`) |
| Subtitle delay/sync ± | done | `X`/`Z` ±0.1 s (`sub-delay`), reset |
| Visibility toggle | done | `V`; default off (`sub-auto=no`, `sub-visibility=no`) |
| Font size / scale styling | done | Size ± (`sub-scale`, persisted) + Subtitles → Subtitle style: colour presets (`sub-color`), outline ± (`sub-border-size`), position up/down (`sub-pos`), bold, font picker (`sub-font`), ASS force-style toggle (`sub-ass-override`), reset; all persisted |
| Encoding auto-detection (UTF-8/GBK/Win-1256…) | done | Subtitles → Subtitle encoding: Auto-detect (uchardet), UTF-8, Windows-1256 Arabic (+force), GBK, Big5, Shift-JIS, Windows-1252, KOI8-R; persisted, mpv `sub-codepage`, reload subtitle to apply |
| Online subtitle search/download | partial | Wired 2026-12-11: Subtitles → Search subtitles online (OpenSubtitles API v1, moviehash exact-file + title query, Arabic+English, top-30 by downloads, download → temp .srt → normal subtitle path; core hash/URL CI-tested). No shipped/fake API key: API requires a consumer key (403 without), user pastes their own free key once, stored in settings only. Partial until verified with a real key on Windows |
| Speech → Arabic text translation (user addition) | partial | Wired 2026-12-11: Subtitles → Translate speech to Arabic subtitles (Gemini generateContent, default gemini-3.8-flash configurable, user own key, 16 kHz mono 240 s chunks +5 s overlap, timing repair, .ar.srt loaded; core CI-tested; docs/UPDATES_AND_AI.md). Partial until verified with a real key on Windows |
| Learn burned-in subtitle style (user addition) | partial | Few-shot style learning wired: learn from OCR/SRT example file (<=40 lines) injected into Gemini prompts. OCR engine not bundled (lightness); download-on-first-use Tesseract design in docs/UPDATES_AND_AI.md |

## Video

| Feature | Status | Where |
|---|---|---|
| Aspect-ratio control | done | Video → Aspect ratio (`video-aspect-override`) |
| Rotate 90° / reset | done | `R` key (`video-rotate`) |
| Flip (horizontal/vertical) | done | Video menu mirror/vertical via labelled lavfi `hflip`/`vflip`; persisted. CPU note: a video filter forces GPU frame download, so flip is a documented exception to CPU<1% while on (off = zero cost) |
| Deinterlace toggle | done | `D` key (`deinterlace`) |
| Brightness/contrast/saturation/gamma | done | Video menu ±5 steps, persisted |
| Screenshot PNG/JPG to chosen file | done | `S` key (`screenshot-to-file`, subtitles included) |
| GIF capture | partial | Tools → Make GIF clip: second-handle encode, single-pass lavfi split+palettegen+paletteuse graph (palette from the clip, validated FFmpeg 8.1.2), ≤60 s clip, width/fps capped in core; partial until Windows-verified |
| Fullscreen | done | `F`, transport button, Esc exits |
| Mini mode | done | View → Mini mode (compact, chrome hidden) |
| Playback statistics overlay | done | View → Playback statistics (`I`), mpv built-in stats script |
| Window opacity | done | View → Window opacity 100/90/80/70 %, persisted |
| Borderless window | done | View → Borderless window toggle, persisted |
| Always on top | done | View menu |
| Shader upscaling (FSR/Anime4K-style) | partial | Clean-room adaptive-sharpen mpv `.hook` GLSL shader (no FSR/Anime4K code/weights), Video menu toggle OFF by default (zero cost off, GPU-only on, persisted, applied on init), embedded source in core `extras` CI-tested; Windows/GPU verification pending |

## Tools (original: QLTranscoder / QLVideoMergeTool)

| Feature | Status | Where |
|---|---|---|
| Transcode (H.264/H.265/AV1 encode) | partial | Tools menu MP4/MKV/WebM/MP3 via second libmpv handle encoding mode (`o/of/ovc/oac`), core-validated job plans (`tools/encode_job`, CI-tested), codec fallback chains for LGPL libmpv (libx264→mpeg4, libx265→libsvtav1→mpeg4), progress+cancel; partial until Windows-verified |
| Video merge | partial | Tools → Merge playlist files: inputs encode sequentially into one MKV; same-codec/resolution inputs recommended; partial until Windows-verified |
| Clip trim / cut | partial | Start/end trim in every convert tool (frame-accurate re-encode) + fast stream-copy trim (keyframe cut, instant/lossless); partial until Windows-verified |
| Archive-as-playlist (ZIP/RAR) | partial | ZIP: clean-room central-directory listing in core (`archive/zip_listing`, ZIP64, encrypted entries skipped, bounded RAM, CI-tested) → playlist of libmpv `archive://` entries, nothing extracted. RAR/7z: opened directly, libmpv/libarchive expands internally (UI playlist not enumerated). Partial until Windows-verified; non-UTF8 entry names may mojibake |

## Shell, installer, updates

| Feature | Status | Where |
|---|---|---|
| File associations | partial | `packaging/lightplay.iss`: 30 media extensions via capabilities+OpenWithProgids (Default Apps UX, no UserChoice hacking); installer build/verification pending |
| Context-menu entry | partial | Installer task: HKCU `*\shell\LightPlay` "Open with LightPlay"; pending installer verification |
| `lightplay://` protocol handler | partial | Installer task + app unwraps `lightplay://<percent-encoded path/url>`; pending installer verification |
| Thumbnail provider | partial | COM DLL source `src/shell/thumbnail_provider.cpp` (IInitializeWithStream+IThumbnailProvider, Media Foundation frame extract ~1 s, HKCU registration, CLSID {436F3ACB-76A8-4C56-B937-60B274B4D8AA}) + CMake `LightPlayThumbnail` target (WIN32-guarded) + installer `thumbnails` task (unchecked). Partial until built/signed/verified in Explorer on Windows |
| Per-user installer, no admin, no resident process | partial | CI portable ZIP done; Inno Setup script `packaging/lightplay.iss` (per-user %LocalAppData%, Win10 17763+, tasks for assoc/context/protocol) written, ISCC build in CI still todo (workflow untouched this batch) |
| Auto-update, SHA-256 + signature verified | partial | Check-only flow wired: Help → Check for updates (appcast parse HTTPS-only, version compare, EdDSA presence reported, never installs unverifiable). WinSparkle 0.9.4 EdDSA + SignPath design + appcast template in docs/UPDATES_AND_AI.md; keypair/SignPath approval/CI DLL remain maintainer actions. MD5 not replicated |
| Crash reporting (opt-in) | partial | Local minidump handler `src/app/crash_handler.cpp` (SetUnhandledExceptionFilter + MiniDumpWriteDump, precomputed path, no allocation/Qt in handler), Help toggle OFF by default, dump in AppLocalData/crashes, NEVER uploaded (no telemetry). Partial until Windows-verified |
| Telemetry / hardware fingerprinting | **not replicated by design** | Privacy: off/absent, per blueprint §7 |
| QQ account / Tencent cloud / DRM key service | **not replicated by design** | Abandoned proprietary services; DRM playback honestly excluded |

## UI / design / i18n

| Feature | Status | Where |
|---|---|---|
| Modern QQ-Player-like design, custom-painted theme | partial | Qt Widgets + theme tokens; Dark/Light skin variants (View → Theme, persisted `ui/theme`, applied live) done code-complete; fuller QQ-like skinning still partial |
| Playlist + audio panel + waveform layout | done | Main window docks/splitter |
| Arabic UI + RTL (precise, error-free) | done | Full Arabic translation of all 275 unique user-visible `tr()` strings (coverage verified by extraction diff), embedded `QTranslator` in `src/ui/arabic_translator.cpp` (no LinguistTools/`.qm` deployment risk in CI); Language menu Auto/English/العربية persisted, applied at startup; RTL mirroring for menus/docks/panels, media controls (transport, seek, volume, dB sliders, EQ band order, waveform timeline) deliberately stay LTR per professional-player convention |
| High-DPI scaling | partial | Qt 6 per-monitor DPI; verification on target PC pending |
| Keyboard-first navigation | done | Space/arrows/F/M/V/X/Z/L/R/D/S/`[ ]`/PgUp/PgDn |
| Splash screen / Lottie animation | partial | Lightweight painted QSplashScreen (one pixmap, no animation, no delay, finished when window shows), Help toggle persisted `ui/splash`; no Lottie runtime (lightness). Windows visual verification pending |
| Media library / watch history view | partial | View → Media library: searchable index over playlist+recent+added folders (recursive cap 5000, core filter CI-tested), double-click plays; no thumbnails yet (see thumbnail provider) |
| Portable mode (settings beside exe) | partial | `portable.txt` beside exe → settings in `lightplay.ini` beside exe; partial until Windows-verified |

## Honest summary of this batch

Implemented and wired in this batch: playlist (files/folder/m3u/pls,
next/prev/shuffle/loop, double-click), recent files, resume position,
volume/mute/speed persistence, playback-rate menu, frame step,
chapters, A-B loop, screenshot, aspect ratio, rotate, deinterlace,
video adjustments, audio/subtitle/secondary-subtitle track menus,
subtitle load/delay/visibility/size, audio delay, fullscreen, mini
mode, always-on-top.

Second batch (2026-12-11, after CI Build #13 green): subtitle styling
(colour/outline/position/bold/font/ASS-override/reset), video flip
mirror+vertical, single-instance gate, playback statistics overlay,
window opacity, borderless toggle; Open URL dialog already existed
(now remembers last URL). GIF capture assessed and deferred to the
transcoder pipeline (reason in the Video table).

Arabic RTL batch (2026-12-11): complete Arabic UI translation
(187/187 `tr()` strings, extraction-diff verified), embedded
translator (qtbase only, CI-safe), Language menu
Auto/English/العربية persisted and applied at startup, RTL audit:
menus/docks/panels mirror; transport bar, seek/volume sliders, dB
sliders, EQ band order and waveform timeline stay LTR by design;
video-adjustment labels and alert OK button translated.

Pre-analysis batch (2026-12-11): segmented second-handle libmpv
decode scan + streaming analyser + cache + Arabic progress + riding +
real waveform peaks; proxy settings UI; subtitle encoding UI;
187/187 Arabic strings. Windows end-to-end verification pending CI +
target PC, so pre-analysis/waveform stay partial, not done.

Self-audit batch (2026-12-11): pre-analysis audit fixes — one-scan-at-a-time
guard + pending rescan (concurrent-scan temp-WAV clash / destructor
join-only-newest use-after-free), cancel resumes playback we paused,
cache key now includes audio track + ceiling on/off (v2), cache load
rejects non-finite/out-of-range values, unique temp WAV names, no tr()
from the worker thread, scan skipped for streams/archives/non-media.
Plus archive-as-playlist (ZIP listing core + archive:// playback),
bass + stereo widener (optional/off), Dark/Light themes, Arabic
194/194 unique strings extraction-diff verified (0 missing, 0 stale).

Tools/installer batch (2026-12-11): transcoder/trim/merge/GIF wired
(core encode-job plans CI-tested, second-handle mpv encoding,
progress+cancel, Arabic 216/216), Inno Setup per-user installer
script with associations/context-menu/protocol tasks, portable mode,
lightplay:// unwrap. All partial until Windows/CI verification;
workflow file untouched, so ISCC installer build is not in CI yet.

Realtime/resolver/online-subtitles/exciter-reverb batch (2026-12-11):
core RealtimePlanner + yt-dlp resolver pin/classification/bandwidth +
OpenSubtitles moviehash/search-URL (all CI-tested, 24 cases/470 checks),
progressive realtime scan wiring, yt-dlp download-on-first-use with
SHA-256 pin verification, OpenSubtitles search/download UI (user's own
API key), exciter/reverb optional-off, Arabic 232/232 unique strings
extraction-diff verified (0 missing). All partial until Windows/CI +
target-PC verification; live-stream realtime exception stated in UI.

Gemini/update/library batch (2026-12-11): speech→Arabic text via
Gemini (core chunk/prompt/parse/repair/SRT/WAV-resample + appcast/
library core, 27 cases/521 checks), style few-shot learning,
check-only signed-update flow, media library, Arabic 264/275 unique
strings. All partial until real-key/Windows verification.

Extras batch (2026-12-11): clean-room sharpen/upscale shader
(optional/off), Explorer thumbnail COM DLL + installer task, opt-in
local-only minidump crash handler, lightweight splash; core 28 cases/
530 checks, Arabic extraction-diff 0 missing / 0 stale. All partial
until Windows/Explorer/target-PC verification.

Still todo (largest first): signed auto-install (WinSparkle keys +
SignPath), OCR engine,
None of these are marked done anywhere until
they are.
