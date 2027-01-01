Fork: https://github.com/billslack2/libplacebo
Branch: codex/vp-master-beta
Base commit: a89f8241bfd6c5f5affaa9c3ce39fa2b1767b8c7
Upstream: a83aaeb4e60fdd7ed01619885f4f42bb0ef34eaa (API 387)
API: 388; fix version: 0; PE architecture: x86-64
The complete source ZIP includes the pinned submodules, the translated
subtitle ROI copy from the base commit and the following patches in order.
  1. early-peak.patch
  2. split-readback.patch
  3. mix-peak-v1.patch
  4. dynamic-ortho-taps.patch
Build directly from the ZIP. Do not apply the patches again.

Each delta below applies to the preceding archive. Preserve CRLF on
source lines when applying either patch. Build the current ZIP as is.

Input ZIP for mix-peak-v1.patch SHA256: 5c67e880386aa4aeecaac44c43a5698622e94e14bc7533e311e0af59a1316b07
mix-peak-v1.patch SHA256: 4b54fbadbb1f727d97442a678094d0b5fdcb7dceab0f8a691b433e82349f0d67
Input ZIP for dynamic-ortho-taps.patch SHA256: 74b24af1636790843738f47abc04ef094b2cebed30a476d822731708b9a297f9
dynamic-ortho-taps.patch SHA256: 344af021b25ff6117b85836981f7d7851305ecea7fb113deb55db66aa5692e81
Runtime pl_version(): v7.388.0
DLL: libplacebo-388.dll
DLL SHA256: 582fd35b5934680b0713c98b84b68a4f982f3320251ea59768a7fc6a20bc80ec
Source archive: libplacebo-7.388.0-vp-source.zip
Source archive SHA256: 123937c3a889437d87988bb0877e5bab17765b7f94e4ad25d177712f2768d691
Build: MSYS2 mingw64 GCC 16.1.0, Meson 1.11.2, Ninja 1.13.2, x64 Release -O3.
D3D11, shaderc, lcms2 and libdovi enabled; Vulkan/OpenGL and glslang disabled.
Dependencies: shaderc 2026.2.1; SPIRV-Cross 0.68.0; lcms2 2.19; libdovi 3.4.0.

Run these commands in an MSYS2 MINGW64 shell at the extracted source root.
  meson setup build --buildtype=release --default-library=shared --wrap-mode=nodownload \
    -Dd3d11=enabled -Dshaderc=enabled -Dglslang=disabled -Dlcms=enabled \
    -Ddovi=enabled -Dlibdovi=enabled -Dtests=true -Ddemos=false \
    -Dvulkan=disabled -Dopengl=disabled
  meson compile -C build
  meson test -C build --print-errorlogs

The normal VP build copies bin/libplacebo-388.dll with its dependencies.
The hash above identifies the supplied DLL. PE link timestamps can change
the hash on a local rebuild.

Dynamic orthogonal scaling now passes the sample offset and reciprocal
table spacing in one uniform. A new tap count still updates the weights
and loop bound. Static constants retain the original shader expressions.
The patch changes only src/shaders/sampling.c. It retains all 545 exports,
their ordinals and the 12 imported DLL names of the mix-peak-v1 build.
The public headers, import library and packaged dependencies are unchanged.

All 14 non-GPU suites passed for this build. The native D3D11 suite also
passed with a temporary test driver restricted to the Microsoft Basic
Render Driver. The separate tools/filmfi/Test-Scaler.ps1 comparison on
WARP matched 948 output images and all four static cache key sets against
the preceding DLL (SHA256 9759f7795d95b3374d5d7419d9ba3bc81ab293c9e009cdd239370a591168b161).
The preceding DLL had also passed on an RTX 3080. Hardware and live HDMI
qualification of this scaler change remain outstanding.

D3D11 now submits the single-use peak histogram copy at the first successful
detector dispatch. Scaling and contrast recovery can overlap readback. Mapping
still uses this frame's histogram and can wait for its completion. Delayed mode,
compatibility buffers and the public API are unchanged.
The private pl_vp_peak_{prepare,finish,times}_v1 exports are resolved by
name only. The public ABI, headers and import library are unchanged.
A single per-renderer preparation may run the same direct HDR pass to
the tone mapping boundary. The owner guarantees immutable queued pixels
and changes the ticket on source or processing epoch changes. A mismatch,
normal draw, flush, reset or shutdown discards pending work. The commit
uses the actual target and overlays. No previous-frame detector fallback.

Smooth Motion can prepare the first uncached contributor to a frame mix
before the draw via three private exports resolved by name.
  pl_vp_mix_peak_prepare_v1
  pl_vp_mix_peak_cancel_v1
  pl_vp_mix_peak_stats_v1
The renderer serializes calls, keeps source pixels and metadata immutable
and cancels pending work before releasing resources. A changed signature,
source, target description or render parameters invalidates the prepared
pass. A cache hit or unavailable preparation uses the ordinary draw path.
The mix-peak-v1 change retained the 542 earlier exports and imported DLLs.
No public headers or import libraries changed.

All eight transitive runtime DLLs remain byte-identical to stable.
Pinned submodules:
74d8a6cb930c68ef617b202c3ff3c59d919e086b 3rdparty/Vulkan-Headers (v1.4.345)
 97b54ca9e75f5303507699d27c6b4f4efe4641a1 3rdparty/fast_float (v6.1.0-275-g97b54ca)
 73db193f853e2ee079bf3ca8a64aa2eaf6459043 3rdparty/glad (v0.1.11a-302-g73db193)
 15206881c006c79667fe5154fe80c01c65410679 3rdparty/jinja (3.1.6)
 297fc8e356e6836a62087949245d09a28e9f1b13 3rdparty/markupsafe (3.0.3)
 242f35efa067a46c595645eeda7b1771ea1f83b1 demos/3rdparty/nuklear (4.12.8)

Upstream refresh: 2026-10-29. Includes gamut LUT range clamping (ed5d8d70)
and neutral chroma code correction (4828f628). VP gamut overflow correction
remains experimental and defaults Off; it is preserved after the upstream stage.
Stable 7.360.1 remains unchanged. API 388 headers/import library and DLL must
be consumed together; do not rename this DLL to libplacebo-377.dll.
The historical translated ROI patch is retained as provenance and is already
committed in this source; do not apply it again. Full source includes submodules.
Library tests are not live player/HDMI or perceptual gamut qualification.
