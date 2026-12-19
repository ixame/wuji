"""Build exactly the C logic from the XNU patch against a simulated LUN 4."""
from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
PATCH = HERE.parents[1] / 'patches/xnu-12377/0092-wuji-boot-slot.patch'


class KernelSlotTest(unittest.TestCase):
    def test_fake_disk(self):
        added = '\n'.join(line[1:] for line in PATCH.read_text().splitlines()
                          if line.startswith('+') and not line.startswith('+++'))
        code = added[:added.index('int wuji_boot_slot(uint32_t action);')]
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp,'slot_under_test.inc').write_text(code)
            exe = Path(tmp,'host')
            subprocess.run(['clang','-std=c11','-Wall','-Werror','-I',tmp,
                            HERE/'slot_kernel_host.c','-o',exe],check=True)
            subprocess.run([exe],check=True)


if __name__ == '__main__':
    unittest.main()
