# AR-only subtitle background mapping trial

Background sample coordinates and weights now depend only on the accepted native
movie rectangle, source-space output point and configured fill mode. Captions,
cleanup masks and donor-envelope metadata do not select or disable the mapping.
Mirror folds the outer quarters into the movie's central half; stretch maps into
that band upright; the two spatial modes use five fixed cross taps. Every tap is
clamped inside accepted movie bounds. Gaussian preparation applies the same map
throughout its input, avoiding a band-edge branch or mask-dependent switch.

This is an experimental approximation for the required near-top/bottom black-backed
captions. The central band is not guaranteed clean for centered or unusually tall
captions, and it cannot recover hidden detail. Main-picture pixels, glyph ownership,
AR detection, native HDR analysis, capture queues and video scheduling are unchanged.
The work ROI remains a globally aligned coverage optimization, not sampling authority.

The focused GPU test varies subtitle geometry directly, including empty and
out-of-domain legacy donor metadata. It compares common repaired pixels, with blur
on/off, and checks outside-picture poison, current-pixel updates and a true AR
change. The original shader failed the invariance assertion in an executed reference
run. Passing the replacement and live visual/timing qualification remain separate.
