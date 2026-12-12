"""Check RadRay schema validation and stable output independently of DXC."""
from pathlib import Path
import re
import subprocess
import sys


TOOL = sys.argv[1]
SOURCE = Path(__file__).resolve().parents[5] / "include/dxc/RadRayMetadata.td"
SCHEMA = SOURCE.read_text(encoding="utf-8")


def generate(mode, source, error=None):
    run = subprocess.run([TOOL, "-gen-radray-" + mode, "-"], input=source,
                         capture_output=True, text=True)
    if error:
        assert run.returncode == 1 and error in run.stderr, (error, run.stderr)
        assert not run.stdout
    else:
        assert run.returncode == 0 and run.stdout, run.stderr
    return run.stdout


def reject(old, new, error):
    assert old in SCHEMA
    generate("records", SCHEMA.replace(old, new, 1), error)


# Moving definitions without changing IDs must preserve all generated output.
tables = re.split(r"(?=^def \w+ : Table<)", SCHEMA, flags=re.MULTILINE)
assert len(tables) == 20
reordered = tables[0] + "\n".join(reversed(tables[1:]))
for mode in ["records", "visitors", "internal", "doc"]:
    output = generate(mode, SCHEMA)
    assert output == generate(mode, reordered), mode
    if mode != "doc":
        assert "#define" not in output and ".inc" not in output

reject('Table<1, "Entries"', 'Table<2, "Entries"', "duplicate Table ID")
reject('Table<1, "Entries"', 'Table<99, "Entries"', "IDs must be contiguous")
reject('Table<1, "Entries"', 'Table<1, "Modules"', "duplicate table name")
reject('Kind<1>', 'Kind<0>', "duplicate Kind ID")
reject('"Entry">;', '"Missing">;', "invalid reference target")
reject('"BytecodeSize"', '"BytecodeOffset"', "duplicate field Module.BytecodeOffset")
reject('"BytecodeSize"', '"Bad Name"', "invalid C++ name")
reject('Field<String, "Profile">', 'Field<String, "Profile", Unknown>', "invalid default")
reject('Field<ModuleRef, "ModuleIndex">', 'Field<U32, "ModuleIndex">', "invalid ModuleIndex")
reject('Field<ModuleRef, "ModuleIndex">', 'Field<ModuleRef, "ModuleIndex">, Field<U32, "Tail">',
       "must end with ModuleIndex")
