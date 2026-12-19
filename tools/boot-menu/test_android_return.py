"""Exercise android-return.sh with a fake HAL. No device access."""
from pathlib import Path
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).with_name("android-return.sh")
MOCK = """
id() { echo 0; }
getprop() {
    case "$1" in
        ro.product.device) echo TB324ZC;;
        ro.boot.slot_suffix) echo _b;;
        sys.boot_completed) echo 1;;
        init.svc.update_engine) echo stopped;;
    esac
}
service() {
    case "$3" in
        1) v=$(cat active);;
        2|6) v=1;;
        3) v=2;;
        4) v=$merge;;
        7) v=$successful;;
        *) exit 1;;
    esac
    echo "Result: Parcel( 00000000 0000000$v   '........')"
}
mock_bootctl() {
    echo "$*" >>calls
    echo 0 >active
}
sha256sum() {
    case "$1" in
        */xbl_a) echo "$xbl  file";;
        */boot_a) echo "$menu  file";;
        *) echo "$digest  file";;
    esac
}
"""

class ReturnTest(unittest.TestCase):
    def run_case(self, option, expected, **patch):
        script = SCRIPT.read_text().replace('PATH=/system/bin:/system/xbin', MOCK)
        script = script.replace('/data/adb/magisk/bootctl', 'mock_bootctl')
        script = script.replace('/data/adb', './adb').replace('/metadata', './metadata')
        script = script.replace('/dev/block/by-name', './fake').replace('[ -b ', '[ -n ')
        digest = 'a' * 64
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            menu = d / 'adb/wuji-menu'
            menu.mkdir(parents=True)
            (menu/'enabled').touch()
            for slot in 'ab':
                (menu/f'boot_{slot}.sha256').write_text(digest)
            (d/'metadata/ota/snapshots').mkdir(parents=True)
            (d/'metadata/ota/state').touch()
            (d/'active').write_text('1')
            env = dict(digest=digest, menu=digest, xbl=digest, successful='1', merge='0')
            env.update(patch)
            r = subprocess.run(['/bin/sh', '-s', '--', option], input=script, text=True,
                               cwd=d, env=env, capture_output=True)
            self.assertEqual(r.returncode, expected, r.stderr)
            if option == '--arm' and expected == 0:
                self.assertEqual((d/'calls').read_text(), 'set-active-boot-slot 0\n')
            else:
                self.assertFalse((d/'calls').exists())

    def test_check(self):
        self.run_case('--check', 0)

    def test_arm(self):
        self.run_case('--arm', 0)

    def test_reject(self):
        for patch in [dict(xbl='b'*64), dict(menu='b'*64), dict(merge='1'), dict(successful='0')]:
            with self.subTest(patch=patch):
                self.run_case('--arm', 1, **patch)

if __name__ == '__main__':
    unittest.main()
