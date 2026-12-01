# VP-0240 offline glyph reuse probe

This is a CPU-only research harness. It changes no player path and provides no authority for subtitle presentation, cleanup, absence, cropping or reuse. Every input frame still runs the existing full detector as an independent reference. A reported `hit` is only a speculative outcome of the listed sample checks; it is not an implementation recommendation or a proof of unchanged subtitles.

## Reproduce locally

This experiment continues the prior offline work on current beta `24635341653800ce78520e51b77741abf4e072f0`. On the original development machine, run from the worktree root:

```bat
cmd /c experiments\vp0240_glyph_probe\build.cmd
artifacts\glyph-probe\GlyphProbe.exe - 0 artifacts\glyph-probe\synthetic.csv
```

To also stream a private input capture, replace `- 0` with the directory and number of sidecar/bin pairs, for example:

```bat
artifacts\glyph-probe\GlyphProbe.exe "C:\Users\bslac\Documents\ChatGPT\Madve\VP-Mandalorian-Held-Caption\logs\analysis-20261124-114132-30844-3" 64 artifacts\glyph-probe\native.csv
```

No captured frames or media should be committed. The harness keeps one input frame at a time plus detector scratch and seed data. The build script pins MSVC 14.44.35207 and links `x64\Release\VideoProcessor-Lib.lib` from this worktree; it checks beta ancestry, unchanged production library source and SHA-256 `6BDDD7D16708C0F9F0D03C41B5236B735F4C88AAE770D675EB04E80DD373BAF9`. Rebuild the library using `tools/build_release.ps1` and verify provenance before updating the hash. No libplacebo binary is linked or required.

## Interpretation

Each lane has its own immutable qualified positive seed. A hit retains it; a miss/unknown runs the reference and attempts a fresh seed. Sequence, source-frame, strictly increasing timestamp, context and an explicit discontinuity are checked. A maximum seed age of 48 limits retention only: it does **not** bound the duration of an unseen cue change. The source timestamp has no assumed unit here.

- `glyph` tests only old owned sampled glyph positions. It cannot detect extra strokes, changed holes or additional lines.
- `strict_glyph` checks the classified sampled line rectangles, including old negative space, using the seed-palette luma/chroma classes rather than exact glyph or contrast equality. It can still miss new lines outside those rectangles, weak or alternate-colored text and off-lattice changes. It retains classified ROI evidence, not movie pixels for output.
- `novelty` checks the glyph positions then screens current sampled encoded bars and nearby picture for potential ink, without comparing current film pixels to saved background. It excludes only seed-owned sample positions.
- `roi_novelty` first checks the strict sampled ROI, then runs the same current-source screen while excluding only those exact sampled positions which were just checked; it does not exclude all native pixels in the rectangle.
- `cluster_novelty` instead requires eight fresh bright/dark-neighbor points somewhere on the same sampled picture row. They can be scattered rather than grouped. This crude heuristic accepted the deliberately added single picture-side glyph and native off-lattice marks, and rejected all 55 eligible native frames.
- `anchor_novelty` screens both encoded bars but only the sampled picture band on the seed anchor's side. Opposite picture-only text, expanded panels and native fringe remain unchecked. Its stable synthetic and native controls also vetoed, so vetoes on changed cases do not establish detection.
- `sparse`, `dense` and `hybrid` are earlier reference candidates. Hybrid checks the dense lane on alternating sources and labels a scout-only pass as a speculative hit. An A/B/A change that occurs wholly on an unchecked frame can escape forever. It is not a one-frame-detection guarantee.

The novelty screen is deliberately conservative and is not a complete detector: the screened picture bands, luma heuristics, sampled positions and simple horizontal backing test omit native-resolution fringe/marks, wider panel search, some weak or colored text, pure-chroma/no-luma-contrast changes and other detector behaviors. Its rejection of an unchanged frame cannot establish detection of a changed one. A 3-by-3 synthetic off-lattice mark is known changed native input; it is not claimed to be an actual glyph. No lane or detector reference establishes absence of all added text.

`*_oracle_shape_equal` compares sampled final owned bits, line bounds and line signatures; `*_oracle_authority_equal` is a legacy CSV name for selected detector geometry equality only. It excludes some detector fields such as anchor and panel-top-edge details and never means current-source pixel, crop or cleanup authority. The reference itself can miss synthetic changes. `truth_cue` is independent test input truth where known, and is `unknown` for real captures. The reference analyzer scores truth relative to each lane's actual seed.

Each frame alternates whether the detector or candidate checks run first. A persistent detector object is reset per distinct source, and warmed twice per scenario. `oracle_ms` is full detector plus reset wall time, not full subtitle worker or presentation time. Candidate checks, attempted seed cost and detector fallback must all be charged; there is no runtime speedup measurement. Read IO, frame construction/copy and warmup are excluded; seed and detector timings are separately recorded. Logical byte counts are six addressed YUV bytes per sampled location for these 16-bit test formats, not physical memory traffic. Lanes run sequentially and can warm one another's caches, so timing comparisons and projections are indicative only. Scanning complete sampled bands is still a wide-band scan, not elimination of the rescan.

## Experimental current-backed glyph lane

`backed_glyph` is a separate candidate; the original `strict_glyph` and other lanes remain unchanged. After a complete qualifying reference acquisition, it selects every acquired owned glyph sample plus acquired dark negative-space samples within the actual line bounds and a measured per-line card interior or physical bar. It checks every acquired owned bit against the selected spans, and refuses to seed when any owner is masked or outside those spans. Negative-space samples outside the line are deliberately excluded to avoid treating neighboring movie as backing. Each new source compares the selected sampled classes; outside movie pixels are ignored as evidence, although row reads can still load them. A hit is only a layout-reuse candidate. It cannot grant current-pixel, background, cleanup, crop or absence authority and cannot detect arbitrary additions outside or off its sampled mask. The lane does not establish a full current native-pixel proof, and a finite acquisition card rectangle is not proof that all later pixels in it stay black. No old movie pixels are used for output.

The synthetic `top_` and `bottom_` fixtures include cards wholly in picture separated from the bar by actual picture pixels and glyphs crossing the bar boundary. Each scenario asserts the original detector acquires a near-bar-eligible cue with the intended geometry. Stable and moving-exterior controls, sampled glyph/backing changes and policy-context resets are measured separately. They are controlled fixtures rather than real playback or proof that every subtitle remains correct. Source-sequence, format, context and time changes still invalidate a lane as documented above. Compare full-detector fallback, seed and probe cost together; the main program continues to run the full detector independently on every frame.

## Isolated candidate timing

Append `--backed-only` after the CSV path when replaying a native capture. The synthetic suite still runs all lanes, but each native source then runs only the full detector reference and `backed_glyph`, alternating which runs first. The CSV schema is unchanged; disabled native lanes report `not_run`. Compare the sum of `backed_glyph_ms` and `backed_glyph_seed_ms`, plus `oracle_ms` on every miss or unknown, to the full-detector reference. This is a projected offline serial comparison, not a live speedup: it omits worker/presentation scheduling and all current-pixel cleanup, backing, and output verification needed for real reuse. Probe-first/detector-first ordering reduces a systematic bias, but shared memory/cache effects may remain. No source frame or picture pixel data is written into the CSV.

The synthetic detached-card fixtures explicitly check the measured line/card geometry on the requested bar side and every native luma sample in the real picture strip spanning the full card width. Wrong-side and touching-bar geometric controls must fail. UHD controls include sampled glyph and backing changes as well as moving picture. The sampled-class method can accept changed pixels between grid points or values remaining in the same luma/chroma class, even within an existing cue: the off-lattice synthetic fixture exercises an added mark outside the old cue; off-lattice changes inside the cue and class-preserving changes remain untested limitations. Neither permits a safe live policy without further validation.
