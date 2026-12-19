"""Ensure a temporary image cannot request either persistent operation."""
import tomllib
import unittest
from kernel_menu import config

BASE = b'''[boot]
timeout = 0
default = "xnu"
[[entry]]
id = "xnu"
title = "Wuji"
type = "xnu"
path = "Payloads/kernel.macho"
initrd = "Payloads/scratch-data.img"
args = "wuji-map=67903739 wuji-autoreset=0 data-persist=2 wuji-snapshot-exits=0"
[[entry]]
id = "reset"
type = "action"
action = "reset"
[[entry]]
id = "shutdown"
type = "action"
action = "shutdown"
'''


class MenuTest(unittest.TestCase):
    def test_modes(self):
        for mode, expected in [('probe', [1]), ('ram-menu', [0, 1]), ('installed-a', [3, 2])]:
            with self.subTest(mode=mode):
                doc = tomllib.loads(config(BASE, mode).decode())
                entries = [x for x in doc['entry'] if x['type'] == 'xnu']
                self.assertEqual(len(entries), len(expected))
                for entry, op in zip(entries, expected):
                    args = entry['args'].split()
                    self.assertEqual([a for a in args if a.startswith('wuji-ab=')],
                                     ['wuji-ab='+str(op)] if op else [])
                    self.assertIn('wuji-autoreset=90' if op in (1,2) else 'wuji-autoreset=0', args)
                    self.assertIn('data-persist=2', args)
                if mode != 'probe':
                    self.assertEqual(entries[1]['id'], 'android')
                    self.assertEqual(doc['driver'][0]['path'], 'WujiKeys.efi')

    def test_refuse(self):
        for flag in [b'wuji-ab=2',b'data-reset=1',b'wuji-s=2',b'wuji-le=1']:
            with self.subTest(flag=flag), self.assertRaises((ValueError,SystemExit,RuntimeError)):
                config(BASE.replace(b'data-persist=2',b'data-persist=2 '+flag),'probe')


if __name__ == '__main__':
    unittest.main()
