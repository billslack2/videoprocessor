# Accepted AR and stable local subtitle drawing

The central-half sampler introduced in d860 was rejected: it was stable but copied
picture from the wrong place. Its destination-invariance test encoded the wrong
contract. Restore the established local mirror/stretch/surround behavior and use
the known final subtitle drawing rectangle as its reference, clipped to accepted
AR bounds. Detector masks and backing confidence cannot resize that same-cue box
or move its mirror. A genuinely changed drawing rectangle moves the mirror.

Keep configured rounded corners and glyph placement fixed for an established cue.
Current source/capture/cleanup evidence remains current and separate. Unknown
bounds may be estimated; known measured bounds and established cue placement are
not unknown. The final layout owner runs after width and coverage preparation.

Tests must assert exact same-cue box dimensions, glyph transform and corner policy,
plus exact reflected source coordinates using recognizable image rows/columns.
Pixel invariance alone is insufficient: a stable but wrongly located image fails.
The RC6 source tag is a rendering reference, not a verified pin for the viewer's
previous working package. No AR detector, native HDR or video-wait changes.
