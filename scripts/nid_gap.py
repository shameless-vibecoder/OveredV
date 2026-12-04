#!/usr/bin/env python3
"""Name import gaps without confusing candidate names with implemented handlers.

Legacy usage: nid_gap.py HOST ACV_IMPORTS DES_IMPORTS TOOLS [--sources PATH ...]
Rename an existing report: nid_gap.py --name-report REPORT [--sources PATH ...]
Both modes print to stdout. Source paths may be files or source directories.
"""
import argparse
from collections import defaultdict
import importlib.util
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parent.parent
PATTERN = rb'\b(?:_?cell|_?sce|_?sys)[A-Za-z0-9_]{3,}\b'


def candidates(path):
    path = Path(path)
    files = (p for p in path.rglob('*') if p.suffix in {'.h', '.hpp', '.c', '.cpp', '.txt'}) if path.is_dir() else [path]
    names = set()
    for file in files:
        data = file.read_bytes()
        names.update(n.decode('ascii') for n in re.findall(PATTERN, data))
        names.update(n.decode('ascii') for n in re.findall(
            rb'\bREG_FUNC\s*\([^,]+,\s*([A-Za-z_][A-Za-z0-9_]*)', data))
        names.update(n.decode('ascii') for n in re.findall(
            rb'\bREG_FNID\s*\([^,]+,\s*"([A-Za-z_][A-Za-z0-9_]*)"', data))
        if file.suffix == '.txt':
            names.update(line for line in data.decode('ascii').splitlines()
                         if re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', line))
    return names


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('legacy', nargs='*', metavar='INPUT')
    ap.add_argument('--name-report', type=Path)
    ap.add_argument('--sources', nargs='*', default=[])
    a = ap.parse_args()
    if (a.name_report and a.legacy) or (not a.name_report and len(a.legacy) != 4):
        ap.error('supply --name-report or HOST ACV_IMPORTS DES_IMPORTS TOOLS')
    tools = Path(a.legacy[3]) if a.legacy else ROOT / 'ps3recomp/tools'
    spec = importlib.util.spec_from_file_location('nid_database', tools / 'nid_database.py')
    nd = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(nd)
    names = set()
    for source in [ROOT / 'scripts/nid_candidates.txt', ROOT / 'ps3recomp/libs', *a.sources]:
        names.update(candidates(source))
    table = {}
    for name in sorted(names):
        value = nd.compute_nid(name)
        if value in table and table[value] != name:
            raise ValueError(f'NID collision: {table[value]} / {name}')
        table[value] = name
    if a.name_report:
        report = a.name_report.read_text()
        print(re.sub(r'0x[0-9a-fA-F]{1,8}\b', lambda m: table.get(int(m[0], 16), m[0]), report), end='')
        return
    host, acv, des, _ = a.legacy
    implemented = {nd.compute_nid(n) for n in candidates(host)}
    acv_i = json.loads(Path(acv).read_text())
    des_set = {int(e['nid'], 16) for e in json.loads(Path(des).read_text())}
    gap = defaultdict(list)
    shared = matched_only = 0
    for e in acv_i:
        value = int(e['nid'], 16)
        if value in des_set:
            shared += 1
        elif value in implemented:
            matched_only += 1
        else:
            gap[e['library']].append(table.get(value, e['nid']))
    print(f'ACV imports: {len(acv_i)}')
    print(f"  also used by Demon's Souls (implemented for sure): {shared}")
    print(f'  not used by DeS but a runtime name matches:        {matched_only}')
    print(f'  REAL GAP (no evidence of an implementation):        {sum(map(len, gap.values()))}\n')
    for lib, items in sorted(gap.items(), key=lambda kv: -len(kv[1])):
        print(f'  {lib:24s} {len(items):3d}  ' + ', '.join(items))


if __name__ == '__main__':
    main()
