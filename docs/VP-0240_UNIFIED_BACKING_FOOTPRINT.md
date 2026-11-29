# One generated subtitle backing footprint

The new backing must contain the original backing position visible within the accepted movie. Original size is a minimum, not a maximum: configured padding and bounded estimates may produce a larger backing. Glyph reduction does not reduce original-card coverage. Plan that box before cue anchoring, then retain its size, position, glyph transform and corners for the same cue. All visible generated cleanup, blur, tint and border use that one rounded backing footprint; a Gaussian halo is sampling storage, not an extra paint region.

Baseline and rollback: eac2f2f6f7f35a3a5687e9bf01ec93f7427a5a34, branch rollback/vp0240-before-unified-backing-20261129, preserved leading-glyph-motion-test-20261129 package. The viewer reproduced the defect on that source. No earlier matching build has been demonstrated correct for this exact sequence. Remote default remainsv2.0.10-beta/d5f69645 and latest integrationv2.0.11-beta/24635341653800ce78520e51b77741abf4e072f0, reverified/fetched on November29. This continues the viewer's pinned trial; no merge or live deployment.

Evidence: recording2026-11-29 16-24-09.mp4 and native captureanalysis-20261129-162430-47040-6. Source7160 retains bright picture at1200,1636 and black backing at1200,1638. Logged original cleanup was1044,1634-2798,1884; the padding estimate enlarged cleanup to1033,1599-2800,1884 while the actual anchored backing destination stayed1032,1622-2810,1874. Thus cleanup extended23native rows above the destination and39above the original backing. The shader independently wrote blurred fill for cleanup outside the rounded destination and prefilled rounded corners with it.

Correction: cover the union of accepted source backing and current repair candidates when acquiring the plan. Local capture proof still governs source pixels, not allowable display padding. After anchoring, clip repair rectangles/contours and their estimated donor veto to the backing bounds and accepted movie. The shader rejects picture pixels outside the same rounded mask before fill work. Opaque composition reveals raw current picture at its AA edge; transparent glyph-only style retains one masked source repair. In split composition, opaque-core repair avoids applying the backing's AA edge twice. Legacy source-bar glyph clearing remains black outside the visible accepted movie. Donor eligibility is unchanged; Gaussian storage now follows the panel plus its existing halo rather than an independent estimate. Production bootstrap uses this same geometry contract.

No new image scan, GPU pass, wait, frame hold, queue depth or AR decision. Coordinate clipping is bounded; contour work runs only when contours exist. Existing native HDR history, exact-current capture/ownership and normal current-source progression remain required. New sampled backing logs expose final backing bounds and whether cleanup was clipped.

Qualification: private original frames7160-7161 exercise the actual native source edge and full planning order with the recorded1599estimate; a deliberately larger later estimate must not resize the cue or escape the mask. The preceding padding-history acquisition is unavailable, so the test explicitly injects the recorded heuristic candidate rather than claiming to reproduce its discovery. These source frames are from a paused scene. Moving-current-pixel GPU controls, both bars, rounded-corner sentinels and All/CleanupOnly/LayerOnly checks supplement them; previous original22moving-frame glyph recovery stays in the regression set. Physical scanout/live worst critical-path timing remain viewer checks. Private movie pixels stay outside Git.

API388-only retirement completion: user clarified the older API360 backend should
already have been removed. Ancestor73020cc2 retired its UI selection and migrated
old configured names, but left build/package requirements and dormant loader/cache
branches. This trial removes the old project, dependency tree, loader family flag,
standard/staging/package requirements and legacy-only prototype stager. Only the
current API388 renderer and matching cache ship. Its historical vprenderer-beta
path remains for compatibility. Old configured names still migrate to VP Renderer;
unrelated DirectShow renderers and installer obsolete-file/rollback support remain.
Prior source pins, previous test packages and the active deployment are untouched.
