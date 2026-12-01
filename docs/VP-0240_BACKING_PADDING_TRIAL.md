# Subtitle backing cleanup padding trial

Baseline: `17c0a413b132091d1e3258c38e06618e1396602f`, rollback branch
`rollback/vp0240-three-line-before-backing-estimate-20261128`.

The native captures at accepted sources 21744 and 22490 reproduce the reported
leftover backing. The latter has stepped backing; a scene-connected oversized
measurement triggers the existing background sanity fallback, whose replacement
padding is too narrow. The movie detector and movie framing remain independent.

The trial keeps estimated backing coverage separate from measured card rectangles
and glyph ownership. Each margin uses current finite measurements first, recent
compatible measured padding second, and existing glyph-relative defaults last:
75% of a line's glyph height at each side, 40% toward the picture and 25% toward
the adjacent bar. Five percent is added to padding once; every resulting margin
is capped at one glyph height and clipped to the picture. An unresolved edge is
not itself evidence that the backing became smaller.

A bounded, worker-local same-cue envelope retains coordinates through missing
edges. Current broad bright contradictions still reject uncertain expansion;
checks apply independently so one unclear edge does not discard supported edges.
Unknown samples do not establish coverage. Defaults and inferred sizes never train
measured history, and no movie/background pixels are retained. Source, profile,
format, picture and cue changes invalidate incompatible state. The prior special
full-glyph ambiguous-dark-run expansion is replaced by the common fallback order.

The renderer consumes only exact-current estimates, after stable subtitle placement.
It expands removal and donor exclusion consistently; contour masks are updated
within their fixed capacity. It does not modify glyph capture, layout, movie crop,
fill, scaling, HDR analysis, queues, or frame submission eligibility.

This approximates ambiguous backing corners. It cannot recover hidden real picture
detail; spatial reconstruction seams may remain even after black backing removal.
Native replay and rendered output checks are recorded in the isolated build identity.
Live HDMI timing and viewer replay remain separate qualification steps.

Native source933 exposed three missed top rows with the35% fallback on98px glyphs.
The source-coverage picture-facing default is calibrated to40%; display styling
remains unchanged. Measured edges and compatible history retain priority.
