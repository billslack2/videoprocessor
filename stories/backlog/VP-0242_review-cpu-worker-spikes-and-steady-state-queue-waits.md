# VP-0242: Review CPU worker spikes and steady-state queue waits at 24 fps

## Status

Backlog

Requested November 30, 2026. Start with the existing trace and a matched playback comparison. The deliverable is a review with a measured recommendation on worker cost, queue eligibility and how the OSD represents headroom.

## Why this matters

During 24 fps playback the viewer sees high CPU-worker peaks. Four workers using 4 CPU-ms each can finish in about 4 ms when fully concurrent, or about 16 ms when serialized. The question for playback is which work, if any, delays the next required output. A second concern is whether maintaining the steady-state queue reserve can itself delay a converted, ready frame.

## Recorded incident

At 16:22:01 Eastern on November 30, source 941 (capture frame 20832, generation 1) had a 59.083 ms interval between output submissions. Input callbacks were 41.782 ms apart. Smooth Motion was inactive. The head frame's conversion was ready. VP waited 24.709 ms for the queue depth to rise from three to its configured target of four. The next enqueue released the wait. Preparation and render took 17.960 ms and 16.029 ms respectively. The same output had 13.605 ms of measured GPU stages, which can overlap CPU work. Physical presentation timestamps were unavailable. The trace identifies a reserve wait, but does not establish a worker-caused stall or a visible drop.

Local evidence is in `E:/codex/videoprocessor/benhur-lattice-20261130/artifacts/bar-line-5fc9fbbc/logs/vp.log` at source pin `5fc9fbbc3a6bf02d08b02ec869739c008fa03fce`. Find the `Alpha preview queue stall` and `Alpha frame pacing trace` rows for source 941 and the corresponding `VP output trace row` at 16:22:02. The subsequent counter trial is `bfbde9aa818d132cd1e38246645bb81bf183939a`. Keep its reported worker spikes separate until source and output identities are available for them.

## Deadline evidence required for the queue decision

In the incident log, 35 queue-stall records show startup prefill off, a converted head and release on enqueue. Of these, 32 waited at depth three for four (11.686–31.378 ms) and three waited at eight for nine (4.630–11.874 ms). These are logged incidents. Use a continuous output sample for rates and percentiles. Source 941 was 39.016 seconds past the logged transition. Its intended deadline and absolute GPU completion time are unavailable.

- For each scheduled output, record its identity, new-frame or Smooth Motion repeat classification, and intended deadline on the monotonic clock **before any queue wait**. Derive the deadline from the active cadence and its phase. Carry it unchanged through enqueue wakes, retries and submission. Track an unsubmitted due output explicitly. Re-anchor on genuine timing resets and report startup prefill separately.
- Compute **submission margin** as intended deadline minus the CPU submission timestamp. Compute **GPU margin** against the same deadline using completion of that output's final required GPU work, correlated to the same clock and output ID. Positive values are early and negative values are late. Collect GPU timing asynchronously through bounded, nonblocking reads. Leave GPU margin unavailable when completion or clock correlation cannot be verified. Stage durations and the time a polling thread observes completion cannot establish the completion timestamp.
- For a rolling 10 seconds of output deadlines, show the worst (minimum) margin and late-output count separately for new frames and Smooth Motion repeats, for submission and verified GPU completion. Show sample coverage, pending or unavailable GPU observations, and due outputs without a submission. Attribute delayed GPU results to the original output window. Keep actual display timing separate.
- Record head conversion readiness, wait start, reserve depth and target, release time and reason, and actual submission for the same output. Flag a converted head held for reserve followed by late submission. Distinguish a deadline crossed inside the wait from one already missed on entry or crossed during subsequent preparation/rendering. A verified early completion clears that output of a deadline miss even if the reserve consumed substantial time. An early submission alone establishes only submission margin.
- Keep capture and presentation advancing during measurement. Check instrumentation off/on under matched playback and report any added critical-path cost. Retain startup prefill and test any steady-state reserve change independently.

## Review and acceptance

1. Reconstruct that output and representative healthy and slow outputs on one monotonic timeline. Record input arrival, conversion readiness, queue eligibility and release reason, worker start and finish, renderer submission, and presentation where observed. Separate startup prefill, steady reserve, a missing or unconverted head frame, and a late optional subtitle result. Check whether a ready frame actually had an earlier scheduled output due while the renderer waited.
2. For the expensive workers, identify the job, thread CPU time, elapsed time, overlap, and any dependency or contention on the required video path. Report source-frame and output-frame budgets separately. For steady intervals give sample count, p95, p99, worst case, interval between distinct source submissions and output deadline misses. Where timing permits, calculate headroom against the intended deadline. Mark unavailable display timing explicitly. Review whether OSD labels and sample windows let the viewer distinguish processor usage, waiting and deadline headroom.
3. Compare matched, warm 23.976/24 fps material with source-paced output and Smooth Motion at approximately 60 Hz. Include repeated outputs, a steady cue, a changing cue and a subtitle-off control. Keep native HDR peak analysis and other rendering settings fixed. Compare enhanced logging off/on with the same OSD state, record explicit trace switches, and separate startup, fullscreen/profile/settings changes, seeks, pauses and input resyncs from steady playback.
4. Deliver evidence for each conclusion: how frequently worker spikes delay an eligible output, how often reserve waits explain excess submission intervals, and what headroom remains. If the existing telemetry cannot distinguish these causes, identify the smallest bounded timing probe needed. Recommend retaining the policy or testing one focused change with a rollback point. Any proposed change must preserve live source progression, subtitle and movie framing, required cadence and startup recovery, with bounded latency and no deeper queue to mask a stall.

Reuse the critical-path measurements from VP-0234, subtitle verification work from VP-0232 and presentation-depth context from VP-0211. This story owns attribution at 24 fps and the resulting queue-policy decision.
