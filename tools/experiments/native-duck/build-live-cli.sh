#!/usr/bin/env bash
set -euo pipefail
root=$PWD
pushd ffmpeg-source
git apply "$root/vendor/ffmpeg/aeval-native-duck-live-experiment.patch"
git apply "$root/vendor/ffmpeg/alimiter-live-test-recovery.patch"
./configure --disable-everything --disable-doc --disable-debug --disable-network \
  --disable-autodetect --disable-x86asm --disable-ffplay --disable-ffprobe \
  --enable-ffmpeg --enable-protocol=file,pipe --enable-demuxer=pcm_s16le \
  --enable-muxer=pcm_s16le --enable-decoder=pcm_s16le --enable-encoder=pcm_s16le \
  --enable-filter=abuffer,abuffersink,anull,aformat,aresample,asetnsamples,volume,alimiter,atrim,aeval,asendcmd
make -j4
popd
if [[ "${MSYSTEM:-}" == UCRT64 ]]; then
  python "$root/tools/experiments/native-duck/test-live.py" "$root/ffmpeg-source/ffmpeg.exe"
else
  python3 "$root/tools/experiments/native-duck/test-live.py" "$root/ffmpeg-source/ffmpeg"
fi
