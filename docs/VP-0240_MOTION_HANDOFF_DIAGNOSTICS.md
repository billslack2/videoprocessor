# Motion subtitle handoff investigation

Baseline: source 7aa03a58be9c8562af606492591c6f3bbc928339, active terminal-glyph trial. Video 2026-11-29 02-40-20.mp4 is 19.283s at 60fps,2560x1440. The movie is moving; the same two-line cue is replayed twice. The output changes from relocated/reduced caption to original/clipped caption shortly before the next cue.

| Cue | Current sources composed | Dropouts | Recovery | Stable source crop |
|---|---|---|---|---|
|9|1281-1297|1298-1307 (10 frames),1309-1330 (22 frames)|1308 one-frame recovery,1331-1333|28,276-3810,1886|
|14|1545-1556|1557-1566 (10),1568-1589 (22)|1567 one-frame recovery,1590-1591|28,276-3810,1886|

Both loss patterns last about 0.42s plus 0.92s at 23.976 input fps. Through these spans, raw detection and acceptance stay true, cue ID and raw/accepted box 966,1670-2874,1934 stay fixed, glyph match is 100% with 0% difference, and transport/format/renderer/viewport/policy/continuity IDs remain stable. Output selected/source PTS keep advancing with the current source; composed becomes 0 and cue_source 0. The tracker changes to held / strict-current-ink, then layout becomes invalid before the final anchor. The old and reacquired destinations are identical 899,1633-2938,1876, scale 0.7 and translation 575.55,494.15. No AR change or setting transition explains these stable-interval losses.

Capture 024010 contains healthy source 1287 and failing source 1319; 024036 contains failing 1571,1572,1579,1584. Native frames are sparse (28/64 retained,452/415 diagnostic drops). They do not preserve every intervening source or the original 1255 acquisition pixels. Cold replay of 1287 and 1319 both passes detection, current support and local cut/paste. Both have identical verified/capture 974,1677-2863,1924 and line bounds 979,1824-2861,1924 plus 1256,1680-2592,1776. Their inferred current card/cleanup extents differ with the scene. Setting held=true on the endpoint template also passes; a two-endpoint tracker replay without live lookahead stays valid. These probes do NOT reproduce the full live handoff, and do not prove that a blanket held check is responsible.

The existing logs do not expose whether grouping, measured capture containment or resolved-row count caused templateHeld. Multiple CutPaste rejection branches report only reset. Do not change cue holds, crop, padding, renderer or verification thresholds from this correlation. The next build only records the already-computed hold booleans and the exact existing rejection gate, together with current/accepted/resolved capture bounds and proof/context flags. It performs no extra pixel scan, texture read, queue wait or video hold.

## Diagnostic schema

SUBTITLE PIPELINE DECISION is emitted with enhanced logging on layout transitions, plus every 24 new source frames while an accepted cue has invalid layout. Each record includes source identity, repeat flag, cue, detected/final geometry validity, current support and raw/accepted held status. The same state is emitted as the typed subtitle-compose-eligibility event into analysis.jsonl, so frame-budget exhaustion does not erase the cause.

hold_flags: bit31valid; bit0currentTemplateEligible; bit1groupingMatches; bit2captureContainsReference; bit3templateStillVisible; bit4weakTemplateEligible; bit5templateHeld; bit6fewer current lines; bit7fewer resolved lines. Zero valid-bit means that branch was not computed for this call, not that its predicates failed.

reject identifies the existing cut/paste early exit. input-precondition reject_flags: bit0no accepted cue,1invalid accepted box,2preview unavailable,3current not analyzed,4missing subtitle geometry,5work limit,6measured near-bar ineligible. Other labels identify current shared support, local continuation mismatch, unavailable current pending support, capture outside current local proof, continuation geometry rejection, current panel missing accepted ink or recovered side change. These labels are diagnostic metadata only.

A moving replay must then reproduce acquisition through first dropout and recovery through the complete measurement/resolve/tracker/cut-paste/placement/composition chain. Verify unchanged cue/layout while current movie pixels advance, actual subtitle continuity in output, bounded worker/critical-path cost, true cue changes and invalid/context reset controls. No functional fix or new live qualification is claimed by this diagnostic build.

Current-support predicate mask: bits0..15 match HasCurrentSharedGlyphSupport in order (shared geometry, analyzed, not analysis refresh, not pending refresh, detected, not held, no work limit, ink present, raw complete, palette valid, verified rectangle valid, exact identity, policy, continuity, picture range, orientation/current physical support). All satisfied is0xffff. The event also records proof source identity/epoch and picture ranges. Invalid computed layouts retain separate diagnostic labels; existing geometry/reset behavior is unchanged.


Containment is tri-state: hold bit8 marks checked, bit2 then means passed; bit9 records measured reference capture and bit10 records backing proof. Typed records explicitly use Event kind. Generic v1 metrics map:0 hold flags,1 reject flags,2 detected-move valid,3 final-move valid,4 current support,5 raw held,6 accepted held,7 raw lines,8 accepted lines,9 resolved lines,10 local-top,11 local-bottom,12 physical support,13 near-bar measured,14 near-bar eligible,15 work limit,16 support predicate flags,17 donor available,18/19 current picture top/bottom,20/21 proof picture top/bottom,22 physical bar predicate flags(authority,available,top>0,bottom<height). Counters0 cue,1 proof source sequence,2 proof transport generation,3 proof viewport,4 proof renderer generation,5 proof policy,6 proof continuity,7 proof source-format generation. No new semantic authority is assigned to these fields.

