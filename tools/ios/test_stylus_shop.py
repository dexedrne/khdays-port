"""Linux mobile build, US ROM, English mission-mode save with Potion through Ether in stock."""
import argparse
from hashlib import sha256
from pathlib import Path
import re
import tempfile

from PIL import Image
from test_rotate import play

# Input stops at the shop entrance. Both subsequent selections come from SDL fingers.
ROUTE = ("uOv000_TickMenuLoop 60+DOWN 66-DOWN 110+A 116-A 310+A 316-A "
         "uOv000_TickSelectionScene 150+UP 156-UP 350+A 356-A 600+LEFT 606-LEFT 650+A 656-A "
         "s7 250+A 256-A 450+START 456-START s19 450+DOWN 464-DOWN 610+DOWN 624-DOWN 770+A 784-A")
TAPS = "0*ps5 s19 1050!report 1110!touch=183,408 1190!report 1290!touch=183,408 1390!report"


def check(lines):
    reports = []
    requested = False
    for line in lines:
        if re.search(r"pad script: frame .* !report$", line):
            requested = True
        shot = re.match(r"picture \d+: saved to (.+)", line)
        if requested and shot:
            reports.append(Path(shot[1]))
            requested = False
    assert len(reports) == 3, reports
    assert sum("is the stylus at DS 122.0,80.0" in line for line in lines) == 2
    # Compare only static text pixels. The moogle and the cursor animate between runs.
    for path, box, label, expected in [
        (reports[0], (4, 0, 50, 21), "Shop", "8f17241489fd172f"),
        (reports[1], (4, 0, 50, 21), "Sell", "dadcc1df37e7fe54"),
        (reports[2], (131, 222, 195, 249), "Ether", "3d3f5dd3ea6885ff"),
    ]:
        with Image.open(path) as image:
            letters = image.crop(box).convert("L").point(lambda value: 255 * (value > 182))
        assert sha256(letters.tobytes()).hexdigest().startswith(expected), (path, label)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("exe", "rom", "save"):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as scratch:
        lines, exited = play(args.exe.resolve(), args.rom.resolve(), TAPS, ((384, 576), (0, 0, 0, 0)), 180,
                             extra={"KHDAYS_SHOT_WINDOW_FULL": "1"}, pictures=Path(scratch),
                             settings="version = 1\n[save]\nfiles = 3\n", save=args.save, game_input=ROUTE)
        assert exited is None and any("pad script: done" in line for line in lines)
        check(lines)
    print("Shop → Sell → Ether passed")
