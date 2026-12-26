# FilmFI for VP Renderer (experimental)

This trial targets Windows x64, an RTX 3080 (sm_86), D3D11 and API 388. VP loads the optional provider from `filmfi\VpFilmFi.dll` beside the player. The ordinary VP build has no CUDA, Python or TensorRT dependency. The integration uses the [FilmFI v0.9.6 source](https://github.com/FoLLgoTT/FilmFI/tree/9fb8556ab66f8b7520217175a7447c7361b8c300) and [matching model and runtime package](https://github.com/FoLLgoTT/FilmFI/releases/tag/v0.9.6). Leave DirectShow filters and registration unchanged.

## Trying it

In Config, open **VP Renderer → FilmFI** and select a Motion profile. Enable FilmFI and choose a refresh rate. Strength defaults to 60% and accepts 5–100% in steps of five. The saved Smooth Motion mode and mixer remain independent.

- **Best match** is the default. For progressive film inputs VP prefers 59.94 Hz for 23.976 or 29.97 fps, 60 Hz for 24 or 30 fps, and 50 Hz for 25 fps. It can choose another compatible advertised rate such as 48 Hz, then falls back to ordinary rate matching.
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

Use filmfi_refresh_rate with best, 59.94 or 60. VP schedules interpolation against the measured output rate after mode selection. Press **Ctrl+I** to see the FilmFI cadence label. Check `VP FilmFI` in `logs\vp.log`. The counters are cumulative. A rising `generated` count confirms interpolation. `original` counts exact source ticks. `fallback` counts fractional ticks drawn from the scheduled source, including cuts, protected cues, preparation and missed work. `active=1` alone only establishes an eligible cadence. Measure live source progression, actual present gaps and audio sync separately. Exclude the first five seconds following a start or HDMI resync from settled comparisons.

For an eligible FilmFI signal, VP starts with the HDMI mode rate until the capture estimator publishes a measured rate. The first measurement usually arrives five seconds after resync. VP keeps the display grid when that update is within the existing rate tolerance.

The five-second reports separate display scheduling from GPU work.

- **VP FilmFI fallback totals** breaks down the cumulative fractional outputs that used the selected original. Each tick has one reason. `unavailable` covers startup and an unavailable provider. Geometry, protected cues and continuity are pair guards. A missing job means no matching processed pair was available, which can also happen immediately after a guard. Pending means a matching job was still running. Policy means FilmFI chose the original, including on cuts. Phase and strength changes reject mismatched results. Fresh and recycled surface counts measure processed texture storage, independent of HDR peak passes.
- **VP FilmFI window** gives worker job count and independent fence, processing and total peaks in microseconds. Draw times are milliseconds for the single slowest FilmFI draw in that interval. The selected ID is the scheduled floor. The processed ID is the new source rendered during that draw, or zero on cache hits. Times cover current-source processing, worker startup and source preparation, GPU job submission, and the final image draw. They exclude swap and scanout.
- Enable VP_SM_SHADER_TRACE=1 for a diagnostic run to correlate a long 24 to 60 Hz draw with shader activity. A worker peak alone cannot establish a presentation stall.

## Processing and limits

- VP retains ownership of HDMI timing, crop, composition, HDR and presentation. FilmFI schedules its own display ticks and uses two source frames of history (about 83 ms at 24 fps). There is no additional source queue.
- ProcessSource caches full-range FP16 RGB after VP scaling, tone mapping and LUT processing. Changing the processing contract can invalidate the cache. Final output conversion, dithering and OSD stay on the display clock.
- One worker uses the pinned FilmFI IFRNet-L encoder and flow models, pair statistics, cut and shot policy, camera fit and flow derivation. The 0.1875 network setting gives 720×405 padded to 720×416 for UHD. VP-specific CUDA kernels sample the RGB inputs and warp RGB at full output resolution. This avoids a 4:2:0 round trip. The experiment omits adaptive resolution, DirectShow clock correction and cut extrapolation.
- D3D11 signals a fence after copying the two processed pictures. CUDA waits only on the worker. A single in-flight pair produces up to three phases. The render thread accepts only matching processed signatures, strength and timing. The two shared surface sets use about 633 MiB at UHD, in addition to network and VP resources. The first model load or engine build can take several seconds.
- Cuts, flow vetoes, fast-scene vetoes, changed geometry, missing runtime and late results keep VP on its scheduled source. Reconstruction uses originals around known text or missing cue evidence. This can switch motion character while subtitles are visible. Classic and Off can still expose burned-in text or UI to interpolation. Inspect these cases during live trials.
- A local test build should retain its own configuration, state, shader cache, engine cache and logs. Use trusted private model and cache folders. Keep the accompanying license files with the local runtime. The provider and third-party payload are outside the standard installer and portable release.

## Building and checking

Build VP using `tools/build_release.ps1 -IncludeTests`. For a fresh private build root, run the following from the VP worktree with PowerShell 7. The preparation scripts unpack verified dependencies locally. The optional provider uses the same v143 14.44.35207 host toolset. NVIDIA's official TensorRT-RTX Python binding is embedded in the private runtime. It passes GPU pointers and a CUDA stream to the engines. A matching 1.8.2.18 C++ SDK can alternatively be supplied to Build-Provider with `-TensorRtRoot` in a separate build root.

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

The provider test checks a known 4K pan at two strengths and a cut to black. The offscreen temporal test exercises VP's source-rate cache, 24 to 60 timing, caption boundaries, generation reset and HDR peak dispatches at 23.976 to 59.94. It does not include physical HDMI capture, the full player, DXGI scanout or audio. Stage the verified `$build\filmfi` folder beside the player in the isolated test directory. The generated engines belong to the tested GPU/runtime combination.
