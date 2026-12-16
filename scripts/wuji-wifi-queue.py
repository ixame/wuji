"""Summarize scan progress between two byte offsets in a host log, omitting all network identifiers."""
from collections import Counter
from pathlib import Path
import argparse
import re

def report(path, start, end):
    counts = Counter()
    service = re.compile(rb'wifid(?:\([^)]*\))?\[(\d+)\]')
    pids = set()
    ui = False
    results = []
    bands = []
    totals = []
    events = {
        b'event=if_attached': 'attached',
        b'cacheOnly=1': 'cache_requests',
        b'Dequeuing command type: "Scan"': 'dequeued',
        b'Enqueuing command type: "Scan"': 'enqueued',
        b'ScanDone': 'scan_done',
        b'UI-SCAN: Starting scan sequence with': 'ui_sequences',
        b'UI-SCAN: Scan cache query failed': 'cache_query_errors',
        b'UI-SCAN: Cancelled scan sequence': 'ui_cancelled',
    }
    with path.open('rb') as stream:
        stream.seek(start)
        while stream.tell() < end:
            line = stream.readline(end-stream.tell())
            if not line:
                break
            proc = service.search(line)
            if not proc:
                continue
            pids.add(proc[1])
            if b'UI-SCAN: Starting scan sequence with' in line:
                ui = True
            for marker, label in events.items():
                if marker in line:
                    counts[label] += 1
                    if ui and label in ('dequeued', 'scan_done'):
                        counts[label + '_after_ui_start'] += 1
            completed = re.search(rb'UI-SCAN: Completed ([25.46]+)GHz scan with (\d+) results?', line)
            if completed:
                bands.append((completed[1].decode(),int(completed[2])))
            cached = re.search(rb'UI-SCAN: Added .*?scan results to cache.*?total: (\d+)',line)
            if cached:
                totals.append(int(cached[1]))
            if b'proc=Preferences' in line and b'UI SCAN RESULTS DID' in line:
                counts['settings_event_lines'] += 1
            match = re.search(rb'\bresults=(\d+)\b',line)
            if match:
                results.append(('ui' if ui else 'initial',int(match[1])))
    print('wifid instances',len(pids),'event lines',dict(counts))
    print('UI results (GHz, records)',bands[:32],'cache totals',totals[:32])
    print('reported counts by window (not unique networks)',results[:40])

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log',type=Path)
    parser.add_argument('start',type=Path,help='file holding initial byte offset')
    parser.add_argument('end',type=Path,nargs='?',help='file holding exclusive end offset')
    args = parser.parse_args()
    first = int(args.start.read_text())
    size = args.log.stat().st_size
    last = int(args.end.read_text()) if args.end else size
    if not 0 <= first <= last <= size:
        parser.error('offsets outside this log')
    report(args.log, first, last)
