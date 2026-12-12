# LightPlay release stress checklist

Separate CI evidence, time-boxed interactive Windows tests, and runs on the actual target PC. "Build passed" is not a runtime verdict. Record commit, executable/artifact hash, OS/build, codec and hardware/GPU driver, test input, expected/actual behavior, and PASS / FAIL / NOT RUN. Core tests are a baseline, not proof of everything below.

| Area | Cases | What counts as pass |
|---|---|---|
| Startup / idle | Cold and warm start; no media; first file; empty playlist; minimized; second launch | Record p50/p95 startup latency, private working set, CPU time, IO and handle/thread counts. No busy loop or unexpected IO/network while idle. |
| Resource pressure | Two-hour local playback; repeated open/seek/close, playlists, cache cleanup, and cancelled analysis/export; busy CPU and low disk space | Playback remains responsive within measured budgets. Track high-water and post-run baseline RAM/handles; no sustained growth across warm repetitions. No orphan workers/temporary files. |
| Codec/device | Representative H.264/HEVC and heavy software-decoded samples; VFR, mono/stereo/multichannel; change/lose output device, sleep/resume, display disconnect, fullscreen | Correct recovery or actionable error. Record hwdec fallback, dropped frames and A/V sync, without treating a VM as the target GPU. |
| Audio | Synthetic volume steps and inter-sample peaks; seek/change track; toggle levelling, ceiling and effects separately | Measure output peak, continuity, and A/V sync through the shipping path. Core-only peak tests and null outputs do not satisfy this row. |
| Defensive input and failure handling | Empty, truncated, oversized or unsupported local media/playlist/subtitle; ordinary Unicode paths; user cancels; network loss or invalid response | No crash or hang, bounded memory/disk use, normal error and recovery, originals unchanged. Use local synthetic fixtures, not exploit payloads or third-party systems. |
| Network/privacy | Offline startup, online features explicitly invoked, declined updates, cancelled network jobs | No unexpected traffic; optional operations are cancellable; private settings and keys never go to logs or unofficial endpoints. |
| UI / Arabic | Check RTL Arabic, keyboard/focus, subtitles, scaling, restore and multiple monitors | Arabic text and truncation checked in an interactive Windows session; media controls and timeline remain intentional, no inaccessible dialogs. |
| Distribution | Clean machine and portable ZIP; install/uninstall; optional Explorer integration | Archived package launches with declared dependencies; clean removal; Explorer integration is marked unsupported until actually packaged and exercised. |
| Scene cover (future) | Boundary frames and A/V joins, missing tracking, mixed streams, cancellation | Do not mark pass until a candidate implements the feature; no original overwritten or silently broken export. |

Execution order: Windows and Linux core CI → Windows backend smoke → scripted stress + fault handling → interactive UI/audio/device QA → target hardware soak. Mark unavailable rows NOT RUN, not PASS. Use the current project's performance budget as an acceptance target and report raw measurements. Do not attach private media or credentials to public CI logs.
