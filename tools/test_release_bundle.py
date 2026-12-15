"""Regression tests for release archive and version policy."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import release_bundle


HEADER = ('#define XRT_VERSION_MAJOR 2\n#define XRT_VERSION_MINOR 1\n'
          '#define XRT_VERSION_PATCH 0\n#define XRT_VERSION_TEXT "2.1.0"\n')


class BundleTest(unittest.TestCase):
    def test_msvc_libraries_are_linker_inputs(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            for compiler in ('cl.exe', 'clang-cl.exe'):
                with self.subTest(compiler=compiler), patch.object(release_bundle.subprocess, 'run') as run, \
                        patch.object(release_bundle.shutil, 'copyfile'):
                    release_bundle._smoke(root, compiler, 'msvc', 'x64', ['ws2_32'],
                                          'xrt.lib', 'xrt.dll', 'xrt.lib', '2.0.0')
                    commands = [call.args[0] for call in run.call_args_list if call.args[0][0] == compiler]
                    self.assertEqual(len(commands), 4)
                    for cmd, kind in zip(commands, ('static', 'shared') * 2):
                        link = cmd.index('/link')
                        self.assertTrue(cmd[link - 1].endswith('.c'))
                        self.assertFalse(any(arg.endswith('.lib') for arg in cmd[:link]))
                        self.assertEqual(cmd[link + 1:], [str(root/'lib'/kind/'xrt.lib'), 'ws2_32.lib'])

    def test_archive_is_deterministic_and_checks_all_members(self):
        members = {'include/xrt/core.h': b'header', 'LICENSE': b'license'}
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            a, b = root/'a.tar.gz', root/'b.tar.gz'
            release_bundle._archive(a, members, 12)
            release_bundle._archive(b, dict(reversed(list(members.items()))), 12)
            self.assertEqual(a.read_bytes(), b.read_bytes())
            release_bundle._extract_verified(a, root/'good', members)
            self.assertEqual((root/'good/LICENSE').read_bytes(), b'license')
            with self.assertRaisesRegex(ValueError, 'unexpected bundle member'):
                release_bundle._extract_verified(a, root/'bad', {'LICENSE': b'license'})

    def test_approval_requires_exact_stable_tag_and_agreeing_headers(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            paths = [root/name for name in ('include/xrt/core.h', 'single/xrt.h', 'single/xrt_decl.h')]
            for path in paths:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(HEADER, encoding='utf-8')
            with patch.object(release_bundle, 'ROOT', root):
                self.assertEqual(release_bundle.version_for('v2.1.0'), '2.1.0')
                for tag in ['v2.01.0', 'v2.1.1', 'v2.1.0-dev']:
                    with self.assertRaisesRegex(ValueError, 'does not match'):
                        release_bundle.version_for(tag)
                for path in paths:
                    for broken in (HEADER.replace('MAJOR 2', 'MAJOR 1'),
                                   HEADER.replace('MINOR 1', 'MINOR 0'),
                                   HEADER.replace('PATCH 0', 'PATCH 1'),
                                   HEADER.replace('PATCH 0', 'PATCH 00'),
                                   HEADER.replace('#define XRT_VERSION_MINOR 1\n', ''),
                                   HEADER + '#define XRT_VERSION_MAJOR 2\n',
                                   HEADER + '#define XRT_VERSION_TEXT "2.1.0"\n'):
                        with self.subTest(path=path, header=broken):
                            path.write_text(broken, encoding='utf-8')
                            with self.assertRaises(ValueError):
                                release_bundle.version_for(None)
                    path.write_text(HEADER, encoding='utf-8')
                paths[0].write_text(HEADER.replace('2.1.0', '2.1.0-dev'), encoding='utf-8')
                with self.assertRaisesRegex(ValueError, 'disagree'):
                    release_bundle.version_for(None)
                for path in paths:
                    path.write_text(HEADER.replace('2.1.0', '2.1.0-dev'), encoding='utf-8')
                self.assertEqual(release_bundle.version_for(None), '2.1.0-dev')
                with self.assertRaisesRegex(ValueError, 'does not match'):
                    release_bundle.version_for('v2.1.0')


if __name__ == '__main__':
    unittest.main()
