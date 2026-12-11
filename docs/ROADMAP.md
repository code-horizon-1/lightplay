# Roadmap — user features → modules → phases

| User feature | Module(s) | Phase | Status |
|---|---|---|---|
| QQ-Player-like modern fast design, most features | `src/ui`, `src/player` | 1 | Skeleton done; playlist/library/themes next |
| Anti-shouting levelling (screams/fights) | `audio/loudness`, `analysis/event_map` | 1 | Core done + tested |
| Fixed sound ceiling, separate toggle | `audio/limiter`, panel toggle | 1 | Core done + tested; alimiter in mpv chain |
| Pre-analysis mode (whole file first, zero screams) | `analysis` + envelope cache + riding | 1 | Core done; FFmpeg decode scan + cache next |
| Realtime mode (2 s analysis-ahead) | progressive analysis thread | 2 | Designed |
| Optional waveform, loud peaks coloured | `waveform/peaks`, `WaveformWidget` | 1 | Done (core + widget) |
| EQ / dialogue boost / downmix | `audio/equalizer`, `audio/downmix` | 1 | Core done; panel wired |
| Web player servers in-program | yt-dlp resolver tier + direct HLS/DASH | 2 | Designed; DRM honestly excluded |
| Speech → Arabic text translation (API) | Gemini client, chunking, timing repair | 3 | Designed |
| Learn burned-in subtitle style | OCR extraction + few-shot style/glossary | 3 | Designed |
| Subtitles (optional/off) | libass lazy init | 2 | Designed |
| Provable in-chain ceiling | fork-mpv native filter hosting core | 4 | Only if demanded |
| Installer + updates, no resident process | Inno Setup per-user + WinSparkle | 2 | CI portable ZIP first |
| Code signing | SignPath (OSS) | 2 | Repo is public OSS |

Phase 1 exit criteria: CI green on windows-2025 + Linux core, portable
ZIP plays a local file with ceiling + pre-analysis ducking on the target
Windows 10 PC, budgets measured on that PC (not estimated).
