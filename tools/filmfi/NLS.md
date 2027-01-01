# VP nonlinear stretch shader generation

Run `Precompile-NLS.ps1` from the repository root on the x64 Windows build machine, with VP stopped. The tool compiles the production `NlsPipelinePreparation::Request` worker with the Release toolchain. Each request owns a private offscreen Direct3D device. No capture, swapchain, configuration, user shader directory or active shader cache is needed.

## Rebuild and verify

The following PowerShell commands assume `$movie` contains the path to the synthetic `programs.bin` from `Build-ShaderPrograms.ps1`. Include any additional synthetic program sets in the packing command so they remain in the release.

```powershell
$nls = 'G:\codex-vp-builds\shader-programs\nls'
.\tools\filmfi\Precompile-NLS.ps1 -BuildRoot $nls -BuildOnly
.\tools\filmfi\Precompile-NLS.ps1 -BuildRoot $nls -NoBuild -Extended
python tools\filmfi\pack_programs.py $movie "$nls\NlsPrecompile.bin"
python tools\filmfi\pack_programs.py --check
.\tools\filmfi\Precompile-NLS.ps1 -BuildRoot $nls -NoBuild -Extended -Verify -Seed shaders\precompiled\api388-v1\Programs.bin
```

`-BuildOnly` checks the private runtime hashes and expands all stock GLSL templates without creating a GPU device. Generation reloads its temporary output, then runs the same matrix with the other warp axis and another stretch ratio. The tool publishes `NlsPrecompile.bin` only when the warm run has observed programs and every requested program was present in the original seed. This file can include intermediate LUTs. Ship only the filtered program bundle produced by `pack_programs.py`. Run `-Verify` against the final bundle to check for program misses independently of LUT generation.

The default uses the adapter's native feature level. To exercise another supported Direct3D level, add `-FeatureLevel 11_0`, `11_1`, `12_0` or `12_1`. Use a separate build directory per generated set and pass all sets to the packer. Verification errors if the adapter cannot create that device or any requested program is absent. A successful test on one adapter says nothing about timing on another. Driver creation and compilation for uncovered graphs can still occur locally.

## What the matrix covers

Each scaling preset exercises 36 cases using 4K synthetic input and a 10-bit scope output.

- Standard, Protected and Plus use the shipped GLSL templates and stock fixed parameters from `VideoProcessor.cfg`. Protected and Vertical share source. Their warp axis and stretch ratio are dynamic.
- P210, P010 and the full-raster FP16 RGB source produced by Reconstruction each exercise PQ and SDR input.
- Direct output and the FP16 processing path used by temporal rendering are both exercised. The FP16 Reconstruction case includes a separate subtitle overlay.
- Movie is the default scaling preset. `-Extended` adds TV for 72 total cases. Counts refer to configurations, and shared programs are deduplicated.

If stock profile constants or normalization change, update `expand` in `NlsPrecompile.cpp` alongside the bundled rules and rebuild. Custom parameters, alternate sources and input or display graphs outside this matrix keep the normal renderer preparation path.

## madVR

The published interface in `MadVRExternalPixelShaders.h` accepts HLSL text and a profile through `AddPixelShader`. It has no bytecode input. VP's `MadVRShaderLoader.cpp` already caches successful local preflights per source fingerprint and profile, canonicalizing continuous geometry with `NormalizeMadVRNlsRuntimeParametersForPreflight`. Installation still passes the actual crop, warp and safe-fit constants to madVR in source form. Shipping D3D9 bytecode cannot remove that renderer's compilation. The VP program bundle leaves this path unchanged.
