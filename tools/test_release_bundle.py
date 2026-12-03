"""Regression tests for release archive and version policy."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import release_bundle


class BundleTest(unittest.TestCase):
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
                path.write_text('#define XRT_VERSION_TEXT "2.1.0"\n', encoding='utf-8')
            with patch.object(release_bundle, 'ROOT', root):
                self.assertEqual(release_bundle.version_for('v2.1.0'), '2.1.0')
                for tag in ['v2.01.0', 'v2.1.1', 'v2.1.0-dev']:
                    with self.assertRaisesRegex(ValueError, 'does not match'):
                        release_bundle.version_for(tag)
                paths[0].write_text('#define XRT_VERSION_TEXT "2.1.0-dev"\n', encoding='utf-8')
                with self.assertRaisesRegex(ValueError, 'disagree'):
                    release_bundle.version_for(None)


if __name__ == '__main__':
    unittest.main()
