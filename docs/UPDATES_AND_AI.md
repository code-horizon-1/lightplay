# Speech→Arabic, style learning, signed updates, thumbnails (2026-12-11)

## Gemini speech → Arabic TEXT (never voice-to-voice)
- API: `POST https://generativelanguage.googleapis.com/v1beta/models/<model>:generateContent`,
  `x-goog-api-key` header, audio as `inlineData` base64 WAV,
  `responseMimeType: application/json`, temperature 0.2.
- Model: default `gemini-3.8-flash` (latest Flash in Google's cookbook,
  Dec 2026), configurable in settings (`subtitles/geminiModel`,
  validated). The dedicated `gemini-transcribe-1` (2026-12-10,
  ~$0.0032/min paid, 93 languages, word timestamps) is
  transcription-only and rejects JSON mode on generateContent, so
  one-pass transcribe+translate uses multimodal Flash. Audio tokens
  ~32/s; exact Flash pricing must be re-checked on Google's pricing
  page before quoting a per-episode cost — the UI shows upload MB and
  warns it uses the user's quota, it does not promise a price.
- No shipped/fake key: user pastes their own Google AI Studio key
  (password field), stored only in LightPlay settings, sent only to
  Google. Same pattern as OpenSubtitles.
- Pipeline (explicit action only, cancellable): second-libmpv-handle
  decode in 60 s sub-segments → core downmix/resample to 16 kHz mono
  PCM16 → 240 s chunks with 5 s overlap (~10 MB request) → sequential
  POSTs → cue JSON parse (fences/prose tolerant, bounded) → timing
  repair (offset, clamp, sort, overlap-repeat drop, 0.8–7 s cues,
  ≥0.08 s gaps, no overlaps) → `<name>.ar.srt` beside the video →
  loaded through the normal subtitle path, visibility on.
- Internet: ~2.56 MB/min upload incl. base64 (45 min ≈ 118 MB),
  shown before sending. RAM: one chunk (~7.7 MB PCM) at a time.
  CPU: decode/resample only during the explicit job; playback chain
  untouched, timbre rule unaffected (text output only).
- Honest partial: not yet verified with a real key on Windows;
  timing precision is model-dependent and repaired, not guaranteed.

## Burned-in subtitle style learning
- Implemented: Subtitles → Learn subtitle style from OCR/SRT file —
  extracts up to 40 example lines (SRT indices/timestamps skipped),
  stores bounded examples, injects a few-shot style block (register,
  punctuation, line length, name spelling) into every chunk prompt.
- Not bundled: an OCR engine. PaddleOCR/Tesseract + Arabic models
  would add tens of MB and CPU for a rare job, against the lightness
  budget. Design when demanded: sample frames at subtitle-change
  points via the second handle, crop bottom band, OCR with a
  download-on-first-use pinned+SHA-verified Tesseract (ara+eng) like
  yt-dlp, dedupe lines, feed the same few-shot block. Until then the
  user supplies OCR/SRT text from episodes they trust. Partial.

## Signed auto-update (WinSparkle + SignPath)
Research 2026-12-11: WinSparkle 0.9.4 (latest stable, Jul 2026),
single DLL, Sparkle appcast over HTTPS, EdDSA (Ed25519) signature
required per enclosure since 0.9.0 (`winsparkle-tool generate-key` /
`sign`, public key embedded via `win_sparkle_set_eddsa_public_key`),
DSA deprecated. EdDSA ≠ Authenticode: Windows/SmartScreen needs
Authenticode too. SignPath Foundation signs free for public OSS
(OSI licence, MFA everywhere, actively maintained, prior release in
the form to be signed, manual approval per release, publisher shown
as "SignPath Foundation").
- Implemented now: Help → Check for updates (explicit only, no
  background/resident checks): fetch appcast (setting
  `updates/appcastUrl`), core parse (HTTPS enclosure only), version
  compare, report EdDSA-signature presence, open download page only
  on user confirmation. It never downloads/runs an installer it
  cannot verify. Template: `packaging/appcast.xml.template`.
- Remaining (maintainer actions, cannot be faked): publish a first
  GitHub release, generate Ed25519 keypair (private key stays out of
  the repo), apply to SignPath, add WinSparkle.dll + signing steps
  to CI (workflow edit by parent), embed public key, publish signed
  appcast. Partial until then.

## Thumbnail provider / media library
- Implemented: View → Media library — searchable index over playlist
  + recent + user-added folders (recursive, capped 5000, core
  filter/sort/dedupe CI-tested), double-click plays. Zero idle cost.
- Explorer thumbnail provider: a COM DLL (`IThumbnailProvider` +
  `IInitializeWithStream`, per-user HKCU registration, process
  isolation kept ON) extracting a frame via libmpv/Media Foundation.
  Not implemented: it is a separate signed DLL + installer
  registration that must be verified in Explorer on Windows; shipping
  uncompiled shell code would be fake. Design recorded; todo.
