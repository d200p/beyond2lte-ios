#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""One pack of the weights that iOS's networks lack on a phone without a neural engine (docs/photos-analysis.md), for scripts/usb-install.ps1.

  python scripts/weights-pack.py LIST.json weights.b2lw           what the list names is put on the phone
  python scripts/weights-pack.py --gone LIST.json weights.b2lw    and taken away again

LIST.json: [{"path": where it goes on the phone, "plan": the name of the network's .espresso.net beside it, "plan_size": its length there,
"file": the weights, a path from the list's folder}, ...]. The weights are Apple's: they come from the owner's own copy of macOS, and neither
they nor the pack go anywhere but onto that owner's phone. The name must stay weights.b2lw: by it the kernel knows what it is."""
from pathlib import Path
import json, re, struct, sys

FOLDERS = r"/System/Library/(?:Private)?Frameworks/"


def main(a):
    gone = a[:1] == ["--gone"]
    listed, out = a[gone:]
    entries = json.loads(Path(listed).read_text(encoding="utf-8"))
    if not 0 < len(entries) <= 256:
        raise SystemExit("a list of 1 to 256 files")
    pack = bytearray(struct.pack("<4sII", b"B2LW", 1, len(entries)))
    for e in entries:
        path, plan = e["path"].encode("ascii"), e["plan"].encode("ascii")
        if not re.fullmatch(FOLDERS + r"(?:[!-.0-~]+/)*[!-.0-~]+\.espresso\.weights(?:_nonane)?", e["path"]) or "/." in e["path"] or \
           not re.fullmatch(r"[!-.0-~]+\.espresso\.net", e["plan"]) or max(len(path), len(plan)) > 511:
            raise SystemExit("not a place for weights: " + e["path"])
        data = b"" if gone else (Path(listed).parent / e["file"]).read_bytes()
        if not gone and not 0 < len(data) <= 256 << 20:
            raise SystemExit("not the length of weights: " + e["file"])
        pack += struct.pack("<4I", len(path), len(plan), e["plan_size"], len(data)) + path + plan + data
    Path(out).write_bytes(pack)
    print(f"{len(entries)} files, {len(pack) / 1e6:.1f} MB")


if __name__ == "__main__":
    main(sys.argv[1:])
