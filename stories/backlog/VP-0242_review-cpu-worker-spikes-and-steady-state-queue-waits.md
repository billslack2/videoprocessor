# VP-0242: Review CPU worker spikes and steady-state queue waits at 24 fps

## Status

Backlog

Requested November 30, 2026. Start with the existing trace and a matched playback comparison. The deliverable is a review with a measured recommendation on worker cost, queue eligibility and how the OSD represents headroom.

## Why this matters

During 24 fps playback the viewer sees high CPU-worker peaks. Four workers using 4 CPU-ms each can finish in about 4 ms when fully concurrent, or about 16 ms when serialized. The question for playback is which work, if any, delays the next required output. A second concern is whether maintaining the steady-state queue reserve can itself delay a converted, ready frame.

## Recorded incident

At 16:22:01 Eastern on November 30, source 941 (capture frame 20832, generation 1) had a 59.083 ms interval between output submissions. Input callbacks were 41.782 ms apart. Smooth Motion was inactive. The head frame's conversion was ready. VP waited 24.709 ms for the queue depth to rise from three to its configured target of four. The next enqueue released the wait. Preparation and render took 17.960 ms and 16.029 ms respectively. The same output had 13.605 ms of measured GPU stages, which can overlap CPU work. Physical presentation timestamps were unavailable. The trace identifies a reserve wait, but does not establish a worker-caused stall or a visible drop.

Local evidence is in `E:/codex/videoprocessor/benhur-lattice-20261130/artifacts/bar-line-5fc9fbbc/logs/vp.log` at source pin `5fc9fbbc3a6bf02d08b02ec869739c008fa03fce`. Find the `Alpha preview queue stall` and `Alpha frame pacing trace` rows for source 941 and the corresponding `VP output trace row` at 16:22:02. The subsequent counter trial is `bfbde9aa818d132cd1e38246645bb81bf183939a`. Keep its reported worker spikes separate until source and output identities are available for them.

## Review and acceptance

1. Reconstruct that output and representative healthy and slow outputs on one monotonic timeline. Record input arrival, conversion readiness, queue eligibility and release reason, worker start and finish, renderer submission, and presentation where observed. Separate startup prefill, steady reserve, a missing or unconverted head frame, and a late optional subtitle result. Check whether a ready frame actually had an earlier scheduled output due while the renderer waited.
2. For the expensive workers, identify the job, thread CPU time, elapsed time, overlap, and any dependency or contention on the required video path. Report source-frame and output-frame budgets separately. For steady intervals give sample count, p95, p99, worst case, interval between distinct source submissions and output deadline misses. Where timing permits, calculate headroom against the intended deadline. Mark unavailable display timing explicitly. Review whether OSD labels and sample windows let the viewer distinguish processor usage, waiting and deadline headroom.
3. Compare matched, warm 23.976/24 fps material with source-paced output and Smooth Motion at approximately 60 Hz. Include repeated outputs, a steady cue, a changing cue and a subtitle-off control. Keep native HDR peak analysis and other rendering settings fixed. Compare enhanced logging off/on with the same OSD state, record explicit trace switches, and separate startup, fullscreen/profile/settings changes, seeks, pauses and input resyncs from steady playback.
4. Deliver evidence for each conclusion: how frequently worker spikes delay an eligible output, how often reserve waits explain excess submission intervals, and what headroom remains. If the existing telemetry cannot distinguish these causes, identify the smallest bounded timing probe needed. Recommend retaining the policy or testing one focused change with a rollback point. Any proposed change must preserve live source progression, subtitle and movie framing, required cadence and startup recovery, with bounded latency and no deeper queue to mask a stall.

Reuse the critical-path measurements from VP-0234, subtitle verification work from VP-0232 and presentation-depth context from VP-0211. This story owns attribution at 24 fps and the resulting queue-policy decision.
