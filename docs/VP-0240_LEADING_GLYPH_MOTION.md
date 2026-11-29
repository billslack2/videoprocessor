# Detached leading glyph ownership during motion

Rollback source96decd95ceb29f4430ae35c04e685814ce954770, branch rollback/vp0240-before-leading-glyph-20261129. Native inputs stay private outside Git.

The22 original consecutive frames4318-4339 reproduce four lost ownership/composition frames4323-4326. The raw leading dash remains present, but grouping omits it from the upper line and native recovery rejects a short detached component unless it horizontally overlaps the row. Full-height detached marks already have a side path. The footprint guard then correctly refuses the unowned requested glyph.

The detector's current-frame native recovery now also permits a compact short wide side component sharing at least two-thirds of its height with the row. Existing gap/size limits, measured black-card interior, current palette, dark ring, unique-row attachment and65536sample budget remain. This is symmetric at either end, with no text/character/scene rule and no extra search, scan, queue, GPU pass or frame wait. Placement, immutable cue proof, native HDR and accepted AR policies remain unchanged.

The required private replay retains original identities, timestamps and moving pixels. It checks current ownership and strict pixel proof, then full Resolve/tracker/cut-paste/anchor progression across the failure and recovery with fixed output geometry and no missing composition. Independent broken-backing and foreign-palette negatives cannot acquire the leading mark. Synthetic states are not substituted for these original22frames. This replay begins with cold acquisition at4318; the earlier original cue acquisition is not captured. Live playback and worst critical-path cost still need viewer verification.
