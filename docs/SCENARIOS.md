# Scenario matrix — researched 2026-12-11 (dates = source dates)

Status key: **done** = implemented+core-tested · **partial** = wired,
needs Windows/target-PC verification · **manual** = cannot be proven in
CI (real Bluetooth/HDMI/HDR/sleep hardware required). Honest limits:
GitHub Actions proves logic/builds, never Bluetooth/HDMI/HDR/TDR/DPI.

## Audio devices (user's Bluetooth headset is the priority case)
| Scenario | Evidence (dated) | Mitigation | Status |
|---|---|---|---|
| Bluetooth disconnect mid-playback | WASAPI `AUDCLNT_E_DEVICE_INVALIDATED`, Microsoft Learn (crawled 2026-12) https://learn.microsoft.com/en-us/windows/win32/coreaudio/recovering-from-an-invalid-device-error | `audio-device=auto`, shared mode; core `device/DevicePolicy`: pause-mute, never auto-resume on speakers, user resume = 300 ms ramp under ceiling | partial (policy done+tested; endpoint event wiring/manual BT test pending) |
| Reconnect / stale endpoint | mpv #8579, 2021-02-18 (muted after switch back) | follow-default, debounce, circuit breaker 5/30 s | partial |
| Switch output in Windows | mpv #7209, 2019-12-01 | follow-default; pause-mute on change | partial |
| USB DAC/HDMI unplug | same invalidation path | pause-mute + window clamp | partial |
| No audio device at launch | mpv-examples #12 (2017-era) | open paused/silent + warning (design) | partial |
| A2DP→HFP mic switch | Microsoft BT guidance summarised 2025-08-26/2026-10 | never open mic, never Communications stream; notice on format collapse (design) | partial |
| Bluetooth latency | A2DP ~120–220 ms | per-endpoint delay key+clamp in core | partial (UI profile pending) |
| WASAPI exclusive freeze | mpv #11600, build 2023-04-16 | `audio-exclusive=no` default | done (option) |
| Format change 44.1↔48↔96k | Microsoft invalidation doc | shared-mode resample, reopen muted | partial |
| Long pause session expiry | mpv #2738 | validate/reopen AO on resume (design) | partial |
| Device flapping | WASAPI restart races | debounce+backoff+breaker in core, tested | done (core) |

## Power / display / GPU
| Scenario | Evidence | Mitigation | Status |
|---|---|---|---|
| Sleep/hibernate/wake | `WM_POWERBROADCAST` PBT_APMSUSPEND/RESUMEAUTOMATIC, Microsoft Learn upd. ~2025-07 | nativeEvent: pause+save on suspend, stay paused on wake, Arabic status | partial (Windows verify) |
| Display/HDMI unplug, Win+P | — | `screenRemoved` clamp + exit fullscreen; core clampToScreen fuzz-tested | partial |
| Multi-monitor refresh change | mpv video-sync | update on screenChanged (design) | partial |
| DPI 100↔150%, RDP | Qt6 PassThrough; Plex case 2026-10-30 | single native window, PerMonitorV2 (manifest pending), RTL test 125/150% | partial |
| HDR toggle / SDR↔HDR | mpv #13899 2024-04-16→closed 2025-07-11; Plex 2025-07-30 | `gpu-api=d3d11` on Windows, tone-map default | partial |
| GPU TDR/driver reset | DXGI device-removed, Microsoft Learn | watchdog + recreate render context (design) | partial |
| D3D11VA failure 6th-gen Intel | Plex HEVC case 2026 | `hwdec=d3d11va,d3d11va-copy,no` explicit chain | partial |
| Lock/RDP/UAC | endpoint/display vanish | pause + clamp + position saved ≤5 s | partial |

## Network / disk / paths / codecs
| Scenario | Evidence | Mitigation | Status |
|---|---|---|---|
| HTTP drop VOD | reconnect defaults PR 2026-09-03 https://github.com/4gray/iptvnator/pull/1515 | `network-timeout=10`, lavf reconnect bounded, cache-pause | partial |
| Live HLS drop/empty/404 | FFmpeg patch 2026-12-08 | bounded reload + Arabic message (design) | partial |
| Bad audio rendition | issue 2026-12-05 | fallback track / silent+notice (design) | partial |
| Disk full on save | QSaveFile atomicity, Qt docs | QSaveFile+commit, no direct-write fallback (audit UI saves) | partial |
| Controlled Folder Access | Defender, Oct 2017 feature | write AppData only, Arabic explanation | partial |
| AV file lock | MS KB 2006-11-21, ERROR_SHARING_VIOLATION | bounded retry 5×250 ms (design) | partial |
| Long path >260 | Win10 1607 (2016), registry+manifest both required | longPathAware manifest (pending), no truncation | partial |
| Arabic/emoji/ZWJ names | grapheme/surrogate rules | Unicode-safe display, FSI/PDI isolation (design) | partial |
| RLO filename spoof | MITRE T1036.002; CVE-2021-42574 (2021-11) | strip bidi controls in display + true extension | partial |
| Crafted codec file | CVE-2025-71475/71476, 2026-11-29 | keep libmpv/FFmpeg updated; save state before open | partial |
| Truncated file | — | EOF = clean end + notice | partial |

## Subtitles / archive / playlist / yt-dlp / updates
| Scenario | Evidence | Mitigation | Status |
|---|---|---|---|
| Malicious subtitles | Hacked in Translation 2017-07-08 | no silent auto-download, size/line caps, sanitize (tested) | done (core) |
| Heavy ASS/fonts | Kodi/libass #19728, 2021-05-12 | no full font-dir scan, simple-subtitle mode (design) | partial |
| Archive bomb | 42.zip class | actual-byte caps, entry/ratio/depth caps, traversal reject (tested) | done (core listing) |
| Playlist injection | CVE-2026-123095, 2026-11-05; CVE-2021-30145 | scheme allow-list, control-char reject incl. edges (tested) | done (core) |
| yt-dlp breakage/PO token | yt-dlp #18197, 2026-12-06 | independent update, honest Arabic errors, no cookie ask | partial |
| Unsigned EXE SmartScreen | Microsoft 2026; EV no instant bypass since 2024 | sign same identity, publish SHA-256 | partial (maintainer) |
| Forged/rollback update | TUF v1.0.37, 2026-10-08 | signature+hash+anti-rollback before run | partial |

## Simple user behaviour
| Scenario | Evidence | Mitigation | Status |
|---|---|---|---|
| Double-click many files | mpv #4954, 2017-10-04 | single-instance QLocalServer | done (code) |
| Drag-drop variants | mpv drop/Shift-append, commit 2026-05-01 | same rule + Arabic hint (design) | partial |
| Seek spam | mpv #6095 2018-08-29; #10904 2022-11-20 | coalesce seeks, keyframe then exact | partial |
| Pause hours / sleep | mpv #2738; WASAPI fix 2026-05-01 | AO revalidate on resume | partial |
| Fullscreen Alt-Tab | Qt forum 2023, D3D11 device removed | borderless fullscreen, surface recreate | partial |
| Close during analysis | orphan subprocess class | cancel children, atomic state | partial |

## Round-2 violent tests (2026-12-11)
Mutation (bit-flip/truncate/extend/swap/NUL), boundaries
(0/±1/max/min/empty/huge/NaN/Inf/denormal), random-split equivalence,
audio extremes (8–192 kHz, 1–16 ch, ceilings 0…−60 dB), adversarial
corpora (playlist/appcast/cues/zip/WAV), resource bounds under attack,
regression for every prior bug, device-policy/Bluetooth/sleep/display.
Bugs found+fixed this round: EQ coefficient glide snapped early on
small blocks (chunk-dependent output); limiter 4-phase inter-sample
under-read ~3% (now exact cubic maximum); control chars laundered by
trim; thumbnail trailing-space; LRU saturating-sum undercount;
safeNumber(±Inf); test leak + wrong expectations corrected honestly.
