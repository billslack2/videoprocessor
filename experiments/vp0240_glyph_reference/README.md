# Offline glyph probe result analyzer

This script summarizes the **derived CSV**, not native frame data. The separate
offline probe runs the existing full subtitle detector as an empirical reference
beside several candidate pre-group checks. No result authorizes production reuse,
cleanup, absence or crop decisions; the detector can itself miss fine strokes.

Run from the experiment directory:

```powershell
python -m unittest -v vp0240_reference_analyzer_tests
python vp0240_reference_analyzer.py path\to\results.csv --output path\to\summary.json
```

`source_generation` and `sequence` are reported per cohort/scenario; gaps,
duplicates and backwards values are documented separately. Each candidate's
seed is tracked independently. Matching candidate and detector signatures are
only detector evidence. A synthetic `truth_cue` is used for a correctness
assertion only when the corresponding seed is present and unambiguous; raw
native footage uses `unknown` unless an explicit scoped ground truth exists.
An intentionally altered frame after a legitimate reseed is not automatically
a false acceptance.

**The CSV field `oracle_authority_equal` and similarly named report counters
compare selected detector geometry fields only.** Despite the historical field
name, they do not establish authority for cleanup, crop, absence, current
pixels, or presentation.

`sparse_bytes` and `dense_bytes` are the probe's **logical addressed sample
bytes**, including duplicate accesses, not DRAM or cache traffic. A value of
`-1` means unknown. Timing percentiles use the nearest-rank method. Each
distribution is grouped by cohort and scenario; I/O exclusion and any warm-up
or candidate reseed costs must be checked in the probe's own run protocol.
`probe + seed` includes logged seed costs on the rows that incur them and does
not include subsequently required presentation checks or missed frames. This
offline measurement cannot qualify live deadlines or physical presentation.

The projected serial work sums each check, logged seed construction and full
reference analysis on every `miss` or `unknown`. The reference total sums full
analysis for all the same frames. This projection assumes candidate hits can
skip analysis safely; it is an optimistic offline comparison, excludes later
validation, and is not a claim about live behavior or production readiness.

When hybrid columns are present, the summary separately counts scout and
dense cost, dense-not-run frames, and candidate hits when the dense check did
not run. Such a hit is experimental and is never production authorization.
For explicit, unambiguous synthetic cue labels, the first-mismatch lag counts
source-frame intervals from a known cue change to a probe `miss`; it is not
subtitle display latency. A frame on which a probe returns `unknown` must
withhold shortcut authority independently of when a later mismatch is found.

Optional `glyph`, `novelty`, `strict_glyph`, `roi_novelty`, `cluster_novelty`, and `anchor_novelty`
candidates use the same per-probe schema, fixed
seed comparisons, labeled truth checks and fallback-inclusive projection.
The `glyph` candidate checks only selected previously owned positions; it cannot
establish whole-glyph equality, detect new strokes in holes or whitespace, or
discover new text. Novelty checks still have unverified coverage. A reported hit
is a candidate observation, not proof of safety. `strict_glyph` includes retained
ROI negative space, but does not cover all new text, colors or off-grid ink.
`roi_novelty` adds current-source novelty screening outside the exact checked
sampled positions; it still does not establish full native-pixel coverage.
`cluster_novelty` uses a provisional current-pixel row/cluster threshold in the
picture domain. It is a heuristic with unproven coverage, not absence evidence.
`anchor_novelty` inspects sampled bars and picture positions on the seed's side;
the opposite picture-only side, expanded panels, and off-grid pixels are unverified.

Native film pixels and captured screenshots belong to the user. Keep input
frames and reports in private local storage and never commit those media files.
