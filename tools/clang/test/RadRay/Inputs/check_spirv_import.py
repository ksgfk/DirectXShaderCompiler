"""Compile the upstream shaders in a fixed manifest and check RadRay's SPIR-V imports."""

import argparse
import csv
from pathlib import Path
import re
import shlex
import subprocess
import tempfile


def run(command):
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            encoding="utf-8", errors="replace")
    if result.returncode:
        raise ValueError(f"{subprocess.list2cmdline(command)} exited {result.returncode}\n"
                         f"{result.stdout}")
    return result.stdout


def check_import(probe, module, expected_bindings):
    # The probe checks the import status and compares the returned bytecode byte for byte.
    report = run([probe, module, "--import-compute"])
    if not re.search(r"^  schema=10 .* target=1 stageMask=0x4$", report, re.MULTILINE):
        raise ValueError(f"expected a schema 10 SPIR-V compute lane\n{report}")
    match = re.search(r"^  bindings \((\d+)\):$", report, re.MULTILINE)
    actual = int(match.group(1)) if match else None
    if actual != expected_bindings:
        raise ValueError(f"expected {expected_bindings} bindings, got {actual}\n{report}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dxc")
    parser.add_argument("probe")
    parser.add_argument("source_dir", type=Path)
    parser.add_argument("manifest", type=Path)
    args = parser.parse_args()

    seen = set()
    with_bindings = 0
    with args.manifest.open(encoding="utf-8", newline="") as manifest, \
            tempfile.TemporaryDirectory(prefix="radray-import-") as directory:
        for case in csv.DictReader(manifest):
            source = args.source_dir / case["source"]
            if source in seen:
                raise SystemExit(f"{source}: duplicate manifest entry")
            seen.add(source)
            module = str(Path(directory) / f"{len(seen)}.spv")
            compile_command = [args.dxc, "-spirv", "-T", case["profile"], "-E", case["entry"],
                               *shlex.split(case["flags"]), str(source), "-Fo", module]
            try:
                expected = int(case["bindings"])
                run(compile_command)
                check_import(args.probe, module, expected)
            except (OSError, ValueError) as error:
                raise SystemExit(f"{source}: {error}\nCompile command: "
                                 f"{subprocess.list2cmdline(compile_command)}")
            with_bindings += expected > 0
    print(f"Imported {len(seen)} compute shaders ({with_bindings} with bindings)")


if __name__ == "__main__":
    main()
