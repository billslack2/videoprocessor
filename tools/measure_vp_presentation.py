"""Compare VP submissions with Intel PresentMon v1 display changes, outside the player."""

import argparse
from bisect import bisect_left, bisect_right
from collections import Counter, deque
import csv
import json
import math
from pathlib import Path
import re
import statistics
import subprocess
import tempfile
import uuid


def windows(path):
    """Read only complete VP summaries. Ignore a partial line while VP is writing."""
    with path.open(encoding="utf-8", errors="replace") as log:
        for line in log:
            if "VP async flip window:" in line and " first_submit_qpc=" in line and line.endswith("\n"):
                fields = dict(re.findall(r"(\w+)=(\S+)", line))
                if "temporal" in fields:
                    yield fields


def status(path, seconds):
    """Read the newest uninterrupted set of settled summaries without starting ETW."""
    if seconds < 1:
        raise ValueError("A positive duration is required")
    recent = deque()
    previous = None
    warmup_ms = elapsed = 0
    breaks = 0
    with path.open(encoding="utf-8", errors="replace") as log:
        for line in log:
            if not line.endswith("\n"):
                continue
            if any(marker in line for marker in (
                    "VP build identity: module=host ", "VP async flip partial:",
                    "BlackMagic: HDMI format change/resync", "event=first-live-frame-reveal",
                    "=== VP LOG SESSION START", "Application shutdown owned surface cleanup complete")):
                recent.clear()
                previous = None
            if "VP async flip window:" not in line:
                continue
            w = dict(re.findall(r"(\w+)=(\S+)", line))
            key = tuple(w.get(k) for k in ("pid", "chain", "generation", "epoch", "epoch_start_qpc"))
            if key != previous:
                recent.clear()
                previous = key
                warmup_ms = elapsed = breaks = 0
            span = int(w["window_ms"])
            if span <= 0:
                raise ValueError("Invalid flip window duration")
            if "first_submit_qpc" in w:
                hz, origin = int(w["qpc_hz"]), int(w["epoch_start_qpc"])
                if hz <= 0 or origin <= 0 or int(w["first_submit_qpc"]) < origin + 5 * hz:
                    continue
            elif warmup_ms < 10000:
                # Older logs lack the exact reveal time. Skip two full windows.
                warmup_ms += span
                continue
            # Normal logging may suppress entire quiet windows. Do not join
            # the two sides into a purportedly continuous live sample. Compare
            # window ends so a genuine stall included in window_ms is retained.
            if recent and "last_end_qpc" in w and "last_end_qpc" in recent[-1]:
                hz = int(w["qpc_hz"])
                delta = int(w["last_end_qpc"]) - int(recent[-1]["last_end_qpc"])
                if hz <= 0 or int(recent[-1]["qpc_hz"]) != hz or delta <= 0:
                    raise ValueError("Non-monotonic or inconsistent VP clock within an epoch")
                # GetTickCount64 and swap-end QPC sample slightly different boundaries.
                if delta * 1000 > (span + 250) * hz:
                    recent.clear()
                    elapsed = 0
                    breaks += 1
            w["end"] = line[:19]
            recent.append(w)
            elapsed += span
            while elapsed - int(recent[0]["window_ms"]) >= seconds * 1000:
                elapsed -= int(recent.popleft()["window_ms"])
    if not recent:
        raise ValueError("Waiting for a complete settled summary in the latest playback epoch")
    last = recent[-1]
    def total(key):
        return sum(int(w[key]) for w in recent) if all(key in w for w in recent) else None
    def peak(key):
        return max(float(w[key]) for w in recent) if all(key in w for w in recent) else None
    explained = total("over_budget_within_after_queue_wait")
    raw = total("over_budget")
    intervals = total("display_intervals")
    def mean_ms(key, count):
        if count and all(key in w for w in recent):
            return sum(float(w[key]) for w in recent) / count
    samples = total("callback_samples")
    queue_samples = total("queue_samples")
    return dict(last_window_end=last["end"], windows=len(recent), covered_ms=elapsed,
                requested_ms=seconds * 1000, duration_covered=elapsed >= seconds * 1000,
                coverage_breaks_in_epoch=breaks if "last_end_qpc" in last else None,
                generation=int(last["generation"]), epoch=int(last["epoch"]), last_source=int(last["source"]),
                last_target_hz=float(last["target_hz"]) if "target_hz" in last else None,
                sources=total("sources"), skipped=total("skipped"), repeats=total("repeats"),
                nonadvancing=total("nonadvancing"), fifo_after=dict(Counter(w["fifo_after"] for w in recent)),
                over_budget=raw, within_after_queue_wait=explained,
                still_over_budget=raw-explained if raw is not None and explained is not None else None,
                slot_wait_peak_ms=peak("slot_wait_peak_ms"), slot_peak_ms=peak("slot_to_submit_end_peak_ms"),
                slot_excluding_eligibility_peak_ms=peak("slot_excluding_eligibility_peak_ms"),
                eligibility_peak_ms=peak("eligibility_peak_ms"), submit_gap_peak_ms=peak("submit_gap_peak_ms"),
                swap_peak_ms=peak("swap_peak_ms"), callback_to_submit_peak_ms=peak("callback_to_submit_peak_ms"),
                callback_samples=samples, callback_to_submit_mean_ms=mean_ms("callback_to_submit_sum_ms", samples),
                queue_samples=queue_samples,
                callback_to_dequeue_mean_ms=mean_ms("callback_to_dequeue_sum_ms", queue_samples),
                dequeue_to_submit_mean_ms=mean_ms("dequeue_to_submit_sum_ms", queue_samples),
                preview_samples=total("preview_samples"), preview_backlog=total("preview_backlog"),
                preview_attempts=total("preview_attempts"), preview_completed=total("preview_completed"),
                preview_future=(dict(Counter(w["preview_future"] for w in recent if int(w["preview_samples"])))
                                if all("preview_future" in w and "preview_samples" in w for w in recent) else None),
                long_submits=total("long_submits"), transfer_hits=total("transfer_hits"),
                transfer_fallbacks=total("transfer_fallbacks"),
                fallback_long_submits=total("fallback_long_submits"),
                fallback_over_budget=total("fallback_over_budget"), fallback_cpu_peak_ms=peak("fallback_cpu_peak_ms"),
                last_timing_status=last.get("stats_status"), display_intervals=intervals,
                longest_refreshes=peak("longest_refreshes") if intervals else None)


def read_trace(path, pid):
    chains = {}
    with path.open(encoding="utf-8-sig", newline="") as file:
        reader = csv.DictReader(file)
        required = {"ProcessID", "SwapChainAddress", "PresentMode", "Dropped",
                    "msBetweenPresents", "msBetweenDisplayChange"}
        if not required.issubset(reader.fieldnames or []):
            raise ValueError("Use Intel PresentMon --v1_metrics with display tracking enabled")
        for row in reader:
            if int(row["ProcessID"]) == pid:
                key = int(row["SwapChainAddress"], 16)
                row["line"] = reader.line_num
                chains.setdefault(key, []).append(row)
    return chains


def pair(chains, log, pid):
    """A complete 1:1 window permits inference of input identity by submission order."""
    times = {}
    for chain, rows in chains.items():
        ticks = [int(row["QPCTime"]) for row in rows]
        if any(b <= a for a, b in zip(ticks, ticks[1:])):
            raise ValueError("Non-monotonic PresentMon QPC. Cannot match submissions safely")
        times[chain] = ticks

    for w in log:
        chain = int(w["chain"], 16)
        if int(w["pid"]) != pid or chain not in times:
            continue
        start, end = int(w["first_submit_qpc"]), int(w["last_end_qpc"])
        epoch, freq = int(w["epoch_start_qpc"]), int(w["qpc_hz"])
        if epoch <= 0 or freq <= 0 or start < epoch + 5 * freq or end < start:
            continue
        ticks = times[chain]
        lo, hi = bisect_left(ticks, start), bisect_right(ticks, end)
        if hi <= lo:
            continue
        count = int(w["sources"])
        if hi - lo != count + int(w["repeats"]):
            continue  # partial capture, extra presents or lost trace events
        first = int(w["first_input"])
        linear = (first > 0 and int(w["source"]) == first + count - 1 and
                  all(int(w[k]) == 0 for k in ("skipped", "repeats", "nonadvancing", "temporal")))
        key = (chain, w["generation"], w["epoch"], epoch)
        yield key, lo, hi, float(w["target_hz"]), first if linear else None


def measure(chains, spans):
    stats = Counter(presents=0, dropped=0, long_submit=0, display_intervals=0,
                    long_display=0, mode_changes=0)
    modes = Counter()
    events = []
    display_events = []
    display_latencies = []
    previous = shown = None
    peak_submit = peak_display = 0.0
    for key, lo, hi, hz, first in spans:
        if not math.isfinite(hz) or hz <= 0:
            raise ValueError("A positive display refresh rate is required")
        threshold = 1500 / hz
        chain = key[0]
        if previous != (key, lo):
            shown = None
        for i in range(lo, hi):
            row = chains[chain][i]
            source = first + i - lo if first is not None else None
            mode = row["PresentMode"]
            modes[mode] += 1
            stats["presents"] += 1
            flags = []
            submit = display = None
            if previous == (key, i):
                submit = float(row["msBetweenPresents"])
                peak_submit = max(peak_submit, submit)
                if submit > threshold:
                    flags.append("long_submit")
                if mode != chains[chain][i - 1]["PresentMode"]:
                    flags.append("mode_changes")
            previous = (key, i + 1)
            dropped = int(row["Dropped"])
            if dropped not in (0, 1):
                raise ValueError("Unknown PresentMon drop status")
            if dropped:
                flags.append("dropped")
            elif shown is not None:
                # The interval belongs to the previously displayed frame. A
                # discarded present in between never replaced that frame.
                display = float(row["msBetweenDisplayChange"])
                if display > 0 and math.isfinite(display):
                    stats["display_intervals"] += 1
                    peak_display = max(peak_display, display)
                    if display > threshold:
                        flags.append("long_display")
            stats.update(flags)
            # Film-to-60 cadence can fill the first 30 host-gap examples
            # in seconds. Preserve a separate sample of display anomalies.
            on_display = dropped or "long_display" in flags
            if flags and (len(events) < 30 or (on_display and len(display_events) < 30)):
                event = dict(line=row["line"], qpc=row.get("QPCTime"), chain=hex(chain),
                             flags=flags, mode=mode, input=source, submit_ms=submit,
                             display_ms=display, previous_displayed=shown)
                if len(events) < 30:
                    events.append(event)
                if on_display and len(display_events) < 30:
                    display_events.append(event)
            if not dropped:
                latency = float(row.get("msUntilDisplayed") or 0)
                if latency > 0 and math.isfinite(latency):
                    display_latencies.append(latency)
                shown = dict(line=row["line"], mode=mode, input=source)

    if not stats["presents"]:
        raise ValueError("No complete settled VP windows matched. Check PID, chain, log and QPC coverage")
    if not stats["display_intervals"]:
        raise ValueError("No usable adjacent display changes in the selected trace")
    return dict(stats, modes=dict(modes), peak_submit_ms=peak_submit, peak_display_ms=peak_display,
                present_to_display_samples=len(display_latencies),
                present_to_display_median_ms=statistics.median(display_latencies) if display_latencies else None,
                present_to_display_peak_ms=max(display_latencies, default=None),
                excluded_pid_rows=sum(map(len, chains.values())) - stats["presents"],
                first_events=events, first_display_events=display_events)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--csv", type=Path, help="Replay PresentMon v1 metrics with --qpc_time")
    source.add_argument("--presentmon", type=Path, help="Capture with Intel PresentMon CLI")
    source.add_argument("--status", action="store_true", help="Read settled windows from the latest VP log epoch only")
    parser.add_argument("--seconds", type=int, default=30)
    parser.add_argument("--log", type=Path, default=Path("C:/Videoprocessor/vp/logs/vp.log"))
    parser.add_argument("--pid", type=int, help="Defaults to the most recent VP window in the log")
    parser.add_argument("--settled-chain", type=lambda s: int(s, 16),
                        help="Legacy trace ONLY, already past warmup. Requires --pid and --hz")
    parser.add_argument("--hz", type=float)
    args = parser.parse_args()
    legacy = args.settled_chain is not None
    if legacy and (not args.pid or not args.hz or not args.settled_chain):
        parser.error("--settled-chain requires a nonzero swap chain, --pid and --hz")
    if args.hz is not None and not legacy:
        parser.error("--hz is only for --settled-chain")
    try:
        if args.status:
            if args.pid is not None or legacy or args.seconds < 1:
                parser.error("--status uses the latest log epoch and needs a positive duration")
            print(json.dumps(status(args.log, args.seconds), indent=2))
            return
        pid = args.pid
        if not pid:
            for window in windows(args.log):
                pid = int(window["pid"])
        if not pid or pid < 1 or args.seconds < 1:
            parser.error("Need a positive PID and duration. Check VP log for updated flip windows")
        with tempfile.TemporaryDirectory() as folder:
            path = args.csv
            if args.presentmon:
                path = Path(folder) / "capture.csv"
                subprocess.run([str(args.presentmon), "--process_id", str(pid), "--v1_metrics",
                                "--qpc_time", "--no_track_gpu", "--no_track_input", "--session_name",
                                "VP-" + uuid.uuid4().hex, "--timed", str(args.seconds),
                                "--terminate_after_timed", "--no_console_stats", "--output_file", str(path)],
                               check=True, stdout=subprocess.DEVNULL, timeout=args.seconds + 30)
            chains = read_trace(path, pid)
            if legacy:
                chain = args.settled_chain
                spans = [((chain,), 0, len(chains.get(chain, [])), args.hz, None)]
            else:
                spans = pair(chains, windows(args.log), pid)
            result = measure(chains, spans)
            print(json.dumps(dict(pid=pid, vp_paired=not legacy, **result), indent=2))
    except (KeyError, ValueError, OSError, subprocess.SubprocessError, csv.Error) as exc:
        if args.status:
            parser.error(str(exc))
        parser.error(f"{exc}. Check PresentMon --v1_metrics --qpc_time and VP log coverage")


if __name__ == "__main__":
    main()
