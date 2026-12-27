"""Regression cases for VP and Intel PresentMon correlation."""

from pathlib import Path
import tempfile
import unittest

from measure_vp_presentation import measure, pair, read_trace, status, windows


def window(**changes):
    fields = dict(pid=9, chain="0000AB", generation=1, epoch=3, epoch_start_qpc=1000,
                  first_submit_qpc=6000, last_end_qpc=6099, qpc_hz=1000, target_hz=59.941,
                  first_input=41, source=46, sources=6, repeats=0, skipped=0,
                  nonadvancing=0, temporal=0)
    fields.update(changes)
    return {key: str(value) for key, value in fields.items()}


def sample():
    # Dec 12 capture, reduced to the drop and two holds around the mode change
    # plus the separate late submission. Relative times and IDs are synthetic.
    return {0xab: [
        dict(line=2+i, QPCTime=tick, PresentMode=mode, Dropped=drop,
             msBetweenPresents=submit, msBetweenDisplayChange=display)
        for i, (tick, mode, drop, submit, display) in enumerate([
            (6000, "Independent", 0, 55, 55),
            (6017, "Independent", 1, 16.9818, 0),
            (6033, "Independent", 0, 16.4278, 32.9588),
            (6050, "Composed", 0, 17.4677, 16.7032),
            (6066, "Composed", 0, 15.8937, 33.3556),
            (6098, "Independent", 0, 37.7733, 16.7202),
        ])
    ]}


class PresentationTests(unittest.TestCase):
    def test_display_change_belongs_to_previous_shown_input(self):
        rows = sample()
        result = measure(rows, pair(rows, [window()], 9))
        self.assertEqual(result["dropped"], 1)
        self.assertEqual(result["long_display"], 2)
        self.assertEqual(result["display_intervals"], 4)
        self.assertEqual(result["peak_display_ms"], 33.3556)
        self.assertEqual(result["mode_changes"], 2)
        self.assertEqual(result["long_submit"], 1)
        holds = [e for e in result["first_events"] if "long_display" in e["flags"]]
        self.assertEqual([e["previous_displayed"]["input"] for e in holds], [41, 44])
        self.assertEqual(result["first_events"][-1]["display_ms"], 16.7202)

    def test_latency_excludes_missing_values_and_discards(self):
        rows = sample()
        for row, delay in zip(rows[0xab], (20, 999, 30, 0, 21, "nan")):
            row["msUntilDisplayed"] = delay
        result = measure(rows, pair(rows, [window()], 9))
        self.assertEqual(result["present_to_display_samples"], 3)
        self.assertEqual(result["present_to_display_median_ms"], 21)
        self.assertEqual(result["present_to_display_peak_ms"], 30)

    def test_status_uses_only_current_settled_epoch_and_has_no_false_zero(self):
        with tempfile.TemporaryDirectory() as folder:
            log = Path(folder) / "vp.log"
            def line(**changes):
                w = window(window_ms=5000, fifo_after="3..3", over_budget=9)
                w.update(changes)
                return "2026-12-12 12:00:00 | VP async flip window: " + " ".join(
                    f"{k}={v}" for k, v in w.items()) + "\n"
            log.write_text(line() + line(epoch=4, first_submit_qpc=5999))
            with self.assertRaises(ValueError):
                status(log, 10)
            now = line(epoch=4, over_budget=3, over_budget_within_after_queue_wait=2,
                       slot_excluding_eligibility_peak_ms=17, display_intervals=0, longest_refreshes=0,
                       transfer_hits=4, transfer_fallbacks=2, fallback_cpu_peak_ms=3.5,
                       callback_samples=6, callback_to_submit_sum_ms=315.0,
                       queue_samples=6, callback_to_dequeue_sum_ms=300.0, dequeue_to_submit_sum_ms=15.0,
                       preview_samples=6, preview_future="4..5", preview_backlog=1,
                       preview_attempts=5, preview_completed=4,
                       long_submits=1, fallback_long_submits=1, fallback_over_budget=0)
            def shift(i):
                return now.replace("first_submit_qpc=6000", f"first_submit_qpc={6000+i*5000}").replace(
                    "last_end_qpc=6099", f"last_end_qpc={6099+i*5000}")
            log.write_text(line() + line(epoch=4, first_submit_qpc=5999) +
                           "".join(shift(i) for i in range(3)) + line().rstrip())
            result = status(log, 10)
            self.assertEqual(result["covered_ms"], 10000)
            self.assertAlmostEqual(result["last_target_hz"], 59.941)
            with self.assertRaises(ValueError):
                status(log, 0)
            self.assertEqual(result["still_over_budget"], 2)
            self.assertEqual(result["slot_excluding_eligibility_peak_ms"], 17)
            self.assertIsNone(result["longest_refreshes"])
            self.assertEqual(result["callback_samples"], 12)
            self.assertEqual(result["callback_to_submit_mean_ms"], 52.5)
            self.assertEqual(result["callback_to_dequeue_mean_ms"], 50)
            self.assertEqual(result["dequeue_to_submit_mean_ms"], 2.5)
            self.assertEqual(result["preview_samples"], 12)
            self.assertEqual(result["preview_future"], {"4..5": 2})
            self.assertEqual(result["preview_backlog"], 2)
            self.assertEqual(result["preview_attempts"], 10)
            self.assertEqual(result["preview_completed"], 8)
            self.assertEqual(result["transfer_hits"], 8)
            self.assertEqual(result["transfer_fallbacks"], 4)
            self.assertEqual(result["fallback_cpu_peak_ms"], 3.5)
            self.assertEqual(result["fallback_long_submits"], 2)
            self.assertEqual(result["fallback_over_budget"], 0)
            self.assertEqual(result["skipped"], 0)
            legacy = "stamp | VP async flip window: generation=1 epoch=3 window_ms=5000 source=123 fifo_after=3..3 over_budget=7\n"
            log.write_text(legacy * 3)
            result = status(log, 30)
            self.assertEqual(result["over_budget"], 7)
            self.assertIsNone(result["still_over_budget"])
            self.assertIsNone(result["transfer_fallbacks"])
            self.assertIsNone(result["callback_to_submit_mean_ms"])
            self.assertIsNone(result["callback_to_dequeue_mean_ms"])
            self.assertIsNone(result["preview_future"])
            self.assertIsNone(result["display_intervals"])
            log.write_text(legacy * 3 + "stamp | VP async flip partial: reason=epoch\n")
            with self.assertRaises(ValueError):
                status(log, 30)

    def test_quiet_windows_and_resync_do_not_extend_live_coverage(self):
        with tempfile.TemporaryDirectory() as folder:
            log = Path(folder) / "vp.log"
            def row(t, span=5000):
                fields = window(window_ms=span, first_submit_qpc=t, last_end_qpc=t+4900,
                                fifo_after="3..3", over_budget=0)
                return "stamp | VP async flip window: " + " ".join(
                    f"{k}={v}" for k, v in fields.items()) + "\n"
            log.write_text(row(6000) + row(16000))
            result = status(log, 10)
            self.assertEqual(result["coverage_breaks_in_epoch"], 1)
            self.assertFalse(result["duration_covered"])
            self.assertEqual(result["covered_ms"], 5000)
            log.write_text(row(6000) + row(16000, 10000))
            self.assertTrue(status(log, 15)["duration_covered"])
            log.write_text(row(6000) * 2)
            with self.assertRaises(ValueError):
                status(log, 10)
            log.write_text(row(6000) + "stamp | BlackMagic: HDMI format change/resync\n")
            with self.assertRaises(ValueError):
                status(log, 10)

    def test_paced_host_gaps_do_not_hide_later_display_incidents(self):
        first = sample()[0xab][0]
        rows = {0xab: [dict(first, line=i+2, QPCTime=6000+40*i, msBetweenPresents=40,
                            msBetweenDisplayChange=33 if i == 40 else 16,
                            Dropped=int(i == 41)) for i in range(43)]}
        result = measure(rows, pair(rows, [window(temporal=1, sources=18, repeats=25,
                                                  last_end_qpc=7700)], 9))
        self.assertEqual(result["long_submit"], 42)
        self.assertEqual(result["long_display"], 1)
        self.assertEqual(result["dropped"], 1)
        self.assertEqual([e["line"] for e in result["first_display_events"]], [42, 43])

    def test_no_identity_when_order_is_ambiguous(self):
        rows = sample()
        for changes in (dict(temporal=1), dict(repeats=1, sources=5, source=45),
                        dict(nonadvancing=1), dict(skipped=1), dict(source=47)):
            result = measure(rows, pair(rows, [window(**changes)], 9))
            for event in result["first_events"]:
                self.assertIsNone(event["input"])
                self.assertIsNone(event["previous_displayed"]["input"])

    def test_warmup_resync_wrong_output_and_incomplete_windows(self):
        rows = sample()
        for changes in (dict(epoch_start_qpc=1001), dict(epoch=4, epoch_start_qpc=5900),
                        dict(pid=2), dict(chain="CD"), dict(last_end_qpc=6097),
                        dict(sources=5), dict(qpc_hz=0)):
            self.assertEqual(list(pair(rows, [window(**changes)], 9)), [])
        rows[0xab][3]["QPCTime"] = 6033
        with self.assertRaises(ValueError):
            list(pair(rows, [window()], 9))

    def test_continuity_only_within_epoch_and_complete_coverage(self):
        rows = sample()
        a = window(last_end_qpc=6034, sources=3, source=43)
        b = window(first_submit_qpc=6049, first_input=44, sources=3)
        rows[0xab][3]["msBetweenDisplayChange"] = 33
        observed = measure(rows, pair(rows, [a, b], 9))
        self.assertEqual(observed["long_display"], 3)
        b["epoch"] = "4"
        observed = measure(rows, pair(rows, [a, b], 9))
        self.assertEqual(observed["long_display"], 2)
        self.assertEqual(observed["mode_changes"], 1)

    def test_mixed_desktop_csv_and_concurrent_log_write(self):
        with tempfile.TemporaryDirectory() as folder:
            csv = Path(folder) / "fixture.csv"
            csv.write_text("ProcessID,SwapChainAddress,QPCTime,PresentMode,Dropped,"
                           "msBetweenPresents,msBetweenDisplayChange\n"
                           "9,0xAB,6001,Independent,0,17,17\n"
                           "1,0xAB,6009,Composed,0,55,55\n"
                           "9,0xCD,6009,Composed,0,55,55\n"
                           "9,0xAB,6017,Independent,0,16,16\n", encoding="utf-8-sig")
            log = Path(folder) / "vp.log"
            values = window(sources=2, source=42)
            line = "stamp | VP async flip window: " + " ".join(f"{k}={v}" for k, v in values.items())
            log.write_text("old line\n" + line + "\n" + line, encoding="utf-8")
            rows = read_trace(csv, 9)
            result = measure(rows, pair(rows, windows(log), 9))
            self.assertEqual(result["presents"], 2)
            self.assertEqual(result["excluded_pid_rows"], 1)
            self.assertEqual(result["peak_display_ms"], 16)


if __name__ == "__main__":
    unittest.main()
