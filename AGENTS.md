# VideoProcessor repository guidance

## Source and GitHub

- There is no authoritative local source checkout. Preserve existing checkouts
  and worktrees; do not use their branch or HEAD as the integration baseline.
- At the start of source work, query `billslack2/videoprocessor` on GitHub,
  discover and fetch the latest beta integration branch, and start at its current
  remote tip in a clean worktree under `E:\codex\videoprocessor`. Use
  `E:\codex\story-tracker` for tracker worktrees. Do not create new worktrees
  on C: or inside an existing checkout. Use a different base only when requested.
- `billslack2/videoprocessor` is the only GitHub repository of record. This is
  a permanent independent fork; never create, retarget, or merge pull requests
  against `enchywastaken/videoprocessor`.
- Before branching, creating a PR, or merging, discover the current GitHub
  default branch with:
  `gh repo view billslack2/videoprocessor --json defaultBranchRef --jq .defaultBranchRef.name`
  Verify it against the discovered current beta; do not substitute `main` or a
  stale local branch for the beta integration baseline.
- Verify the active checkout, branch, remote, and worktree status before Git
  writes. Feature branches start from the current remote beta tip.

## Aspect transition priorities

Subtitle/caption handling must never override accepted native movie framing,
expand the movie source crop, disable configured fill, or shrink/zoom the
picture to fit captions. Confirmed caption/UI fallback, protected fit and
post-fill hold are not exceptions. Preserve Classic's valid same-size shift
and Reconstruction composition. If layout fails, continue current-source
video with native framing and log it; never hold/replay video for captions.
Regress final source crop, fill and destination, not just reported native AR.

The established native aspect uses the existing 5% minimum-change admission
against the accepted reference, including outward/full-raster candidates and
publication shortcuts. Raw/provisional sampling and old unconfirmed envelopes
must not create a second aspect authority downstream. Full-raster presentation
authority must follow accepted native publication, not raw evidence or mere
eligibility. Preserve same-size Classic translation and current-source video
progression. Test detector decisions through final crop, configured fill and
destination, including missing analysis and profile/format resets.

On a distinct cut with independently proven, materially changed active-picture
boundaries, prioritize correct framing on the first eligible source frame.
Keep gradual-motion protection for ongoing ramps. Regress abrupt return to
scope with captions alongside Mandalorian gradual expansion and Eternals
hard-cut expansion. Verify the submitted crop and caption preservation.

## Subtitle reconstruction geometry

- The accepted native movie rectangle is the sole picture domain for subtitle
  background reconstruction, including all four donor sampling limits. Subtitle
  measurements, held caption envelopes and raw bar observations cannot replace it.
- Keep placement viewport, glyph/backing ownership and background donor geometry
  distinct. A changing cleanup mask must not shrink/revert the donor geometry for
  an unchanged accepted cue. Donor state contains coordinates, never old movie pixels.
- Missing accepted geometry disables optional reconstruction and preserves current
  source video progression. Never invent movie bounds from subtitle detection.
- Regress fixed accepted AR with fluctuating subtitle planes/cleanup; asymmetric
  horizontal crops; accepted AR/context/cue changes; missing authority and current
  source fallback. Check shader sampling, not only the displayed AR statistic.

- Estimated source-backing coverage uses current measured margins, then recent
  compatible measured padding, then glyph-relative defaults. Add the padding
  allowance once and cap every margin at one glyph height. Defaults/inference
  never train measured history or gain glyph, AR or movie-framing authority.
- Missing backing edges alone do not shrink a verified same-cue envelope.
  Keep current bounded pixel checks, context/style/position resets and advancing
  video. Estimated backing geometry never supplies old movie pixels.

## Stories

- Stories are tracked in `C:\Users\bslac\vp\story-tracker\stories`.
- Manage story-state changes from that tracker on `main`, not from this source
  checkout. Synchronize with `origin/main` before editing and commit/push each
  completed state change so the tracker remains authoritative.

## Local x64 Release builds

- The official MWCapture SDK headers are installed at
  `E:\codex\tools\MagewellCaptureSDK-3.3.1.1596\SDKv3`. For builds from
  isolated worktrees, pass `/p:MagewellSdkRoot=E:\codex\tools\MagewellCaptureSDK-3.3.1.1596\SDKv3`
  to MSBuild; the worktree-relative `3rdparty\magewell\SDKv3` path is not
  populated on this workstation. Confirm
  `Include\LibMWCapture\MWCapture.h` exists there before treating a build
  failure as a missing SDK. Keep the SDK outside source worktrees.
- Use `pwsh -NoProfile -File tools/build_release.ps1` from the source root.
  Every source-built project uses v143 / MSVC **14.44.35207**, including the
  player, static libraries, the current API-388 renderer, MFC, Qt config and diagnostic tools.
  Install the matching x64 MFC/ATL component alongside the compiler. The wrapper
  selects one VS 2022-or-newer MSBuild host for the entire build.
  `-IncludeTests` also builds both test projects; it does not run tests.
  Use `-Phase runtime` or `-Phase config` to build only the affected group.
  `-PlanOnly` prints the selected hosts/targets without building.
- Do not choose a bare `MSBuild.exe` from PATH or override the repository's
  `VCToolsVersion`/`PlatformToolset`. `Directory.Build.props` pins the compiler;
  `Directory.Build.targets` rejects mismatched projects before compilation.
  The wrapper clears inherited compiler/library overrides, selects x64 host
  tools, disables node reuse, serializes its invocations, and preserves logs
  and exit-code receipts under `artifacts/release-build`. Do not concurrently
  run manual builds against the same worktree/intermediate directories.
- Normal builds are incremental. If LNK1103 recurs, stop and inspect the first
  failing phase's log and actual compiler/linker/library paths; do not repeatedly
  retry the entire solution. `-Rebuild -IncludeTests` is required once when
  migrating old v142 intermediates to the unified compiler. A narrower
  `-Phase runtime -Rebuild` can recover incompatible runtime intermediates after
  a toolchain change. Re-run the same incremental command afterward to verify
  recovery. Do not disable debug information or change rendering code to hide it.
- LNK1103 was observed during the former mixed v142/v143 build setup. Its exact
  original corruption mechanism was not established. Do not reinstate the split
  or treat repeated clean rebuilds as a permanent fix.

## Testing and diagnostics

- After changing temporal packet lifetime, source processing, or subtitle GPU
  preparation, run `tools/test_subtitle_motion_renderers.ps1` against the current renderer
  dependency in addition to the relevant native/stack regressions.
  The default test target uses the current dependency. See
  `docs/VP-0207_SUBTITLE_MOTION_REGRESSIONS.md` for the command and playback limits.

- For VideoProcessor testing and troubleshooting, inspect the active runtime log at
  `C:\Videoprocessor\vp\logs\vp.log` when launched from the deployment directory.
  Confirm its modification time matches the running process; older sessions may
  have used `C:\logs\vp.log`. Launch the deployed player with working directory
  `C:\Videoprocessor\vp` so logs and relative configuration paths resolve there.

- For an exact native subtitle reproduction, optionally set the child process
  environment variable `VP_SUBTITLE_CAPTURE_PATH` to an absolute scratch-file
  path before launching VP. The subtitle worker writes one native
  frame (including unavailable picture/subtitle detection; zero picture bounds
  in the sidecar must be supplied from independently observed source geometry) and a `.txt` sidecar (dimensions, strides, format, encoding, color space,
  picture bounds, script hint). Clear the variable for ordinary launches; do
  not commit captured video pixels. This does not change active configuration.
  If the suspected fault is the near-black classification itself, also set
  `VP_SUBTITLE_CAPTURE_ALLOW_DARK=1` for that diagnostic child only. It captures
  after 240 accepted frames so a dark paused picture is not vetoed by the
  classifier under investigation. Clear both variables for ordinary launches.

## Deployment

- Deploy to `C:\Videoprocessor\vp` only when asked.
- Always deploy from a successfully completed x64 Release build. Never deploy
  Debug binaries.
- Treat `VideoProcessor.exe` and
  `vprenderer-beta\VideoProcessorVPRendererBeta.dll` as one versioned runtime pair.
  Every VP deployment must back up and replace both files from the same x64
  Release build/commit, even when the implementation change appears confined
  to the host executable. Verify that both deployed hashes match their build
  artifacts before declaring the deployment complete.
- Treat deployed configuration as user data. Before editing any `.cfg`, `.ini`,
  `.json`, or state file, make a timestamped backup in the deployment folder.
- Preserve existing values, comments, and unknown keys. Add or modify only the
  exact entries required for the requested functionality; do not replace an
  entire configuration file with a source-tree sample.
- Report the backed-up paths and the exact deployed configuration edits.

## Release packaging and runtime prerequisites

- VP-0192 setup and its optional portable ZIP are built with
  tools/build_installer.ps1 after a successful x64 Release solution build.
  They use app-local Microsoft runtime DLLs from licensed Visual Studio Release
  redist folders. Verify x64 architecture, Microsoft signatures, dependency
  closure and per-library version floors. Never copy DLLs from Windows/System32,
  run a system-wide runtime installer, or create a desktop shortcut.
- The older tools/package_release.ps1 produces a central-runtime ZIP and is
  still used as a validated staging input by the new builder. Its -VcRedistPath
  (or VP_VC_REDIST_X64) requires the official signed x64 redistributable;
  this EXE is not included or executed by VP-0192 setup or its portable export.
- Preserve `Directory.Build.targets` runtime records when collecting build
  outputs. Packaging verifies their binary hashes; missing or stale records
  require a rebuild. Do not fabricate records to get past a packaging failure.
- Review `packaging/release-manifest.json`'s `vcRuntime.minimumVersion` whenever
  compiler headers, Qt, or other binary dependencies change. PE linker versions
  only identify a family; the policy floor must cover dependency patch versions.
- The legacy tools/package_release.ps1 ZIP alone includes START-HERE.txt,
  SETUP-RUNTIME.cmd and prerequisites/. Do not apply that legacy distribution
  contract to VP-0192's app-local installer or optional portable ZIP.
- Run the installer support, identity and real-installer lifecycle tests.
  Clean Windows qualification without Visual Studio must verify app-local
  dependency loading with absent/old global VC runtimes, then edit, Apply, OK
  and reopen Config. Record any untested VM/interactive coverage explicitly.
- See docs/VP-0192_INSTALLER.md for the current build and runtime contract;
  docs/VP-0107_RELEASE_LAYOUT.md documents the legacy packager.

## Portable sample configuration contract
- Every portable ZIP must contain root VideoProcessor.cfg.example, nonempty and
  byte-identical to the source VideoProcessor.cfg, recorded as a seed in its manifest.
- Never include an active VideoProcessor.cfg in the ZIP or replace an operator's
  saved configuration. For a fresh folder only, copy the example to VideoProcessor.cfg.
- Run tools/test_portable_config_contract.ps1 and validate each finished archive
  with tools/test_portable_config.ps1 before exporting or sharing it.

## Published release assets

- Publish installer EXEs, portable ZIPs, the optional manually applied
  `docs/edid/vertex2-lg-dv30-hdr10bit.bin`, and the required signed
  `vp-update.json` for automatic updates. Never apply the EDID automatically.
- Do not upload SHA/checksum files, manifest sidecars, build receipts, or other
  JSON evidence. Keep hashes and qualification records internal.

## Automatic framing incident diagnostics

- Enhanced logging and isolated test launchers should enable automatic capture
  for possible material framing changes and bounded small-oscillation patterns.
  Associate each recorded incident with source/selected identities, submitted
  rectangles and the capture directory; report coalesced, dropped or unavailable
  captures rather than claiming guaranteed detection.
- Test launchers set `VP_AUTO_FRAMING_CAPTURE=1` and request bounded native
  frames with `VP_AUTO_FRAMING_FRAMES=1` unless the user opts out. Keep frame,
  disk and queue limits, do not block live video, and disclose that the exact
  triggering frame is not prebuffered and may be missing.

## Stable subtitle background mapping

Reconstruction uses the established LOCAL fill relative to the known, stable
final subtitle drawing rectangle, clipped to acceptedMovie. Fixed AR plus fixed
planned drawing geometry must produce the same sampling as detector measurements
change. A genuinely changed planned rectangle must move its local mirror too.
Do not replace local drawing with an arbitrary central/global donor band.
Regress geometry changes directly, not only a tracker that hides those changes.
Any shader geometry contract change must also update the production bootstrap
and pass its actual Compile smoke before handing off a runnable build.

## Same-cue subtitle drawing is fixed

- Hard user requirement: an established subtitle cue keeps the same output box
  size, position, glyph transform and rounded-corner treatment. Backing confidence,
  cleanup estimates and changing measurements must not resize/recenter that box.
- Preserve the established local drawing/mirror behavior. Feed accepted AR bounds
  into that renderer as picture limits; do not substitute a central/global donor
  band or invent another reconstruction policy. Use the known planned draw area.
- Known measured subtitle/backing bounds take priority. Estimate only unknown
  bounds; an already established same-cue output box is not unknown.
- Regress exact output rectangles and local reflected source coordinates, not
  just pixel stability under an arbitrarily changed drawing location.

## Black-backed terminal glyphs

Caption glyph ownership must include finite punctuation on verified current black backing inside or across accepted picture bounds. Do not restrict terminal recovery to lines entirely in encoded bars. Retain native shape, palette, dark-ring, unique-line and bounded-worker checks. Regress the real detector-owned mask through current pixel/worker proof; a hand-authored ink mask cannot exercise ownership omissions. AR remains independent.

## Current glyph extraction is separate from cue placement

An acquired cue may keep its output bounds/transform/corners while its exact-current
worker-owned line/capture/backing fields change. Never require blank historical
line envelopes to fit current ownership, and never make those envelopes pixel
authority. Refresh only after strict acquired-pixel matching, complete current
proof and containment of all acquired and subsequently confirmed glyph footprints.
Reuse the existing comparison traversal; do not add render-path pixel scans/waits.
Keep immutable acquired ink, new-glyph confirmation and current proof limits.
Regress successive margin contractions/expansions, local/physical support, both
bars, one to three rows, repeated outputs, lost real components and stale proof.
Final output plan remains fixed; capture/cleanup stay current; native AR/HDR stay independent.

Detached leading/trailing short strokes on current verified black backing are
caption components when their native size, baseline, palette, dark ring and
unique-row proof pass. Do not require short marks to overlap an existing word
horizontally or borrow ownership from a held cue. Regress original moving input
sequences through ownership, current proof and final composition, with palette
and backing negatives; retain native AR/HDR and live-source progression.

## One subtitle backing footprint

The final new backing must cover the original backing position. It may be larger
because of configured padding or bounded estimates; glyph reduction cannot shrink
it below that coverage. Plan that footprint before cue anchoring and keep its
position, size and corners fixed for the same cue. All visible generated cleanup,
backdrop blur, tint and border writes must use that same rounded backing mask.
A late estimate cannot create an independent erase/blur strip outside it. Gaussian
ROI halos and donor exclusions are sampling domains, never paint authority.
Preserve exact-current glyph/capture proof, native AR authority, normal video
progression and split Smooth Motion composition. Regress moving current picture
outside the box/corners and original backing larger than reduced text.

## API 388 is the only supported libplacebo renderer

The former API-360 renderer is retired, not a fallback. Build and package only
VideoProcessor-VPRendererBeta with libplacebo-388.dll and its private dependencies.
The historical vprenderer-beta directory/DLL name remains for compatibility; it
is the single current VP Renderer. Keep old configured renderer names migrating
to VP Renderer, without exposing or loading the removed backend. Isolated trials
include only the matching API-388 shader cache. Do not restore two-family build,
package or cache requirements. Existing user installs, rollback packages and
installer rollback/obsolete-file handling are preserved unless explicitly requested.

## Current glyph edges do not require a fresh movie boundary

Accepted native movie bounds remain the subtitle picture domain when local bar confidence changes. A recovered native glyph can own a weak antialias sample below the grouping threshold. Current-pixel proof may validate that nonblack, palette-compatible edge against a bright same-line native core within max(1, samplingStep-1) pixels, charged to the existing worker budget. Black/erased samples, foreign palette and brightness outside the line cannot provide proof. Keep native AR/HDR, same-cue drawing and live-source progression unchanged; never add render-thread scans or waits. Regress the original moving emergency-booster frames1212-1214, sampling steps1-4, both bars, corners, missing-core/palette/erasure negatives and repeated outputs.

For subtitle stability changes, compare the affected decision with a pinned RC6
source or package. Record whether the same input was replayed and identify
missing original frames. For an established black-backed cue, a partial grouping
or isolated failed backing sample should trigger bounded current-source
verification before replacing the cue. Regress cue identity, capture area,
placement and current glyph extraction across the weak frames, plus immediate
release for changed or erased text and context changes.
