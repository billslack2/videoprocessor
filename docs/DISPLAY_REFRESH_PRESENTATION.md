# VP Renderer presentation controls

## Who controls presentation

| Playback mode | Who chooses the next picture | What limits submission |
| --- | --- | --- |
| Ordinary progressive HDMI | VP dequeues the next ready source in order. | The configured source reserve and DXGI presentation capacity. |
| Smooth Motion actively mixing | The temporal renderer selects timed inputs for each output. | The existing temporal schedule and DXGI capacity. |
| Every-refresh requested and eligible | The matched-rate clock can select a new picture or reuse a completed output. | The bounded refresh schedule and DXGI capacity. |
| Deinterlacing | The selected deinterlacer determines field or frame output. | Its output cadence and DXGI capacity. |

VP keeps the capture timestamp with each source. On the ordinary path it
uses that timestamp to measure age. It does not sleep until that timestamp
or correct a rate mismatch by synthesizing a schedule. A 24 fps input on a
60 Hz display can therefore show natural holds with Smooth Motion off.

Conversion runs on its own worker. The render thread can prepare the current
upload before waiting for DXGI capacity and offer the successor to the transfer
worker. It releases the render lock during the wait and rechecks the source and
output lifetime on return. A missed transfer uses the current source directly.
The render thread still owns the immediate context, libplacebo rendering and
presentation. Only the optional matched every-refresh mode can hold an
already rendered picture for a timestamp deadline.

## Queue and Display controls

These two VP Renderer settings apply to all profiles. Applying a change to
either setting restarts VP Renderer.

- **Queue → Presentation queue depth** sets the maximum number of pending
  device presentations, including repeated pictures. Higher values can absorb
  short stalls but add latency. The setting is independent of the capture
  queue's capacity, target and lookahead. Set `presentation_queue_depth` from
  1 through 8 in each Queue profile. Profiles inherit missing settings from
  the first profile. If no depth is defined, VP uses the legacy `[general]`
  value or 2. A depth change rebuilds the VP Renderer swap chain.
- **Display → Present on every display refresh** allows repeats of final
  processed output when progressive input and display rates match and temporal
  processing is inactive. The `[general] present_every_vsync` key defaults to false.

DirectShow/madVR retain their own presentation policy. Absent keys preserve the
old device-latency request of two and ordinary source-paced presentation.

The D3D11 device limit is set and read back before swapchain creation. Normal
flip chains allocate that limit plus one buffers, matching bundled libplacebo;
diagnostic bitblt uses one. `VP presentation queue` records the requested and
applied device limit. Neither the limit nor buffer count reports queue occupancy.
A rejected limit fails initialization rather than silently claiming it applied.

Every-refresh mode uses interval-1 DXGI presentation and its bounded queue for
backpressure. Several calls can fill the queue before a call blocks: this is not
a per-vblank callback. An interruptible emergency wait caps software workahead
at the configured depth when Present returns too quickly. It releases render
and queue locks and rechecks the scheduling lifetime; it is not a vblank event
or a replacement for normal Present pacing. Valid, stable DXGI statistics can
discipline the next queued-slot estimate using mpv's guarded queue-tail calculation.
Missing, zero, disjoint, stale, future or implausible statistics are rejected.

Cadence classification compares paired DXGI sync-count/QPC deltas with the
selected display rate, never with source FPS. A minimum 200 ms window, at least
five unique intervals and 80% agreement outside a 3% tolerance identify a
reported mismatch. These are VP heuristics. Microsoft warns that frame
statistics can be unreliable on multiple monitors; agreement does not certify
physical scanout. Absolute sample age must be no more than the larger of
250 ms and three target periods, and sample timestamps cannot be in the future.
The guarded DXGI queue-tail phase estimate applies the same age limit. Invalid
ages clear its accumulated qualification, so fresh observations must establish
agreement again before feedback can shift the local clock.

A mismatch suppresses cached repeats and returns to source-paced capture.
Swapchain recreation additionally requires three distinct successful-submission
serials that each needed a workahead wait greater than a quarter target period.
They must span at least one period and all be within 500 ms. Repeated CV wakeups
cannot add evidence. Output, source, profile, depth or clock reanchors retire
this evidence; only the mismatch's own fallback reset preserves a qualified
request. The current containing output must also match the negotiated monitor.
Each attempt consumes its evidence. At most two attempts are allowed per
persistent episode, with a two-second cooldown; further stats-only mismatches
continue source-paced playback. With a deep queue, fallback can occur before
three clamps, deliberately avoiding an uncorroborated rebuild.

Repeats resume after 500 ms of fresh DXGI agreement; five seconds of agreement
replenish the attempt budget. A rebuild is logged with timing_verified=0 until
later observations arrive. This local recovery policy is experimental: neither
upstream player code nor the CPU tests establish that rebuilding repairs the
Windows compositor or physical HDMI timing. User settings and capture PTS
remain unchanged.

The host continuously estimates the selected output's rate from QPC timestamps
after `IDXGIOutput::WaitForVBlank`. These timestamps include worker wake latency;
they support a filtered rate estimate, not exact scanout phase. The estimator is
seeded from the selected target's nominal rate. DWM composition timing is not
used to seed or timestamp this output-specific measurement. A failed wait or an
unusable successive wake interval invalidates the measurement generation and
backs off for 100 ms, with an earlier wake on target changes. Wakes from an old
target generation cannot publish timestamps or rate evidence for the new one.

For the optional matched-rate mode, source PTS chooses pictures and an output-slot
estimate controls repeats. Clock drift and late sources can retire due source frames while
preserving the configured source-queue reserve. Elapsed slots are not repaid with
a catch-up burst. Frozen/backward/implausible timestamps use a monotonic
sequence/rate estimate anchored once per source generation; raw capture ticks
remain available in telemetry. If neither timestamp nor rate can be estimated,
repeat pacing falls back to the ordinary source path rather than starving it.

Final output is copied to owned GPU storage, independent of capture/backbuffers.
Repeats preserve pixels, overlays and dithering without repeating conversion,
tone mapping or source/subtitle analysis. Smooth Motion still chooses temporal
pixels. Deinterlacing alone keeps the selected field or frame cadence at every
display rate. Windows can hold a displayed picture across intervening refreshes.

When Smooth Motion actually engages mixing, it already produces display-rate
outputs and owns cadence. The every-refresh preference stays saved/checked but
its separate repeat clock, cache and source-retirement policy are bypassed.
When Auto bypasses mixing, the repeat preference applies only to matched
progressive input. Presentation queue depth applies in both cases. The log names the active cadence
owner and requested/effective every-refresh states.

Resets, resize/output changes, pending profile/shader/LUT changes and visibility
changes retire the cached repeat path. Already submitted frames may drain from
the bounded driver queue. During a source stall, an output change can stop new
repeat submissions until a new source can be processed; the displayed image can
remain held by scanout. Queued output can cover a short future-render stall only
within the available queue lead; no finite depth covers arbitrary rendering stalls.

`VP display refresh` logs repeat/source-retirement counts, feedback acceptance
and timestamp-fallback state. Successful Present and software slot cadence are
not proof of HDMI scanout or source-to-display latency. See
[the source comparison and qualification report](VP-0211_PRESENTATION_REVIEW.md).


Source eligibility includes a small timestamp precision allowance: the larger
of one capture-clock tick and 10 microseconds, capped at 100 microseconds.
The 10-microsecond minimum covers the observed DeckLink hardware PTS grid even
when its API timebase is 1 MHz. This prevents rounding at a refresh boundary
from inserting a cached repeat followed by discarding the adjacent source.
It preserves cadence phase and genuine rate drift; it is not a half-refresh
advance or a video speed adjustment. The same allowance applies to source
selection, stale-source retirement and nonmixing temporal output checks.
Repeat diagnostics include `next_pts_lead_ms`, `pts_tolerance_us` and
`queued_sources`. These CPU submission records do not prove HDMI scanout.


Live profile-change testing showed that precision alone was insufficient: raw
capture phase moved by up to about 1.14ms, causing an eligible successor to be
used as evidence for dropping its predecessor. Source selection now uses two
boundaries around the unchanged slot clock. A source is eligible up to 3ms after
the nominal slot; its successor may justify retirement only when it is more than
3ms before that slot. At high refresh rates this band is capped at one quarter
of the refresh interval. The separate 10-100us timestamp precision value remains
reported, while `decision_band_ms` reports the actual selection/retirement band.
This limits early selection in matched-rate mode and leaves long-run drift visible.

After an output profile change, one successful changed output pays shader/driver
warmup, then VP resets its internal repeat clock and cache eligibility once.
The following source anchors the replacement cadence. The log reports
`VP display cadence restart ... hdmi_resync=0`; no display-mode change is requested.
Failed presentation does not consume the pending restart. Subtitle packet data,
source PTS, capture Queue/lookahead and NLS pixels remain unchanged.

## Diagnosing a hitch on a shared desktop

When latency or motion looks wrong, compare the VP submit time with the
interval between actual display changes reported by Windows. VP's five-second
flip summaries provide process, swap-chain and performance-counter boundaries.
The renderer only counts adjacent, uniquely attributed DXGI display samples on
a verified output. A value of `two_refresh=-1` means unavailable. On a shared
desktop use the external tool below. It runs separately and never steers playback.

Read the latest settled VP summaries without starting a trace with
`python tools/measure_vp_presentation.py --status --seconds 60`. The report
covers whole windows within the latest playback epoch. Check `last_window_end`
for freshness and `covered_ms` for the actual duration. Older logs lack exact
timing boundaries, so the tool skips ten seconds of summaries on those builds.
Null display readings indicate missing evidence. The source FIFO count is
measured after dequeue. It cannot tell how many frames are pending in Windows.

With Python 3 and Intel PresentMon CLI 2.6.1, run either command from this checkout
after VP has logged at least one flip window. Use the actual path to the executable.
The first command captures in a temporary directory and prints a JSON summary.
The second reads a saved trace collected with `--v1_metrics --qpc_time` and display
tracking enabled.

~~~powershell
python tools/measure_vp_presentation.py --presentmon C:\Tools\PresentMon-2.6.1-x64.exe --seconds 60
python tools/measure_vp_presentation.py --csv C:\Temp\vp.csv --log C:\Temp\vp.log
~~~

By default the tool uses the latest PID in `C:\Videoprocessor\vp\logs\vp.log`.
Use `--pid` for an earlier session. Only complete matching windows starting at
least five seconds into a generation/output epoch qualify. Partial windows,
other swap chains and count mismatches contribute to `excluded_pid_rows`.
A short capture can miss an event at either end. A trace from an older build
without the new log fields requires an already settled recording and explicit
`--pid 1234 --settled-chain 0xABC --hz 59.94` with the actual values.
This mode provides no VP source identities or automatic warmup filtering.

- `long_submit` and `long_display` count separate intervals over 1.5 refresh periods.
  A queued present can cover a late submission. A long display interval refers
  to the previous displayed frame, even if Windows discarded a present in between.
- `dropped` counts PresentMon discards. Mode changes are context, and a nearby
  flip transition alone cannot establish the cause of a hitch.
- `input` is inferred from submission order only when counts agree and the VP
  window is contiguous, non-temporal and free of skips or repeats. A null
  identity means unknown. The report includes the first 30 relevant events.
- Present-to-display statistics use only displayed presents with valid positive
  latency. This measures the delay after the Present call, separate from the
  interval between display changes and the source's time inside VP.
- These observations describe Windows display events. Neither source motion nor
  the projector's physical scanout is measured by PresentMon.

### Reading a recovery incident

For matched progressive input, the bounded history also records submit gaps
over 1.5 refresh periods with every-refresh scheduling disabled. A gap means a
late CPU submission. Use the Windows trace to check display changes separately.
The first displayed result in a trace has no verified predecessor. Starting a
trace can itself perturb playback. Check incidents at capture boundaries before
attributing them to steady playback.

Each marked row gives the input and selected source, slot-ready, submit and
swap-end performance counters and their frequency. Compare the slot wait with
work after admission. The preview and dequeue waits, active pre-render work,
render lock, preparation, render and Present fields help locate a stall.
Lookahead is included in active pre-render time and upload is included in
preparation. GPU work overlaps CPU work. Avoid summing nested counters or
adding GPU time to wall time. Negative stage values mean unavailable.
The trace reuses existing measurements and adds no new wait or readback.

The five-second flip summary keeps the full `over_budget` count.
`over_budget_within_after_queue_wait` counts its subset that falls within one
refresh after removing the measured time until the same source became eligible
for dequeue. This wait can include conversion or queue readiness. Lock and
wake delays remain charged. Unknown eligibility gives no credit. Both counters
are diagnostic only and retain the original playback decisions.

The queue wait must belong to the same input and reserved DXGI slot.
`slot_excluding_eligibility_peak_ms` is the maximum after subtracting that
wait from each individual sample. `eligibility_peak_ms` is the largest
verified wait and may come from a different frame. The remaining time
includes scheduling and blocking as well as rendering. An otherwise normal
slot exceeding budget solely due to verified eligibility time no longer
uses an incident entry. Genuine submission gaps remain eligible for logging.

Dialog size notifications apply to the operator window. When VP renders into
a separate fullscreen host, that host supplies its own size notifications.
A dialog resize must leave fullscreen timing and the output epoch intact.
Windows display changes still request output negotiation. DirectShow keeps
its existing notification behavior.

### Asynchronous planar transfer and crop preparation

VP Renderer enables the transfer worker, startup queue correction and
prospective crop recheck by default. A direct launch needs no environment
settings. The following per-process overrides are for comparisons.

| Variable | Effect |
|---|---|
| `VP_ASYNC_PLANAR_UPLOAD=0` | Disable the transfer worker and its queue correction. |
| `VP_TRIAL_QUEUE_SETTLE=0` | Disable startup and recovery correction while retaining the worker. |
| `VP_TRIAL_CROP_HANDOFF=0` | Run the existing independent crop recheck directly. |

Older test launchers can remove `VP_EARLY_UPLOAD_FRAMES`,
`VP_TRIAL_STARTUP_OVERLAP` and `VP_RENDER_AHEAD_FLUSH`. These variables are
ignored. They no longer replace the worker, shorten the initial queue or
force an extra GPU flush at handoff.

Crop preparation uses a bounded worker. Only the exact source and matching
retention request may consume the result. A miss uses the existing direct
check. Detection criteria and movie framing are unchanged.

The transfer worker handles already converted P210 and P010 on matched,
progressive, source-driven D3D11 output. Native planes, packed RGB, temporal
output, unsupported dimensions and invalid DV tunnel pictures retain their
current paths. Valid DV still requires its own source metadata.

For asynchronous planar uploads the conversion worker can prepare the
current draw and the next two sources if they are already queued. Larger
conversion windows retain their configured depth. This adds no queue
entries, startup delay or wait for a future source.

The renderer snapshots the first two available converted source references
without waiting for the queue mutex. It can issue a ready copy for the head
before waiting for DXGI capacity, then offer the successor to one worker.
The worker only copies CPU bytes to memory already mapped by the renderer.
Three reusable staging pairs allow previous GPU transfers to finish. The
scene renderer also tries to allocate a spare pair at startup. At 3840x2160
P210 the three pairs and the destination textures use about 127 MiB before
driver padding. The optional spare costs another 32 MiB. Both paths keep
one worker job, one destination and the same number of queued sources.
The renderer retains the immediate context and uses a
nonblocking map. On a miss the existing upload still uses the exact current
payload. No previous frame is held for the worker.

At scene renderer startup the context owner tries to map each new staging
pair once without waiting. The same upload worker writes the spare first,
then the normal pairs, yielding to a real job between chunks of at most
64 KiB. A real job takes permanent ownership of its pair from warmup. The
first upload overwrites both planes before either is issued. The warmup
never submits work to the GPU.

`VP transfer warmup` reports mapped, fully warmed and early-claimed masks
(bits 0 through 2 are regular pairs, bit 3 is the spare). A missing map
uses the original path. The last stale copy and peak offer-to-ready job
report pair index, use number, warmup status, worker thread CPU time and
cycle count. Thread accounting can be coarse. Compare the QPC wake and
copy durations separately. A small CPU time alone cannot prove preemption.

`VP transfer worker window` reports offers, copies before slot admission, busy
or stale jobs, map misses, failures and peak costs. Only `VP async flip window`
counts successful submissions. `transfer_fallbacks` counts eligible direct
uploads, and `fallback_cpu_peak_ms` and `fallback_peak_source` identify the
slowest one. `fallback_long_submits` and `fallback_over_budget` count
coincidences on those submissions. `long_submits`, skipped sources, repeated
sources and Windows display intervals answer separate questions. Use settled
windows for playback comparisons and inspect startup separately.

Each offer checks the three regular pairs before using the spare. Only
a busy or reserved pair permits trying another pair. A mapping error ends
the attempt. If the pool or worker is busy, or conversion is still
pending, the render thread can try once more after its normal DXGI wait.
It takes a fresh snapshot and protects a job for the current source while
checking the successor. Neither pass can wait for the worker or introduce
an extra frame of lead.

`busy_pairs` counts individual busy results. `map_miss` counts passes where
all pairs were busy. `alternate_maps` counts successful maps after skipping
a busy pair. `retry_offers` counts successor jobs accepted on the second
pass, and `after_slot` counts copies issued for the current head there.
Worker windows and submission windows have independent boundaries. A retry
can succeed after a miss, and an accepted job can still miss its deadline.
Use the incident row's `transfer_reason` to distinguish a busy pool, busy
worker, unfinished copy, failed map or no recorded offer for that source.
The status tool weights callback-to-submit time by valid source samples.
Compare it alongside queue occupancy and Windows display timing.

For the isolated handoff probe, compile `tools/benchmark_d3d11_planar_stage.cpp`
from an x64 v143 developer prompt using `cl /O2 /MD /EHsc /std:c++17 /DNOMINMAX
/I src/VideoProcessor-Lib tools/benchmark_d3d11_planar_stage.cpp /link d3d11.lib`.
The probe uses synthetic 60 Hz input, a hardware device and test-only flushes
and readback outside the measured sections. Measure live HDMI separately.

### Startup and recovery reserve

On eligible matched progressive playback, VP protects the configured number
of future sources after dequeue. It primes the source queue and available
presentation slots within the existing capacity. During startup or genuine
recovery, consecutive observations of excess reserve under DXGI backpressure
permit a single bounded correction. The controller disarms once settled.
Check `VP transfer worker` for `settle_reserve=1` and compare `fifo_after` in
settled windows with the source target. A target of four can appear as four
or five in the OSD as captures arrive.

On matched progressive input, Smooth Motion Auto uses the same reserve as Off
while mixing is bypassed. VP can prime from the HDMI mode and display rate
before the measured capture rate is available. Active mixing, deinterlacing
and every-refresh presentation exclude this path. An integer multiple such
as 24 fps on 120 Hz can bypass mixing but does not qualify as a 1:1 match.

For example, with a reserve of four and three slots, the normal startup
target is seven sources if capacity allows it. Matched 59.94/60 Hz worker
playback can start with six on a new output when preroll and lookahead fit.
Repriming a live output restores seven. This special initial stock does not
change the steady reserve or limit the separate startup delay check to 60 Hz.

### Reading the queue

The status tool splits callback-to-submit time at the dequeue. The first part
includes source waiting, conversion and work done before removal. The second
ends at the start of Present. Neither includes the subsequent display wait.
`preview_future` reports available successor counts at the earlier preview
snapshot. The number of actual attempts and completions is separate. A queue
above the target plus the current input trips the existing preview backlog
guard even when the queue depth stays constant. Count those observations
independently of skips, stale recovery and the asynchronous outward worker.

## Observed presentation in the OSD

The **Present** row shows the most recent Windows presentation mode for
the live VP Renderer output. An Independent Flip can become Composed Flip
while **Surface** still says Fullscreen. An embedded window normally uses
Composed Copy (GPU). If the observer lacks a fresh match, the row shows
only the swapchain model, for example **Flip (swapchain)**. The separate
**- Present** timing under Delay is measured in milliseconds.

**Signal** reports NVIDIA BT.2020 signaling, including pending requests
and failures. VP hides the row when the driver status is blank or no
signaling was requested. Driver acceptance cannot verify the HDMI wire.

## Per-frame budget in the OSD

**Frame (5s)** shows the average and longest render time over five
seconds of matched presentations. Each total includes the submission work
below and any time still needed for that frame's GPU presentation packet
to complete. Work completed during submission is counted once. The time
waiting in the display queue after completion is excluded.

If observation stops, the OSD can show the previous complete window with
its age for up to 15 seconds on the same output. A few new measurements
cannot replace that window. Once it expires, a shorter reading is marked
"Partial". The observer still clears invalid measurements immediately.
Historical values are never used for presentation or correction.

**Headroom (5s)** shows the average and smallest remaining time over those
same frames. Each sample uses its own render budget minus its total.
For example, a 43.71 ms total at 23.976 Hz leaves about -2.00 ms. A negative
margin can occur while the next frame is already in progress. Use the
display counters to check for an actual missed refresh. Unavailable or
stale completion timestamps show dashes.

**Submit (5s)** shows the average and maximum time the renderer spent
submitting frames over five seconds of matched Windows display events.
The maximum and its budget percentage belong to the same frame. At 23.976
fps, 4.00 ms uses 9.6% of the 41.71 ms budget. A slow submission can exceed
100%. Check actual output counts and gaps to assess playback continuity.

For flip presentations VP measures from the DXGI slot opening to Present
return, excluding measured queue eligibility and deliberate handoff waits.
**Timing (5s avg)** separates two durations from that budget.
**Sync wait** is the time excluded when a graphics queue wait blocks a
packet from the presenting thread inside this draw and ends at a measured
refresh of the same Independent Flip output. Zero means VP confirmed no
such wait. Other waits remain in the submission measurement.
**Packet lag** measures time from Present return until the matched packet
completes. That interval can overlap the next draw. Adding it to each
submission would overstate the time needed between successive frames.

The two-second CPU rows report the renderer thread's average CPU time,
average elapsed time off CPU (including waits and preemption), peak wall
time and call count. Prep is a subset of drawing. The five-second sync
wait estimate uses a different set of frames, so subtracting it from the
two-second off-CPU average would be unreliable. GPU timestamps measure
elapsed time between commands and can include stalls. The GPU span as a
percentage of the budget is separate from hardware utilization.

On ordinary direct flip draws, VP leaves the first backbuffer write to
libplacebo's output pass. This keeps display ownership waits out of the
command stream preceding the same-frame HDR histogram readback. The output
pass clears an opaque black border on partial destinations. Diagnostics,
temporal draws, custom borders, blending and failed draws retain explicit
clears. Check the VP output matte entry, new frame timing, Present time,
display delay and source progression together when comparing runs.

A windowed composed copy has no waitable slot. VP reports draw cost
against the render budget, including for 24p on a 60 Hz desktop. Packet
lag starts at submission and ends at copy packet completion. This excludes
subsequent VSync waits inside Present and the desktop composition queue.

The V7 observer supplies the five-second minimum headroom independently
of the peak render duration. V5 and V6 still provide total render time and
average headroom. V5 lacks the separate submission and wait measurements.
The OSD log retains its previous submission fields and adds render_avg_ms,
render_max_ms, headroom_avg_ms, headroom_worst_ms and worst_available.
Use frame_samples to check coverage. A negative margin is valid.

The observer log retains separate ten-second minima. Its flip margin
includes queued frames and can exceed one period. It measures time from
packet completion to the preceding screen event plus one output period.
It does not measure per-frame capacity or the panel's response time.

The OSD shows dashes without fresh matched packet evidence. Flip timing
requires matched rates or Smooth Motion. Copy timing never supplies flip
minima or correction evidence. Output changes and trace resets clear the window.
The observer calculates these statistics in the background as Windows
delivers events in batches. They never control playback.

## What the display observer can change

The observer correlates VP submissions with Windows display events off the
render thread. An observation belongs to a source generation, output epoch,
settings revision, viewport and swapchain. Delayed events, a changed output
or missing coverage cannot by themselves authorize a correction. Screen time
is the Windows display event. It excludes any later projector processing.

| Consumer | Maximum age of the screen event | Behavior |
| --- | --- | --- |
| OSD delay | 3 seconds | Use the latest matching measurement, otherwise try the presentation estimate. |
| Startup check | 750 ms | Check once for a spare slot if source and presentation evidence agree. |
| Scene correction | 1 second while learning, 500 ms to act | Recheck the current cut and the latest counters before acting. |
| Delay action | 750 ms | Publish only a stable measured value after startup, with no estimated fallback. |

The 200 ppm rate check distinguishes 23.976 from 24 and 59.94 from 60.
A different 2,000 ppm margin is used only in queue recovery and to judge
an existing hardware credit. It cannot select a new cadence. A change of
both clocks together invalidates the previous delay reference.

### Native resolution

Select **Native resolution** in Output Display or set `mode_policy: native`
in that profile. Enable refresh switching for fullscreen playback. VP asks
Windows for the preferred pixel dimensions of the physical output hosting
the video. It ranks progressive modes at that size using the input rate. If
the display lacks a compatible movie rate, VP tries the current refresh at
the preferred resolution. Embedded previews cannot request a native switch.

VP verifies both the desktop and the outgoing signal, even when the refresh
already matches. It saves the previous desktop size, signal and timing for
restoration on exit. A separate preview can retain an unchanged dedicated
output with switching set to Always. An unavailable target, a shared source
or missing mode can prevent a switch. Check the Surface and Resolution rows
in the OSD. A GPU scaling line means the desktop and signal sizes differ.
The Auto and Advanced policies retain their existing behavior.

### Delay settings per queue profile

The VP Renderer has two independent checkboxes on **Queue**. Both default
to checked. Changing the first queue leaves other profiles alone. An older
file with an explicit `[general] optimize_startup_delay` supplies the fallback
for both settings until the selected queue supplies its own value. Applying a
change restarts VP Renderer. The audio settings, configured source reserve,
presentation depth and scene correction settings stay unchanged.

- **Optimize startup and resync delay** (`optimize_startup_delay`) checks
  for excess delay during initial playback and after HDMI reacquisition.
- **Correct delay after presentation changes** (`correct_presentation_delay`)
  checks for excess delay after a surface or flip transition, preview restore
  or a recovered late presentation slot. If desktop interruptions keep
  triggering recovery skips, clear this box to keep startup optimization
  while accepting that an extra frame of delay may remain during playback.

For example, this profile keeps only the startup and HDMI checks enabled.

```ini
[queue.Film]
optimize_startup_delay: true
correct_presentation_delay: false
```

Neither option disables ordinary overflow or stall recovery. The log records
both effective values under `VP delay policy`.

#### Startup and HDMI resync

On the first eligible submission at the live warm-up boundary, a source
reserve still above target can reopen the normal bounded settlement check
once. The initial queue may have settled before fullscreen reveal. Only
persistent excess under backpressure and ready contiguous input can lead to
a counted recovery skip. Ordinary phase variation at target depth never
triggers that check. Resetting the statistics manually does not rearm it.
Before display measurements arrive, timeout recovery uses the same cached
output rate as queue admission.

After live warm-up, matched progressive playback with a settled source reserve,
three presentation slots and Independent Flip can qualify. VP needs at least
four distinct measurements over three seconds. A high total with a normal
post-Present delay can qualify for a single source advance if the independent
capture callback clock also shows an extra frame. The live queue must have
one spare and the following source must be ready. Verification requires a
one-frame decrease in total delay with steady presentation delay. Scene
correction waits for a valid baseline before learning its target.

Hardware capture precedes delivery to VP. At the normal delay boundary,
the observer checks the callback, dequeue and screen timestamps for the
same settled source. A frame dequeued at the target reserve can qualify
if the draw through Present takes at most one period and callback to screen
fits within the reserve plus one draw and three presentation slots. The
learned target still includes capture delivery time. Missing or contradictory
timestamps cannot authorize this exception. The observed delay log includes
`callback_screen_ms` and `callback_dequeue_ms` when available.

Ordinary phase variation and Composed Flip cannot trigger a startup
correction. A new HDMI session can arm a new check.
Resetting the OSD counters or changing a viewport cannot.

For an extra post-Present refresh, VP rechecks the monitor, queue head and
measurement before dequeue. It can
retire one already signaled spare slot without waiting or replacing the live
swapchain. Only a measured improvement in both presentation and total delay
counts as verified. A missing spare or inconclusive result ends the check.
Look for `VP startup flip` in the log.

#### Presentation changes

A successful timeout fallback in matched progressive worker playback
accounts for one late DXGI signal inside the existing wait budget, even
when correction is disabled. If that wait also times out, VP ends the check.
With presentation correction enabled, the next valid slot on that chain
or a measured return to Independent Flip can reopen the bounded reserve
check at film and higher rates.
The transition alone cannot retire a source. Existing backpressure,
continuity, age and conversion checks still apply, and any skipped sources
are counted as recovery drops.

When Composed Flip changes to Independent Flip, VP checks for delay that
moved into the source queue. It can recognize the change from successive
fresh PresentMon modes on the same output even if a batch omitted the
transition timestamp. For five seconds it compares capture age with
distinct displayed sources. A correction requires sustained excess source
delay and a ready successor that preserves the configured reserve. If the
delay after Present is also elevated, VP requires an extra queued source
after dequeue and at least one extra period of callback age. A longer
wait after Present alone cannot cause a skip. VP can retire at most two
sources, one at a time, and verifies a one-frame improvement before a
second skip. Each step needs
fresh evidence after the preceding correction. On a brief return from
composition, a wait during the draw can also qualify if PresentMon ties
the wait to the display and the prior direct output confirms the extra
delay. See VP flip transition and VP source reserve in the log.

With scene detection enabled and a learned matched-rate reference, the
scene controller owns discretionary correction instead of this short
transition check. Queue overflow and stalled video retain their separate
safety handling.

After one verified backlog retirement, Reconstruction can still use a
completed scan for the exact next source when the picture bounds and
analysis settings agree and that scan verified local glyph pixels. A
new source, a profile or format change, or incomplete evidence disqualifies
the result. This does not carry over a prior cue, cleanup or movie framing.
Video submission never waits for a replacement scan.

### Optional scene correction

`[general] scene_detect` defaults to false. When enabled, VP loads the
scene-enabled renderer and observer at construction. The ordinary renderer
excludes the scene correction code. Both use the same presentation path.

Scene correction uses the same reserve eligibility and requires matched
measured capture and display rates. When Auto starts mixing, correction
discards its reference. Returning to matched bypass requires fresh evidence.
The `VP display cadence owner` log records the reserve policy as mixing
starts or stops. Check `settle_reserve` alongside `enabled` and `base_ms` in
`VP cut evidence` to distinguish queue eligibility from a learned delay.

Correction learns a reference from distinct displayed sources. It requires a
confirmed change in delay, a fresh cut and prepared pixels. A drop needs its
successor ready. A repeat needs room in the queue and reusable current planes.
A new Windows hold, discard, repeat or loss of observation can invalidate the
decision. The renderer verifies the effect before authorizing another step.
The OSD separates planned corrections from unplanned outcomes. A submit gap
alone is insufficient evidence of either.

During matched playback there is no time limit after a taskbar or flip
event. Each confirmed boundary can correct one frame in the measured
direction. VP checks the next displayed sources for a one-frame change
and waits at least five seconds before considering another boundary.
Larger offsets above 3.5 frames require consistent direct display timing
near a whole number of refreshes. A viewport-only change on the same
input and output keeps the target and any outstanding verification.
Reports for the previous viewport cannot authorize a new action.

When the delay indicates a likely drop, the upload worker can prepare
the following source while the current frame draws. The completed next
source stays in the staging pool until needed. While waiting for DXGI,
VP can also wake when the worker finishes the current source. That signal
allows another upload attempt without granting a presentation slot. DXGI
takes priority when both signals are ready. If the current source was
already issued but the successor could not be mapped, the renderer can
retry on existing DXGI wait timeouts with the exact same current source
and its immediate successor. It never waits for an upload or replaces an
outstanding job on these retries. No capture slot or timer is added.

A missed upload spends that cut and playback continues. The OSD shows
"Last cut missed (upload)" while the same correction remains due. A new
cut is required. The deferred correction log identifies the target source,
offer pass, offer age and any worker or mapping refusal. The transfer
window reports spare uses and retries with an already resident source.

If VP retires a contiguous range of queued sources during a brief disruption,
scene correction keeps the original delay target on the same input and output.
It discards earlier votes and waits for observations of the retained sources
and three quiet seconds before reconsidering a correction. Clearing OSD stats
also clears the votes. A real resync, rate change, new output or unexplained
source gap starts a new measurement. If Windows already restored the delay,
VP leaves the next cut alone.

After an output reset at matched 60/59.94 Hz, a full capture queue can
still reach scanout one refresh early. Once startup finishes, three
seconds of consecutive independent flips with matching capture, dequeue
and scanout timestamps can establish an adjacent target if adding one
refresh puts the sample inside the normal band. The controller still
requires fresh confirmations, a prepared cut and post-step verification.
A telemetry gap by itself never requests a correction.

Clock drift shows current capture-to-screen delay minus the active correction
target in milliseconds and frames. Positive means late. A repeat or drop
changes the displayed error by its measured effect, leaving any residual
visible. The historical rate in ms/h and the predicted frame interval
remain separate. The cumulative clock offset is diagnostic log data only.

For up to six seconds the OSD can reuse the last valid estimate for the
same signal and output during revalidation. New measured errors take effect
immediately. An observed step invalidates the old correction message.
These display values cannot vote for, verify or schedule a correction.

Matched progressive Independent Flip compares consecutive displayed
source identities with elapsed refreshes. A held refresh and a skipped
source can cancel in timing. The same event never increments the planned
and unplanned rows twice. Verification requires both the intended source
skip or reuse and the corresponding change in measured delay. Ambiguous
observations require a fresh measurement of outstanding error.

Standard logging includes a VP display incident when an observed hold,
discard, unplanned reuse or matched source skip occurs. The observer
matches submissions before inspecting them, so a delayed batch can
still identify the actual affected frame. A planned step alone does
not trigger an incident. The log includes at most six matched frames
before and four after, with the affected frame at relative zero.
An observer gap or output change truncates the surrounding context.
One report per five seconds of submission time is allowed. Further
triggers are counted in the next report. The log is diagnostic only.
The output counters remain the authority for totals.

Use id (submission QPC) to group rows. Screen and packet timestamps
refer to observed presentation and GPU packet completion. Missing
timestamps are zero and missing durations or load samples are -1.
phase_valid qualifies delay minus target. CPU and busiest GPU engine
percentages are periodic system samples, not per-frame timings. The
foreground sample indicates whether VP owned focus and how recently
the foreground window changed. These correlations cannot identify
which application caused an interruption. No images, foreground
window names or other applications' process IDs are recorded here.

The OSD drop/repeat estimate describes how long the clocks would take to
drift apart by one frame. For matched progressive VP playback in Independent
Flip, the UI estimates drift from at least 40 observations of capture-to-screen
delay spanning at least 60 seconds. The drift rate row shows the duration
of the measured fit while it grows. A viewport change on the same output
can retain the previous fit and measured refresh rate when capture,
scanout, present times and source counts prove continuous progress.
The new viewport starts a separate delay segment. Its processing cost
cannot change the slope attributed to earlier measurements.

Scene correction is independent of the OSD estimate. After an isolated
observation gap, the next cut can qualify once direct one-to-one display
progress has been reestablished for a second and three fresh samples
confirm the delay error. Missing observations cannot authorize a step.
An outstanding correction, mode change, Windows intervention or existing
cooldown keeps the original safeguards.

The fallback marked "rates" uses a full ten-minute window of
measured rates. Neither can start the countdown. The countdown requires
ten minutes of qualified display timing, allowing one UI sampling interval
at the boundary. VP retains up to 30 minutes of observations. Overrides
and madVR keep their three-minute rate window.

The scene observer runs at normal process priority. One worker serializes
ETW queries and flushes so a slow request cannot hold the event writer.
The writer sends each health measurement once. Missing health and stale
timestamps still block live decisions.

On a locked shared-display clock, one independent-flip interval more
than 4% and at most 9% off a single refresh can await the next matched
observation in the existing ETW ring. Both steps must advance by exactly
one source on the same verified output, with opposite timing errors of
at most 9% each and a combined error within 2% of one refresh. A second
consecutive pair cannot qualify. No candidate delay is published while
waiting. A confirmed span keeps both measured timestamps and excludes
the displaced middle tick from forecast fits and threshold crossings.
`VP screen clock recovered` records both intervals. An unconfirmed pair
uses the ordinary rejection path. Loss, resets, source changes and real
multi-refresh holds are never repaired this way.

A missed OSD read adds no measurement. When the next UI sample spans
more than two seconds on a validated signal, the trend can continue if
the same output reports every source, display and interval in order.
Capture, present and screen time must agree. The existing ten-second
continuity limit still applies. No synthetic samples are inserted.
The decision affects only the OSD fit. A confirmed frame correction
continues to start a separate delay segment.

`OSD presentation read` identifies failed nonblocking snapshot checks.
`OSD trend read` distinguishes a missed poll from a verified continuation.
`OSD trend recovery` records the first failed check or explicit pause,
the preceding source, measured span, missed reads and retained history.
A resume carries the original reason. A nonzero pause count by itself
does not establish loss of PresentMon events.

A reported observer gap pauses the display fit. After a gap of at most
30 seconds, VP checks the source advance against capture and screen time,
the present timestamps, output identity, counters and delay. Two clean
follow-up observations are required. Each segment has its own starting
delay, so an offset across the gap cannot count as drift. The unobserved
interval earns no time toward the countdown. HDMI reacquisition or a
physical display clock change starts a new measurement.

F12 and the `reset_stats` action restart Stats elapsed and zero the
displayed output drops and repeats, including planned, unplanned and drop
detail counts. The command uses the latest published totals. It preserves
capture counts, scene detections, the observer cutoff, five-second samples, clock
offset, drift history and scene correction state.
A narrow exception applies to a reported gap of up to three seconds
with every source accounted for, unchanged outcome counters and a one-
or two-refresh scanout offset independently confirmed by capture and
submission clocks. A new segment excludes that offset and requires two
fresh confirmations. Coverage remains partial. If no latency target was
learned, a full FIFO with three seconds of paired late timing at 60 Hz
can independently qualify for a one-frame drop at a prepared cut.

When the HDMI signal generation, nominal modes, monitor and QPC frequency
are known and unchanged, the OSD retains measured segments inside its
30-minute window across longer interruptions, renderer rebuilds, profile
changes and scene corrections. It validates three seconds of fresh direct
one-to-one capture, submission and scanout progression within the new
segment when the old and new counters cannot be connected. Neither the
gap nor this validation contributes measured seconds. The measured offset
still shows a queue step. No correction votes or old frame identities pass
between renderer instances. Without confirmed signal identity, the
additional short recovery check remains limited to ten seconds.
This estimate neither schedules corrections nor predicts the next cut.
It cannot measure the projector's internal latency.

### Forecast-assisted scene correction trial

The observer compares elapsed DeckLink input time and elapsed scanout time
for the same continuous, one-to-one independent flips. Two-second block
means at least 15 seconds apart reduce timestamp jitter. Capture and screen
rates and the measured change in delay must agree. The observer publishes
a prediction with the exact scanout sample. A missing or cancelled forecast
leaves the ordinary 0.65-frame correction path available.

Each VP phase forecast records three QPC times. Half a refresh is the
break-even point for correcting the residual delay by one frame. Entry
at 0.525 frames includes a margin above half. The original 0.65-frame
gate stays in the log for comparison. None predicts the existence of a cut. The forecast is issued using observer time, with
at least two seconds to the predicted midpoint. Extrapolation stops at
five minutes to the midpoint. An already displayed event in an ETW batch
cannot validate a forecast. Input phase is capture-to-screen modulo the
measured refresh period. Packet and submission leads describe the last
matched frame, not the panel's physical illumination.

During the last second before entry, a predicted drop can start preparing
a successor through the existing bounded upload path. A repeat uses the
current source planes. Early eligibility requires three fresh measurements
at or beyond entry, matching the forecast within 0.02 frames, on a single
continuous independent-flip output. A new confirmed cut, display credit,
prepared pixels, reserve checks and a final measurement check still apply.
An intervening step invalidates the forecast. No timer forces a correction.

Join VP phase cut and VP phase result to their forecast by id. A cut row
is a proposal. Require the matching VP scene verification to confirm it.
Positive error means late. With entry_seen=1, entry_error_s measures the
observed crossing against the predicted entry and entry_to_step_s shows
the wait until the actual step. A negative gate_error_s indicates an
outcome before the predicted original threshold. For unexpected single
steps compare half_error_s. Report direction separately and include wrong
directions and expired forecasts as misses. crossing_error_s is the first
observed crossing relative to the predicted gate, valid only with
gate_seen=1. An actual step can precede that crossing. The first outcome
consumes the prediction, even if it missed. No step within 60 seconds
after the gate expires it. Count unforecast events, compound disruptions,
cancelled windows and pending forecasts separately. Zero timing fields
with no corresponding observation are unavailable. Discarded presents
alone cannot prove a displayed skip. A gap, target change or loss of
matched independent flip invalidates the observation. A new prediction
requires fresh evidence without changing the playback trend.

### Fullscreen presentation

Windows selects the actual flip mode. Under **Display**, each output display
profile has a `fullscreen_presentation` setting. Choose **Prefer Independent
Flip** (default, `prefer_independent`) or **Windows managed** (`windows_managed`).
This preference
does not change VSync or swap effect. Windows managed leaves fullscreen
detection and window ordering to Windows. VP skips explicit shell registration
and taskbar recovery. Queue delay settings still apply independently.

With Prefer Independent Flip, VP registers its fullscreen window with the
Windows shell. After VP presents live video on the named fullscreen display,
a UI timer checks whether the retracted taskbar has moved above VP.
Advancing capture renews the check even if the display observer times out.
This works with the primary or a secondary taskbar. VP checks the window stack
and can raise its own topmost host without taking focus, moving it, resizing
it or restarting playback. The watch stops on display changes, loss of playback
evidence or fullscreen exit. Windows keeps control of taskbar visibility.

A pointer over the edge, an open or active taskbar, or another window covering
the picture prevents this intervention. After a raise the early check backs
off for five seconds. If Composed Flip persists, the existing recovery can
still try twice and uses the display observer to confirm Independent Flip.
The log distinguishes an early "VP fullscreen edge intervention" from a
later "VP fullscreen flip recovery". Neither guarantees uninterrupted scanout.

### Delay actions

An action subscribed to `renderer.delay_ready` can read `${video_delay_ms}`.
VP requires at least three distinct stable observations across 1.5 seconds
and publishes once per live start. The UI handles the action. Configured
audio delays stay manual unless the user explicitly adds an action.
