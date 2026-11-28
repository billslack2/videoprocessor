# VP-0240 accepted movie geometry for subtitle reconstruction

The v3 playback failure includes fixed movie bounds (276..1884) with changing
caption cleanup geometry. The old shader used that changing rectangle to select
donor edges, stretch mapping and spatial weights. A second defect allowed raw
subtitle picture planes to remain the donor domain even after accepted AR was
known; accepted horizontal picture limits were not enforced for donors.

This correction gives reconstruction one explicit accepted movie rectangle.
Subtitle measurements cannot replace it. Placement and physical glyph/backing
ownership stay separate. For the same accepted cue/context/movie, donor exclusion
coordinates can grow to avoid contamination but cannot shrink on weaker cleanup
measurements. Only coordinates are retained; pixels always come from the current
source. Missing accepted movie geometry skips optional composition without waiting
for it or replaying an old video frame.

Simplification assessment: the competing background picture domain and its raw
subtitle fallback are redundant and removed from background authority. Physical
sampling edges, rounded cleanup masks, black-backing verification, glyph ownership
and cue reuse remain necessary: AR establishes picture boundaries, not caption
pixels. The old small-edge reconciliation remains an extraction/ownership concern,
not a reconstruction donor authority. This is a focused correction, not a claim
that the entire subtitle state machine has been simplified or fully audited.

Validation must cover fixed accepted AR with drifting raw subtitle planes and
cleanup masks, asymmetric horizontal crops, poisonous pixels outside accepted
bounds, wholly-bar captions, actual accepted AR/context changes and missing
geometry. CPU geometry checks alone do not prove GPU sampling or live deadlines.

Trial limitation: explicit fixed-crop/full-raster policy paths without current accepted native geometry skip optional reconstruction. Their later final-policy crop is not yet plumbed back into this stage. This avoids guessing from subtitle analysis; automatic accepted-AR paths are the target of this correction.
