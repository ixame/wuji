"""Check consistency across the board, boot scripts, firmware and ADT."""
import json
from pathlib import Path
import re
import runpy
import struct
import tempfile
import tomllib
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
BOARD = tomllib.loads((ROOT/'board.toml').read_text())
OS = BOARD['os_overrides'][BOARD['board']['os_profile']]
ARGS = BOARD['payload']['kernel_args']
FLAGS = dict(arg.split('=', 1) for arg in ARGS if '=' in arg)
MEM = runpy.run_path(str(ROOT/'scripts/wuji-memory-check.py'))
BASE = MEM['BASE']
END = BASE + (12 << 30) + MEM['MARGIN']


class Board(unittest.TestCase):
    def test_appsync_off(self):
        self.assertIs(BOARD['payload']['runtime']['appsync'], False)
        self.assertFalse(int(FLAGS['wuji-f'], 0) & 0x20000000)
        self.assertNotIn('appsync', FLAGS)
        self.assertEqual(int(FLAGS['wuji-f'], 0), 0x25aa01ae ^ 0x20000000)

    def test_boot_budget(self):
        self.assertLessEqual(len(' '.join(ARGS).encode('ascii')), 1000)
        self.assertEqual(len({x.split('=')[0] for x in ARGS}), len(ARGS))
        self.assertTrue({'data-reset','wg-max','wg-log'}.isdisjoint(FLAGS))

    def test_scanout(self):
        self.assertTrue(int(FLAGS['wuji-f'], 0) & 0x80000)
        for key, value in [('vsync','120'), ('vsync-fixed','1'), ('early-retire','0'),
                           ('wdma','1'), ('fb-bgra','1'), ('pandora_gpu_perf','9')]:
            self.assertEqual(FLAGS[key], value, key)

    def test_smp_and_root(self):
        for arg in ('native-ufs-root=1','wuji-ufs-dma=3','smp=1','armcpu-spi-ipi=1',
                    'armcpu-ipi-clearpend=1','pandora_cpu=2','wuji-clear-sigp=1'):
            self.assertIn(arg, ARGS)
        self.assertIn('VerifiedRoot', BOARD['components']['include'])

    def test_prelink(self):
        p = OS['kernel']['prelink']
        self.assertTrue(json.loads((ROOT/p['regression_policy']).read_text()))
        roots = p['roots']
        self.assertEqual(len(roots), len(set(roots)))
        self.assertNotIn('com.apple.filesystems.tmpfs', roots)
        self.assertIn('com.apple.driver.FairPlayIOKit', roots)
        for name in ('AppleUSBXDCI','IOGPUFamily','IOHIDFamily','IOAudio2Family'):
            self.assertIn(name, [r.split('.')[-1] for r in roots])

    def test_apple_id_f1_is_off_by_default(self):
        self.assertFalse(int(FLAGS['wuji-f'], 0) & 0x10000000)
        patch = (ROOT/'patches/xnu-12377/0059-wuji-backboardd-physical-backlight.patch').read_text()
        for text in ('vmm-hide', 'WUJI_F_APPLE_ID', 'backboardd,adid,fairplayd,fairplaydeviceidentityd,akd'):
            self.assertIn(text, patch)
        self.assertIn('#define WUJI_F_APPLE_ID 0x10000000u', (ROOT/'package/WujiAppleId.h').read_text())
        policy = (ROOT/'package/BootWatchdogPolicy.c').read_text()
        for text in ('append_lite_job', 'com.apple.adid', 'com.apple.fairplayd.A2'):
            self.assertIn(text, policy)

    def test_patch_series(self):
        seen = set()
        for spec in BOARD['kernel']['patch_series']:
            if spec.startswith('device:'):
                series = ROOT/spec.split(':')[1]
                for line in series.read_text().splitlines():
                    if name := line.partition('#')[0].strip():
                        path = series.parent/name
                        self.assertTrue(path.is_file(), path)
                        self.assertNotIn(path, seen)
                        seen.add(path)
        self.assertGreater(len(seen), 0)

    def test_gpu_transitions(self):
        select = runpy.run_path(str(ROOT/'scripts/wuji_gpu_modes.py'))['select']
        modes = dict(fixed500=0, legacy500=1 << 27, gov=16)
        for base in (0x5a201ae, 0x5aa01ae, 0x25a201ae, 0x25aa01ae):
            for old in modes.values():
                for mode, bits in modes.items():
                    with self.subTest(base=base, old=old, mode=mode):
                        self.assertEqual(select(base | old, mode), base | bits)
        for invalid in (0, 0x5aa01af, 0xdaa01be):
            with self.assertRaises(ValueError):
                select(invalid, 'fixed500')

    def test_dts(self):
        path = ROOT/OS['device_tree']['source'].split(':')[1]
        cells = re.search(r'reg\s*=\s*<([^>]+)>', path.read_text())[1].split()
        addr, size = struct.unpack('>QQ', struct.pack('>IIII', *(int(x,0) for x in cells)))
        self.assertEqual((addr, addr+size), (BASE, END))
        self.assertEqual(int(OS['payload']['adt']['owned_memory_size'],0), size-MEM['MARGIN'])
        self.assertEqual(OS['firmware']['defines']['WUJI_RAM16'], '1')


class Memory(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_firmware(self):
        pkg = self.root/'Platforms/Lenovo/wujiPkg'
        lib = pkg/'Library/MemoryMapLib'
        lib.mkdir(parents=True)
        required = ['-DWUJI_RAM16=1','PcdPlatformBootTimeOut|1','WUJI_HIGH_RAM_SIZE 0x310000000ULL']
        script = ROOT/OS['firmware']['preflight'][0]
        with patch.dict('os.environ', UNIXNU_UEFI=str(self.root)):
            for omit in [None, *required]:
                (pkg/'wuji.dsc').write_text('\n'.join(s for s in required[:2] if s != omit))
                (lib/'MemoryMapLib.c').write_text('' if omit == required[2] else required[2])
                if omit:
                    with self.assertRaises(SystemExit):
                        runpy.run_path(str(script))
                else:
                    runpy.run_path(str(script))

    def test_contiguous(self):
        end = MEM['coverage_end']
        self.assertEqual(end([(BASE+8, END), (BASE, BASE+8), (BASE, BASE+1)]), END)
        self.assertEqual(end([(BASE, BASE+7), (BASE+8, END)]), BASE+7)
        self.assertEqual(end([]), BASE)

    def test_reservations(self):
        for lo, hi, expected in [(0, BASE, END), (BASE-1, BASE+1, BASE),
                                 (END-1, END, END-1), (END, END+1, END)]:
            self.assertEqual(MEM['limit']([(BASE, END+5)], [(BASE, END)], [(lo, hi)]), expected)

    def test_capture(self):
        reg = self.root/'reg.bin'
        reg.write_bytes(struct.pack('>QQ', BASE, END-BASE))
        reserved = self.root/'reserved.txt'
        reserved.write_text('low 0 1')
        iomem = self.root/'iomem.txt'
        iomem.write_text(f'{BASE:x}-{END-1:x} : System RAM\n')
        self.assertEqual(MEM['read_map'](self.root), END)
        iomem.write_text(iomem.read_text()+f'  {END-1:x}-{END-1:x} : reserved')
        self.assertEqual(MEM['read_map'](self.root), END-1)
        for invalid in ('', 'high 10 1'):
            reserved.write_text(invalid)
            with self.assertRaises(ValueError):
                MEM['read_map'](self.root)
        reg.write_bytes(struct.pack('>QQ', 2**64-1, 2))
        with self.assertRaisesRegex(ValueError, 'DT range'):
            MEM['read_map'](self.root)

    def test_invalid_iomem(self):
        for text in ('oops', 'f-0 : System RAM'):
            with self.assertRaises(ValueError):
                MEM['check_iomem']([], [], text)

    def test_boot_guard(self):
        image = self.root/'mock'
        def attr(key, value):
            return struct.pack('<32sIQ', key, 8, value)
        data = attr(b'darwinboot-memory-size', 12 << 30)
        with patch('subprocess.check_output', return_value=b'invalid') as read:
            image.write_bytes(data)
            with self.assertRaisesRegex(SystemExit, 'inconsistent'):
                MEM['check_boot'](image, '')
            image.write_bytes(data + attr(b'dram-size', END-BASE) + attr(b'dram-base', BASE))
            with self.assertRaisesRegex(SystemExit, 'from Android'):
                MEM['check_boot'](image, '')
            read.assert_not_called()
            with self.assertRaisesRegex(SystemExit, 'unverified'):
                MEM['check_boot'](image, 'mock')
            read.assert_called_once()
