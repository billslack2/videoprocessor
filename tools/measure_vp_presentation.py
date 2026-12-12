"""Compare VP submissions with Intel PresentMon v1 display changes, outside the player."""

import argparse
from bisect import bisect_left, bisect_right
from collections import Counter
import csv
import json
import math
from pathlib import Path
import re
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
            if flags and len(events) < 30:
                events.append(dict(line=row["line"], qpc=row.get("QPCTime"), chain=hex(chain),
                                   flags=flags, mode=mode, input=source, submit_ms=submit,
                                   display_ms=display, previous_displayed=shown))
            if not dropped:
                shown = dict(line=row["line"], mode=mode, input=source)

    if not stats["presents"]:
        raise ValueError("No complete settled VP windows matched. Check PID, chain, log and QPC coverage")
    if not stats["display_intervals"]:
        raise ValueError("No usable adjacent display changes in the selected trace")
    return dict(stats, modes=dict(modes), peak_submit_ms=peak_submit, peak_display_ms=peak_display,
                excluded_pid_rows=sum(map(len, chains.values())) - stats["presents"], first_events=events)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--csv", type=Path, help="Replay PresentMon v1 metrics with --qpc_time")
    source.add_argument("--presentmon", type=Path, help="Capture with Intel PresentMon CLI")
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
        parser.error(f"{exc}. Check PresentMon --v1_metrics --qpc_time and VP log coverage")


if __name__ == "__main__":
    main()
