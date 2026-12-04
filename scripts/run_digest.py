#!/usr/bin/env python3
"""Stream a ps3recomp stderr log into a compact text or JSON digest.

Usage: python3 -B scripts/run_digest.py LOG [--top 40] [--family-examples 1] [--json]
First/last lines represent distinct normalized families (blank lines excluded).
Highlights retain the first 50 distinct exact lines per tag and count later repeats;
omitted occurrences are reported. SPURSTRACE counts calls and returns separately.
Memory scales with distinct families, paths and wait objects, not total line count.
"""
import argparse
from collections import Counter, OrderedDict
import json
from pathlib import Path
import re
import sys

NUMBER = re.compile(r'\b(?:tid|thread(?:_id)?)\s*[=:]\s*(?:0x[0-9a-f]+|\d+)|0x[0-9a-f]+|(?<![A-Za-z_])\d+', re.I)
TAGS = ('[prx]', '[libspurs_jq]', '[libsre]', 'LLE-ONLY', 'UNRESOLVED',
        '[boot]', '[cellGame]', '[cellSaveData]', 'panic', 'assert', 'SIGSEGV', 'Cannot access memory')
HIGHLIGHT = re.compile('|'.join(re.escape(t) for t in TAGS))
TRACE = re.compile(r'\[SPURSTRACE\]\s+nid=(0x[0-9a-fA-F]+)')
TARGET = re.compile(r'->\s*(libsre|libspurs_jq|HLE)\b')
REG = re.compile(r'\br([3-6])=(0x[0-9a-fA-F]+|\d+)')
OPEN = re.compile(r'''\[fs\]\s+open\s+(['"])(.*?)\1''')
WAIT = re.compile(r'\[WAIT\]\s+(?:t=\d+us\s+)?(\w+)\(([^)]*)\)')
OBJECT = re.compile(r'\b(?:q|sem|mutex|cond|event|ef|flag|id|tid|obj|object|rwlock|queue|equeue|eq|event_flag)\s*=\s*(0x[0-9a-fA-F]+|\d+)')


def normalize(line):
    return NUMBER.sub(lambda m: '<thread>' if m[0].lower().startswith(('tid', 'thread'))
                      else '<hex>' if m[0].lower().startswith('0x') else '<num>', line)


def digest(path, top=40, examples=1):
    families = {}
    first, last = [], OrderedDict()
    highlights = {tag: {} for tag in TAGS}
    omitted = Counter()
    traces, paths, waits = {}, Counter(), {}
    count = 0
    with path.open(encoding='utf-8', errors='replace') as stream:
        for count, raw in enumerate(stream, 1):
            line = raw.rstrip('\r\n')
            family = normalize(line)
            row = families.get(family)
            if row is None:
                row = families[family] = dict(template=family, count=0, first_line=count,
                                               last_line=count, examples=[])
            row['count'] += 1
            row['last_line'] = count
            if len(row['examples']) < examples and line[:160] not in row['examples']:
                row['examples'].append(line[:160])
            if line.strip():
                item = dict(line_number=count, text=line)
                if row['count'] == 1 and len(first) < 3:
                    first.append(item)
                last.pop(family, None)
                last[family] = item
                if len(last) > 3:
                    last.popitem(last=False)
            for tag in set(HIGHLIGHT.findall(line)):
                bucket = highlights[tag]
                if line in bucket:
                    bucket[line]['count'] += 1
                    bucket[line]['last_line'] = count
                elif len(bucket) < 50:
                    bucket[line] = dict(text=line, count=1, first_line=count, last_line=count)
                else:
                    omitted[tag] += 1
            if '[SPURSTRACE]' in line:
                match = TRACE.search(line)
                if match:
                    nid = match[1].upper().replace('0X', '0x')
                    trace = traces.setdefault(nid, dict(nid=nid, count=0, returns=0, targets=[], first_registers={}))
                    if 'RETURNED' in line:
                        trace['returns'] += 1
                    else:
                        trace['count'] += 1
                        target = TARGET.search(line)
                        if target and target[1] not in trace['targets']:
                            trace['targets'].append(target[1])
                        for reg, value in REG.findall(line):
                            trace['first_registers'].setdefault('r' + reg, value)
            if '[fs]' in line:
                for match in OPEN.finditer(line):
                    paths[match[2]] += 1
            if '[WAIT]' in line:
                match = WAIT.search(line)
                if match:
                    obj = OBJECT.search(match[2])
                    key = (match[1], obj[1] if obj else None)
                    wait = waits.setdefault(key, dict(call=key[0], object_id=key[1], count=0,
                                                      first_line=count, last_line=count))
                    wait['count'] += 1
                    wait['last_line'] = count
    selected = {}
    for bucket in highlights.values():
        for line, row in bucket.items():
            selected[line] = row
    return dict(file=str(path), line_count=count, file_size=path.stat().st_size,
                first_lines=first, last_lines=list(last.values()),
                families=sorted(families.values(), key=lambda r: (-r['count'], r['first_line']))[:top],
                highlights=sorted(selected.values(), key=lambda r: r['first_line']),
                highlight_omitted_occurrences=dict(omitted), spurs_trace=list(traces.values()),
                file_opens=[dict(path=p, count=c) for p, c in paths.items()],
                dcx_seen=any('.dcx' in p.lower() for p in paths), waits=list(waits.values()))


def print_text(data):
    print(f"{data['file']}\nLines: {data['line_count']:,}  Size: {data['file_size']:,} bytes")
    for key in ('first_lines', 'last_lines'):
        print('\n' + key.replace('_', ' ').title() + ' (distinct families):')
        for row in data[key]:
            print(f"  {row['line_number']}: {row['text']}")
    print('\nFamilies: count | first | last | template | examples (160 chars)')
    for row in data['families']:
        print(f"{row['count']} | {row['first_line']} | {row['last_line']} | {row['template']}")
        for example in row['examples']:
            print('    ' + example)
    print('\nHighlights: count | first | last | line')
    for row in data['highlights']:
        print(f"{row['count']} | {row['first_line']} | {row['last_line']} | {row['text']}")
    if data['highlight_omitted_occurrences']:
        print('Omitted occurrences beyond per-tag 50-line cap: ' + json.dumps(data['highlight_omitted_occurrences']))
    print('\nSPURSTRACE: NID | calls | returns | targets | first call registers')
    for row in data['spurs_trace']:
        print(f"{row['nid']} | {row['count']} | {row['returns']} | {','.join(row['targets']) or 'unknown'} | {row['first_registers']}")
    print('\nFile opens: count | path')
    for row in data['file_opens']:
        print(f"{row['count']} | {row['path']}")
    print(f"Any .dcx path: {data['dcx_seen']}")
    print('\nWAIT: call | object id | count | first | last (objectless calls use -)')
    for row in data['waits']:
        print(f"{row['call']} | {row['object_id'] or '-'} | {row['count']} | {row['first_line']} | {row['last_line']}")


def nonnegative(value):
    number = int(value)
    if number < 0:
        raise argparse.ArgumentTypeError('must be nonnegative')
    return number


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--top', type=nonnegative, default=40)
    parser.add_argument('--family-examples', type=nonnegative, default=1)
    parser.add_argument('--json', action='store_true')
    args = parser.parse_args()
    try:
        data = digest(args.log, args.top, args.family_examples)
    except OSError as error:
        parser.exit(1, f'{error}\n')
    if args.json:
        json.dump(data, sys.stdout, ensure_ascii=True, indent=2)
        print()
    else:
        print_text(data)


if __name__ == '__main__':
    main()
