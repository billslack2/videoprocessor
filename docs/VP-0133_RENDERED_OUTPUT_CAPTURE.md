# VP-0133 rendered-output capture

This diagnostic captures VP Renderer's own final render target. It is taken
after libplacebo finishes rendering and immediately before that backbuffer is
submitted to DXGI. It is therefore more useful than a desktop screenshot for
comparing VP's generated pixel values with another renderer.

## Capture a comparison

1. Use a static SDR near-black or grayscale pattern and confirm the VP OSD
   reports SDR input. HDR/PQ input invokes tone mapping and is a separate test.
2. Let playback and the output mode settle.
3. Press `Ctrl+Alt+S`. The shortcut is editable on the Shortcuts page as
   **Capture rendered output**; an explicitly empty value disables it.
4. Wait for `Rendered-output capture complete` in the VP log.
5. Collect the matching `.png` and `.json` files from the `screenshots` folder
   beside `VideoProcessor.exe`.

The PNG is 16-bit RGBA. For an R10 swapchain, each original 10-bit channel code
`c` is stored as `(c << 6) | (c >> 4)`. The exact original code is recovered by
shifting the 16-bit PNG sample right by six. No display ICC transform, desktop
capture, or JPEG encoding is applied.

The sidecar's `raw_r10_sha256` hashes the tightly packed authoritative R10
pixels before PNG expansion. It is the preferred identity check when two
captures are expected to contain exactly the same output codes.

## Live playback and verification

One request can be outstanding. The renderer queues a GPU copy before Present
and tests for completion after subsequent submissions without waiting or flushing.
A worker copies the mapped rows, calculates statistics and hashes, and writes
the files. The render thread owns all D3D calls, including the nonblocking map
and eventual unmap. It can reject a busy request, cancel on renderer retirement
or abandon a GPU copy still pending after two seconds of polling. Count only a
successful `capture complete` record with a matching PNG and JSON as a saved
capture. Detailed output diagnostics use a separate bounded readback.

`source_sequence` and source metadata describe the incoming packet.
`selected_sequence` identifies the selected temporal source. Multiple output
frames can share that source. `intended_submission` is the next renderer serial
before Present, and `before_copy_qpc` is a CPU timestamp before the GPU copy.
Neither establishes successful display. Capture precedes the optional frame
stamp. Match against actual presentation events and inspect adjacent frames.

`issue_ms` includes metadata setup and GPU enqueue. `poll_peak_ms` is the
largest readiness, map or unmap probe cost. `ready_ms` includes the wait
across frames until the map succeeds. `row_copy_ms` is worker time.
`total_ms` ends when the renderer notices worker completion. Verify actual
display intervals and source progression independently of these measures.
Use passive counters during playback comparisons. A screenshot still requires
GPU bandwidth, memory and CPU.

Run `tools/filmfi/Test-Temporal.ps1 -BuildRoot <existing-directory> -ReadbackOnly`
on an idle D3D11 system to test odd row pitches, source reuse, a blocked writer,
duplicate requests, retirement and retry without a live swapchain.

## What to send with a report

- The VP PNG and its JSON sidecar.
- The full VP log from the same run. Enable **Capture detailed output
  diagnostics** for the most useful DXGI and near-black records.
- The comparison renderer's lossless screenshot, if it provides one.
- The exact test pattern, VP renderer profile, projector range/gamma setting,
  and whether Windows HDR/Advanced Color was enabled.

The JSON records source levels/transfer/primaries, renderer ingress, requested
output values, accepted DXGI declaration, pixel-transfer override, presenter
owner, target/black nits, tone/gamut mapping, and code-value statistics.
It also records the SDR gamma-adjustment decision: configured and declared
source transfer, effective source transfer, accepted target transfer, action,
and reason. `OFF` suppresses only SDR transfer-curve conversion; matrix/range,
primaries, scaling, LUTs, shaders, dithering, quantization, and display response
may still alter the result.

## Interpretation limits

Matching VP and madVR files strongly suggests both renderers generated matching
pixels. It does not prove that the GPU driver, HDMI link, projector range, or
projector gamma interpreted those pixels identically. A fixed-exposure camera
or calibration meter is still required for the physical display chain.

Conversely, different screenshots localize the issue before the display. Pay
particular attention to source levels, actual output range, and the near-black
code buckets in the JSON/log.

VP currently has exact output-policy mappings for Auto/sRGB, pure 2.2 under the
explicit guarded experiments, and Limited/pure 2.4. Values such as 1.8, 2.0,
2.6, and 2.8 have no matching implemented DXGI output contract. The log now
states when one of those selections is unsupported and which fallback is used;
do not treat changing such a value as proof that the rendered transfer changed.
## Dolby Vision test captures

For a validated HDMI DV tunnel, the sidecar also records:

- `source_representation`, `source_sample_depth`, `source_color_depth` and
  `source_bit_shift`: the libplacebo input contract, normally Dolby Vision with
  12-bit codes shifted four bits in 16-bit samples.
- `dolby_vision.active`, `composition`, `fel_status`: active DV decoding,
  composition in the source player, and an explicitly unknown FEL status.
- `source_range_origin`, `l1_present`, source minimum/maximum nits and scene
  peak/average PQ values inside `dolby_vision`: the metadata supplied for the
  captured frame. These DV-specific values are meaningful when `active` is true;
  `l1_present` distinguishes absent L1 from a supplied all-zero black scene.

The PNG remains final R10 output. It does not prove 12-bit ingress preservation
or upstream FEL reconstruction. Use the independent software transport tests
and [UHD qualification protocol](VP_DV_UHD_QUALIFICATION.md) for those claims.
