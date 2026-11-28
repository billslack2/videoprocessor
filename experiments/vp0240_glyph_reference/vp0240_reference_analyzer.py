#!/usr/bin/env python3
"""Summarize an offline glyph probe without importing any source-frame pixels.

Full detection is a reference, not native-pixel ground truth.  A hit means
only that a prototype check accepted; it does not authorize subtitle cleanup,
absence, cropping, or presentation.  Raw source frames remain outside Git.
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import math
import sys
from collections import Counter, defaultdict
from pathlib import Path

PROBES = ("sparse", "dense")
OPTIONAL_PROBES = ("glyph", "novelty", "strict_glyph", "roi_novelty", "cluster_novelty", "anchor_novelty", "backed_glyph")
BASE = (
    "cohort", "scenario", "sequence", "source_frame", "source_generation",
    "oracle_detected", "oracle_held", "oracle_worklimit", "oracle_lines",
    "oracle_left", "oracle_top", "oracle_right", "oracle_bottom",
    "oracle_owner_hash", "oracle_ms", "expected_changed", "known_native_change",
)
PROBE_FIELDS = ("seed_sequence", "oracle_shape_equal", "oracle_authority_equal",
                "result", "reason", "samples", "bytes", "ms", "seed_ms")
REQUIRED = set(BASE) | {f"{p}_{f}" for p in PROBES for f in PROBE_FIELDS}
HYBRID_INPUT = {
    "hybrid_seed_sequence", "hybrid_oracle_shape_equal", "hybrid_oracle_authority_equal",
    "hybrid_result", "hybrid_scout_result", "hybrid_dense_result", "hybrid_scout_samples",
    "hybrid_dense_samples", "hybrid_scout_ms", "hybrid_dense_ms", "hybrid_seed_ms",
}
BOOLS = ("oracle_detected", "oracle_held", "oracle_worklimit", "expected_changed", "known_native_change")
INTS = ("sequence", "source_frame", "source_generation", "oracle_lines", "oracle_left", "oracle_top", "oracle_right", "oracle_bottom")


def number(row, key, allowed=None, minimum=None):
    try:
        v = int(row[key])
    except (KeyError, TypeError, ValueError) as exc:
        raise ValueError(f"invalid integer {key}={row.get(key)!r}") from exc
    if (allowed is not None and v not in allowed) or (minimum is not None and v < minimum):
        raise ValueError(f"out-of-range {key}={v}")
    return v


def milliseconds(row, key):
    try:
        v = float(row[key])
    except (KeyError, TypeError, ValueError) as exc:
        raise ValueError(f"invalid timing {key}={row.get(key)!r}") from exc
    if not math.isfinite(v) or v < 0:
        raise ValueError(f"invalid timing {key}={v!r}")
    return v


def distribution(values):
    if not values:
        return {"n": 0, "mean": None, "p50": None, "p95": None, "max": None}
    s = sorted(values)
    at = lambda p: s[max(0, math.ceil(len(s) * p) - 1)]
    return {"n": len(s), "mean": round(sum(s)/len(s), 6),
            "p50": round(at(.50), 6), "p95": round(at(.95), 6), "max": round(s[-1], 6)}


def parse(reader, backed_only=False):
    names = reader.fieldnames or []
    if len(names) != len(set(names)):
        raise ValueError("duplicate CSV field names")
    required_fields = (set(BASE) | {f"backed_glyph_{f}" for f in PROBE_FIELDS}) if backed_only else REQUIRED
    missing = sorted(required_fields - set(names))
    if missing:
        raise ValueError("missing CSV fields: " + ", ".join(missing))
    probes = ["backed_glyph"] if backed_only else list(PROBES)
    for p in (() if backed_only else OPTIONAL_PROBES):
        required = {f"{p}_{f}" for f in PROBE_FIELDS}
        present = {name for name in names if name.startswith(f"{p}_")}
        if present:
            if not required <= set(names):
                raise ValueError(f"incomplete {p} CSV fields: " + ", ".join(sorted(required-set(names))))
            probes.append(p)
    hybrid = not backed_only and bool(HYBRID_INPUT & set(names))
    if hybrid and not HYBRID_INPUT <= set(names):
        raise ValueError("incomplete hybrid CSV fields: " + ", ".join(sorted(HYBRID_INPUT-set(names))))
    rows = []
    for lineno, row in enumerate(reader, 2):
        try:
            if None in row or any(row.get(k) is None for k in required_fields):
                raise ValueError("malformed CSV row")
            if not row["cohort"] or not row["scenario"]:
                raise ValueError("empty cohort/scenario")
            for k in INTS:
                row[k] = number(row, k, minimum=0)
            for k in BOOLS:
                row[k] = number(row, k, allowed={0, 1})
            row["oracle_ms"] = milliseconds(row, "oracle_ms")
            for p in probes:
                row[f"{p}_seed_sequence"] = number(row, f"{p}_seed_sequence", minimum=0)
                for f in ("oracle_shape_equal", "oracle_authority_equal"):
                    row[f"{p}_{f}"] = number(row, f"{p}_{f}", allowed={-1, 0, 1})
                if row[f"{p}_result"] not in {"hit", "miss", "unknown"}:
                    raise ValueError(f"invalid {p}_result={row[f'{p}_result']!r}")
                if not row[f"{p}_reason"]:
                    raise ValueError(f"empty {p}_reason")
                row[f"{p}_samples"] = number(row, f"{p}_samples", minimum=0)
                row[f"{p}_bytes"] = number(row, f"{p}_bytes", minimum=-1)
                row[f"{p}_ms"] = milliseconds(row, f"{p}_ms")
                row[f"{p}_seed_ms"] = milliseconds(row, f"{p}_seed_ms")
            if hybrid:
                row["hybrid_seed_sequence"] = number(row, "hybrid_seed_sequence", minimum=0)
                for f in ("oracle_shape_equal", "oracle_authority_equal"):
                    row[f"hybrid_{f}"] = number(row, f"hybrid_{f}", allowed={-1, 0, 1})
                if row["hybrid_result"] not in {"hit", "miss", "unknown"}:
                    raise ValueError(f"invalid hybrid_result={row['hybrid_result']!r}")
                if row["hybrid_scout_result"] not in {"hit", "miss", "unknown"}:
                    raise ValueError(f"invalid hybrid_scout_result={row['hybrid_scout_result']!r}")
                if row["hybrid_dense_result"] not in {"hit", "miss", "unknown", "not_run"}:
                    raise ValueError(f"invalid hybrid_dense_result={row['hybrid_dense_result']!r}")
                row["hybrid_reason"] = f"scout={row['hybrid_scout_result']};dense={row['hybrid_dense_result']}"
                for part in ("scout", "dense"):
                    row[f"hybrid_{part}_samples"] = number(row, f"hybrid_{part}_samples", minimum=0)
                    row[f"hybrid_{part}_ms"] = milliseconds(row, f"hybrid_{part}_ms")
                    name=f"hybrid_{part}_bytes"
                    row[name] = number(row, name, minimum=-1) if name in names else -1
                row["hybrid_samples"] = row["hybrid_scout_samples"]+row["hybrid_dense_samples"]
                row["hybrid_bytes"] = (row["hybrid_scout_bytes"]+row["hybrid_dense_bytes"]
                    if row["hybrid_scout_bytes"]>=0 and row["hybrid_dense_bytes"]>=0 else -1)
                row["hybrid_ms"] = row["hybrid_scout_ms"]+row["hybrid_dense_ms"]
                row["hybrid_seed_ms"] = milliseconds(row, "hybrid_seed_ms")
            row["truth_cue"] = row.get("truth_cue", "unknown") or "unknown"
            rows.append(row)
        except ValueError as exc:
            raise ValueError(f"line {lineno}: {exc}") from exc
    if not rows:
        raise ValueError("CSV contains no data rows")
    return rows


def continuity(rows):
    # Sequence continuity is meaningful only within the same source generation.
    # No interpretation of frame content or actual capture loss is implied.
    result = {"pairs": 0, "consecutive": 0, "duplicates": 0, "forward_gaps": 0,
              "missing_sequence_ids": 0, "backwards": 0, "generation_changes": 0}
    for a, b in zip(rows, rows[1:]):
        if a["source_generation"] != b["source_generation"]:
            result["generation_changes"] += 1
            continue
        result["pairs"] += 1
        d = b["sequence"] - a["sequence"]
        if d == 1: result["consecutive"] += 1
        elif d == 0: result["duplicates"] += 1
        elif d < 0: result["backwards"] += 1
        else:
            result["forward_gaps"] += 1
            result["missing_sequence_ids"] += d-1
    return result


def summarize_probe(rows, p):
    result = Counter()
    reasons = Counter()
    seeds = set()
    truth_by_seq = defaultdict(set)
    for row in rows:
        if row["truth_cue"].lower() != "unknown":
            truth_by_seq[(row["source_generation"], row["sequence"])].add(row["truth_cue"])
    for row in rows:
        state = row[f"{p}_result"]
        result[state] += 1
        reasons[row[f"{p}_reason"]] += 1
        seed = row[f"{p}_seed_sequence"]
        if seed:
            seeds.add((row["source_generation"], seed))
        shape = row[f"{p}_oracle_shape_equal"]
        authority = row[f"{p}_oracle_authority_equal"]
        qualified = row["oracle_detected"] and not row["oracle_held"] and not row["oracle_worklimit"] and row["oracle_lines"] > 0
        if state == "hit":
            if not qualified: result["hits_with_unqualified_oracle"] += 1
            if shape == 0: result["hits_with_oracle_shape_change"] += 1
            if authority == 0: result["hits_with_oracle_authority_change"] += 1
            if shape == -1 or authority == -1: result["hits_without_comparable_oracle_seed"] += 1
            if row["expected_changed"]: result["hits_on_labeled_altered_frame"] += 1
            if row["known_native_change"]: result["hits_on_labeled_native_change"] += 1
        elif state == "miss":
            if shape == 1: result["misses_with_oracle_shape_equal"] += 1
            if authority == 1: result["misses_with_oracle_authority_equal"] += 1
        truth = row["truth_cue"]
        baseline = truth_by_seq.get((row["source_generation"], seed), set())
        # Only an unambiguous explicit synthetic truth token supports a known
        # true-same/true-different conclusion. Native inputs use "unknown".
        if seed and truth.lower() != "unknown" and len(baseline) == 1:
            result["rows_with_truth_seed"] += 1
            different = truth != next(iter(baseline))
            result["truth_cue_changed" if different else "truth_cue_same"] += 1
            if different and state == "hit": result["hits_despite_truth_cue_change"] += 1
            if not different and state != "hit": result["nonhits_on_same_truth_cue"] += 1
            if different and shape == 1: result["truth_cue_change_with_oracle_shape_equal"] += 1
        elif seed and truth.lower() != "unknown":
            result["truth_seed_unavailable_or_ambiguous"] += 1
    byte_rows = [r[f"{p}_bytes"] for r in rows if r[f"{p}_bytes"] >= 0]
    # Serialized, conditional projection, not a measurement of a player path:
    # every non-hit must fall back to full analysis, including unseeded/unknown.
    # Hits are optimistically treated as safe solely to bound possible savings.
    projected = [r[f"{p}_ms"] + r[f"{p}_seed_ms"] +
                 (r["oracle_ms"] if r[f"{p}_result"] != "hit" else 0)
                 for r in rows]
    oracle_total = sum(r["oracle_ms"] for r in rows)
    summary = {
        "decisions": {key: result[key] for key in ("hit", "miss", "unknown")},
        "reasons": dict(sorted(reasons.items())),
        "seed_count": len(seeds),
        "seed_scope": "per-probe fixed until miss; each seed is compared independently",
        "checks": {key: result[key] for key in (
            "hits_with_unqualified_oracle", "hits_with_oracle_shape_change",
            "hits_with_oracle_authority_change", "hits_without_comparable_oracle_seed",
            "misses_with_oracle_shape_equal", "misses_with_oracle_authority_equal",
            "hits_on_labeled_altered_frame", "hits_on_labeled_native_change",
            "rows_with_truth_seed", "truth_cue_same", "truth_cue_changed",
            "hits_despite_truth_cue_change", "nonhits_on_same_truth_cue",
            "truth_cue_change_with_oracle_shape_equal", "truth_seed_unavailable_or_ambiguous")},
        "samples_per_frame": distribution([r[f"{p}_samples"] for r in rows]),
        "logical_sample_bytes_per_frame": distribution(byte_rows),
        "logical_sample_bytes_unknown_frames": len(rows)-len(byte_rows),
        "probe_ms_all_decisions": distribution([r[f"{p}_ms"] for r in rows]),
        "probe_ms_hits_only": distribution([r[f"{p}_ms"] for r in rows if r[f"{p}_result"] == "hit"]),
        "seed_ms_per_frame_including_zero": distribution([r[f"{p}_seed_ms"] for r in rows]),
        "amortized_probe_plus_seed_ms": distribution([r[f"{p}_ms"]+r[f"{p}_seed_ms"] for r in rows]),
        "projected_serial_ms_with_full_analyze_on_nonhits": distribution(projected),
        "projected_serial_total_ms": sum(projected),
        "reference_full_analyze_total_ms": oracle_total,
        "projected_to_reference_total_ratio": sum(projected) / oracle_total if oracle_total else None,
        "projection_scope": "serial offline sum; assumes every hit skips analysis safely, excludes downstream validation and live scheduling; not production readiness",
    }
    return summary


def changed_cue_miss_lag(rows, probe):
    # A miss is only when that probe rejects the existing seed. UNKNOWN already
    # withholds shortcut permission; this is not a subtitle presentation delay.
    lag=[]
    episodes=0
    unresolved=0
    for i in range(1,len(rows)):
        old, first=rows[i-1],rows[i]
        if old["source_generation"]!=first["source_generation"] or first["sequence"]!=old["sequence"]+1:
            continue
        before, after=old["truth_cue"], first["truth_cue"]
        if before.lower()=="unknown" or after.lower()=="unknown" or before==after:
            continue
        episodes+=1
        prev=first["sequence"]-1
        found=False
        for current in rows[i:]:
            if (current["source_generation"]!=first["source_generation"] or current["sequence"]!=prev+1
                    or current["truth_cue"]!=after):
                break
            prev=current["sequence"]
            if current[f"{probe}_result"]=="miss":
                lag.append(current["sequence"]-first["sequence"])
                found=True
                break
        if not found:
            unresolved+=1
    return {"truth_changed_episodes":episodes,"miss_seen_while_contiguous":len(lag),
            "no_miss_observed_before_gap_change_or_end":unresolved,
            "first_miss_lag_source_frames":distribution(lag),
            "meaning":"probe mismatch delay only; UNKNOWN withholds reuse and this is not presentation latency"}


def summarize(rows, digest, backed_only=False):
    groups = defaultdict(list)
    for row in rows:
        groups[(row["cohort"], row["scenario"])].append(row)
    summaries = []
    for (cohort, scenario), group in sorted(groups.items()):
        probes = (("backed_glyph",) if backed_only else PROBES + tuple(p for p in OPTIONAL_PROBES if f"{p}_result" in group[0]) + (("hybrid",) if "hybrid_result" in group[0] else ()))
        probe_results = {p: summarize_probe(group, p) for p in probes}
        for p in probes:
            probe_results[p]["explicit_truth_change_miss_lag"] = changed_cue_miss_lag(group,p)
        if "hybrid" in probe_results:
            hybrid=probe_results["hybrid"]
            hybrid["scout_ms"] = distribution([r["hybrid_scout_ms"] for r in group])
            hybrid["dense_ms_when_run"] = distribution([r["hybrid_dense_ms"] for r in group if r["hybrid_dense_result"]!="not_run"])
            hybrid["dense_not_run"] = sum(r["hybrid_dense_result"]=="not_run" for r in group)
            hybrid["hits_without_dense_run"] = sum(r["hybrid_result"]=="hit" and r["hybrid_dense_result"]=="not_run" for r in group)
            hybrid["labeled_native_change_hits_without_dense_run"] = sum(
                r["known_native_change"] and r["hybrid_result"]=="hit" and r["hybrid_dense_result"]=="not_run" for r in group)
            truth_by_seq=defaultdict(set)
            for r in group:
                if r["truth_cue"].lower()!="unknown":
                    truth_by_seq[(r["source_generation"],r["sequence"])].add(r["truth_cue"])
            hybrid["truth_changed_hits_without_dense_run"] = sum(
                r["hybrid_result"]=="hit" and r["hybrid_dense_result"]=="not_run" and
                r["truth_cue"].lower()!="unknown" and
                len(truth_by_seq[(r["source_generation"],r["hybrid_seed_sequence"])])==1 and
                r["truth_cue"]!=next(iter(truth_by_seq[(r["source_generation"],r["hybrid_seed_sequence"])]))
                for r in group)
            hybrid["unchecked_frame_scope"] = "hit without dense check is an experimental candidate, never production authorization"
        summaries.append({
            "cohort": cohort, "scenario": scenario, "rows": len(group),
            "sequence_first": group[0]["sequence"], "sequence_last": group[-1]["sequence"],
            "continuity": continuity(group),
            "oracle": {"detected": sum(r["oracle_detected"] for r in group),
                       "held": sum(r["oracle_held"] for r in group),
                       "worklimit": sum(r["oracle_worklimit"] for r in group),
                       "full_analyze_ms": distribution([r["oracle_ms"] for r in group])},
            "explicitly_labeled_changed_frames": sum(r["expected_changed"] for r in group),
            "explicitly_labeled_native_pixel_changes": sum(r["known_native_change"] for r in group),
            "probes": probe_results,
        })
    return {
        "schema": "vp0240-offline-glyph-reference-v1", "input_sha256": digest,
        "rows": len(rows), "groups": summaries,
        "detector_field_terminology": "CSV oracle_authority_equal and report keys containing oracle_authority compare selected detector geometry fields only; they do not confer or establish authority for cleanup, crop, absence, current pixels, or presentation.",
        "limits": [
            "The original full detector is an empirical reference, not infallible ground truth.",
            "A hit or matching normalized shape/ownership does not authorize cleanup, crop, absence, or pixel reuse.",
            "Known truth comparisons use only explicit unambiguous cue tokens and the individual probe's active seed; unlabeled native rows remain unknown.",
            "Labeled altered frames are observations, not necessarily false hits after a correct reseed.",
            "Probe, seed and oracle elapsed times exclude input file I/O as recorded by the harness; no live deadline or physical scanout is measured.",
            "Logical sample-byte counts are address-level estimates, not measured cache traffic or physical memory bandwidth.",
        ],
    }



def check_backed_fixtures(rows):
    """Require stable, changed and reset decisions for both sides/card layouts.

    This checks the controlled fixtures' explicit inputs and decisions, not
    live playback, full subtitle coverage, or permission to reuse pixels.
    """
    grouped = defaultdict(list)
    for r in rows:
        if r["cohort"] == "synthetic":
            grouped[r["scenario"]].append(r)
    stable = ("unknown", "hit", "hit", "hit")
    changed = ("unknown", "hit", "miss", "hit")
    reset = ("unknown", "hit", "unknown", "hit")
    required = {}
    for side in ("top", "bottom"):
        for geometry in ("crossing", "detached"):
            prefix = f"{side}_{geometry}_"
            for case, expected in (("stable", stable), ("moving_outside", stable),
                                   ("glyph_changed", changed), ("backing_changed", changed),
                                   ("context_reset", reset)):
                required[prefix + case] = (expected, case.endswith("_changed"))
            required[prefix + "moving_outside_uhd"] = (stable, False)
            required[prefix + "glyph_changed_uhd"] = (changed, True)
            required[prefix + "backing_changed_uhd"] = (changed, True)
            required[prefix + "moving_side_only_uhd"] = (stable, False)
            required[prefix + "moving_gap_only_uhd"] = (stable, False)
    for name, (expected, has_change) in required.items():
        group = sorted(grouped.get(name, []), key=lambda r: r["sequence"])
        if [r["sequence"] for r in group] != [1, 2, 3, 4]:
            raise ValueError(f"backed fixture {name}: expected exactly source sequences 1..4")
        if "backed_glyph_result" not in group[0]:
            raise ValueError("backed fixtures require the complete backed_glyph lane")
        actual = tuple(r["backed_glyph_result"] for r in group)
        if actual != expected:
            raise ValueError(f"backed fixture {name}: decisions {actual!r}, expected {expected!r}")
        if not group[0]["oracle_detected"] or group[0]["oracle_held"] or group[0]["oracle_worklimit"]:
            raise ValueError(f"backed fixture {name}: initial detector cue is not qualified")
        if name.endswith("_moving_gap_only_uhd") and any(not r["oracle_detected"] for r in group):
            raise ValueError(f"backed fixture {name}: detector lost the unchanged cue during gap-only motion")
        expected_truth = ("A", "A", "B", "B") if has_change else ("A",) * 4
        if tuple(r["truth_cue"] for r in group) != expected_truth:
            raise ValueError(f"backed fixture {name}: unexpected input truth labels")
    return len(required)



def split_motion_detector_results(rows):
    """Characterize full-detector outcomes, without declaring failures correct."""
    result = {}
    for side in ("top", "bottom"):
        for geometry in ("crossing", "detached"):
            for motion in ("side", "gap"):
                name = f"{side}_{geometry}_moving_{motion}_only_uhd"
                group = sorted((r for r in rows if r["cohort"] == "synthetic" and r["scenario"] == name),
                               key=lambda r: r["sequence"])
                result[name] = {
                    "oracle_detected": [r["oracle_detected"] for r in group],
                    "oracle_undetected_source_sequences": [r["sequence"] for r in group if not r["oracle_detected"]],
                    "backed_glyph_decisions": [r["backed_glyph_result"] for r in group],
                    "scope": "controlled unchanged backed cue; detector non-detection is a finding, not an acceptance requirement",
                }
    return result


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("csv_file", type=Path)
    ap.add_argument("--output", type=Path, help="write JSON here rather than stdout")
    ap.add_argument("--check-backed-fixtures", action="store_true", help="require controlled black-backed cue fixtures and expected decisions")
    ap.add_argument("--backed-only", action="store_true", help="parse only backed_glyph when other lanes are marked not_run")
    args = ap.parse_args(argv)
    raw = args.csv_file.read_bytes()
    text = raw.decode("utf-8-sig")
    import io
    rows = parse(csv.DictReader(io.StringIO(text, newline="")), backed_only=args.backed_only)
    fixture_count = check_backed_fixtures(rows) if args.check_backed_fixtures else None
    report = summarize(rows, hashlib.sha256(raw).hexdigest(), backed_only=args.backed_only)
    if fixture_count is not None:
        report["backed_fixture_scenarios_checked"] = fixture_count
        report["split_motion_detector_characterization"] = split_motion_detector_results(rows)
        report["backed_fixture_scope"] = ("Controlled black-backed top/bottom crossing and detached-card "
            "scenarios with stable cue, outside motion, glyph/backing change and context reset; "
            "other synthetic stress cases are not presumed representative of the user's subtitles.")
    if args.backed_only:
        report["analysis_mode"] = "backed-glyph lane only; other benchmark lanes were not analyzed"
    output = json.dumps(report, indent=2, allow_nan=False) + "\n"
    if args.output:
        args.output.write_text(output, encoding="utf-8")
    else:
        sys.stdout.write(output)


if __name__ == "__main__":
    try:
        main()
    except (OSError, UnicodeError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        sys.exit(2)
