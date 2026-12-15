#!/usr/bin/env bash
# Experimental downstream build. Keep the stock release pin unchanged.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
work="$(mktemp -d)"
out="$root/experimental-mpv"
mkdir -p "$out"
recipe=75033c1e5b207aee88d0c44a5839331ba64dfb5d
wrapper=4b2acbd735cb8ed6501fdcd910e152a84221163f
export LP_MPV_COMMIT=afd386480c27e8556e9fdef503a9ca82ab754d4f
export LP_FFMPEG_COMMIT=3166f4523bb7c31e18fdcc498d41fc5c284a21ab
export LP_NATIVE_DUCK_PATCH="$root/vendor/ffmpeg/aeval-native-duck-cursor-experiment.patch"
export LP_RECOVERY_PATCH="$root/vendor/ffmpeg/alimiter-recovery.patch"
export LP_POST_PATCH="$root/vendor/mpv/post-conversion-ceiling-experiment.patch"
export LP_PCM_PATCH="$root/vendor/mpv/timed-null-pcm-capture-test.patch"
export LP_CURSOR_PATCH="$root/vendor/mpv/live-duck-cursor-test.patch"
export LP_SCAN_TIMING_PATCH="$root/vendor/mpv/lightplay-scan-timing-experiment.patch"
printf '%s  %s\n' 3c965e2b91bd0bc517d00b6d8fc2efeb31f4e2d15ad8d63f46ac3f35497be230 "$LP_POST_PATCH" | sha256sum -c -
printf '%s  %s\n' 8f89fef979408ec3cddf916108fd2d59fc69769630ab33ab3d504d5195774fed "$LP_RECOVERY_PATCH" | sha256sum -c -
printf '%s  %s\n' 25e98f944ca54784dd839819432948e493fd3814d1bca9a1aa043f37854c26af "$LP_SCAN_TIMING_PATCH" | sha256sum -c -
fetch_pinned() {
  local directory="$1" url="$2" sha="$3"
  git init --quiet "$directory"
  git -C "$directory" fetch --quiet --depth=1 "$url" "$sha"
  git -C "$directory" checkout --quiet --detach FETCH_HEAD
  test "$(git -C "$directory" rev-parse HEAD)" = "$sha"
}
fetch_pinned "$work/wrapper" https://github.com/zhongfly/mpv-winbuild.git "$wrapper"
fetch_pinned "$work/recipe" https://github.com/shinchiro/mpv-winbuild-cmake.git "$recipe"
cd "$work/recipe"
# CI-local committer identity also inherited by nested git am invocations.
# Do not override authors from the upstream patch headers or edit global Git config.
export GIT_COMMITTER_NAME='LightPlay candidate CI'
export GIT_COMMITTER_EMAIL='lightplay-ci@users.noreply.github.com'
git config user.name 'LightPlay candidate CI'
git config user.email 'lightplay-ci@users.noreply.github.com'
sed -i '/ccache_conf.in/d' CMakeLists.txt
sed -i '/ccache/d' exec.in
for patch in "$work/wrapper"/patch/*.patch; do
  git -c core.hooksPath=/dev/null am --3way "$patch"
done
git -c core.hooksPath=/dev/null am --3way "$work/wrapper/compile-lgpl-libmpv.patch"
# libgme moved from the archived Bitbucket repository to its official GitHub home.
# The warm upstream build already had a checkout; a clean runner cannot clone the archived URL.
gme_recipe=packages/game-music-emu.cmake
gme_old=https://bitbucket.org/mpyne/game-music-emu.git
gme_new=https://github.com/libgme/game-music-emu.git
test "$(grep -Fc "$gme_old" "$gme_recipe")" -eq 1
sed -i "s|$gme_old|$gme_new|" "$gme_recipe"
grep -Fq "$gme_new" "$gme_recipe"
export LP_LOCKFILE="$out/source-revisions.txt"
export LP_LOCK_RECIPE="$recipe" LP_LOCK_WRAPPER="$wrapper"
python3 - "$work/wrapper/build.sh" "$work/build.sh" <<'PY'
from pathlib import Path
import sys
script = Path(sys.argv[1]).read_text()
script = script.replace("set -x\n", "set -ex\n", 1)
download = "    ninja -C $buildroot/build$bit download || true\n"
if script.count(download) != 1:
    raise SystemExit("Expected one upstream dependency download step")
# On a cold runner do not spend an hour on compilers after failed source fetches.
script = script.replace(download, r'''    if ! ninja -C "$buildroot/build$bit" download; then
        find "$buildroot/build$bit" -name '*-download-err.log' -size +0c -exec tail -n 15 {} \;
        exit 1
    fi
''')
anchor = "    ninja -C $buildroot/build$bit update\n"
if script.count(anchor) != 1:
    raise SystemExit("Expected one upstream dependency update step")
add = r'''
    # Verify the exact wrapper and nested checkout used by the SPIRV-Cross patch.
    (
        cd "$srcdir/spirv-cross"
        "$buildroot/build$bit/exec" git var GIT_COMMITTER_IDENT |
            grep -F -- "$GIT_COMMITTER_NAME <$GIT_COMMITTER_EMAIL>"
    ) || exit 1
    git -C "$srcdir/ffmpeg" fetch --depth=1 https://github.com/FFmpeg/FFmpeg.git "$LP_FFMPEG_COMMIT"
    git -C "$srcdir/ffmpeg" checkout -B lightplay-ci "$LP_FFMPEG_COMMIT"
    git -C "$srcdir/mpv" fetch --depth=1 https://github.com/mpv-player/mpv.git "$LP_MPV_COMMIT"
    git -C "$srcdir/mpv" checkout -B lightplay-ci "$LP_MPV_COMMIT"
    git -C "$srcdir/mpv" apply --check "$LP_POST_PATCH"
    git -C "$srcdir/mpv" apply --index "$LP_POST_PATCH"
    git -C "$srcdir/mpv" apply --check "$LP_CURSOR_PATCH"
    git -C "$srcdir/mpv" apply --index "$LP_CURSOR_PATCH"
    git -C "$srcdir/mpv" apply --check "$LP_PCM_PATCH"
    git -C "$srcdir/mpv" apply --index "$LP_PCM_PATCH"
    git -C "$srcdir/mpv" apply --check "$LP_SCAN_TIMING_PATCH"
    git -C "$srcdir/mpv" apply --index "$LP_SCAN_TIMING_PATCH"
    git -C "$srcdir/mpv" -c user.name=LightPlay-CI -c user.email=lightplay-ci@users.noreply.github.com -c core.hooksPath=/dev/null commit -qm "Add experimental post-conversion ceiling"
    git -C "$srcdir/mpv" update-ref refs/remotes/origin/lightplay-ci HEAD
    git -C "$srcdir/mpv" branch --set-upstream-to=origin/lightplay-ci lightplay-ci
    git -C "$srcdir/ffmpeg" apply --check "$LP_RECOVERY_PATCH"
    git -C "$srcdir/ffmpeg" apply --index "$LP_RECOVERY_PATCH"
    git -C "$srcdir/ffmpeg" apply --check "$LP_NATIVE_DUCK_PATCH"
    git -C "$srcdir/ffmpeg" apply --index "$LP_NATIVE_DUCK_PATCH"
    git -C "$srcdir/ffmpeg" -c user.name=LightPlay-CI -c user.email=lightplay-ci@users.noreply.github.com -c core.hooksPath=/dev/null commit -qm "Apply test-only alimiter recovery"
    git -C "$srcdir/ffmpeg" update-ref refs/remotes/origin/lightplay-ci HEAD
    git -C "$srcdir/ffmpeg" branch --set-upstream-to=origin/lightplay-ci lightplay-ci
    {
        printf 'recipe %s\nwrapper %s\n' "$LP_LOCK_RECIPE" "$LP_LOCK_WRAPPER"
        for d in "$srcdir"/*; do
            if [ -e "$d/.git" ]; then
                printf '%s %s\n' "$(basename "$d")" "$(git -C "$d" rev-parse HEAD)"
            fi
        done
    } > "$LP_LOCKFILE"
'''
script = script.replace(anchor, anchor + add)
# Artifact staging, not publication. No packaging-tree download.
Path(sys.argv[2]).write_text(script)
PY
bash -n "$work/build.sh"
bash "$work/build.sh" -t 64 -c clang -s true
test "$(git -C src_packages/mpv rev-parse HEAD^)" = "$LP_MPV_COMMIT"
git -C src_packages/mpv apply --reverse --check "$LP_POST_PATCH"
git -C src_packages/mpv apply --reverse --check "$LP_CURSOR_PATCH"
git -C src_packages/mpv apply --reverse --check "$LP_PCM_PATCH"
git -C src_packages/mpv apply --reverse --check "$LP_SCAN_TIMING_PATCH"
test "$(git -C src_packages/ffmpeg rev-parse HEAD^)" = "$LP_FFMPEG_COMMIT"
git -C src_packages/ffmpeg apply --reverse --check "$LP_RECOVERY_PATCH"
git -C src_packages/ffmpeg apply --reverse --check "$LP_NATIVE_DUCK_PATCH"
shopt -s nullglob
archives=(release/mpv-dev-lgpl-x86_64-*.7z)
test "${#archives[@]}" -eq 1
7z x -y -o"$work/unpacked" "${archives[0]}"
mapfile -t dlls < <(find "$work/unpacked" -name libmpv-2.dll -type f)
test "${#dlls[@]}" -eq 1
cp "${dlls[0]}" "$out/libmpv-2.dll"
cp "$LP_NATIVE_DUCK_PATCH" "$LP_RECOVERY_PATCH" "$LP_POST_PATCH" "$LP_CURSOR_PATCH" "$LP_PCM_PATCH" "$LP_SCAN_TIMING_PATCH" src_packages/mpv/Copyright src_packages/ffmpeg/COPYING.LGPLv2.1 "$out/"
(cd "$out" && sha256sum libmpv-2.dll > SHA256SUMS.txt)
