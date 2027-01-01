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
input, SDK flag, interface status, first failed float field and HRESULT,
failure mask, validation outcome and the captured state values. The two
GetInt results have separate HRESULTs and current values (`read_eotf`
and `read_colorspace`, -1 placeholders on failure). The `accepted_*`
values can survive a failure or a reserved EOTF. Bits 0–11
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

### What should persist across an ambiguous gap?

A short, conditional fallback is worth testing with live HDMI. The policy
below is an offscreen experiment. It is **not enabled** in the player.
The shader preparation and viewport fixes work independently of it.

**Settled playback.** Motion Off on December 24 is a useful control.
In 1,429 successive windows from 12:08:44 to 14:07:53 in SM-Scene, the
source counters advanced by exactly the number of new sources in every
window after the first. This covered 171,509 source frames over 7,153.203 s,
including the 12:59:47 metadata event. There were zero reported skipped,
repeated or nonadvancing sources and zero slot failures. The largest host
submission gap was 71.401 ms and the highest callback-to-submit time was
178.898 ms over the whole interval. Neither peak is attributed to that
event. These counters support long uninterrupted source progression. They
cannot certify every display refresh or the absence of a color change.

**Receiver and player precedents**

* [HDMI 2.1 §8.7, p. 267 (unofficial mirror)](https://it.scribd.com/document/797508292/HDMI2-1)
  permits the applicable DRM InfoFrame to be sent once per two video fields.
  The source signals termination with an explicit zero EOTF and descriptor
  for two seconds or until video is interrupted. That duration governs the
  transmitter. It does not justify retaining stale HDR for two seconds in VP.
  This describes the cited edition and cannot predict the DeckLink callback
  sequence on a particular link.
* [CTA-861.3 Table 5 and p. 6 (mirror)](https://manuals.plus/m/daba89fd26a25086fa5fbb4855bca4cf77e76cfecbf8bd748a139fcbdc220332.pdf#page=11)
  treats all-zero groups as unknown. [CTA-861-I §6.9.1 (mirror)](https://www.scribd.com/document/800341552/ANSI-CTA-861-I-Errata-Updated)
  explicitly allows partial data. Preserve usable groups independently.
  A successfully read unknown group is different from an SDK failure.
* [Blackmagic HDR capture](https://sdk-doc.blackmagicdesign.com/decklink-sdk/HighLevel/hdrmetadata.html)
  checks each frame. The [metadata extension](https://sdk-doc.blackmagicdesign.com/decklink-sdk/DeckLinkAPI/interfaces/idecklinkvideoframemetadataextensions.html)
  distinguishes a missing item of the requested type from a general failure.
  Neither page prescribes a grace period. [GStreamer's DeckLink source](https://github.com/GStreamer/gstreamer/blob/main/subprojects/gst-plugins-bad/sys/decklink/gstdecklinkvideosrc.cpp#L1634-L1656)
  clears absent mastering and light-level information when updating caps.
* [Amlogic HDMI receiver in the Nest kernel source](https://nest-open-source.googlesource.com/manifest_repos/kernel/%2B/1650886512330522da41d487bb2ce75fd5da5ec8/drivers/amlogic/media/vin/tvin/hdmirx/hdmi_rx_drv.c#1081)
  counts missing polls before reporting a null HDR state and resets the
  counter on receipt. The comment indicates about 100 ms. This is one
  device's filtering policy, with no specified DeckLink frame count.
* [FFmpeg HEVC](https://ffmpeg.org/doxygen/trunk/libavcodec_2hevc_2hevcdec_8c_source.html#l03939)
  has coded-sequence boundaries for retaining static data.
  [mpv](https://github.com/mpv-player/mpv/blob/master/filters/f_decoder_wrapper.c#L581-L676)
  can fill missing frame values from track information. A live input has
  no equivalent trustworthy track default. [libplacebo's FFmpeg adapter](https://github.com/haasn/libplacebo/blob/master/src/include/libplacebo/utils/libav_internal.h#L295-L323)
  handles mastering luminance, primaries and light levels separately.

**Proposed eligibility**

1. Keep the capture observation and profile inputs truthful. Only the
   effective static metadata for tone mapping may be inferred. Bind it to
   the exact current capture ID, timestamp and signal generation before
   queuing. Preserve that association across copies and temporal processing.
   GUI state changes are asynchronous and cannot count missing source frames.
2. Start with a failed read of required static information while the SDK flag
   remains set. Require a previously verified complete block, fresh matching
   PQ and BT.2020 reads, continuous input, stable format and unchanged
   overrides. Require every successfully read field to agree. Keep explicit
   unknown groups unknown. A missing interface, withdrawn flag or stale
   transfer reading alone is insufficient. In particular, missing metadata
   can be part of the legacy LLDV signature.
3. Limit reuse to two consecutive input frames and at most 100 ms from the
   last verified block, whichever expires first. Two frames are 83.4 ms at
   23.976 Hz and 33.4 ms at 59.94 Hz. Repeats, interpolation, inferred
   values and UI updates cannot renew it. Expire to ordinary untagged
   processing on the next ineligible frame. No wait, replay or extra queue.
4. Apply fresh values immediately. Clear on contrary evidence, signal loss,
   discontinuity, format/source/profile change, SDR, HLG, Dolby Vision or
   resync. Never carry dynamic metadata, detected peaks, scene data or old
   pixels. Log reason and age separately from measured values. The earlier
   incidents cannot be classified retrospectively under this rule.

**4K offscreen experiment**

One D3D11 renderer per five-frame sequence, same 23.976 Hz source times,
fixed crop, constant P210-like normalized Y/Cb/Cr 0.55/0.36/0.62, PQ in
BT.2020, 79 nit output as above. A represents P3 4000 nit mastering and B
represents BT.2020 250 nit mastering. A dash withholds the block. This
isolates the rendering effect of the time limit, bypassing SDK eligibility.
The numbers are 64×64 center means in RGB10 code values on the first
affected direct frame, with other comparisons using whole-texture hashes
at corresponding frame indices. FP16 was sampled before interpolation.

| Sequence | Effective behavior | RGB10 | Whole-frame result on both paths |
| --- | --- | --- | --- |
| AAAAA | Always current | 911, 321, 107 | Reference |
| A--AA | Infer from untagged PQ immediately | 962, 343, 102 | Different on first missing frame and still different on return |
| A--AA | Use verified A twice | 911, 321, 107 | All five hashes match uninterrupted A |
| A---A | Expire at third missing frame | 962, 343, 102 | Third missing frame diverges from A |
| ABBBB | Apply verified B immediately | 945, 340, 103 | Reference for real change |
| A--BB | Hidden change to B, assume A twice | 911, 321, 107 | Incorrect through the gap, some difference persists after B arrives |

There were no stage translations during these renders with the prepared seed.
The trace isolated one 68.368 ms translation after rendering on the first
FP16 readback (key `826d8f5056072866`). The harness downloads textures to
compare pixels. The player does not issue that download. This synthetic
color patch demonstrates a possible mapping change. It cannot establish
what appeared on screen during any historical event.

Before enabling a fallback, collect the new capture observations, then
compare one and two missing frames, a persistent absence, explicit unknown
groups, a hidden switch, LLDV and resync under the same settings on direct,
Smooth Motion and FilmFI. Check actual source and presentation gaps and
worst-case path time. Keep valid changes such as 250 to 4000 immediate.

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

The local evidence directory is
`G:\codex-vp-capture-archive\20261226\filmfi-shader-reuse-6de3bda`.
It includes the standalone HDR comparison source, logs, Motion Off query,
test results and seed manifests. The 377-test focused run predates the
final GetInt logging change. The subsequent x64 Release build and 149
affected tests passed. Two broader runs were stopped during the slow
subtitle preparation suite. The full GPU suite was not completed.

## Reducing scaler variants

The earlier API 388 library baked two values into the separated scaler
even with dynamic constants enabled. The starting sample offset depends
on the number of taps. The other value is the spacing between columns
of the weight table. A different scaling ratio can cross a tap threshold
without changing the operations performed by the shader. Many adjacent
ratios use the same number of taps and never caused a new program.

An offline check of the 1,715-object prepared seed (`ba9a1b24f5d6`)
identified 133 distinct DXBC blobs with a candidate scaler loop. Seven
lacked an unambiguous offset. Of the other 126, masking just the offset
and reciprocal in the instruction stream left 51 distinct streams
(87 pixel stages reduced to 38 and 39 compute stages to 13). This
heuristic measures similarity in historical code. It cannot establish
that cache keys or resource bindings are interchangeable, or how often
those stages are used in a movie.

The new library (`582fd35b`) supplies both values in a single uniform
when dynamic constants are enabled. The table contents, loop bound,
tap order and filter selection still follow the requested geometry.
The reciprocal is rounded on the CPU before multiplication, matching
the folded D3D11 instruction. The static path keeps its original GLSL.

There was a second source of overhead. `pl_str_builder_hash` hashes
the packed arguments before template conditions run. In a 21-draw
prototype the inactive static branch still varied, causing 14 extra
loads of already cached DXBC. Using fixed placeholders on the inactive
branch removed those loads. Zero translations alone would have missed
that cost.

The [scaler test](../tools/filmfi/README.md#changing-scaler-sizes)
compared the preceding DLL at `a3e9807` with the candidate on D3D11
WARP. Counts below are per cold run, with separate processes and empty
caches. Each program in these runs has two translated stages.

| Sweep | Draws | Old programs | New programs | Old stages | New stages |
| --- | ---: | ---: | ---: | ---: | ---: |
| 512×416, each of four filter and format combinations | 31 | 27 | 4 | 54 | 8 |
| 3840×2160 Lanczos to RGB10 | 34 | 28 | 4 | 56 | 8 |
| 3840×2160 Catmull-Rom to FP16 | 34 | 28 | 4 | 56 | 8 |

All 948 pairs of output hashes matched across cold runs, repeats and
fresh renderers, including fractional crops, two-axis scaling and a
4,096-tap stress case. All four static key sets matched. No candidate
run required an extra program load while changing sizes. A new renderer
loaded four cached programs with zero translations. Different passes
still compile on first use. The first horizontal, vertical and combined
cases accounted for all eight translations in each 4K sweep.

A single 4K Lanczos software run spent 578 ms translating across the
sweep before the change and 229 ms after it. Its slowest cold submission
rose from 117 ms to 201 ms. The harness synchronizes and reads back each
image. These figures do not establish a hardware frame budget or a
playback speedup. Keep startup preparation. Test cold and warm costs
on the target adapter and create a new, matching shader seed before a
live trial. Do not relabel the previous DLL's cache. The change leaves
HDR signal handling and FilmFI motion synthesis untouched.

The candidate also completed the five-frame FilmFI portion of the 4K
P210 HDR software test with and without expanded preparation. The same
five output hashes were produced. The original preparation plan required
ten translations during these draws. The expanded plan required zero.
All four previous worker cases, a repeat startup and the replay with the
primary entries held out of the cache also required zero translations.
These are comparisons of preparation plans on the candidate DLL. The
direct and untagged replays and a full comparison with the preceding
library are incomplete.

I stopped that extra test after the installed player registered another
skipped source. The player was running the earlier DLL with temporal
processing inactive. From 20:51:00 through
21:05:30 on 2026-12-26, five settled five-second summaries each
recorded one skip. All five followed stale queue age recovery and
four had matched display incidents. Three coincided with software
tests, one occurred between them and another after testing stopped.
The largest reported host submission gap was 34.165 ms with 1.016 ms
spent rendering that frame. None of those events logged a translation.
Quiet windows may be suppressed. These observations cannot exclude
contention or establish shader compilation as a cause. The comparison script now checks for an active player
before running either software or hardware cases.
