#!/usr/bin/env python3
"""Writes the SELinux labels of vendor_file_contexts into vendor.img (ext4) with debugfs, without root, and reads them back.

Usage: label-vendor.py <vendor.img> <staged vendor tree> <vendor_file_contexts>
"""

import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def read_contexts(path: Path) -> list[tuple[re.Pattern[str], str]]:
    rules = []
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        fields = line.split("#", 1)[0].split()
        if not fields:
            continue
        if len(fields) != 2 or not re.fullmatch(r"u:object_r:\w+:s0", fields[1]):
            sys.exit(f"{path}:{number}: expected '<regex> u:object_r:<type>:s0'")
        rules.append((re.compile(fields[0]), fields[1]))
    return rules


def debugfs(image: str, commands: list[str], write: bool) -> str:
    with tempfile.NamedTemporaryFile("w", suffix=".cmd", encoding="utf-8") as script:
        script.write("\n".join(commands) + "\n")
        script.flush()
        return subprocess.run(
            ["debugfs", *(["-w"] if write else []), "-f", script.name, image],
            check=True, capture_output=True, text=True,
        ).stdout


def main() -> None:
    image, stage, contexts = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
    rules = read_contexts(contexts)
    labels = {}
    names = ["/", "/lost+found"]
    for base, dirs, files in os.walk(stage):
        for name in dirs + files:
            names.append("/" + (Path(base) / name).relative_to(stage).as_posix())
    for name in names:
        full = ("/vendor" + name).rstrip("/")
        found = [label for pattern, label in rules if pattern.fullmatch(full)]
        if not found or not re.fullmatch(r"/[\w.+@/-]*", name):
            sys.exit(f"no label for {full}, or a name that debugfs would misread")
        labels[name] = found[-1]

    with tempfile.TemporaryDirectory() as tmp:
        values = {}
        for label in sorted(set(labels.values())):
            values[label] = Path(tmp) / label.replace(":", "_")
            values[label].write_bytes(label.encode() + b"\0")
        debugfs(image, [f"ea_set -f {values[label]} {name} security.selinux" for name, label in labels.items()], True)

    # debugfs ends with 0 whatever happens: only what can be read back counts
    out = debugfs(image, [f"ea_get {name} security.selinux" for name in labels], False)
    read = re.findall(r'debugfs: +ea_get (\S+) security\.selinux\n(?:security\.selinux )?\(\d+\)(?: =)? "?(u:object_r:\w+:s0)', out)
    wrong = {name for name, label in labels.items() if (name, label) not in set(read)}
    if wrong:
        print(out[:2000])
        sys.exit(f"{len(wrong)} of {len(labels)} labels are not in the image, for example {sorted(wrong)[:5]}")
    print(f"labels: {len(labels)} files, {len(set(labels.values()))} types, all read back")


if __name__ == "__main__":
    main()
