# Beta 18 subtitle verification and submission tracing

## Scope

The baseline is the watched beta 18 starting point `9556f44d70c9cf1e504e6ed8535fd187905755bc`.
The December 15 trace recorded a possible interruption around source 351 at 23.976 fps.
The native pixels for that source were missing. Its last known good build is unknown.
See [the earlier investigation](VP-0240_SUBTITLE_REUSE_INVESTIGATION.md) for package pins and older scheduling behavior.

## Following a missing subtitle

With enhanced logging or explicit incident capture, inspect `subtitle-submit` records for the selected
source. Counters 0 through 5 hold the requested source, selected source, accepted cue, submitted layer
source, submission serial and present ID. Flags 1, 2, 4, 8, 16, 32 and 64 indicate measurement,
pending verification, acceptance, preparation, confirmed absence, valid identity and a matching
submitted layer. The displayed rectangle is the final source crop. Metrics 0 through 3 are the target.
Use the worker trace for job start, completion, retirement and rejection details.

A submitted layer, one missing layer, then another layer on consecutive sources triggers the
existing bounded incident recorder. Code 16 indicates the same cue on either side. Code 32 means
different or unconfirmed cue IDs. The event identifies the middle source even though the evidence
arrives one submission later. Repeated, skipped or incompatible identities break the sequence.
A real blank can produce the same sequence. Check the selected pixels and capture summary before
calling it a flash. These records establish submission only. The bounded recorder can miss the
trigger frame and cannot prove panel scanout.

## Worker behavior

- At rates above 30 fps, full scans can be two inputs apart. An intervening verification may
  confirm current glyphs against the last full proof. It adds no acquisition vote or hold time.
  Fresh or changed text on an intervening input may wait one frame for the next full scan.
- Live displayed-cue recovery is enabled by default. Set `VP_SUBTITLE_DISPLAYED_RECOVERY=0` to
  disable it for comparison. `VP_SUBTITLE_STROKE_TRIAL=1` independently enables diagnostics.
  Start a new process for each switch combination.
- Reuse starts with current calibrated ink across both search bands. Identical masks can reuse
  component traversal. Identical surviving components can reuse row grouping. Native backing,
  punctuation, fringe, ownership and cleanup checks remain current. An exhausted search budget
  cannot start another widened search. `verified_masks` and `verified_rows` are counts of passes.
- The worker checks pending glyphs, continuation and intrusion of black backing into the picture.
  The renderer consumes exact-source evidence only for its own accepted cue, context, geometry and
  configured hold. A pending bar check cannot authorize crossing-panel cleanup. Missing evidence
  gives no absence or crop authority. No movie pixels are carried forward.
- This change preserves the native aspect detector, configured fill, queue limits and scheduling.
  The separate Smooth Motion composition failure path is outside this change.

## Offline checks on December 16

A local x64 Release probe loaded the native files in memory before replaying at 24000/1001 fps
with three inputs of lookahead. It used the recorded source identities, omitted duplicate sources
and kept gaps. For each run it tried both prior top boundaries of 254 and 262 pixels with symmetric
bottom bars. These are replay inputs only.

| December 15 capture suffix | Distinct inputs | Gaps in saved sequence |
| --- | ---: | ---: |
| 214929-41360-6 | 33 | 1 |
| 215046-41360-7 | 64 | 3 |
| 221114-14756-1 | 64 | 1 |

The prior comparison library came from the earlier local build. Its checkout at `223f8a9d`
has identical player, renderer and library sources to `9556f44d`. Each version had three runs
on the same saved native planes. The prior and updated builds ran in reverse order for the middle
run. Across 966 source evaluations per version, every lookup
returned the expected identity and both lines, with complete width and a stable destination per
sequence. No worker job failed or dropped.

| Measured elapsed time in ms | Pre-RC6 | RC6 | Prior | Updated |
| --- | ---: | ---: | ---: | ---: |
| Calling thread average per iteration | 1.878 | 2.249 | 2.025 | 1.610 |
| Calling thread peak after worker launch | 9.514 | 3.890 | 3.610 | 2.696 |
| Worker job average | 11.038 | 13.790 | 16.965 | 16.240 |
| Worker job peak | 18.748 | 31.626 | 27.815 | 24.424 |
| Worker queue wait peak | 0.479 | 0.646 | 0.589 | 0.530 |

The reference probes compiled each pin separately with MSVC 14.44.35207. The original v142
project files were inspected. No old compiled libraries were linked with the current ones.
Pre-RC6 `c71b4459` reads the captured 10-bit planes through P210 and has no analysis-domain
or range field. Its consuming read required retaining the lookahead observations in the probe.
RC6 `d5607e080537` supports decoded Dolby Vision 4:2:2 and a non-consuming read. Its worker
and lookahead headers match `e3a34b6c` and `7af23836`. The older variants lack some of the
current checks. Their results are architectural references, measured separately from package
startup, live scheduling and GPU output.

The calling thread submitted jobs, read available results, ran the applicable cue verification
and placement code, and published the cue reference where supported. Each run included three drain iterations.
Worker and caller times overlap. The probe excludes HDMI input, conversion, GPU drawing and
presentation. The renderer regression suite ran concurrently. These figures measure the selected
CPU work only.

A separate stable two-line P210 test returned all 2,184 queued sources at 23.976, 24, 25, 30, 50,
59.94 and 60 fps. With rapid changes at the three highest rates, all scheduled full scans completed
and all 390 unchanged intervening captions verified. The 32 onsets after blanks and 34 changes
on intervening inputs were left for the next full scan. The 59.94 fps stable run had a 21.17 ms
peak job and 6.17 ms peak queue wait. Individual jobs can exceed a refresh despite keeping up
on average. The short grouping-only benchmark improved its mean in both runs, while the 95th
percentile went from 14.12 to 14.58 ms in one and 18.41 to 16.17 ms in the other.

Live HDMI, actual display cadence, a comparison of the shipped RC6 player and the original missing
frame remain unverified. Use `tools/test_subtitle_motion_renderers.ps1` for the renderer tests.
Keep private capture data outside Git.
