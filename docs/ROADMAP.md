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
| Pre-analysis mode (whole file first, zero screams) | `analysis` + envelope cache + riding | 1 | Core done; FFmpeg decode scan + cache + UI progress next |
| Realtime mode (2 s analysis-ahead) | progressive analysis thread | 2 | Designed |
| Optional waveform, loud peaks coloured | `waveform/peaks`, `WaveformWidget` | 1 | Core + widget done; real-file peaks generation next |
| EQ / dialogue boost / downmix | `audio/equalizer`, `audio/downmix` | 1 | Core done; panel wired |
| Subtitles incl. dual, delay, styling (optional/off) | libmpv/libass via `MpvPlayer` | 1–2 | Tracks/dual/delay/visibility/size + styling UI (colour/outline/position/bold/font/ASS-override) done; online search todo |
| Tools: transcode / merge / trim / GIF | FFmpeg job UI | 2 | Todo |
| Web player servers in-program | yt-dlp resolver tier + direct HLS/DASH | 2 | Direct URL/HLS done; resolver tier todo; DRM honestly excluded |
| Arabic UI + RTL | `src/ui/arabic_translator.*`, Language menu | 1 | Done 2026-12-11: 168/168 strings, embedded translator, media controls stay LTR by design |
| Speech → Arabic text translation (API) | Gemini client, chunking, timing repair | 3 | Designed |
| Learn burned-in subtitle style | OCR extraction + few-shot style/glossary | 3 | Designed |
| Shell: associations, context menu, protocol | installer + shell extension | 2 | Todo (Default Apps UX, no hash hacking) |
| Installer + updates, no resident process | Inno Setup per-user + WinSparkle | 2 | CI portable ZIP first |
| Code signing | SignPath (OSS) | 2 | Repo is public OSS |
| Provable in-chain ceiling | fork-mpv native filter hosting core | 4 | Only if demanded |

Phase 1 exit criteria: CI green on windows-2025 + Linux core, portable
ZIP plays a local file with ceiling + pre-analysis ducking on the target
Windows 10 PC, budgets measured on that PC (not estimated).
- **Voice timbre untouched (user rule, 2026-12-11):** volume/levelling/ceiling are pure gain only - never alter a person's voice character, not even slightly. Colouring effects (EQ/exciter/reverb) optional and off by default.
- **CPU < 1% (user top priority, 2026-12-11):** idle/background zero work; audio chain <1% of one core; video via D3D11VA hardware decode. Software-decoded heavy codecs (AV1/4K on 6th-gen Intel) are the documented exception - no fake claims.
