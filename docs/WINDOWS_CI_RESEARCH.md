# Windows CI failure — dated research (2026-12-11/12)

Order fixed by the user: (1) fix Windows + prove CI green Windows/Linux,
(2) scene-cover feature + CI, (3) four deeper strict verification rounds.
Fix/feature tests do not replace the four rounds. No cause is claimed
before evidence.

## Proven facts

- Last fully green: #102 `b49d685`; first red: #112 `882334e`
  (shader/thumbnail COM DLL/crash handler/splash batch).
- #122 `2ae5903`: Linux 47s pass; Windows Build Release fail.
  Reported errors C1083 `pch.h` in `src/core/ffmpeg_metadata.cpp` and
  C1128 `/bigobj`. **That file does not exist in this repository** and
  the tree contains no `pch.h`, no `target_precompile_headers`, no
  unity/jumbo build (grep 2026-12-11). So the C1083 line cannot be a
  compile of a repository TU as-is; its provenance is unproven and it
  must not drive fixes until reproduced from a real log/annotation.
- #124 `4544a3a` (`/bigobj` every MSVC target, AUTOMOC app-only):
  Linux 30s, Windows 2m42s fail, annotations only
  `stage core start/built` on Windows. Targets are serialized
  core → tests → app → thumbnail, so failure is in/after test suites
  and before app start. `/bigobj` alone was not sufficient.
- Test suites then split into chained STATIC libs
  (audio→security→round2, WHOLE_ARCHIVE) `5d31167`, MSVC hygiene
  fixes `1b3fa87`. Local Linux ASan+UBSan: 60 cases, 0 failures.
- Upload comparison at `1b3fa87`: intended 78, remote 78,
  identical 77, different 1 (`.github/workflows/build.yml`),
  missing 0, remote-only 0. Workflow push via GitHub App integration:
  `403 Resource not accessible by integration` at tree creation;
  other files push fine.

## Sources (dated)

- Microsoft, `/bigobj` (learn.microsoft.com, crawled 2026-11):
  default COFF limit 65,279 sections, `/bigobj` raises to 2^32;
  machine-generated/template-heavy code may need it; disabling on
  UWP causes C1128. https://learn.microsoft.com/en-us/cpp/build/reference/bigobj-increase-number-of-sections-in-dot-obj-file
  Strength: proven mechanism; our app has only 4 Q_OBJECT classes,
  so AUTOMOC section overflow is unlikely, not proven.
- Qt Forum, 2025-02-17: AUTOMOC merges meta-objects into
  `mocs_compilation.cpp`; ~100 QObjects hit too-many-sections;
  including `moc_foo.cpp` per TU avoids the merged TU.
  https://forum.qt.io/topic/126691.rss
  Strength: real mechanism, weak fit (4 Q_OBJECTs here).
- CMake Discourse, 2021-11-03: generated files not in CMakeLists can
  still be compiled by MSBuild and fail C1083 on PCH when
  `target_precompile_headers` is used. https://discourse.cmake.org/t/possible-cmake-bug-in-target-precompile-headers-with-windowsstore-app/4415
  Strength: proven mechanism, **no fit** — we use no PCH.
- CMake docs, LINK_LIBRARY added 3.24: WHOLE_ARCHIVE supported on
  Windows/MSVC >1900. https://cmake.org/cmake/help/git-next/genex/LINK_LIBRARY.html
  Strength: proven supported; split is not inherently broken.
- Microsoft C4127 (level 4): constant conditional; trivial `true`/`1`
  exempt since VS2015 Update 3. Our harness `do{}while(0)` was
  identical at green #102, so it is not the regression.
  https://docs.microsoft.com/en-us/cpp/error-messages/compiler-warnings/compiler-warning-level-4-c4127?view=msvc-160
- runners.io, checked 2026-11-20: workflow files are guarded
  separately; GitHub App tokens need the **Workflows** repository
  permission, OAuth/PAT need `workflow` scope; contents write alone
  is insufficient. https://www.runners.io/blog/github-actions-refusing-to-allow-oauth-app-workflow-scope
  Strength: strong fit for the 403; fix is granting Workflows
  permission to the app installation or editing via signed-in browser.
- runners.io, checked 2026-11-16: `Resource not accessible by
  integration` = token lacks the permission the endpoint needs.
  https://www.runners.io/blog/github-actions-resource-not-accessible-by-integration

## Conclusions so far

1. Do not chase `pch.h`/`ffmpeg_metadata.cpp`: no such file/mechanism
   in tree. Demand the real error via stage annotations / build log.
2. `/bigobj` is correct to keep (documented, harmless) but was not
   the whole cause.
3. Next evidence needed: CI annotations for `1b3fa87` (which test
   suite stage, if any, completes on Windows), then fix only what
   that stage proves. If suites pass and app fails, split app TUs
   similarly (main/ui/player/crash) before guessing.
4. Workflow file needs Workflows permission or browser edit; until
   then build-log capture cannot land, annotations are the channel.
