"""Read the anonymized hardware traces, never a serial port."""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent / 'evidence'


def read(revision):
    lines = (ROOT / f'V{revision}.txt').read_text(encoding='utf8').splitlines()
    assert lines.count('QY,SELLER_V7,RAM,GPIO46=LOW,PSRAM=8388608,UART=115200') == 1
    assert lines[-2].endswith(',GPIO46=LOW')
    assert lines[-1].endswith('physical_timing=NOT_TESTED')
    assert ('internal_test=OK' in lines[-1]) == (revision != 1)
    assert any(x.startswith(f'QY,diag=V{revision},') for x in lines)
    phases = (0, 1, 1024, 1024, 1024, 4096)[revision-1]
    metrics = {}
    seen = set()
    window = None
    summary = None
    for line in lines:
        fields = dict(re.findall(r'(\w+)=([^,]+)', line))
        if 'metric' in fields:
            name = fields.pop('metric')
            metrics[name] = {key: int(value) for key, value in fields.items()}
        if 'vsync_us' in fields:
            stamps = [int(v) for v in fields['vsync_us'].split('/') if int(v)]
            assert len(stamps) == (2 if revision == 1 else 1)
            assert abs(int(fields['lcd_us']) - stamps[-1]) <= 5
            if fields['part'] == '0':
                assert abs(int(fields['rmt_loop_us']) - 6670) <= 3
        if 'eof_ticks,' in line:
            eof = [int(v) for v in line.split(',')[3:]]
            seen.add(fields['part'])
            assert len(eof) == (25 if fields['part'] == '0' else 19)
            assert all(a < b for a, b in zip(eof, eof[1:]))
        if 'phases' in fields:
            summary = int(fields['phases'])
        if 'window_us' in fields:
            window = int(fields['window_us'])
            assert int(fields['deadline_ticks']) == 240000000 // 85
    assert summary == phases and seen == ({'0'} if revision == 1 else {'0', '1'})
    if revision >= 3:
        assert any('observer_anomalies=0' in x for x in lines)
        if revision <= 4:
            assert metrics['prefill_ticks']['n'] == 2*phases
        assert metrics['refill32_ticks']['n'] == 41*phases
        for key in ('refill28_ticks','phase_ticks','scan_ticks','rearm_ticks'):
            assert metrics[key]['n'] == phases
        assert metrics['refill32_ticks']['over'] == (1 if revision == 3 else 0)
        assert metrics['refill28_ticks']['over'] == 0
        assert (metrics['refill32_ticks']['max'] <= 45120) == (revision >= 4)
    if revision >= 5:
        assert window and any('diagnostic_complete=1,qualification=NOT_RUN' in x for x in lines)
        period = metrics['period_ticks']
        assert period['n'] == period['over'] == phases-1
        assert period['min'] > 240000000 / 85
        assert metrics['idle_us']['n'] == (phases-1)//128
        for key in ('last_isr0_ticks','gate_gap_us','eof_span_768_ticks'):
            assert metrics[key]['n'] == phases
        mean_hz = phases * 1e6 / window
        assert abs(mean_hz - 240000000 / period['mean']) < 0.01
        clock = 240 * 276 * 768 / metrics['eof_span_768_ticks']['mean']
        assert abs(clock - 100/3) < 0.005
        print(f'V{revision}: {phases} phases, {mean_hz:.5f} Hz, EOF implies {clock:.5f} MHz')
    if revision == 6:
        assert metrics['ready26_lead_ticks']['min'] > 0
        assert metrics['period_nonidle_ticks']['n'] + metrics['idle_us']['n'] == phases-1
        assert metrics['gap_after_cmd_ticks']['n'] == phases
        assert metrics['gap_after_cmd_ticks']['max'] < 240*40
    return metrics


if __name__ == '__main__':
    runs = [read(i) for i in range(1, 7)]
    m = runs[3]
    assert runs[5]['gate_gap_us']['mean'] < runs[4]['gate_gap_us']['mean']
    assert runs[2]['prefill_ticks']['max'] > m['prefill_ticks']['max']
    print('V1-V6 offline trace checks passed')
    for name in ('lcd0_us', 'lcd1_us', 'rmt0_us', 'rmt1_us', 'last_eof0_ticks',
                 'last_eof1_ticks', 'tail0_ticks', 'tail1_ticks', 'prefill_ticks',
                 'refill32_ticks', 'refill28_ticks', 'phase_ticks', 'scan_ticks', 'rearm_ticks'):
        scale = 240 if name.endswith('_ticks') else 1
        print("V4", name, 'min/mean/max us', *(round(m[name][k]/scale, 3) for k in ('min', 'mean', 'max')))
