"""Package the static device build and inspect each expanded member before publishing."""
import argparse
import os
from pathlib import Path
import plistlib
import re
import struct
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo


def check_executable(data):
    # mach_header_64, followed by its load commands. arm64 simulator apps have a different platform.
    magic, cpu, _, kind, count, size = struct.unpack_from("<6I", data)
    if (magic, cpu, kind) != (0xfeedfacf, 0x0100000c, 2):
        raise ValueError("expected an arm64 Mach-O executable")
    pos = 32
    end = pos + size
    device = False
    for _ in range(count):
        cmd, length = struct.unpack_from("<II", data, pos)
        if length < 8 or pos + length > end or end > len(data):
            raise ValueError("invalid Mach-O load command")
        if cmd == 0x1d:
            raise ValueError("embedded code signature")
        if cmd == 0x32 and length >= 24:  # LC_BUILD_VERSION, PLATFORM_IOS
            device = struct.unpack_from("<I", data, pos + 8)[0] == 2
        pos += length
    if pos != end or not device:
        raise ValueError("expected an iPhoneOS build")


def package(app, output, deny):
    prefix = "Payload/khdays-native.app/"
    required = {"Info.plist", "Assets.car", "Settings.bundle/Root.plist", "khdays-native"}
    allowed = re.compile(r"AppIcon[\w@~.-]+\.png|Shaders/[a-f0-9]{8}\.metallib")
    forbidden = ["Apple Development:", "Apple Distribution:", "iPhone Developer:", "iPhone Distribution:",
                 "com.apple.developer.team-identifier", "ProvisionedDevices", "/Users/", *deny]
    needles = [word.lower().encode(enc) for word in forbidden for enc in ("utf-8", "utf-16le", "utf-16be")]
    with tempfile.TemporaryDirectory(dir=output.parent) as folder:
        tmp = Path(folder) / "unsigned.ipa"
        with ZipFile(tmp, "w") as archive:
            for path in sorted(app.rglob("*")):
                name = path.relative_to(app).as_posix()
                if path.is_symlink() or (path.is_dir() and name not in {"Settings.bundle", "Shaders"}):
                    raise ValueError("unexpected bundle entry: " + name)
                if path.is_dir():
                    continue
                if name not in required and not allowed.fullmatch(name):
                    raise ValueError("unexpected bundle file: " + name)
                info = ZipInfo(prefix + name)  # fixed timestamp, sorted paths, no host metadata
                info.create_system = 3
                info.external_attr = (0o100755 if name == "khdays-native" else 0o100644) << 16
                archive.writestr(info, path.read_bytes(), compress_type=ZIP_DEFLATED)
        with ZipFile(tmp) as archive:
            if not all(prefix + name in archive.namelist() for name in required):
                raise ValueError("incomplete app bundle")
            for member in archive.namelist():
                data = archive.read(member)  # also verifies CRC
                if member == prefix + "khdays-native":
                    check_executable(data)
                if member.endswith(".plist"):
                    plist = plistlib.loads(data)
                    if member == prefix + "Info.plist" and plist.get("CFBundleExecutable") != "khdays-native":
                        raise ValueError("wrong bundle executable")
                    data += plistlib.dumps(plist)
                lower = member.encode().lower() + b"\0" + data.lower()
                if any(needle in lower for needle in needles):
                    raise ValueError("signing identity or private build string in " + member)
        # Keep an existing release intact if a build or check fails.
        os.replace(tmp, output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--deny-file", type=Path, help="private team IDs and names to reject, one per line")
    args = parser.parse_args()
    deny = args.deny_file.read_text().splitlines() if args.deny_file else []
    package(args.app, args.output, [word.strip() for word in deny if word.strip()])
    print("Verified unsigned device IPA:", args.output)
