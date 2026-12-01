# VP-0240 earlier offline glyph reuse results

These are historical results from the November 26 worktree and source pin `86505841`. For the beta-based black-backing continuation, see [BACKING_RESULTS.md](BACKING_RESULTS.md).

The experiment is research only. It does not alter the player or native HDR analysis and does not establish safe subtitle, crop, cleanup, absence or presentation authority.

## Local replay

Two private 4K native YUV422 captures were streamed one frame at a time. Neither source pixels nor derived media are included in this repository. Each capture had 64 available frames and a source-sequence gap. Every source ran the existing detector as a separate reference. The known glyph area was checked against an immutable, context-bound sampled template until invalidated or the experiment's 48-hit retention limit. Nine independent analyzer unit tests passed. The Sol extra-high review identified and checked the corrected current-source sampled-span exemption and found no basis to enable the shortcut.

| Capture | Full detector median / p95 / max | Sampled known-glyph hit median / p95 / max | Candidate hits |
| --- | --- | --- | --- |
| 11:41:32 | 12.483 / 12.835 / 15.723 ms | 0.072 / 0.081 / 0.124 ms | 54 of 64 |
| 11:53:03 | 8.624 / 9.071 / 9.885 ms | 0.010 / 0.011 / 0.013 ms | 61 of 64 |

These times are not equivalent workloads or playback timings. The candidate only tests previously known sampled line regions. A hit is speculative and does not prove the subtitle is unchanged. The detector measures full offline Analyze plus reset; file I/O and frame construction are excluded. Probe order alternates, but sequential probes may warm caches. Measurements do not include worker scheduling, rendering, HDR or presentation.

The second capture had one strict-glyph miss; unknown decisions include initialization and source gaps. Matched detector output is not independently proven subtitle ground truth. The retained-seed age cap is a resource limit, not a bound on how long a missed change could remain undetected.

## Why this cannot yet avoid regrouping

The strict sampled glyph check detects the synthetic added-stroke and filled-hole cases, but it can accept an added line outside its old regions, an alternate-colored mark, or an off-grid mark. Alternating checks can miss an entire one-frame A-B-A change. A current-source screen for additions is needed before any reuse is considered.

Four proposed novelty screens rejected every eligible comparison in both captures: 55 of 55 in the first and 62 of 62 in the second. The fallback-inclusive serial projection was 1.085–1.202 times reference work in the first capture and 1.104–1.106 times in the second. These projections include probe, attempted seed, and fallback detector costs, but exclude live scheduling and downstream checks. Some synthetic changed and unchanged controls trigger the same background veto; that is fallback, not evidence that a new glyph was found. A looser picture-row heuristic accepted synthetic additions, including a single glyph and off-grid marks. These candidates do not demonstrate a safe or useful reduction in total work.

Next investigation should profile the existing detector phases and inspect exact-equivalence opportunities for redundant per-pixel and row reads, while refining a current-source novelty check that covers the detector's actual picture-side, encoded-bar, panel, color and fringe domains. Retain exact-source/context invalidation and bounded current-pixel verification. Any eventual worker optimization must stay off the mandatory video path and be tested with changing and dense subtitles, moving picture, UI overlays, source progression and live deadlines. Do not rely on stale background pixels or a cached cue as evidence of absence or permission to discard picture.

## Reproduction and limitations

See [README.md](README.md) and the adjacent `vp0240_glyph_reference` analyzer. The stand-alone MSVC 14.44 CPU harness uses the static library from source `86505841bf125b7ddccc1e6fe9ca21bdc6660e0f`; its build script checks the source and library SHA-256. It runs controlled synthetic cases alongside a native capture and emits only derived CSV measurements. The detailed independently analyzed summaries for this local run are in the user's workspace, `vp0240_results_114132_verify_summary.json` and `vp0240_results_115303_verify_summary.json`. A production player build, live playback, GPU work and an end-to-end performance result were not part of this experiment.
