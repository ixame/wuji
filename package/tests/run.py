"""Run Wuji unit tests locally, without device access or a boot image."""
import argparse
import concurrent.futures
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
PKG = ROOT / 'package'
SOURCES = {p.stem: [p] for p in HERE.glob('*_host.c')}
SOURCES['battmgr_host'].append(PKG/'ShengBattmgr.c')
SOURCES['geni_i2c_host'].append(PKG/'GeniI2c.c')
SOURCES['ipc_host'].extend([PKG/'QcomSmem.c', PKG/'QcomGlink.c'])
SOURCES['wuji_frame_stats'] = [HERE/'wuji_frame_stats.cpp']
SOURCES['wuji_peripherals'] = [HERE/'wuji_peripherals.c'] + [
    PKG/(name+'.c') for name in ('WujiAudioReach','WujiSensorsCore','WujiTouchCore','WujiBtCore')]


def run(cmd):
    subprocess.run(cmd, cwd=ROOT, check=True, timeout=60, capture_output=True, text=True)


def native(item):
    name, sources = item
    cpp = sources[0].suffix == '.cpp'
    cc = os.environ.get('CXX', 'c++') if cpp else os.environ.get('CC', 'cc')
    libs = []
    if name in ('RootLayout', 'VerifiedTableCache'):
        prefix = Path(os.environ.get('OPENSSL_PREFIX','/opt/homebrew/opt/openssl@3'))
        if prefix.is_dir():
            libs.extend(['-I'+str(prefix/'include'), '-L'+str(prefix/'lib')])
        libs.append('-lcrypto')
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp)/name
        if name == 'VerifiedTableCache':
            kit = ROOT.parent/'UniXNU/kits/VerifiedRoot'
            obj = Path(tmp)/'verified_root.o'
            run([os.environ.get('CC','cc'), '-std=c11', '-I', kit/'include',
                 '-c', kit/'src/verified_root.c', '-o', obj])
            libs.extend(['-I'+str(kit/'include'), obj])
        run([cc, '-std=c++17' if cpp else '-std=c11', '-Wall', '-Wextra',
             '-Werror', '-UNDEBUG', '-pthread', *sources, *libs, '-o', exe])
        run([exe])


def component(repo, includes, sources):
    repo = repo.resolve()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp)/'fixture'
        run(['clang', '-std=gnu11', '-O1', '-g', '-pthread', '-UNDEBUG',
             '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
             *['-I'+str(repo/d) for d in includes],
             *[repo/p for p in sources], '-o', exe])
        run([exe])


def radio_tests(wifi, bt):
    if wifi:
        inc = ['shim/include','include','userspace','out/pinned']
        wire = 'src/nw_control_wire.c'
        rt = 'shim/src/lx_rt.c'
        for name, files in {
            'control_wire': [wire],
            'control_endpoint': ['src/nw_control.c', wire, rt],
            'control_client': ['userspace/nw_control_client.c','src/nw_control.c',wire,rt],
            'locks': [],
            'runtime': [rt,'src/nw_rfkill.c','src/nw_device.c'],
            'wireless_event': ['userspace/nw_wireless_event.c',wire],
        }.items():
            dirs = inc
            if name == 'wireless_event':
                dirs = ['userspace','include','out/wpa-src/src','out/wpa-src/src/utils',
                        'out/wpa-src/src/drivers']
            yield 'wifi_'+name, (wifi, dirs, ['tests/'+name+'_test.c', *files])
    if bt:
        inc = ['include','src','shim','out/linux']
        core = 'src/qbt_core.c'
        yield 'bt_geni', (bt, inc, ['src/qbt_geni.c','tests/geni.c'])
        yield 'bt_coex', (bt, inc, [core,'tests/coex_test.c'])
        yield 'bt_runtime', (bt, inc, [core,'src/qbt_linux.c','out/linux/btqca.c','tests/runtime.c'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ufs', type=Path, help='local pinned ShengUfs checkout')
    parser.add_argument('--wifi', type=Path, help='prepared Ath12kWifi checkout')
    parser.add_argument('--bt', type=Path, help='prepared QcaBluetooth checkout')
    args = parser.parse_args()
    sources = tomllib.loads((ROOT/'unixnu.lock').read_text())['source']
    for name, path in [('ShengUfs',args.ufs), ('Ath12kWifi',args.wifi), ('QcaBluetooth',args.bt)]:
        if not path:
            print('Skipping optional component:', name)
            continue
        # QCA_BLUETOOTH_DIR is a local override recorded in porting.toml.
        pin = ('745fa8722f8c65e7f63bdd84e4158e7d58d7bfcd' if name == 'QcaBluetooth'
               else sources[name]['commit'])
        if subprocess.check_output(['git','rev-parse','HEAD'], cwd=path, text=True).strip()!=pin:
            parser.error(f'{name} requires {pin}')
    if args.ufs:
        repo = args.ufs.resolve()
        for name in ('CompletionWait','TransferPoll','RootPublication','RootWindowRead',
                     'RootDiagnostics','RootLayout','SmmuTakeover','VerifiedTableCache'):
            SOURCES[name] = [repo/'tests'/(name+'.cpp')]
    failed = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        jobs = {pool.submit(native, item): item[0] for item in SOURCES.items()}
        for name, fixture in radio_tests(args.wifi, args.bt):
            jobs[pool.submit(component, *fixture)] = name
        jobs[pool.submit(run, [sys.executable, '-B', 'scripts/wuji-native-test.py',
                               'package/WujiGpu.c'])] = 'gpu'
        for job in concurrent.futures.as_completed(jobs):
            try:
                job.result()
                print('ok', jobs[job])
            except (OSError, subprocess.SubprocessError) as e:
                failed.append(jobs[job])
                print('FAIL', jobs[job], e, getattr(e,'stdout',''), getattr(e,'stderr',''))
    suite = unittest.defaultTestLoader.discover(str(HERE), pattern='test_*.py')
    result = unittest.TextTestRunner().run(suite)
    print(len(jobs), 'native suites, failures:', failed)
    return int(bool(failed) or not result.wasSuccessful() or not result.testsRun)


if __name__ == '__main__':
    sys.exit(main())
