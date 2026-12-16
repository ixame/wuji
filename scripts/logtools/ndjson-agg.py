import json, sys, re, collections
f = sys.argv[1]; mode = sys.argv[2]
T = lambda m: m * 625 / 12 / 1e9
byfmt = collections.Counter(); bypid = collections.Counter(); bysub = collections.Counter()
span = {}; perpid = collections.defaultdict(collections.Counter)
norm = lambda s: re.sub(r'\[\d+\]', '[N]', re.sub(r'0x[0-9a-f]+', '0x..', s))
for line in open(f):
    try:
        e = json.loads(line)
        if 'machTimestamp' not in e: continue
    except Exception: continue
    t = T(e['machTimestamp']); pid = e['processID']
    if mode == 'amxd':
        key = (e.get('subsystem') or '', e.get('category') or '', e.get('messageType', e.get('eventType')), e.get('formatString') or e['eventMessage'][:120])
    else:
        m = re.search(r'audiomxd\[(\d+)\]', e['eventMessage']); pid = int(m.group(1)) if m else 0
        key = ('launchd', e.get('subsystem') or '', e.get('messageType', e.get('eventType')), norm(e['eventMessage'])[:200])
    byfmt[key] += 1; bypid[pid] += 1; bysub[(key[0], key[1])] += 1
    perpid[pid][key] += 1
    s = span.setdefault(key, [t, t, None]); s[0] = min(s[0], t); s[1] = max(s[1], t)
    if s[2] is None: s[2] = e['eventMessage'][:300]
print('== by pid'); [print(p, n) for p, n in sorted(bypid.items())]
print('== by subsystem:category'); [print(n, k) for k, n in bysub.most_common(25)]
print('== top messages (all pids)')
for k, n in byfmt.most_common(40):
    a, b, ex = span[k]; r = n / max(b - a, 1e-3)
    print(f'{n:9d} {a:8.2f}-{b:8.2f}s {r:9.0f}/s  {k[0]}:{k[1]} [{k[2]}] {k[3]!r}\n            ex: {ex!r}')
print('== top 8 per pid')
for p in sorted(perpid):
    print('-- pid', p, sum(perpid[p].values()))
    for k, n in perpid[p].most_common(8): print(f'   {n:9d}  {k[0]}:{k[1]} [{k[2]}] {k[3][:160]!r}')
