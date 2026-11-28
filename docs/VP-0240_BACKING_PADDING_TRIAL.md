# Subtitle backing cleanup padding trial

Baseline: `17c0a413b132091d1e3258c38e06618e1396602f`, rollback branch
`rollback/vp0240-three-line-before-backing-estimate-20261128`.

The native captures at accepted sources 21744 and 22490 reproduce the reported
leftover backing. The latter has stepped backing; a scene-connected oversized
measurement triggers the existing background sanity fallback, whose replacement
padding is too narrow. The movie detector and movie framing remain independent.

The trial keeps cleanup estimates separate from measured card rectangles and glyph
ownership. The bounded subtitle worker remembers padding from recent compatible,
distinct cues, normalizes by glyph height, and uses the largest reliable top and
side margins with five percent additional padding. Current source checks nominate
and corroborate finite backing edges and reject bright added strips. Estimates do
not train subsequent history. Source/profile/format/picture/style changes invalidate
incompatible history. No movie/background pixels are cached by this policy.

The renderer consumes only exact-current estimates, after stable subtitle placement.
It expands removal and donor exclusion consistently; contour masks are updated
within their fixed capacity. It does not modify glyph capture, layout, movie crop,
fill, scaling, HDR analysis, queues, or frame submission eligibility.

This approximates ambiguous backing corners. It cannot recover hidden real picture
detail; spatial reconstruction seams may remain even after black backing removal.
Native replay and rendered output checks are recorded in the isolated build identity.
Live HDMI timing and viewer replay remain separate qualification steps.
