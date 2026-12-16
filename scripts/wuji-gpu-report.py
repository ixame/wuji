"""Validate a native GPU trace using only numeric GPU and restart markers."""
import argparse
from collections import Counter
import json
from pathlib import Path
import re


def analyze(path, mhz, rows):
    text = (path/'console-wuji.txt').read_text(errors='replace')
    target = re.search(r'Wuji native: start (\d+) MHz, ceiling (\d+) MHz',text)
    if not target or tuple(map(int,target.groups())) != (222, mhz):
        raise ValueError('unexpected startup profile')
    for marker in ('table: variant 0 (built 0), 18 GX levels + off (160..1200 MHz), 4 GMU levels + off',
                   'HFI perf table ACKED', 'HFI bandwidth table ACKED',
                   'HFI GX vote 222 MHz, 2136718 KBps ACKED', 'gov: on (gpu-hyper'):
        if marker not in text:
            raise ValueError(f'missing native startup evidence: {marker}')
    requests = {}
    replies = {}
    samples = {}
    def record(series, ticket, value):
        if ticket in series or not 1 <= ticket <= 128:
            raise ValueError(f'duplicate or invalid trace ID {ticket}')
        series[ticket] = value

    for line in text.splitlines():
        m = re.search(r'GVT (\d+) ask (\d+)->(\d+) MHz ddr (\d+)->(\d+) seq (\d+)',line)
        if m:
            ticket,old,new,prev,bw,seq = map(int,m.groups())
            if max(old,new)>mhz or (prev,bw)!=(rows[old]['bw'],rows[new]['bw']):
                raise ValueError(f'vote {ticket} violates the DT or cap')
            record(requests,ticket,(old,new,seq))
        m = re.search(r'GVT (\d+) return (\d+) seq (\d+) submitted (\d+)',line)
        if m:
            ticket,ok,seq,submitted = map(int,m.groups())
            record(replies,ticket,(ok,seq,submitted))
        m = re.search(r'GVT (\d+) sample submitted (\d+) done (\d+) busy_us (\d+) slept (\d+)',line)
        if m:
            ticket,submitted,done,busy,slept = map(int,m.groups())
            record(samples,ticket,done)
    if list(requests) != list(range(1,len(requests)+1)) or replies.keys()-requests.keys() or samples.keys()-requests.keys():
        raise ValueError('trace contains gaps or orphan events')
    at = 222
    seqs = set()
    for ticket,(old,new,seq) in requests.items():
        if old != at or old == new or seq in seqs:
            raise ValueError(f'inconsistent level at vote {ticket}')
        seqs.add(seq)
        at = new
    missing = sorted(k for k,(_,_,seq) in requests.items() if replies.get(k,())[:2]!=(1,seq))
    crossings = sum((old>=578)!=(new>=578) for old,new,_ in requests.values())
    observed = Counter(new for _,new,_ in requests.values())
    changes = sum(rows[old]['bw'] != rows[new]['bw'] for old,new,_ in requests.values())
    progress = sum(1 for k in requests if k in samples and k in replies and samples[k]>=replies[k][2])
    reboot = re.search(r'wuji-autoreset: user space asked for a reboot at (\d+) s',text)
    issues = re.findall(r'panic\(|\[PUGPU\].*(?:NOT ACKED|work in hand for|GMU did not|not ack|no response|queue bad|queue full)',text)
    temps = [float(x) for x in re.findall(r'PANDORA THERMAL: .*?gpu ([0-9.]+) C',text)]
    last = re.findall(r'^\[\s*([\d.]+)\]',text,re.M)
    print('last kernel timestamp',last[-1] if last else None)
    print(path.name, 'requested MHz and count',sorted(observed.items()))
    print('traced',len(requests),'missing or mismatched ACKs',missing,'crossings',crossings,
          'DDR changes',changes,'samples',len(samples),'retired through vote by next sample',progress)
    print('highest logged GPU temperature',max(temps,default=None),'fault markers',len(issues),
          'user reboot at',reboot[1] if reboot else None)
    print('SpringBoard ImageIO faults',len(re.findall(r'wuji-fault: SpringBoard.*#0 ImageIO',text)))
    if not (requests and mhz in observed and reboot and int(reboot[1]) > 165 and progress and changes
            and (mhz < 578 or crossings >= 2) and not missing and not issues):
        raise SystemExit('GPU trial incomplete or failed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture',type=Path)
    parser.add_argument('mhz',type=int)
    args = parser.parse_args()
    profile = json.loads((Path(__file__).resolve().parents[1]/'patches/gpu-lab/wuji.json').read_text())
    analyze(args.capture,args.mhz,{r['hz']//1000000:r for r in profile['gpu']})
