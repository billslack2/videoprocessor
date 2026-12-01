import csv
import io
import unittest

import vp0240_reference_analyzer as analyzer


FIELDS=list(analyzer.BASE)+[f'{p}_{f}' for p in analyzer.PROBES for f in analyzer.PROBE_FIELDS]+['truth_cue']


def row(seq, truth='A', sparse='miss', dense='miss', sparse_seed=0, dense_seed=0):
    r={k:'0' for k in FIELDS}
    r.update(cohort='synthetic',scenario='new-glyph',sequence=str(seq),source_frame=str(seq+100),
             source_generation='1',oracle_detected='1',oracle_held='0',oracle_worklimit='0',
             oracle_lines='1',oracle_left='10',oracle_top='20',oracle_right='50',oracle_bottom='30',
             oracle_owner_hash='123',oracle_ms='20',expected_changed='0',known_native_change='0',truth_cue=truth)
    for p,state,seed in (('sparse',sparse,sparse_seed),('dense',dense,dense_seed)):
        r.update({f'{p}_seed_sequence':str(seed),f'{p}_oracle_shape_equal':'1' if seed else '-1',
                  f'{p}_oracle_authority_equal':'1' if seed else '-1',f'{p}_result':state,
                  f'{p}_reason':'test',f'{p}_samples':'4',f'{p}_bytes':'24',
                  f'{p}_ms':'1.5',f'{p}_seed_ms':'0.5' if not seed else '0'})
    return r


def parse(rows, fields=FIELDS):
    s=io.StringIO(newline='')
    w=csv.DictWriter(s,fieldnames=fields)
    w.writeheader();w.writerows(rows);s.seek(0)
    return analyzer.parse(csv.DictReader(s))


class AnalyzerTests(unittest.TestCase):
    def test_explicit_truth_is_relative_to_each_active_seed(self):
        first=row(1,truth='A')
        changed=row(2,truth='B',sparse='hit',dense='miss',sparse_seed=1,dense_seed=1)
        changed['expected_changed']='1';changed['known_native_change']='1'
        changed['sparse_oracle_shape_equal']='1'  # oracle can alias; truth must still flag
        after=row(3,truth='B',sparse='miss',dense='hit',sparse_seed=1,dense_seed=2)
        after['expected_changed']='1'  # altered relative to initial A, but same as dense seed B
        out=analyzer.summarize(parse([first,changed,after]),'abc')['groups'][0]['probes']
        self.assertEqual(out['sparse']['checks']['hits_despite_truth_cue_change'],1)
        self.assertEqual(out['sparse']['checks']['truth_cue_change_with_oracle_shape_equal'],2)
        self.assertEqual(out['dense']['checks']['hits_despite_truth_cue_change'],0)
        self.assertEqual(out['dense']['checks']['truth_cue_same'],1)
        self.assertEqual(out['dense']['checks']['hits_on_labeled_altered_frame'],1)
        self.assertEqual(out['sparse']['checks']['misses_with_oracle_shape_equal'],1)

    def test_native_unknown_never_becomes_ground_truth(self):
        a=row(8,truth='unknown');b=row(10,truth='unknown',sparse='hit',sparse_seed=8)
        a['cohort']=b['cohort']='native'
        b['sparse_oracle_shape_equal']='0';b['sparse_oracle_authority_equal']='0'
        report=analyzer.summarize(parse([a,b]),'abc')['groups'][0]
        self.assertEqual(report['continuity']['missing_sequence_ids'],1)
        self.assertEqual(report['probes']['sparse']['checks']['rows_with_truth_seed'],0)
        self.assertEqual(report['probes']['sparse']['checks']['hits_with_oracle_shape_change'],1)
        self.assertEqual(report['probes']['sparse']['checks']['hits_despite_truth_cue_change'],0)

    def test_generation_reset_and_duplicate_are_not_flattened(self):
        data=[row(1),row(1),row(3),row(1)]
        data[-1]['source_generation']='2'
        c=analyzer.summarize(parse(data),'abc')['groups'][0]['continuity']
        self.assertEqual((c['duplicates'],c['forward_gaps'],c['missing_sequence_ids'],c['generation_changes']),(1,1,1,1))

    def test_invalid_input_and_sample_bytes_are_reported(self):
        r=row(1);r['sparse_bytes']='-1'
        p=analyzer.summarize(parse([r]),'abc')['groups'][0]['probes']['sparse']
        self.assertEqual(p['logical_sample_bytes_unknown_frames'],1)
        self.assertEqual(p['logical_sample_bytes_per_frame']['n'],0)
        r['sparse_ms']='nan'
        with self.assertRaises(ValueError): parse([r])
        with self.assertRaises(ValueError): analyzer.parse(csv.DictReader(io.StringIO('cohort\nx\n')))

    def test_nearest_rank_percentiles_are_deterministic(self):
        d=analyzer.distribution(list(range(1,21)))
        self.assertEqual((d['p50'],d['p95'],d['max']),(10,19,20))

    def test_projection_includes_detector_on_miss_and_unknown(self):
        a=row(1,sparse='unknown');b=row(2,sparse='miss',sparse_seed=1)
        c=row(3,sparse='hit',sparse_seed=2)
        p=analyzer.summarize(parse([a,b,c]),'abc')['groups'][0]['probes']['sparse']
        self.assertEqual(p['projected_serial_total_ms'],45.0)
        self.assertEqual(p['reference_full_analyze_total_ms'],60.0)
        self.assertEqual(p['projected_to_reference_total_ratio'],0.75)
        self.assertEqual(p['projected_serial_ms_with_full_analyze_on_nonhits']['max'],22.0)

    def test_hybrid_reports_untested_frames_and_truth_change_lag(self):
        items=[row(1,'A'),row(2,'A'),row(3,'B'),row(4,'B')]
        fields=FIELDS+sorted(analyzer.HYBRID_INPUT)+['hybrid_scout_bytes','hybrid_dense_bytes']
        for i,r in enumerate(items):
            r.update(hybrid_seed_sequence='1',hybrid_oracle_shape_equal='1',
                hybrid_oracle_authority_equal='1',hybrid_scout_result='hit',
                hybrid_dense_result='not_run' if i in (0,2) else ('miss' if i==3 else 'hit'),
                hybrid_result='miss' if i==3 else ('unknown' if i==0 else 'hit'),
                hybrid_scout_samples='5',hybrid_dense_samples='0' if i in (0,2) else '10',
                hybrid_scout_bytes='30',hybrid_dense_bytes='0' if i in (0,2) else '60',
                hybrid_scout_ms='0.1',hybrid_dense_ms='0' if i in (0,2) else '0.3',hybrid_seed_ms='0')
        report=analyzer.summarize(parse(items,fields),'abc')['groups'][0]['probes']['hybrid']
        self.assertEqual(report['dense_not_run'],2)
        self.assertEqual(report['hits_without_dense_run'],1)
        self.assertEqual(report['checks']['hits_despite_truth_cue_change'],1)
        self.assertEqual(report['explicit_truth_change_miss_lag']['first_miss_lag_source_frames']['max'],1)
        self.assertEqual(report['logical_sample_bytes_per_frame']['max'],90)
        self.assertAlmostEqual(report['projected_serial_total_ms'],41.0)

    def test_incomplete_hybrid_schema_is_rejected(self):
        items=[row(1)]
        items[0]['hybrid_result']='hit'
        with self.assertRaises(ValueError): parse(items,FIELDS+['hybrid_result'])

    def test_optional_v2_candidates_have_independent_seed_and_projection(self):
        items=[row(1,'A'),row(2,'B')]
        extra=[f'{p}_{f}' for p in analyzer.OPTIONAL_PROBES for f in analyzer.PROBE_FIELDS]
        for i,r in enumerate(items):
            for p in analyzer.OPTIONAL_PROBES:
                for f in analyzer.PROBE_FIELDS:
                    r[f'{p}_{f}']=r[f'sparse_{f}']
                if i:
                    r[f'{p}_seed_sequence']='1'
                    r[f'{p}_oracle_shape_equal']='1'
                    r[f'{p}_oracle_authority_equal']='1'
                    r[f'{p}_seed_ms']='0'
                    r[f'{p}_result']='hit' if p=='glyph' else 'miss'
        out=analyzer.summarize(parse(items,FIELDS+extra),'abc')['groups'][0]['probes']
        self.assertEqual(out['glyph']['checks']['hits_despite_truth_cue_change'],1)
        self.assertEqual(out['novelty']['checks']['hits_despite_truth_cue_change'],0)
        self.assertEqual(out['strict_glyph']['checks']['hits_despite_truth_cue_change'],0)
        self.assertEqual(out['roi_novelty']['checks']['hits_despite_truth_cue_change'],0)
        self.assertEqual(out['cluster_novelty']['checks']['hits_despite_truth_cue_change'],0)
        self.assertEqual(out['anchor_novelty']['checks']['hits_despite_truth_cue_change'],0)
        self.assertEqual(out['glyph']['projected_serial_total_ms'],23.5)
        self.assertEqual(out['novelty']['projected_serial_total_ms'],43.5)
        self.assertEqual(out['strict_glyph']['projected_serial_total_ms'],43.5)
        self.assertEqual(out['roi_novelty']['projected_serial_total_ms'],43.5)
        self.assertEqual(out['cluster_novelty']['projected_serial_total_ms'],43.5)
        self.assertEqual(out['anchor_novelty']['projected_serial_total_ms'],43.5)
        with self.assertRaises(ValueError): parse([dict(row(1),glyph_result='hit')],FIELDS+['glyph_result'])


    def test_backed_glyph_tracks_own_seed_truth_and_fallback_cost(self):
        items = [row(1, 'A'), row(2, 'A'), row(3, 'B'), row(4, 'B')]
        states = ('unknown', 'hit', 'hit', 'miss')
        fields = FIELDS + [f'backed_glyph_{f}' for f in analyzer.PROBE_FIELDS]
        for i, r in enumerate(items):
            for field in analyzer.PROBE_FIELDS:
                r[f'backed_glyph_{field}'] = r[f'sparse_{field}']
            r['backed_glyph_result'] = states[i]
            if i:
                r['backed_glyph_seed_sequence'] = '1'
                r['backed_glyph_seed_ms'] = '0'
                r['backed_glyph_oracle_shape_equal'] = '1' if i == 1 else '0'
                r['backed_glyph_oracle_authority_equal'] = '1' if i == 1 else '0'
            if i >= 2:
                r['expected_changed'] = '1'
        probe = analyzer.summarize(parse(items, fields), 'abc')['groups'][0]['probes']['backed_glyph']
        self.assertEqual(probe['decisions'], {'unknown': 1, 'hit': 2, 'miss': 1})
        self.assertEqual(probe['checks']['truth_cue_same'], 1)
        self.assertEqual(probe['checks']['truth_cue_changed'], 2)
        self.assertEqual(probe['checks']['hits_despite_truth_cue_change'], 1)
        self.assertEqual(probe['checks']['hits_with_oracle_shape_change'], 1)
        self.assertEqual(probe['projected_serial_total_ms'], 46.5)
        self.assertEqual(probe['reference_full_analyze_total_ms'], 80.0)

    def test_backed_glyph_is_optional_but_incomplete_schema_fails(self):
        old = analyzer.summarize(parse([row(1)]), 'abc')['groups'][0]['probes']
        self.assertNotIn('backed_glyph', old)
        with self.assertRaisesRegex(ValueError, 'incomplete backed_glyph CSV fields'):
            parse([dict(row(1), backed_glyph_result='hit')], FIELDS + ['backed_glyph_result'])


    def test_backed_fixture_checker_rejects_missing_and_wrong_decisions(self):
        fields = FIELDS + [f'backed_glyph_{f}' for f in analyzer.PROBE_FIELDS]
        items = []
        for side in ('top', 'bottom'):
            for geometry in ('crossing', 'detached'):
                for case in ('stable', 'moving_outside', 'glyph_changed',
                             'backing_changed', 'context_reset', 'moving_outside_uhd',
                             'glyph_changed_uhd', 'backing_changed_uhd',
                             'moving_side_only_uhd', 'moving_gap_only_uhd'):
                    is_changed = case in ('glyph_changed', 'backing_changed', 'glyph_changed_uhd', 'backing_changed_uhd')
                    decisions = ('unknown', 'hit', 'miss' if is_changed else
                                 ('unknown' if case == 'context_reset' else 'hit'), 'hit')
                    for i, state in enumerate(decisions):
                        r = row(i+1, 'B' if is_changed and i >= 2 else 'A')
                        r['scenario'] = f'{side}_{geometry}_{case}'
                        for field in analyzer.PROBE_FIELDS:
                            r[f'backed_glyph_{field}'] = r[f'sparse_{field}']
                        r['backed_glyph_result'] = state
                        items.append(r)
        self.assertEqual(analyzer.check_backed_fixtures(parse(items, fields)), 40)
        side = [r for r in items if r['scenario'] == 'top_detached_moving_side_only_uhd']
        side[2]['oracle_detected'] = side[3]['oracle_detected'] = '0'
        parsed = parse(items, fields)
        self.assertEqual(analyzer.check_backed_fixtures(parsed), 40)
        detail = analyzer.split_motion_detector_results(parsed)['top_detached_moving_side_only_uhd']
        self.assertEqual(detail['oracle_detected'], [1, 1, 0, 0])
        self.assertEqual(detail['oracle_undetected_source_sequences'], [3, 4])
        gap = [r for r in items if r['scenario'] == 'bottom_detached_moving_gap_only_uhd']
        gap[2]['oracle_detected'] = '0'
        with self.assertRaisesRegex(ValueError, 'detector lost the unchanged cue during gap-only motion'):
            analyzer.check_backed_fixtures(parse(items, fields))
        gap[2]['oracle_detected'] = '1'
        with self.assertRaisesRegex(ValueError, 'expected exactly source sequences'):
            analyzer.check_backed_fixtures(parse(items[:-1], fields))
        items[2]['backed_glyph_result'] = 'miss'
        with self.assertRaisesRegex(ValueError, 'decisions'):
            analyzer.check_backed_fixtures(parse(items, fields))


    def test_isolated_backed_lane_does_not_parse_or_project_unrun_lanes(self):
        fields = FIELDS + [f'backed_glyph_{f}' for f in analyzer.PROBE_FIELDS]
        r = row(1, 'unknown')
        for field in analyzer.PROBE_FIELDS:
            r[f'backed_glyph_{field}'] = r[f'sparse_{field}']
        r['sparse_result'] = r['dense_result'] = 'not_run'
        stream = io.StringIO(newline='')
        writer = csv.DictWriter(stream, fieldnames=fields)
        writer.writeheader(); writer.writerow(r); raw = stream.getvalue()
        with self.assertRaises(ValueError):
            analyzer.parse(csv.DictReader(io.StringIO(raw)))
        parsed = analyzer.parse(csv.DictReader(io.StringIO(raw)), backed_only=True)
        report = analyzer.summarize(parsed, 'abc', backed_only=True)
        self.assertEqual(list(report['groups'][0]['probes']), ['backed_glyph'])
        self.assertEqual(report['groups'][0]['probes']['backed_glyph']['decisions']['miss'], 1)


if __name__=='__main__':
    unittest.main()
