"""The unsigned release package is stable and a failed check preserves the previous file."""
from pathlib import Path
import plistlib
import struct
import tempfile
import unittest
from zipfile import ZipFile

from unsigned_ipa import package


class UnsignedIPATest(unittest.TestCase):
    def test_package(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            app = root / "game.app"
            (app / "Settings.bundle").mkdir(parents=True)
            (app / "Info.plist").write_bytes(plistlib.dumps({"CFBundleExecutable": "khdays-native"}))
            (app / "Settings.bundle/Root.plist").write_bytes(plistlib.dumps({}))
            (app / "Assets.car").write_bytes(b"fixture")
            # A header with one LC_BUILD_VERSION. This fixture checks packaging only.
            header = struct.pack("<8I", 0xfeedfacf, 0x0100000c, 0, 2, 1, 24, 0, 0)
            exe = app / "khdays-native"
            exe.write_bytes(header + struct.pack("<6I", 0x32, 24, 2, 0, 0, 0))
            ipa = root / "test.ipa"
            package(app, ipa, [])
            expected = ipa.read_bytes()
            with ZipFile(ipa) as archive:
                self.assertEqual(archive.getinfo("Payload/khdays-native.app/khdays-native").external_attr >> 16,
                                 0o100755)
            exe.touch()
            package(app, ipa, [])
            self.assertEqual(ipa.read_bytes(), expected)
            with self.assertRaisesRegex(ValueError, "private build string"):
                package(app, ipa, ["FIXTURE"])
            exe.write_bytes(header + struct.pack("<6I", 0x32, 24, 7, 0, 0, 0))
            with self.assertRaisesRegex(ValueError, "iPhoneOS"):
                package(app, ipa, [])
            exe.write_bytes(header + struct.pack("<6I", 0x1d, 24, 0, 0, 0, 0))
            with self.assertRaisesRegex(ValueError, "embedded code signature"):
                package(app, ipa, [])
            self.assertEqual(ipa.read_bytes(), expected)


if __name__ == "__main__":
    unittest.main()
