# FilmFI for VP Renderer (experimental)

The Windows x64 player ships with the FilmFI V5 provider, models and private runtime. VP Renderer (API 388) loads `filmfi\VpFilmFi.dll` on demand. No separate CUDA or Python installation is required. See [the included setup guide](README.txt). The integration uses the [FilmFI v0.9.6 source](https://github.com/FoLLgoTT/FilmFI/tree/9fb8556ab66f8b7520217175a7447c7361b8c300) and [matching model and runtime package](https://github.com/FoLLgoTT/FilmFI/releases/tag/v0.9.6). Leave DirectShow filters and registration unchanged.

## Advanced processing

Open **VP Renderer → Motion**, select a profile and turn FilmFI on. **Presets** keeps the original modes. **Advanced** replaces the preset picker with cadence, analysis and sampling controls. The first switch copies the effective settings of the selected preset. No profile is edited by simply opening it. Existing profiles with individual overrides open in Advanced using the previous renderer's effective values.

Each Motion profile stores its own Advanced choices. Returning to Presets keeps those choices for later. To start over from another preset, choose it, select Advanced and click **Reset advanced settings**. This keeps Strength, refresh and fallback. A profile with no processing keys retains the original preset behavior. In a legacy configuration without filmfi_processing, a per-control value of preset or an omitted value follows the existing preset.

| Control | Stored choices | What it changes |
| --- | --- | --- |
| filmfi_processing | preset, advanced | Use the profile's saved preset or the independent controls below |
| filmfi_cadence | film, 60, 30, 20 | Interpolate film to a higher display rate, or center processing on every frame, every second frame or every third frame of a 59.94/60 fps input |
| filmfi_analysis | 480, 720, 960, adaptive | Analysis width at 4K. Film and single midpoints at 30 fps can switch between 960 and 480 |
| filmfi_retry | on, off | Retry a fast pair at 480 during adaptive analysis |
| filmfi_samples | 3, 5 | Center frame plus two half-frame estimates or four quarter and three-quarter estimates |
| filmfi_camera | off, on | Weight the centered estimates according to camera motion |
| filmfi_sensitivity | 50, 100, 200 | Camera speed multiplier in percent. Higher values respond to slower pans |
| filmfi_limit | 50, 65 | Maximum generated share at full Strength. Strength scales this limit |
| filmfi_ghost | low, normal, high | Higher suppression retains more original pixels where estimates disagree |
| filmfi_graphics | off, low, normal, high | Protect static graphics. Five samples or camera weighting need at least the low setting |
| filmfi_midpoint | single, subframe, pan | At 30 fps use a single estimate, average several exposure samples or correct changes in pan speed |
| filmfi_pan_limit | 5, 10, 15 | Maximum pan correction in hundredths of a percent of picture width |
| filmfi_spacing | 8, 16 | Distance from center to each side sample as 1/8 or 1/16 of the reference interval |

For a controlled comparison choose Native 60 Five-Sample and switch to Advanced. Turn Camera weighting on and leave Generated limit at 50%. At full Strength the original still contributes at least half, and the four estimates contribute up to 12.5% each. The separate Native 60 Five-Sample Adaptive preset retains its 65% limit. Protected regions, cuts and missed estimation deadlines can use the entire scheduled original.

The bundled V5 provider keeps the V2–V4 entry points. New analysis and motion parameters are compared at GPU result lookup. An earlier provider can still run its supported presets. When a required capability is missing VP keeps submitting current originals. The worker loads additional engine sizes on demand. Higher detail or a retry can cost more GPU time. Resolution changes do not change the HDMI output raster. Native blend controls use dynamic shader values, with all three blend layouts prepared during FilmFI startup. For the GPU checks, run the provider smoke and TemporalSmoke.exe --advanced in the isolated build. The latter includes pixel readbacks and is a correctness check.

## Native 60 scheduling

The optional V4 provider rotates between two existing outputs per mailbox.
VP resolves both neighbors of the current center before handing the next pair
to the worker. It queues that work before drawing the center only when the
destination is independent of both reads. V2 and V3 retain the original order.
The number of inputs, queued jobs and frames of lookahead stays the same.

The dispatch log separates busy rejections from duplicate requests and policy
vetoes. First demand counts each ticket once. The lookup log counts both sides
of every eligible center, so a single late pair can affect two centers.
The five-second intervals can cross ticket boundaries. The display-slot
timeout path reconciles a late signal only for a successful matched-rate
progressive Native 60 submission or the existing direct path. If the
recovery submission also times out in Native 60, VP checks once for an
already available signal before the next dequeue. A miss does not arm another
wait. The flip log separates eligibility, a signal owed and a one-shot probe.

## Native 60 comparison profiles (private V3 or newer provider)

Keep matched 59.94p or 60p input and output. Enable filmfi and filmfi_sports,
select filmfi_sports_fps 60 and use the following filmfi_sports_mode values.
The weights below assume filmfi_strength 100. Lower strengths reduce all
side weights proportionally and restore the difference to the original.

| Mode | Minimum real center | Samples relative to center | Maximum per sample |
| --- | ---: | --- | ---: |
| standard (Strong) | 50% | ±0.5 | 25% |
| native_ultra | 35% | ±0.5 | 32.5% |
| native_five | 50% | ±0.25 and ±0.75 | 12.5% |
| native_adaptive | 35% | ±0.5 | 32.5% |
| native_five_adaptive | 35% | ±0.25 and ±0.75 | 16.25% |

One flow estimate per adjacent pair drives both quarter phases. CUDA averages
each pair before sharing it with the two neighboring output frames. Adaptive
uses camera-fit agreement from both sides and fades on slow or invalid pans,
at image borders and where the estimates disagree with the real center.
The four comparison modes reduce displaced samples on stationary graphics
by comparing each pixel with its position in the next real frame. This
does not recognize individual objects. The native blend count measures
successful composites. Individual pixels can still be entirely original.
Use TemporalSmoke --native-lab for packet, pixel and caption checks at 4K.
Run --native-shot to check a ball crossing the pan and a static score graphic.
A V2-only plug-in supports the previous modes and Ultra. The other variants
require V3 and fall back to the real frame when unavailable.

## Original Native 60 profiles (private V2 or newer provider)

Set filmfi and filmfi_sports to true and filmfi_sports_fps to 60. Input
and output must be matched 59.94p or 60p. Each output keeps the source
frame at its exact timestamp. Two half-interval samples come from FilmFI
on consecutive input pairs. Adjacent outputs share one sample. The strength
is a fraction of the maximum exposure, capped at 50% total contribution.

| Profile | Strength | Minimum real center | Each side at most |
| --- | ---: | ---: | ---: |
| Light | 30% | 85% | 7.5% |
| Medium | 60% | 70% | 15% |
| Strong | 100% | 50% | 25% |

A large RGB difference between the real pixel and the average of the
two estimates reduces both sides equally. This can reduce ghosting but
does not identify objects. Both exact samples must be ready, with no cut,
geometry change or protected cue in the span. Otherwise the entire real
center is passed through. The existing two-frame source buffer, one job
limit and nonblocking deadline fallback are unchanged. Use TemporalSmoke
--native60 to check measured weights and packet timing. The VP FilmFI
Native 60 log counts submitted adjacent pairs, blended centers and originals.

## Experimental sports profiles (private V2 provider)

For matched progressive 59.94 or 60 Hz input and output, set filmfi and
filmfi_sports to true. With filmfi_sports_fps set to 30 the optional
filmfi_sports_mode setting accepts the following values.

- standard keeps the real anchors and reconstructs every midpoint.
- subframe integrates a centered 1:2:1 exposure on every tick. FilmFI
  warps the 3/8, 1/2 and 5/8 positions between real anchors. At the closing
  anchor, sample the real image at its center and at symmetric offsets
  projected from endpoint flow. This approximates a 120 Hz sample spacing,
  without waiting for the following pair or changing the output rate.
- pan corrects background positions using camera velocity changes across
  successive fits, bounded to 0.15% of image width. The camera mask limits
  correction to regions consistent with camera motion. Constant velocity,
  invalid fits and cuts do not accumulate a shift.
- adaptive uses FilmFI ResolutionSwitch at 960 and 480 analysis pixels
  across UHD. Retry a fast pair at lower resolution and switch back on calm
  motion. The first use loads two extra model sizes on the worker.

At lower strength the original at each corresponding time contributes
to the result. Late, disallowed or missing work uses the current original.
The separate 20 fps setting uses standard thirds only. The film path below
retains its own rate and strength rules. Use TemporalSmoke --lab for UHD
pixel, cue, phase and deadline tests. See the VP FilmFI sports log for
completed exposures, pan corrections, analysis width and retries.

## Trying it

In Config, open **VP Renderer → Motion** and select a profile. Turn **FilmFI** on and choose **Presets** or **Advanced**. Both use the same refresh rate and strength controls. Strength defaults to 60% and accepts 5–100% in steps of five. Choose Off, Auto or Always for the Smooth Motion fallback. It applies to unsupported signals. Late or unavailable FilmFI results keep original pictures. Turning FilmFI off restores the saved Smooth Motion choice. Turn both off to disable interpolation and blending. Deinterlacing has its own collapsible section.

The live banner follows submitted pictures from the player even when editing another profile. FilmFI active requires at least one generated or blended output within the last second. Original-only, unavailable, Smooth Motion fallback and bypass states distinguish actual processing from saved preferences. Status expires after two seconds without an update and is read on the next Config poll. The display rate is VP's display timing, not a measurement of panel scanout.

- **Auto** is the default and retains the existing `best` setting. For progressive film inputs VP prefers 59.94 Hz for 23.976 or 29.97 fps, 60 Hz for 24 or 30 fps, and 50 Hz for 25 fps. It can choose another compatible advertised rate such as 48 Hz, then falls back to ordinary rate matching.
- **Prefer 2×** tries the matching double first. The 23.976 and 24 fps families use 47.952 and 48 Hz respectively. A display offering 48.000 Hz and 59.94 Hz without 47.952 Hz will use Auto for 23.976 fps. The other doubles are 25 → 50, 29.97 → 59.94 and 30 → 60. Driver rounding is allowed within the normal close-match tolerance.
- **Advanced** saves a preferred progressive mode and optional fallback for each of those five film input rates per Motion profile. If the preferred mode cannot be used, VP tries the fallback and then Auto. A preferred choice of Auto skips both overrides. Each choice includes the resolution and exact timing. Unavailable choices remain saved. The preview uses the selected Display profile and cannot guarantee that Windows accepts the switch. Check the FilmFI refresh selection and verified output in the playback log. Both Prefer 2× and Advanced leave sports at matching input and output rates.
- **Fixed 59.94 Hz** or **Fixed 60 Hz** requests the same output timing across inputs, including menus and sports, while the profile is active. VP accepts driver rounding within the normal close-match tolerance. If the selected timing is unavailable within the chosen output policy, it leaves the display alone. A fixed rate can reduce HDMI resyncs. Other display or source changes can still require a resync.
- The Display page controls when switching is allowed. Never preserves the current desktop mode. Native uses the selected monitor's preferred resolution. Advanced only considers available modes on its allowed list.

Set the HDMI player to match the original film rate. Film embedded in a 60 Hz input bypasses interpolation. VP does not recover film cadence from that transport.

Eligible examples include 23.976 → 59.94, 24 → 60, 24 → 48, 25 → 50 and 30 → 60. Interlaced and 50p or 60p input, a 24 Hz display and a 120 Hz display are outside this trial. On these signals or with FilmFI off, VP follows the saved Smooth Motion settings. No blending filter runs alongside FilmFI.

```ini
[vprenderer.motion.Film]
filmfi: true
filmfi_strength: 60
filmfi_refresh_rate: best
smooth_motion: off
```

Use filmfi_refresh_rate with best, prefer_2x, advanced, 59.94 or 60. Advanced uses the suffixes 23976, 24, 25, 2997 and 30. An omitted key inherits the default profile. Use auto to clear an inherited preference. For example, a 4K profile can select the fractional double and fall back to 59.94 Hz.

    filmfi_refresh_rate: advanced
    filmfi_preferred_23976: 3840x2160p48000/1001
    filmfi_fallback_23976: 3840x2160p59.94
    filmfi_preferred_24: 3840x2160p48
    filmfi_fallback_24: 3840x2160p60

VP schedules interpolation against the measured output rate after mode selection. Press **Ctrl+I** to see the FilmFI cadence label. Check `VP FilmFI` in `logs\vp.log`. The counters are cumulative. A rising `generated` count confirms interpolation. `original` counts exact source ticks. `fallback` counts fractional ticks drawn from the scheduled source, including cuts, protected cues, preparation and missed work. `active=1` alone only establishes an eligible cadence. Measure live source progression, actual present gaps and audio sync separately. Exclude the first five seconds following a start or HDMI resync from settled comparisons.

For an eligible FilmFI signal, VP starts with the HDMI mode rate until the capture estimator publishes a measured rate. The first measurement usually arrives five seconds after resync. VP keeps the display grid when that update is within the existing rate tolerance.

The five-second reports separate display scheduling from GPU work.

- **VP FilmFI fallback totals** breaks down the cumulative fractional outputs that used the selected original. Each tick has one reason. `unavailable` covers startup and an unavailable provider. Geometry, protected cues and continuity are pair guards. A missing job means no matching processed pair was available, which can also happen immediately after a guard. Pending means a matching job was still running. Policy means FilmFI chose the original, including on cuts. Phase and strength changes reject mismatched results. Fresh and recycled surface counts measure processed texture storage, independent of HDR peak passes.
- **VP FilmFI window** gives worker job count and independent fence, processing and total peaks in microseconds. Draw times are milliseconds for the single slowest FilmFI draw in that interval. The selected ID is the scheduled floor. The processed ID is the new source rendered during that draw, or zero on cache hits. Times cover current-source processing, worker startup and source preparation, GPU job submission, and the final image draw. They exclude swap and scanout.
- Enable VP_SM_SHADER_TRACE=1 for a diagnostic run to correlate a long 24 to 60 Hz draw with shader activity. A worker peak alone cannot establish a presentation stall.

## Processing and limits

- VP retains ownership of HDMI timing, crop, composition, HDR and presentation. FilmFI schedules its own display ticks and uses two source frames of history (about 83 ms at 24 fps). There is no additional source queue.
- ProcessSource caches full-range FP16 RGB after VP scaling, tone mapping and LUT processing. Changing the processing contract can invalidate the cache. Final output conversion, dithering and OSD stay on the display clock.
- One worker uses the pinned FilmFI IFRNet-L encoder and flow models, pair statistics, cut and shot policy, camera fit and flow derivation. The 0.1875 network setting gives 720×405 padded to 720×416 for UHD. VP-specific CUDA kernels sample the RGB inputs and warp RGB at full output resolution. This avoids a 4:2:0 round trip. Sports 30 Adaptive and Film with adaptive analysis can switch resolution. VP omits DirectShow clock correction and cut extrapolation.
- D3D11 signals a fence after copying the two processed pictures. CUDA waits only on the worker. A single in-flight pair produces up to three phases. The render thread accepts only matching processed signatures, strength and timing. The two shared surface sets use about 633 MiB at UHD, in addition to network and VP resources. The first model load or engine build can take several seconds.
- Cuts, flow vetoes, fast-scene vetoes, changed geometry, missing runtime and late results keep VP on its scheduled source. Reconstruction allows FilmFi across complete pictures when Smooth Motion verifies the same cue, glyphs, layout and context. Each pair must also agree on the caption rectangle. The renderer restores that rectangle from the scheduled processed source on the private output before dithering. The surrounding picture can use optical flow. Cue changes, incomplete evidence, native text, rotation and unverified warp mappings keep the scheduled source. Run `TemporalSmoke.exe --caption-lab` to check stable lettering over motion and cue changes. Classic and Off can still expose burned-in text or UI to interpolation. Inspect these cases during live trials.
- A local test build should retain its own configuration, state, shader cache, engine cache and logs. Use trusted private model and cache folders. Keep the accompanying license files with the local runtime. Each installation generates its own engine files and caches.

## Building and checking

Every x64 player build runs `Stage-Player.ps1` through MSBuild. Use PowerShell 7 with `pwsh.exe` on PATH, Git, curl.exe, tar.exe, and the normal VP toolchain. Run `tools/build_release.ps1 -IncludeTests` for the full application. Config-only builds retain the editor controls and skip provider compilation.

On the first build, `Prepare-Release.ps1` obtains FilmFI v0.9.6, the pinned CUDA command-line tools, CPython and TensorRT for RTX components. It checks package hashes, compiles the V5 provider with MSVC 14.44.35207, then stages the private files under `x64/Release/filmfi`. Native targets are SM 75, 80, 86, 89 and 120 with compute 86 PTX. This describes the compilation targets, not hardware qualification. An NVIDIA GPU is required for interpolation, not for compiling the package.

For an offline build, set `VP_FILMFI_SOURCE` to a clean FilmFI checkout at the commit above and `VP_FILMFI_DOWNLOADS` to a mirror containing `FilmFI-0.9.6.zip`, the three archives named by `Prepare-PythonEngine.ps1` under `sdk/`, and the CUDA manifest and its five archives under `sdk/cuda-archives/`. These values apply only at build time. The cached provider in `artifacts/filmfi` is reused across identical inputs after hash checks. Keep SDKs, source mirrors and generated engines out of the distribution.

The full installer and portable ZIP include the managed files in `packaging/release-manifest.json`. Validate with `tools/test_filmfi_package_contract.ps1` and `tools/test_filmfi_package.ps1 -ZipPath <archive>`. To exercise the provider separately on an idle test system, use a dedicated test directory and these commands.

```powershell
$build = 'G:\codex-vp-builds\filmfi-local'
$upstream = 'G:\codex\tools\FilmFI-0.9.6'
git clone --depth 1 --branch v0.9.6 https://github.com/FoLLgoTT/FilmFI.git $upstream
New-Item -ItemType Directory -Force -Path $build
gh release download v0.9.6 --repo FoLLgoTT/FilmFI --pattern FilmFI-0.9.6.zip --dir $build
.\tools\filmfi\Prepare-Cuda.ps1 -BuildRoot $build
.\tools\filmfi\Build-Provider.ps1 -BuildRoot $build -FilmFiSource $upstream -Smoke
.\tools\filmfi\Test-Temporal.ps1 -BuildRoot $build
```

The provider test checks a known 4K pan at two strengths and a cut to black. The offscreen temporal test exercises VP's source-rate cache, 24 to 60 timing, caption boundaries, generation reset and HDR peak dispatches at 23.976 to 59.94. It does not include physical HDMI capture, the full player, DXGI scanout or audio. The generated engines belong to the tested GPU/runtime combination.

## Shader cache coverage

The player prepares representative programs before admitting HDMI capture. On
progressive BT.2020 PQ input with peak detection and an SDR destination, the
direct and FilmFI paths exercise both container and P3 mastering primaries,
with and without tone mapping. The input container, target gamut and live HDR
settings are unchanged. FilmFI uses the FP16 processing pass and separate
presentation pass. Overlapping FilmFI cases run on one synthetic renderer
for this input and output combination. The existing Smooth Motion worker plan
remains independent. Explicit VP_SM_WARM_WORKERS values 1, 2 and 4 still
exercise the four private FilmFI jobs for comparisons. VP_SM_COLD_CONTROL=1
bypasses the additional cases.

The dimension uniforms are already dynamic. The remaining expensive changes can
include a mastering-space matrix in the peak compute pass, a 3D gamut lookup in
the pixel shader, or a fade that drops the tone curve while retaining gamut
mapping. A fresh all-black draw can miss that last path. The extra startup cases
use synthetic scene metadata with a matching black level to reach it reliably.
All additional work uses synthetic textures and a private renderer. A new
profile, driver, hook, input format or shader can still incur a first use cost.

The cache grows on demand up to 4 GiB of objects, with a 512 MiB limit per
object and room for headers and padding up to 5 GiB on disk. Initialization
and shutdown stream the cache using API 388. No serialization runs during a
draw. These are retention limits, with no up-front reservation. Initialization
also keeps an immutable copy of the populated cache for simultaneous readers.
API 388 temporarily removes primary entries during use. Another device can
borrow those bytes without allocating or waiting for the first device. The
snapshot can approximately double actual cache memory. Concurrent first use
of a key absent at startup can still compile on both devices.

### Reproduce the comparison

Use PowerShell 7 on a hardware D3D11 system and a fresh build directory. The
shader check needs the pinned compiler and API 388 runtime. It runs without
the optional interpolation provider. Omit `-ShaderCache` for an empty cache.

```powershell
$build = 'G:\codex-vp-builds\shader-check'
New-Item -ItemType Directory -Path $build
.\tools\filmfi\Test-Temporal.ps1 -BuildRoot $build -ShadersOnly
```

The test uses the same initial cache for each side and a separate processing
renderer after warmup. It changes mastering metadata at a fixed upscaled crop,
then exercises a full-raster fade through consecutive draws. It compares output
hashes for RGB10 and processed FP16, counts actual translations, and repeats
startup with the populated cache. The reference is the single-renderer plan
before private workers were added. The suite also checks that all four private
FilmFI variants can run after the new plan without additional translations.
A forced overlap holds every primary entry across a fresh replay. The empty
cache test covers loss of mastering tags and seeds the test process's random
blue-noise generator for reproducible output. Draw and GPU drain times exclude
readback.
This measures shader coverage. It does not measure HDMI capture, interpolation,
queue progression, DXGI presentation or audio sync.

### Reuse compatible trial caches

Use trusted, stopped installations from the same machine. The merger loads only
the checkout's API 388 library. It checks the nine runtime DLLs, verifies each
input by round trip, rejects conflicting keys, and verifies the union before
writing a new directory. The manifest records every source and output hash.
No installed configuration, executable or cache is replaced.

```powershell
$seed = Join-Path $build 'seed'
python -I tools\merge_vp_shader_caches.py --output $seed G:\codex\testing\TrialA G:\codex\testing\TrialB
.\tools\filmfi\Test-Temporal.ps1 -BuildRoot $build -ShadersOnly -ShaderCache "$seed\VideoProcessorShaderCache.bin" -PrepareSeed
```

The optional -PrepareSeed step adds the tested 4K P210 programs to a copy
of that seed in a new prepared-* directory under the build root. It reloads
the file and requires both plans to run again without translation. Keep
the input manifest, resulting seed and its runtime manifest together. Check the receiver's runtime hashes and
cache-clear request before using a seed in an isolated test package. A seed is
local to the tested environment and does not belong in a release archive.

### Diagnose live misses

`VP draw cache miss` reports the incoming source, generation, render path,
geometry-change flag, total object misses, first four keys and invocation
duration. This event counts misses after the startup snapshot lookup.
The snapshot and retirement messages include the number of objects recovered
from that copy. The callback does no logging or allocation. A miss can be
a LUT. A cache store can be a hit reinserted after use. Neither counter by
itself measures compiler time. Use `VP_SM_SHADER_TRACE=1` for translation timing
on eligible film-to-60 mixing draws. Correlate the source with FilmFI's
selected and processed IDs, submit gaps and queue recovery. Exclude the first
five seconds after startup or HDMI resync from settled playback reports.

See [Shader compilation and HDR input review](../../docs/SHADER_COMPILATION_REVIEW.md)
for the incident evidence, cache behavior and DeckLink diagnostic fields.

## Changing scaler sizes

Run `Test-Scaler.ps1` from PowerShell 7.4 or later on Windows x64 with
MSVC 14.44.35207. The reference directory must contain all nine DLLs
from `3rdparty/libplacebo-beta/bin` at `a3e9807`. The candidate defaults
to the checkout's bundled DLLs. The script checks the dependencies,
creates a fresh subdirectory of an existing build root, and records the
hashes and per-draw logs there. For example, from the repository root

```powershell
$root = 'G:\codex-vp-builds\scaler-reference'
New-Item -ItemType Directory -Path $root
git archive -o "$root\baseline.zip" a3e9807 3rdparty/libplacebo-beta/bin
Expand-Archive -LiteralPath "$root\baseline.zip" -DestinationPath $root
.\tools\filmfi\Test-Scaler.ps1 -BuildRoot $root `
    -ReferenceBin "$root\3rdparty\libplacebo-beta\bin" -Uhd
```

The default is D3D11 WARP. Omit `-Uhd` for only the smaller cases.
Use `-Hardware` to exercise a physical adapter. Run both modes with VP
closed on an idle machine. CPU load can affect live capture even with WARP.

Each process uses in-memory caches and a synthetic RGB10 source.
`cold` starts empty, `repeat` keeps the renderer and `reload` creates
another renderer over the same cache. The comparison checks every
output hash, repeatability when returning to a previous size, static
program keys, and dynamic pass counts. A translation counts one GLSL
stage. Its downstream DXBC compile is logged separately. Cache hits
count program loads. Readback and hashing are outside the draw timer.
This tool does not exercise HDMI, the FilmFI provider or presentation.
