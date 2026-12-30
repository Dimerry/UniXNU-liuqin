#!/usr/bin/env python3
"""Summarize a compact WindowServer log captured during one controlled trial."""
import argparse
import re
from collections import Counter
from pathlib import Path


def summarize(path, expected_flags=None):
    lines = path.read_text(errors='replace').splitlines()
    flags = set()
    for line in lines:
        if not re.search(r'liuqin-(?:buckets|pass) ', line):
            continue
        match = re.search(r'\bflags=(0x[0-9a-fA-F]+|\d+)\b', line)
        if not match:
            raise SystemExit('Missing tuning flags in P6 telemetry')
        flags.add(int(match[1], 0))
    if len(flags) > 1:
        raise SystemExit(f'Mixed P6 tuning flags {sorted(flags)}. Repeat after warm-up.')
    if expected_flags is not None and flags != {expected_flags}:
        raise SystemExit(f'Expected P6 flags {expected_flags}, observed {sorted(flags)}')
    if flags:
        print(f'P6 observed flags={next(iter(flags)):#x}')
    totals = {kind: Counter() for kind in ('frame', 'wall', 'compose', 'draw')}
    groups = Counter()
    buckets = {}
    bucket_groups = 0
    pass_stats = Counter()
    pass_kind_us = Counter()
    pass_kind_cnt = Counter()
    pass_flags = Counter()
    seen = set()
    for line in lines:
        if line in seen:
            continue
        bmatch = re.search(r'liuqin-buckets n=(\d+)', line)
        if bmatch:
            seen.add(line)
            bucket_groups += 1
            for name, vals in re.findall(r'\b(surf_lin|surf_copy|priv|priv_pfv|shared|memless|other)=(\d+/\d+/\d+/\d+/\d+/\d+/\d+/\d+)', line[bmatch.start():]):
                nums = [int(x) for x in vals.split('/')]
                cur = buckets.setdefault(name, [0] * 8)
                for i, v in enumerate(nums):
                    cur[i] += v
            continue
        pmatch = re.search(r'liuqin-pass task_us=(\d+)', line)
        if pmatch:
            seen.add(line)
            tail = line[pmatch.start():]
            pfields = {k: int(v, 0) for k, v in re.findall(r'\b(task_us|passes|timed|dropped|invalid|sum_us|flags)=(0x[0-9a-fA-F]+|\d+)', tail)}
            pass_stats['samples'] += 1
            for k in ('task_us', 'passes', 'timed', 'dropped', 'invalid', 'sum_us'):
                pass_stats[k] += pfields.get(k, 0)
            if 'flags' in pfields:
                pass_flags[hex(pfields['flags'])] += 1
            km = re.search(r'kinds=([^\s]+)', tail)
            if km:
                for name, us, cnt in re.findall(r'(surf_lin|surf_copy|priv|priv_pfv|shared|memless|other):(\d+)/(\d+)', km[1]):
                    pass_kind_us[name] += int(us)
                    pass_kind_cnt[name] += int(cnt)
            continue
        match = re.search(r'liuqin-(frame|wall|compose|draw) n=\d+', line)
        if not match:
            continue
        seen.add(line)
        kind = match[1]
        fields = {key: int(value) for key, value in re.findall(r'(\w+)=(\d+)', line[match.start():])}
        if 'late' not in fields and kind != 'draw':
            continue
        if kind == 'frame' and 'invalid' in fields and 'missing' not in fields:
            fields['unclassified'] = fields['invalid']
        groups[kind] += 1
        for key, value in fields.items():
            totals[kind][key] += value * fields['n'] if key.endswith('_us') else value
    for kind, data in totals.items():
        n = data['n']
        if not groups[kind]:
            continue
        if kind == 'draw':
            print('draw', ' '.join(f'{key}={value}' for key, value in data.items()))
            continue
        if not n:
            reasons = ' '.join(f'{k}={data[k]}' for k in ('missing','early','reversed','future','unclassified') if k in data)
            print(f"{kind} groups={groups[kind]} no valid samples invalid={data['invalid']} {reasons}")
            continue
        print(f"{kind} groups={groups[kind]} n={n} late={100*data['late']/n:.2f}%")
        if kind == 'wall' and data['gpu_n']:
            print(f"  raw_turn_us={data['turn_total_ns']/data['gpu_n']/1000:.1f}")
        for key, value in sorted(data.items()):
            if key.endswith('_us'):
                print(f'  {key}={value/n:.1f}')
            elif key not in ('n', 'late'):
                print(f'  {key}={value}')
    if bucket_groups:
        print(f'buckets groups={bucket_groups} fields=p/f/l/c/g/akpx/bkpx/fkpx')
        for name in ('surf_lin', 'surf_copy', 'priv', 'priv_pfv', 'shared', 'memless', 'other'):
            if name in buckets and buckets[name][0]:
                print(f"  {name}={'/'.join(str(v) for v in buckets[name])}")
    if pass_stats['samples']:
        s = pass_stats['samples']
        print(f"pass samples={s} avg_task_us={pass_stats['task_us']/s:.1f} avg_sum_us={pass_stats['sum_us']/s:.1f} "
              f"timed={pass_stats['timed']} dropped={pass_stats['dropped']} invalid={pass_stats['invalid']} "
              f"flags={dict(pass_flags)}")
        for name in ('surf_lin', 'surf_copy', 'priv', 'priv_pfv', 'shared', 'memless', 'other'):
            if pass_kind_cnt[name]:
                print(f"  {name}_us={pass_kind_us[name]/s:.1f}/task ({pass_kind_us[name]/pass_kind_cnt[name]:.1f}/pass, n={pass_kind_cnt[name]})")
    return totals


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--allow-unpaired', action='store_true')
    parser.add_argument('--expect-flags', type=lambda text: int(text, 0), choices=range(8))
    args = parser.parse_args()
    if not summarize(args.log, args.expect_flags)['frame']['n']:
        if not args.allow_unpaired:
            raise SystemExit('No valid display samples')
        print('WARNING: no valid frame pairs. Queue latency is unknown. Ignore zero timing fields.')
