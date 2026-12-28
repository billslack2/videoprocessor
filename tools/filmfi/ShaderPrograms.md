# Building and checking the offline D3D11 programs

Run from the repository root in PowerShell 7.4+ on x64 Windows with MSVC
14.44.35207 and matching MFC. Stop VP before running the GPU workload.
Use fresh, dedicated local build folders. The generator stages the checkout's
API 388 DLLs, verifies each copy and runs the actual preparation code against
synthetic frames. It does not open HDMI, a swapchain or the FilmFI provider.

```powershell
$work = 'G:\codex-vp-builds\shader-preparation'
$build = Join-Path $work 'programs'
$tool = '.\tools\filmfi\Build-ShaderPrograms.ps1'
& $tool -BuildRoot $build -Mode Extended
```

| Mode | Synthetic cases |
| --- | --- |
| `Core` (default) | 4K limited P210 PQ to RGB10, Movie, FilmFI. The subtitle worker prepares normalization, both selectable backgrounds, blur on/off, composition, cleanup, glyph layers and presentation with and without the overlay. The reference run exercises 16 distinct D3D11 programs. |
| `Movie` | Core plus Movie and TV, SDR and PQ, FilmFI and direct processing, HDR metadata changes, dim scenes, geometry transitions and direct subtitle preparation. |
| `Extended` | Movie plus linear Smooth Motion, synthetic overlays, TV SDR BWDIF and bob subtitle preparation, full-range P210 and limited/full P010 inputs for both profiles with direct and FilmFI draws. Normalized RGB presentation also covers fit, full raster, full to scope, vertical upscaling and downscaling. |

For a quick rehearsal, use `-Mode Core -Verify -Seed <trusted Programs.bin>`.
A cold Core run still compiles the expensive Reconstruction shaders.
`-BuildOnly` stages the tool without using a GPU. `-NoBuild` reuses that
executable and rechecks the private DLLs. Rebuild after any source changes.

Each completed case that adds entries checkpoints the raw cache in
`$build\programs.bin`. Resume after interruption using the last checkpoint.
The tool repeats earlier cases as hits and fills in any missing programs.

```powershell
$raw = Join-Path $build 'programs.bin'
& $tool -BuildRoot $build -Mode Extended -Seed $raw -NoBuild
```

For additional D3D feature levels use a separate directory for each run
with `-FeatureLevel 11_0`, `11_1`, `12_0` or `12_1`. The default is the
adapter's native level. `-Warp` requests the Windows software adapter and
can be slow. Different levels, compiler versions and shader sources can
require distinct cache keys. Keep a record of the adapter, compiler, source
revision and successful cases for every input to a package.

## Installation and compatibility

Both renderer variants use the same immutable
**vprenderer-beta/precompiled/api388-v1/Programs.bin**. The packer emits the
compiled identity and companion JSON together. Keep the versioned directory
separate from the user cache. Both the release manifest and the MSBuild
staging target must follow any directory version change.

VP checks the actual loaded libplacebo, shaderc and SPIRV-Cross DLLs,
payload length, SHA-256 and program count before attaching to the GPU. A bad
or missing bundle leaves the writable cache untouched. The renderer removes
only overlapping local keys from the in-memory cache before startup.
The first matching request goes to the immutable snapshot. API 388 can
reinsert used records into the writable cache, and concurrent checkouts
can still use the snapshot. Clearing the user cache keeps the shipped
programs available. The diagnostic cache-disable setting bypasses both.

The bundle stores D3D11 bytecode. Matching depends on the original shader,
compiler signatures, D3D compiler version and feature level. VP never
rewrites keys to force a match. The GPU driver still creates device objects.
Custom hooks, new settings, compiler changes and other graphs may compile
locally. VP does no bundle file access during frame submission.

## Release bundle verification

Only use trusted, synthetic cache files as input. The intermediate
`programs.bin` may contain generated lookup tables. The packer filters
out non-program records, checks the 16 reference keys and writes a sorted
bundle and its matching source identity. Pass all desired synthetic inputs
in the same invocation, including the separate NLS generator output.
Packing replaces the previous bundle and identity.

```powershell
$nlsBuild = Join-Path $work 'nls'
.\tools\filmfi\Precompile-NLS.ps1 -BuildRoot $nlsBuild -Extended
$nls = Join-Path $nlsBuild 'NlsPrecompile.bin'
python -I tools\filmfi\pack_programs.py $raw $nls
if ($LASTEXITCODE) { throw "Bundle packing failed" }
python -I tools\filmfi\pack_programs.py --check
if ($LASTEXITCODE) { throw "Bundle identity mismatch" }
$bundle = '.\shaders\precompiled\api388-v1\Programs.bin'
& $tool -BuildRoot $build -Mode Extended -VerifyBundle
.\tools\filmfi\Precompile-NLS.ps1 -BuildRoot $nlsBuild -Extended -Verify -Seed $bundle -NoBuild
```

For the full release, pass the eight generated inputs from all four levels
to the packer in one invocation. Run the two verification commands for each
level with its matching FeatureLevel argument. Rebuild the verification
tool after packing. The VerifyBundle switch exercises the production loader
with an empty writable cache and reports immutable lookups.

Check the packer exit status before testing or rebuilding VP. Repeat device
verification for each included feature level and selected mode. Verification
runs in a fresh process, reads the filtered bundle and leaves it untouched.
The renderer may compile a missing pass in memory before verification fails.

- `programs` counts distinct keys per case. `hits` and `misses` count program
  creations, including repeated creations on private renderers. Every key
  used in verification must be present in the original seed.
- `missed_stages` counts two stages for a missing raster pass and one for
  compute. `logged_translations` covers only the primary device. The private
  worker devices have no logger, so their pass hits and misses come from
  shared API 388 cache callbacks.
- `objects_added` can increase even on a clean verification because the
  renderer can regenerate non-program resources such as dither tables.
- `elapsed_ms` includes the case's device, rendering and GPU drain costs,
  excluding checkpoint writes. A bytecode hit can still incur driver work.
  These runs measure program coverage. Live capture and scanout need
  separate timing checks.
