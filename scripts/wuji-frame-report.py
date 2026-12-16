"""Summarize Wuji display counter windows without using GPU submissions as frame counts."""
import argparse
from pathlib import Path
import re
from statistics import median

PATTERN = re.compile(
    r'\[\s*([0-9.]+)\] wuji frames: direct (\d+) n (\d+) us (\d+) fps10 (\d+) '
    r'p50 (\d+) p95 (\d+) p99 (\d+) max (\d+) repeat (\d+) late (\d+) '
    r'idle (\d+) unknown (\d+) fallback (\d+)'
    r'(?: fence8 (\d+) post (\d+) long20 (\d+))?')


def report(path):
    text = (path / 'console-wuji.txt').read_text(errors='replace')
    print(path.name)
    for line in text.splitlines():
        if re.search(r'wuji (?:display: refresh|dsi:|dpu: (?:120 Hz: autorefresh|scanout READY|verified early-retire|zero-copy|FAULT|scanout rollback|first flip did not latch)|autoreset: user)', line):
            print(line[:190])
    windows = []
    seen = set()
    duplicates = 0
    for row in PATTERN.findall(text):
        t = float(row[0])
        total,n,us,fps10,p50,p95,p99,longest,repeat,late,idle,unknown,fallback = map(int,row[1:14])
        if not (0 < n <= 128 and us and p50 <= p95 <= p99 <= longest <= 100000
                and abs(n * 10000000 / us - fps10) <= 0.51):
            raise ValueError(f'inconsistent sample near {t}s')
        extra = tuple(map(int, row[14:])) if row[14] else ()
        if extra and (extra[0] > n or extra[1] > late or extra[2] > n):
            raise ValueError(f'inconsistent stage counters near {t}s')
        values = (total,n,us,fps10,p50,p95,p99,longest,repeat,late,idle,unknown,fallback,*extra)
        # The console may replay a whole block on shutdown with fresh timestamps.
        if values in seen:
            duplicates += 1
            continue
        if windows and total < windows[-1][1] + n:
            raise ValueError(f'overlapping windows near {t}s')
        seen.add(values)
        windows.append((t, *values))
    if duplicates:
        print('identical windows ignored:', duplicates)
    flips = re.findall(r'wuji dpu: flips (\d+) .*?timeouts (\d+), faults (\d+)\).*?fence (\d+) waits .*?timeouts (\d+), surfaces \d+/\d+, panel (\d+)', text)
    if flips:
        print('last sampled flips, latch timeouts, faults, fence waits, fence errors, panel restores:',
              list(map(int, flips[-1])))
    if not windows:
        print('No complete confirmed-latch window. No FPS estimate.')
        return
    count = sum(row[2] for row in windows)
    elapsed = sum(row[3] for row in windows)
    print(f'{len(windows)} completed windows, {count} active intervals, {elapsed/1e6:.3f}s, {count*1e6/elapsed:.2f} FPS')
    print('repeated transfers, late transfers after offer, idle gaps, unknown distances:',
          [sum(row[k] for row in windows) for k in range(9,13)])
    print('latest cumulative direct, worker fallbacks:', windows[-1][1], windows[-1][13])
    if all(len(w) == 17 for w in windows):
        print('fence >=8.33ms, extra transfers after commit, intervals >=20ms:',
              [sum(row[k] for row in windows) for k in range(14,17)])
    paced = re.findall(r'panel \d+ paced (\d+) polls (\d+)', text)
    if paced:
        print('last sampled paced waits, polls:', *paced[-1])
    peak = max(windows, key=lambda row: row[4])
    print('fastest window end_s FPS p50_us p95_us p99_us:', peak[0], peak[4] / 10, *peak[5:8])
    fast = [row for row in windows if row[5] < 10000]
    if fast:
        # Compare high-cadence windows separately from intentionally slow UI.
        nfast = sum(row[2] for row in fast)
        print('p50 <10ms windows, FPS, median window p95/p99 us, extra transfers per 100 intervals:',
              len(fast), round(nfast*1e6/sum(row[3] for row in fast), 2),
              median(row[6] for row in fast), median(row[7] for row in fast),
              round(100*sum(row[10] for row in fast)/nfast, 2))
    print('time_s active_nsamples FPS p50_us p95_us p99_us max_us repeated late idle unknown')
    for t,_,n,_,fps10,*rest in windows:
        print(t,n,fps10 / 10,*rest[:8])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('captures',type=Path,nargs='+')
    for capture in parser.parse_args().captures:
        report(capture)
