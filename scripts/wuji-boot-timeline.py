#!/usr/bin/env python3
"""Read-only stage comparison. Host clocks and XNU counter clocks are independent."""
import argparse
import re
from pathlib import Path

EVENTS = {
    'watchdog':'wuji-autoreset: watchdog: armed',
    'ufs':'SourceStorage: UFS started',
    'init':'load_init_program: attempting to load /sbin/launchd',
    'dyld_check':'dyld[1]: result from check_np()',
    'dyld_mapped':'dyld[1]: dyld cache mapped system-wide',
    'audio_publish':'audio: service published early (1)',
    'speakers':'audio: service serving (1, speakers)',
    'wifi':'wifi-net: en0 is up',
    'touch_probe':'wuji touch: detect 1:',
    'launchd':'hello, launchd UUID:',
    'backboardd':'by backboardd',
    'fb_copy':'sheng-fb: copy 1:',
    'usb_reset':'AppleUSBXDCI::handleUSBReset:',
    'reset':'wuji-autoreset: user space asked for a reboot',
}

def first(pattern, text):
    m = re.search(pattern,text,re.M)
    return m[1] if m else None

def seconds(hms):
    h,m,s=map(int,hms.split(':'))
    return h*3600+m*60+s

def report(path):
    log=(path/'cycle.log').read_text(errors='replace')
    events={}
    for line in (path/'console-wuji.txt').read_text(errors='replace').splitlines():
        stamp = re.match(r'^\[\s*(\d+\.\d+)\]',line)
        if stamp:
            for key,token in EVENTS.items():
                if token in line:
                    events.setdefault(key,float(stamp[1]))
    print(path.name)
    a=first(r'^([\d:]{8}) android .*reboot bootloader',log)
    b=first(r'^([\d:]{8}) fastboot boot$',log)
    print('host(s): android_to_fastboot', (seconds(b)-seconds(a))%86400 if a and b else '-', 'fastboot_send_and_boot', first(r'Finished\. Total time: ([.\d]+)s', log) or '-')
    print('device(s):',' '.join(f'{k}={v:.3f}' for k,v in sorted(events.items(),key=lambda pair:pair[1])))
    for start,end in [('watchdog','ufs'),('ufs','init'),('dyld_check','dyld_mapped'),('launchd','backboardd'),('watchdog','fb_copy')]:
        if start in events and end in events:
            print(f'{start} -> {end}: {events[end]-events[start]:.3f}s')
    for slots in (path/'decoded').glob('*/slots.txt'):
        tick=None
        previous=None
        for line in slots.read_text(errors='replace').splitlines():
            if line.startswith('#slot '):
                tick=first(r't=(\d+)s',line)
            if line.startswith('[cs 4k]') and previous!=line:
                print(f'slot+{tick}s {line}')
                previous=line
    print()
if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('captures',type=Path,nargs='+')
    for path in parser.parse_args().captures:
        report(path)
