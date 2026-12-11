# LightPlay resume point

Resumed by the user on 2026-12-11 after the Shotcut deep analysis finished. Order: fix Windows build first, then scene-cover feature, then four deeper test rounds. Do not claim any step successful without evidence.

## Exact state verified 2026-12-11 21:30 UTC

- Repository: `code-horizon-1/lightplay`, branch `main`.
- Remote head `4544a3a137841a8dc5255ced1db0a1ecce63c03b` got CI #124: Linux 30s, Windows 2m42s failure, annotations only `stage core start/built` on Windows (no test-suite/app stage), so failure is after core, before app. `docs/RESUME_POINT.md` then pushed as `9de70f31e43391973c392e4511b249190233f5cf`.
- CI #123 for `e958d5d`: Linux 28s, Windows 3m06s failure, no artifacts. Windows annotations reached `stage core built` only (targets serialized), so failure was after core and before app/thumbnail completion notices.
- CI #122 for `2ae5903`: Linux passed 47s; Windows failed Build Release. Errors reported: `C1083` cannot open `pch.h` in `src/core/ffmpeg_metadata.cpp` (not a repository file) and `C1128` section limit requiring `/bigobj`.
- `4544a3a` adds `/bigobj` to every MSVC target via `cmake/LightPlayWarnings.cmake`, restricts AUTOMOC to the app target, and syncs test static_assert updates. CI #124 still failed, so /bigobj alone was not sufficient.
- Last fully green CI: #102 at `b49d685b86fff9921eb06d6c6fa82a6e0dc538e1`; first failing run #112 at `882334e23801408a320d7fc1d4a40d9342f9de6f`.
- Strict upload comparison at `4544a3a`: local intended 77, remote 76, identical 75, different 1 (`.github/workflows/build.yml`), missing 1 (`docs/RESUME_POINT.md`), remote-only 0. After pushing resume point (`9de70f3`): intended 77, remote 77, identical 76, different 1 (workflow only), missing 0, remote-only 0. Pushing the workflow via the GitHub App integration returned `403 Resource not accessible by integration` at tree creation; it needs workflow permission or the user's signed-in browser. Local workflow adds build-log capture/upload + `cmake --version`. Excluded only ignored build/temp/secret files; sync metadata is outside the repo.
- Diagnostic split prepared locally: test suites are per-suite STATIC libraries chained audio→security→round2 with stage annotations and WHOLE_ARCHIVE linking, plus `tests/test_main.cpp` anchor. Local Linux ASan+UBSan: 60 cases, 2,584,898 checks, 0 failures.
- Local tree contains extensive uncommitted/untracked work relative to old local Git HEAD; never reset/discard. Compare local vs remote blob SHA after every push until intended files are 0 missing / 0 different.
- Four deeper rounds have not started. Scene-cover research: `~/workspace/lightplay_research/SCENE_COVER_RESEARCH.md`.

## Next steps

1. Push the 2 differing/missing files in one snapshot if workflow permission allows; otherwise split only for that permission reason, then recompare blob SHA from scratch.
2. Verify CI for the resulting head on Linux and Windows separately. If Windows fails, research dated sources, audit Windows/UI/app code between `b49d685` and `882334e`, fix root cause, push one complete snapshot, repeat until green.
3. Only after green: implement scene-cover feature cleanly, test, push, verify CI.
4. Then four different deeper rounds, each fresh research/scenarios, local proof, one push, green CI before the next.
