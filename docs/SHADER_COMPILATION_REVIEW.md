# FilmFI shader compilation and HDR input review

Review date 2026-12-26. Source baseline `codex/filmfi-20261226` at
`bc33b924aa3914b4e7cd9a10ba03e38b3c91b92f`. The trials used the
bundled API 388 library (SHA-256 prefix `9759f779`). Library paths below
refer to the corresponding 7.388.0 VP source archive. Logs are from the
named FilmFI-20261226 trial directories under `G:\codex\testing`. Line
numbers refer to the captured logs and the indicated source pins.

## Two separate problems during settled playback

The Refresh trial (`1ffdc3b`) used 3840x2160 P210, PQ in BT.2020,
23.976 to 59.94 Hz, FilmFI, 79 nit SDR BT.2020, gamma 2.4, 10 bit, scope
2.35, peak detection and no calibration LUT. The output interval was about
16.68 ms. The following incidents exclude the first five seconds after
startup or HDMI resynchronization. Submission times are host measurements.

| Refresh vp.log | Observation | Consequence |
| --- | --- | --- |
| 1067–1153, 18:15:46 | Static block present, absent, present again, same 0.05–250 nit mastering. PQ/BT.2020 stayed active. | Two viewport and temporal resets, five deferred output attempts for incoming 1033–1036, then 178.011 ms between submissions with only 5.732 ms rendering at 1037. |
| 3429–3456, 18:17:21 | Valid 0.05–250 changed to valid 0.005–4000, MaxCLL 1003, MaxFALL 882, same source crop (28,380)–(3810,1990). | Three stage translations took 364.528 ms within 374.342 ms render. Submission gap 395.084 ms, four overflow and four recovery drops. |
| 11076–11083, 11131–11138 | A dim transition at incoming 3034 in a different generation switched programs with unchanged geometry. | Two stage translations took 26.067 ms, rendering 35.592 ms, submission gap 54.556 ms. |

At 3329 the selected source was 3327. Preparing a later FilmFI packet took
373.523 ms synchronously before submission. The compiler time is nested
inside that cost. The next reported incoming submission was 3340, selected
3338. This is why speculative source work can still delay a ready picture.
Neither queue growth nor a change to the input color interpretation is an
appropriate response.

## Was metadata lost?

The earlier UI trial (`b0fd844`, vp.log.0 lines 20968 and 21191,
vp.log lines 5757–5851) had the same transient absence with 4000 nit
mastering restored at 16:48:02. The submission gap was 124.063 ms. Both
incidents recovered in the same logged second. The logs lack exact capture
counters at these transitions. No corresponding HDMI resync was logged.
All 15 Fades and 8 Pacing PQ state notifications reviewed carried a block.
These counts cover state notifications only.

There is also evidence predating FilmFI. On December 24 in the SM-Scene
trial (dirty 18eb7f5, vp.log.3 lines 7953 and 16182–16251), the same
0.005–3999 nit block disappeared and returned at 11:16:16 during PQ with
temporal processing off. That build requested a renderer restart. The log
does not establish visibility or a cross-restart gap. This was a different
build and profile, so it cannot be used as a matched comparison.

A second Motion Off event at 12:59:47 is a better comparison (same trial,
vp.log.2 lines 27283 and 27532, vp.log.0 lines 1613–1714). The renderer
reported no block and then 0.005–3999 nit mastering again while still PQ.
There was no renderer restart. The surrounding five-second window tracked
120 sources, zero skips, zero repeats and a maximum host submission gap
of 50.097 ms at 23.976 Hz input. The 41.708 ms source interval and the
59.951 Hz output interval both matter. Those numbers cannot establish
scanout, prove identical tone mapping or rule out visible disruption.

* The GUI's `LLDV state trace` reads the capture state's HDR pointer before
  overrides in `BuildPushVideoState`. That is **after** DeckLink validation.
  The legacy LLDV heuristic recognizes the absence, but LLDV follow modes
  were not selected at the Refresh incident.
* `BlackMagicDeckLinkCaptureDevice::VideoInputFrameArrived` reads transfer
  and colorspace independently. With a metadata interface, an absent
  `bmdFrameContainsHDRMetadata` flag clears block availability immediately.
  An unsuccessful GetFloat is represented by zero. A missing interface
  leaves previous state in place. `SendVideoStateCallback` publishes the
  block only when present and `HDRData::IsValid()` accepts it.
* A single missing primary or white-point coordinate, or a zero mastering
  maximum, can reject the entire block. Zero minimum, MaxCLL and MaxFALL
  are allowed. The existing minimum-luminance comparison also ignores
  differences up to 0.001 nit. That tolerance cannot explain 0.05 to 0.005.
* A valid block is copied by value through VideoState, TranslateColorSpace
  and the stored temporal packet. FilmFI processes each source before
  interpolation and presents already mapped output. Incoming luminance
  diagnostics and selected source can describe different packets.
  A zero declared range with effective HDR true is compatible with PQ.
* The original recordings cannot distinguish a source or driver withdrawal
  from a failed field read or a partial block rejected by VP. The shader
  experiment deliberately removed tags on synthetic textures. It supplies
  coverage evidence only. No live source fields are fabricated, held over
  or discarded by the warmup.

The new `DeckLink HDR observation` records generation, capture counter,
input, transfer, SDK flag, interface status, first failed field and HRESULT,
failure mask, validation outcome and the captured state values. Bits 0–11
are Bx, By, Rx, Ry, Gx, Gy, Wx, Wy, mastering max, mastering min, MaxCLL and
MaxFALL. A zero failure mask with flag present and validation rejected points
to an invalid value after capture comparison. Check status before interpreting
numeric fields. Zero placeholders are logged when there was no block to read.
Correlate with GUI state publication, selected packet, viewport request,
submission and enhanced capture counters. Even the SDK flag alone cannot
establish the contents of the HDMI wire.

A second consequence is avoidable. The profile runtime publishes a fresh
snapshot when the `hdr_metadata` source variable changes. The previous
application path advanced the viewport even with identical selections and
effective settings. OnVideoState could then see pending work and advance it
again. Refresh recorded requests 3/4 then 5/6 with the same resolved profiles.
The change skips that redundant application when settings are already
committed. Real profile updates, pending or consumed changes, source
publication, actions and metadata validation remain active. This needs a
matched live run before attributing a particular amount of recovery time to it.

The distinction between frame history and presentation records matters.
Refresh line 1097 and UI both show eight source packets still available.
In the renderer, a new viewport serial clears temporal source evidence and
presentation mappings. FilmFI selects an older packet on its ordinary
schedule. Without that packet's mapping for the new viewport it can defer
submission. A direct draw can use the current source immediately. The
static block alone is absent from the reset conditions in
`TemporalRenderer::Begin`. This mechanism explains how a small metadata
notification can have different consequences in the two paths.

### Carry-forward decision

Preserve presentation continuity independently of metadata. The observed
values matched again after both short gaps, but the arriving frame gives
no such guarantee. Reusing stale mastering values across a real program
switch can change tone mapping. A missing block can also be meaningful to
configured LLDV detection. Keep source and effective metadata separate.
If future evidence isolates transient read failures, test a narrowly scoped
fallback against uninterrupted HDR, true changes of master, a deliberate
untagged interval, SDR, LLDV and resync. Never delay a packet waiting for
the next tag or replay an old picture.

## When compilation is necessary

* `LibplaceboVideoRenderer::ConfigureRenderParams` already enables dynamic
  constants. Dimensions, subtitle positions, OSD pixels and FilmFI strength
  do not each require a new shader. A scaler branch, planar layout, overlay
  type or different color graph can. NLS still embeds some curve values.
* `src/renderer.c` flushes frame textures and detected peak history in
  `pl_renderer_flush_cache`. It does not erase the persistent compiler
  cache. `src/dispatch.c` separately caches pass objects by builder and
  render state. A pass miss can recreate D3D device objects from cached
  bytecode. The initial 100-pass threshold is growable.
* `src/d3d11/gpu_pass.c:515–542` keys compiled programs by final GLSL,
  including the paired vertex source for raster passes, compiler and
  SPIRV-Cross signatures, D3D compiler version and feature level. There is
  no per-frame source ID or driver-version key. A raster miss translates
  vertex and pixel stages together. Compute misses translate one stage.
* `src/shaders/colorspace.c` specializes peak analysis and color mapping
  for mastering primaries and whether the source needs tone and gamut
  mapping. Synthetic P3 inside a BT.2020 container reproduced the expensive
  compute and raster keys `dfb8599c0189da09` and `1e9a4137b6c97e41`.
  The old log did not record coordinates, so actual P3 cannot be inferred
  from its luminance alone. A fade can remove tone mapping while retaining
  gamut mapping (`21775c1da91f4339`). Black alone can reset the peak.
  Fades already warmed all three keys in variant 2, lines 1047–1080.

## Avoidable work

Across 11 observed Pacing and Fades startups, private FilmFI jobs 2 and 3
covered every traced worker key. Job 4 matched 2 and job 1 matched 2 or 3.
Two concurrent jobs could still request nine common D3D programs. Five
worker runs translated 11 stages over 1127.044 ms combined despite no
additional worker keys. These are initialization costs. In 943 settled
diagnostic rows sampled up to Fades line 22240 there were zero translations.
A 64.724 ms gap with a 37.087 ms draw and a separate 101.141 ms gap with a
0.187 ms draw are reminders to investigate other causes as well.

API 388 `src/cache.c:207–245` removes a hit until reinsertion. In
`src/d3d11/gpu_pass.c:699–823` that window spans device creation. A second
consumer can recompile an existing program. Store callbacks also occur on
hits. Historical traces cannot attribute each translation to a specific
collision. The regression holds every primary entry out of the cache across
real draws. The immutable startup copy serves the exact requested keys
without taking a lock or copying their payloads on lookup. New keys first
seen during playback can still have simultaneous cold misses.

The 1706-object Fades cache contained 1703 D3D programs. Its 516 raster
records used just 11 distinct vertex and 305 pixel bytecodes. 279 complete
records duplicated bytecode and binding maps under other keys. All 279
were inherited. Each of the six new pixel and four new compute programs
had distinct executable code. All six new raster pairs reused existing
vertex code. Keep the original keys. A future backend change could cache
vertex compilation independently if it preserves the interface, compiler
signature and bindings. Also measure NLS and subtitle worker re-preparation
from configuration identity changes separately from actual compilation.
The progressive Smooth Motion worker can issue 64 synthetic mix draws.
That loop does not run for FilmFI.

## Hardware checks

See [the shader test procedure](../tools/filmfi/README.md). With the
1696-entry original seed, these are single-run CPU draw times for the
pre-worker reference plan (`1ffdc3b`) and expanded startup. They do not
measure the improvement over the later Fades worker plan.

| Case | Reference ms | Expanded ms | Stage translations |
| --- | ---: | ---: | ---: |
| FilmFI FP16 fixed-crop mastering change | 373.050 | 9.781 | 3 to 0 |
| FilmFI FP16 fade | 28.496 | 7.439 | 2 to 0 |
| Direct RGB10 fixed-crop mastering change | 379.773 | 8.937 | 3 to 0 |
| Direct RGB10 fade | 36.157 | 6.948 | 2 to 0 |

With empty, original, merged and Fades caches, all tested replays and
repeat startups had zero translations after preparation. Output hashes
matched the reference on both paths. All four earlier worker cases also
ran without translations. The forced overlap recovered 17 FP16 and 18
direct lookups. A tagged-to-untagged cold test exposed a further 58.651 ms
translation before adding the untagged case. It now has zero translations.

Preparation moves cost to initialization. In this run empty-cache FilmFI
startup took 3.69 s, repeat startup 0.195 s. A prepared 1715-object local
seed reloaded with zero translations for both startup plans. The combined
seed from five trials contributed 1713 byte-identical objects and offline
preparation added `036644a14c5baea5` and `4989ed31817a952c`. This covers
the measured signal and profile. The test excludes the provider, capture,
queueing, physical presentation and audio. Even some translation-free
draws plus a forced GPU drain exceeded a 16.68 ms interval. Live deadlines,
the cause of transient flag or field changes, and actual scanout continuity
remain unverified.
