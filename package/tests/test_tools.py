"""Use synthetic images, disk mappings and console excerpts only."""
from contextlib import redirect_stdout
from io import StringIO
import json
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib
import unittest

SCRIPTS = Path(__file__).resolve().parents[2]/'scripts'


def load(name):
    return runpy.run_path(str(SCRIPTS/(name+'.py')))


class Fixtures(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name)
        self.console = self.path/'console-wuji.txt'

    def report(self, script, *args):
        out = StringIO()
        with redirect_stdout(out):
            load('wuji-'+script)['report'](*(args or (self.path,)))
        return out.getvalue()


class Logs(Fixtures):
    window = ('[1.0] wuji frames: direct 120 n 120 us 1000000 fps10 1200 '
              'p50 8300 p95 8400 p99 8500 max 9000 repeat 2 late 1 '
              'idle 3 unknown 0 fallback 4 fence8 1 post 1 long20 0\n')

    def test_frame_replay(self):
        self.console.write_text(self.window + self.window.replace('[1.0]', '[9.0]'))
        result = self.report('frame-report')
        self.assertIn('1 completed windows, 120 active intervals, 1.000s, 120.00 FPS', result)
        self.assertIn('[2, 1, 3, 0]', result)

    def test_frame_invalid(self):
        for before, after in [('1200','600'), ('p95 8400','p95 1200'), ('post 1','post 2'),
                              ('n 120','n 0'), ('direct 120','direct 239')]:
            self.console.write_text(self.window + self.window.replace(before,after))
            with self.assertRaises(ValueError):
                self.report('frame-report')

    def test_no_frames(self):
        self.console.write_text('wuji dpu: scanout rollback\n')
        self.assertIn('No FPS estimate', self.report('frame-report'))

    def test_wifi_window(self):
        prefix = b'wifid[4] ScanDone\n'
        body = (b'wifid[5] UI-SCAN: Starting scan sequence with ssid=PRIVATE\n'
                b'other[4] ScanDone\nwifid[5] ScanDone\n'
                b'wifid[5] UI-SCAN: Completed 5GHz scan with 3 results\n')
        self.console.write_bytes(prefix+body+prefix)
        result = self.report('wifi-queue', self.console,len(prefix),len(prefix+body))
        self.assertIn('wifid instances 1',result)
        self.assertIn("'scan_done_after_ui_start': 1",result)
        self.assertIn("('5', 3)",result)
        self.assertNotIn('PRIVATE',result)

    def test_boot_clocks(self):
        (self.path/'cycle.log').write_text('23:59:58 android x reboot bootloader\n00:00:01 fastboot boot\n')
        self.console.write_text('[2.0] SourceStorage: UFS started\n[2.9] SourceStorage: UFS started\n'
                                '[3.5] load_init_program: attempting to load /sbin/launchd\n')
        result = self.report('boot-timeline')
        self.assertIn('android_to_fastboot 3 ', result)
        self.assertIn('ufs -> init: 1.500s', result)


class Storage(Fixtures):
    def test_addon(self):
        names = load('stage-audio-runtime')['addon_names']
        entry = struct.pack('<IIQQ8s8s',6,0,3,3,b'audio',b'abc')
        header = struct.pack('<8sIIQ',b'NGPUADD2',1,0,24+len(entry))
        self.console.write_bytes(header+entry)
        self.assertEqual(names(self.console), ['audio'])
        for invalid in (b'', header+entry[:-1], header+bytes(len(entry))):
            self.console.write_bytes(invalid)
            with self.assertRaises(SystemExit):
                names(self.console)

    def test_jobs(self):
        jobs = {'a': {'Label':'audio'}, 'b': {'Label':'audio'}, 'c':{}}
        self.assertEqual(load('stage-launchd-environment')['by_label'](jobs),
                         {'audio':['a','b'], None:['c']})

    @unittest.skipUnless(shutil.which('mformat'), 'install mtools for FAT32 image test')
    def test_gpu_image(self):
        src, dst = self.path/'test.img', self.path/'result.img'
        with src.open('wb') as f:
            f.write(b'ANDROID!')
            f.truncate(4096 + (144 << 20))
        def fat(tool, *args, image=src):
            return subprocess.check_output([tool,'-i',f'{image}@@4096',*args], timeout=20)
        fat('mformat','-F','-c','4','-T','294912','::')
        fat('mmd','::/EFI','::/EFI/UniXNU')
        name = '::/EFI/UniXNU/unixnu.toml'
        args = tomllib.loads((SCRIPTS.parent/'board.toml').read_text())['payload']['kernel_args']
        original = ('args = "'+' '.join(args)+'"\n').encode()
        self.console.write_bytes(original)
        fat('mcopy',self.console,name)
        self.console.write_bytes(b'Wuji native: start\0wg-max\0wg-log\0')
        fat('mcopy',self.console,'::/fixture')
        subprocess.run([sys.executable,'-B',SCRIPTS/'wuji-gpu-args.py',src,'gov',dst],
                       stdout=subprocess.PIPE,check=True,timeout=30)
        self.assertEqual(fat('mtype',name),original)
        result = tomllib.loads(fat('mtype',name,image=dst).decode())['args'].split()
        self.assertEqual(set(result)-set(args),{'wuji-f=0x5aa01be','wg-max=500','wg-log=1'})
        self.assertEqual(set(args)-set(result),{'wuji-f=0x5aa01ae','pandora_gpu_perf=9'})

    def test_extents(self):
        vud = load('wuji-vud')
        def parse(rows):
            self.console.write_text(json.dumps(dict(size=16384,extents=rows)))
            return vud['extents'](self.console)
        a, b = [0,40960,8192,0], [8192,81920,8192,0]
        rows, size = parse([b,a])
        self.assertEqual(size,4)
        self.assertEqual(vud['slice_extents'](rows,1,2),[(1,11,1),(2,20,1)])
        with self.assertRaises(SystemExit):
            vud['slice_extents'](rows,3,2)
        for bad in ([a], [b], [a,a], [a,[8192,123,8192,0]]):
            with self.assertRaises(SystemExit):
                parse(bad)

    def test_fileset(self):
        parser = load('fix-wuji-prelink')
        header = struct.pack('<8I',0xfeedfacf,0,0,0,1,72,0,0)
        outer = header+struct.pack('<IIQQII8s',0x80000035,40,0x1234,72,32,0,b'test')
        data = outer+header+struct.pack('<II16s4Q16x',0x19,72,b'__TEXT',4096,8192,512,1024)
        self.assertEqual(parser['parse_fileset_entries'](data), [('test',0x1234,72)])
        self.assertEqual(parser['entry_segments'](data,72), [('__TEXT',4096,8192,512,1024)])
        with self.assertRaises(AssertionError):
            parser['parse_fileset_entries'](bytes(32))
