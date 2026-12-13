"""Exercise public SDK behavior using the JSON probe and native DXC."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


DXC, PROBE = sys.argv[1:3]
TEST = Path(__file__).resolve().parents[1]
DATA = TEST / "Inputs" / "schema12"
SPIRV = TEST.parent / "CodeGenSPIRV"
UNKNOWN = 0xffffffff


def check(*args, error=None, warning=None):
    command = [PROBE, *map(str, args), "--json"]
    result = subprocess.run(command, capture_output=True)
    try:
        report = json.loads(result.stdout)
    except ValueError as exc:
        raise AssertionError((command, result.returncode, result.stderr, result.stdout[:500])) from exc
    diagnostics = report["Diagnostics"]
    codes = [d["Code"] for d in diagnostics]
    assert (report["Abi"], report["Schema"]) == (6, 12)
    if error is not None:
        assert result.returncode == 1 and report["Status"] and not report["Lanes"], command
        assert error in codes, (command, error, diagnostics)
        return
    assert result.returncode == 0 and not report["Status"], (command, diagnostics)
    assert report["Deterministic"], command
    if "--discover" in args:
        assert not report["Lanes"]
        return report["SourceContract"]
    assert report["Lanes"], command
    if warning is not None:
        assert warning in codes, (command, warning, diagnostics)
    for lane in report["Lanes"]:
        assert lane["ToolchainIdentity"] == 0x010a021b
        assert lane["Contract"] == report["SourceContract"]["Hash"]
        assert lane["StageMask"] == sum({1 << e["Stage"] for e in lane["Entries"]})
        for use in lane["Uses"]:
            entry = lane["Entries"][use["EntryIndex"]]
            refs = [lane[table][use[key]] for table, key in
                    [("Bindings", "BindingIndex"), ("RootConstants", "PushIndex"),
                     ("Specializations", "SpecIndex")] if use[key] != UNKNOWN]
            assert len(refs) == 1 and entry["ModuleIndex"] == refs[0]["ModuleIndex"]
            assert refs[0].get("StageMask", UNKNOWN) & (1 << entry["Stage"])
    return report["Lanes"]


def named(lane, name, table="Bindings"):
    matches = [r for r in lane[table] if r["Name"] == name]
    assert len(matches) == 1, (name, table, matches)
    return matches[0]


def require(record, **fields):
    assert all(record[key] == value for key, value in fields.items()), (fields, record)


def write_shader(tmp, name, source):
    path = tmp / (name + ".hlsl")
    path.write_text(source, encoding="utf-8")
    return path


def reflected(tmp, name, profile, entry):
    output = tmp / (name + ".spv")
    subprocess.run([DXC, "-spirv", "-T", profile, "-E", entry, "-fspv-reflect",
                    "-fspv-target-env=vulkan1.2", str(DATA / (name + ".hlsl")),
                    "-Fo", str(output)], check=True)
    return output


def without_debug(source, dest):
    # Strip OpName, OpMemberName and OpSource. The result is validated on import.
    data = source.read_bytes()
    words = struct.unpack("<%dI" % (len(data) // 4), data)
    kept = list(words[:5])
    pos = 5
    while pos < len(words):
        n = words[pos] >> 16
        assert n > 0
        if words[pos] & 0xffff not in {3, 5, 6}:
            kept.extend(words[pos:pos+n])
        pos += n
    dest.write_bytes(struct.pack("<%dI" % len(kept), *kept))
    return dest


def check_resources(tmp):
    def source(name, model=60, targets=3, *options):
        path = DATA / (name + ".hlsl")
        return check(path, model, targets, "--dump-prefix", tmp / name, *options)

    def module(name, index=0):
        return tmp / f"{name}.SPIRV.{index}.spv"

    def imported(name, index=0):
        lane, = check(module(name, index), "--import")
        assert lane["Flags"] == 2
        return lane

    dx, sp = source("buffers")
    for lane, stride in [(dx, 20), (sp, 32)]:
        src = named(lane, "Src")
        require(src, Type=4, ElementStride=stride)
        require(lane["Types"][src["TypeIndex"]], Name="Foo", Size=20)
        require(named(lane, "index", "Types"), Offset=16, ScalarKind=3)
        require(named(lane, "Indices"), Type=4)
        require(named(lane, "Raw"), Type=6)
        assert named(lane, "Results")["Access"] & 4
    assert named(sp, "Results")["Access"] & 128
    plain = imported("buffers")
    # An array of uint alone doesn't tell us which HLSL buffer was used.
    for name in ["Indices", "Raw"]:
        require(named(plain, name), Type=17, ElementStride=4)
    decorated, = check(reflected(tmp, "buffers", "cs_6_0", "CSMain"), "--import")
    require(named(decorated, "Indices"), Type=4)
    require(named(decorated, "Raw"), Type=6)

    sp, = source("combined", 60, 2)
    assert len(sp["Bindings"]) == 1
    require(sp["Bindings"][0], Type=15, Group=1, Binding=0)
    assert {(a["BindingIndex"], a["Name"], a["RegisterKind"]) for a in sp["Aliases"]} == {
        (0, "Tex", 1), (0, "Sam", 3)}
    require(imported("combined", 1)["Bindings"][0], Type=15)

    dx, sp = source("counter")
    require(named(dx, "Results"), RegisterKind=2, Counter=2, CounterIndex=UNKNOWN)
    auto = (DATA / "counter.hlsl").read_text().replace(", vk::counter_binding(7)", "")
    auto_sp, = check(write_shader(tmp, "auto", auto), 60, 2)
    decorated_path = reflected(tmp, "counter", "cs_6_0", "CSMain")
    decorated, = check(decorated_path, "--import", "--dump-prefix", tmp / "returned")
    assert module("returned").read_bytes() == decorated_path.read_bytes()
    assert any(r["Extension"] == "SPV_GOOGLE_hlsl_functionality1" for r in decorated["Requirements"])
    assert not any(r["Extension"].startswith("SPV_GOOGLE") for r in sp["Requirements"])
    for lane, slot, origin in [(sp, 7, 1), (auto_sp, 0, 2), (decorated, 7, 3)]:
        owner = named(lane, "Results")
        require(owner, Counter=2, Binding=3)
        counter = lane["Bindings"][owner["CounterIndex"]]
        require(counter, Type=16, Group=2, Binding=slot, BindingOrigin=origin)
        assert lane["Bindings"][counter["OwnerIndex"]] == owner
    for binding in imported("counter")["Bindings"]:
        require(binding, OwnerIndex=UNKNOWN, CounterIndex=UNKNOWN)

    for lane in source("fixed"):
        require(named(lane, "Color"), Arrayed=1, Count=3, Dimensions=[0, 3, UNKNOWN])
    for lane in [*source("unbounded", 66), imported("unbounded")]:
        resource = named(lane, "InputTex")
        require(resource, Count=0, Arrayed=0, Dimensions=[1, 0, UNKNOWN])
        assert resource["Access"] & 2048
    dx, sp = source("heaps", 66)
    for lane in [dx, sp]:
        assert lane["Entries"][0]["Flags"] & 768 == 768
    assert len([b for b in sp["Bindings"] if b["Access"] & 4096]) == 2
    assert len(imported("heaps")["Bindings"]) == 3
    for lane in [*source("ray", 65), imported("ray")]:
        require(named(lane, "Scene"), Type=13)
    feedback, = source("feedback", 65, 1)
    require(named(feedback, "Feedback"), Type=14, FeedbackType=0)
    for lane in check(TEST / "ok_texture_buffer.hlsl", 60, 3):
        require(named(lane, "Tb"), Type=12)
    for lane in source("shape"):
        require(named(lane, "Color"), Dimension=1, Arrayed=1, Multisampled=1,
                SampleCount=4, ScalarKind=3, BitWidth=32, Components=4)
        require(named(lane, "Shadow"), Components=1, Multisampled=0)
        require(named(lane, "Compare"), Comparison=1)
    require(named(imported("shape"), "Color"), SampleCount=UNKNOWN, Components=UNKNOWN,
            UserTypeOrigin=0)
    require(named(imported("shape"), "Compare"), Comparison=1)
    annotated = reflected(tmp, "shape", "cs_6_0", "CSMain")
    decorated, = check(annotated, "--import")
    require(named(decorated, "Color"), SampleCount=4, Components=4, UserTypeOrigin=3)
    require(named(decorated, "Shadow"), Components=1)
    require(named(decorated, "Output"), Components=4)
    # Unknown or conflicting optional hints never override the physical type.
    different = tmp / "mismatch.spv"
    different.write_bytes(annotated.read_bytes().replace(
        b"texture2dmsarray:<uint4,4>", b"texture2dmsarray:<float,4>"))
    mismatch, = check(different, "--import")
    require(named(mismatch, "Color"), SampleCount=UNKNOWN, Components=UNKNOWN, ScalarKind=3,
            UserType="texture2dmsarray:<float,4>")
    sp, = source("storage", 60, 2)
    for lane in [sp, imported("storage")]:
        require(named(lane, "Color"), Type=9, ImageFormat=2)
        require(lane["Specializations"][0], SpecId=9, ScalarKind=3, BitWidth=32, DefaultWords=[4])
    stripped, = check(without_debug(module("storage"), tmp / "stripped.spv"), "--import")
    require(stripped["Bindings"][0], Name="", ImageFormat=2, Binding=0)
    require(stripped["Specializations"][0], SpecId=9, DefaultWords=[4])

    for lane in [*source("impl"), imported("impl")]:
        require(lane["Entries"][0], ThreadsX=8, ThreadsY=4, ThreadsZ=1, GroupSharedBytes=128)
        assert {s["Direction"] for s in lane["Signatures"]} == {0, 12}
    dx, sp = source("wave", 66, 3, "--allow-warnings")
    require(dx["Entries"][0], WaveMin=32, WaveMax=32)
    require(sp["Entries"][0], WaveMin=UNKNOWN)
    require(named(sp, "WaveSize", "Properties"), Origin=6, Values=[32, 0, 0])
    assert not imported("wave")["Properties"]
    for lane in [*source("matrix", 60, 2), imported("matrix")]:
        require(named(lane, "m", "Types"), ColumnCount=3, RowCount=2, MatrixStride=16,
                Size=40, AllocationSize=48, Flags=0)
    source("offset", 60, 2)
    require(named(imported("offset"), "b", "Types"), Offset=32)
    check(DATA / "offset.hlsl", 60, 3, error=2108)
    dx, sp = check(DATA / "offset.hlsl", 60, 3, "--full", warning=2108)
    require(named(dx, "b", "Types"), Offset=4)
    require(named(sp, "b", "Types"), Offset=32)

    control = TEST / "ok_input_attachment.hlsl"
    baseline, = check(control, 60, 2, "--dump-prefix", tmp / "control")
    for lane in [baseline, imported("control", 1)]:
        require(named(lane, "Samples"), Type=11, InputAttachmentIndex=2,
                InputScalarKind=3, MultisampledInput=1)
        require(named(lane, "Color"), Type=11, InputAttachmentIndex=1,
                InputScalarKind=1, MultisampledInput=0)
    change = control.read_text().replace("input_attachment_index(1)", "input_attachment_index(5)")
    modified, = check(write_shader(tmp, "modified", change), 60, 2)
    assert baseline["Contract"] == modified["Contract"]
    for key in ["BytecodeDigest", "BasePipelineLayoutDigest", "GpuArtifact", "ReflectionDigest"]:
        assert baseline[key] != modified[key], key

    for lane in [*source("vertexmatrix"), imported("vertexmatrix")]:
        assert len([s for s in lane["Signatures"] if s["Semantic"] == "TEXCOORD"]) == 3
    for lane in [*source("post", 60, 2), imported("post", 1)]:
        assert lane["Entries"][-1]["Flags"] & 5 == 5
    for lane in [*source("depth", 60, 2), imported("depth", 1)]:
        assert lane["Entries"][-1]["Flags"] & 24 == 24
        assert {22, 20} <= {s["BuiltIn"] for s in lane["Signatures"]}
    for lane in [*source("dual", 60, 2), imported("dual", 1)]:
        assert {s["Index"] for s in lane["Signatures"] if s["Location"] == 0} == {0, 1}
    sp, = source("inputs", 60, 2)
    joined, = check(module("inputs"), "--import", "--module", module("inputs", 1))
    assert joined["BytecodeDigest"] == sp["BytecodeDigest"]
    for lane in [sp, joined]:
        assert len(lane["Modules"]) == 2
        require(lane["Entries"][1], Stage=1, Flags=1, ModuleIndex=1)
        assert len([s for s in lane["Signatures"] if s["Location"] == 3 and s["Flags"] & 1]) == 2
    decorated = reflected(tmp, "inputs", "vs_6_0", "VSMain")
    vs, = check(decorated, "--import-vertex")
    mapped, = check(decorated, "--import", "--map", 4, "MY_POSITION", 7)
    for lane, name, index, origin in [(sp, "POSITION", 0, 6), (joined, "TEXCOORD", 4, 5),
                                       (vs, "POSITION", 0, 3), (mapped, "MY_POSITION", 7, 4)]:
        sig, = [s for s in lane["Signatures"] if s["Location"] == 4]
        require(sig, Semantic=name, SemanticIndex=index, SemanticOrigin=origin)
    check(decorated, "--import", "--map", 4, "A", 0, "--map", 4, "B", 0, error=2130)
    check(decorated, "--import-pixel", error=2130)
    invalid = tmp / "invalid.spv"
    for data in [decorated.read_bytes()[:-4], b"not spirv", bytes(20)]:
        invalid.write_bytes(data)
        check(invalid, "--import", error=2130)



def check_layouts(tmp):
    for lane in check(DATA / "widths.hlsl", 62, 3, "--16bit"):
        for name, width, scalar in [("h", 16, 1), ("i", 16, 2), ("u", 16, 3),
                                    ("v", 64, 1), ("w", 64, 3)]:
            require(named(lane, name, "Types"), BitWidth=width, ScalarKind=scalar)
        require(named(lane, "z", "Types"), Dimensions=[0, 2, 48, 0, 3, 16],
                Size=84, AllocationSize=96)
    dx, sp = check(DATA / "bool.hlsl", 62, 3)
    for lane, kind in [(dx, 4), (sp, 3)]:
        require(named(lane, "value", "Types"), SourceScalarKind=4, ScalarKind=kind, BitWidth=32)
    bits = DATA / "bits.hlsl"
    dx, sp = check(bits, 67, 3, "--full", warning=2108)
    require(named(dx, "Data"), ElementStride=4)
    require(named(sp, "Data"), ElementStride=12)
    require(named(dx, "b", "Types"), Offset=0, BitOffset=4, BitCount=6, ScalarKind=2)
    require(named(sp, "b", "Types"), Offset=4, BitOffset=0, BitCount=6, ScalarKind=2)
    same = write_shader(tmp, "same", bits.read_text().replace("int b :", "uint b :"))
    for lane in check(same, 67, 3):
        require(named(lane, "c", "Types"), Offset=0, BitOffset=10, BitCount=22)
    for lane in check(TEST / "ok_compute.hlsl", 60, 3):
        assert len(lane["Roots"]) == 1
        assert [r["Kind"] for r in lane["Parameters"]] == [2, 1, 0]
        require(lane["Parameters"][0], RegisterKind=0, Num32BitValues=1, ParameterIndex=0)
        require(lane["Parameters"][2], RangeIndex=0, RangeOffset=UNKNOWN)
        require(lane["RootConstants"][0], Size=4)
    for lane in check(TEST / "ok_sampler_states.hlsl", 60, 3):
        assert len(lane["Roots"]) == 2 and len(lane["Samplers"]) == 4
        for binding in lane["Bindings"]:
            if binding["Type"] == 10:
                require(binding, Placement=2 if lane["Target"] == 0 else 0)
                assert lane["Samplers"][binding["SamplerIndex"]]["ModuleIndex"] == binding["ModuleIndex"]

    variant = write_shader(tmp, "variant", """
        #pragma radray_keyword_group QUALITY "1" "2"
        [[vk::binding(0, 0)]] RWStructuredBuffer<uint> Out : register(u0);
        [shader("compute")][numthreads(1,1,1)]
        void main(uint i : SV_GroupIndex) {
        #ifdef QUALITY
          Out[i] = QUALITY;
        #endif
        }
    """)
    contract = check(variant, 60, 3, "--discover")
    assert contract["Keywords"] == [{"Name": "QUALITY", "Values": ["1", "2"]}]
    check(variant, 60, 3, error=2010)
    check(variant, 60, 3, "--keyword", "QUALITY=other", error=2010)
    for lane in check(variant, 60, 3, "--keyword", "QUALITY=1", "--debug-info"):
        assert lane["Contract"] == contract["Hash"]
    implicit = """
        RWStructuredBuffer<uint> Output;
        [shader("compute")][numthreads(8,1,1)]
        void main(uint i : SV_GroupIndex) { Output[i] = i; }
    """
    path = write_shader(tmp, "implicit", implicit)
    check(path, 60, 1, error=2111)
    check(path, 60, 2, error=2113)
    dx, sp = check(path, 60, 3, "--full")
    require(named(dx, "Output"), RegisterOrigin=2, HasDeclarationRegister=0)
    require(named(sp, "Output"), BindingOrigin=2, HasDeclarationRegister=0)
    bare = write_shader(tmp, "bare", implicit.replace('[shader("compute")]', ""))
    for lane in check(bare, 60, 3, "--full", "--stage", "cs", "--entry", "main"):
        require(lane, Flags=1)
        require(lane["Entries"][0], Name="main", Stage=2)
    check(bare, 60, 3, "--full", "--stage", "cs", "--entry", "missing", error=2004)
    active = """
        Texture2D<float4> Never;
        [[vk::binding(0, 0)]] RWStructuredBuffer<uint> Output : register(u0);
        [shader("compute")][numthreads(8,1,1)]
        void main(uint i : SV_GroupIndex) { Output[i] = i; }
    """
    first = check(write_shader(tmp, "unused", active), 60, 3)
    second = check(write_shader(tmp, "body", active.replace("= i;", "= i + 1;")), 60, 3)
    for a, b in zip(first, second):
        assert [v["Name"] for v in a["Bindings"]] == ["Output"]
        assert a["BasePipelineLayoutDigest"] == b["BasePipelineLayoutDigest"]
        assert a["BytecodeDigest"] != b["BytecodeDigest"] and a["GpuArtifact"] != b["GpuArtifact"]


def check_dxil_properties(tmp):
    helpers = SPIRV / "wave-ops-include-helper-lanes.hlsl"
    dx, sp = check(helpers, 67, 3, "--full", "--stage", "ps", "--entry", "main")
    require(named(dx, "WaveOpsIncludeHelperLanes", "Properties"), Origin=3, Values=[1])
    require(named(sp, "WaveOpsIncludeHelperLanes", "Properties"), Origin=6, Values=[1])

    wave = write_shader(tmp, "wave_range", (DATA / "wave.hlsl").read_text().replace(
        "WaveSize(32)", "WaveSize(16, 64, 32)"))
    dx, sp = check(wave, 68, 3, "--allow-warnings")
    require(dx["Entries"][0], WaveMin=16, WaveMax=64, WavePreferred=32)
    require(named(dx, "ExpectedWaveLaneCount", "Properties"), Values=[16, 64])
    require(named(sp, "WaveSize", "Properties"), Origin=6, Values=[16, 64, 32])

    view = write_shader(tmp, "view", """
        [shader("vertex")]
        float4 main(float4 p : POSITION, uint view : SV_ViewID) : SV_Position {
            p.x += view;
            return p;
        }
    """)
    dx, = check(view, 61, 1)
    for name, values in {"UsesViewID": [1], "PositionOutput": [1],
                         "SignatureVectors": [1, 1, 0, 0, 0, 0],
                         "ViewIDToOutput": [0, 1, 1],
                         "InputToOutput": [0, 1, 1, 1, 2, 4, 8]}.items():
        require(named(dx, name, "Properties"), Origin=3, Values=values)

    # Use inlined operations in the library so validation can determine their
    # shader stage. The original helper-only test uses -Vd for RDAT inspection.
    fixture = TEST.parent / "CodeGenDXIL" / "reflection" / "linalg_rdat.hlsl"
    lib = write_shader(tmp, "linalg", fixture.read_text().replace("[noinline] ", ""))
    psv, = check(fixture, 610, 1, "--full", "--16bit", "--stage", "cs", "--entry", "AllOps")
    rdat, = check(lib, 610, 1, "--full", "--16bit", "--library")

    def linalg(lane, entry):
        index = lane["Entries"].index(named(lane, entry, "Entries"))
        return sorted((p["Name"], p["Values"]) for p in lane["Properties"]
                      if p["EntryIndex"] == index and p["Name"].startswith("LinAlg"))

    data = linalg(psv, "AllOps")
    assert data == linalg(rdat, "AllOps")
    assert ("LinAlgWaveMatrixMultiply", [9, 8, 4, 2, 6, 4, 3, 5, 4]) in data
    assert ("LinAlgThreadGroupMatrixMultiply", [4, 4, 5, 2, 3, 4]) in data
    assert ("LinAlgThreadMatrixVectorMultiply", [8, 8, 8, 3]) in data
    assert len({name for name, _ in data}) == 6
    assert not linalg(rdat, "NoLinAlg")
    assert 0 < len(linalg(rdat, "WaveOnly")) < len(data)


def check_stages(tmp):
    for name, stage, entry, model, expected, properties in [
        ("gs.emit", "gs", "main", 60, 3, {"InputPrimitive": 2, "OutputVertices": 2,
                                           "Invocations": 1, "StreamTopologies": 3}),
        ("hs.pcf.void", "hs", "main", 60, 4, {"InputControlPoints": 16, "Domain": 3,
                                               "Partitioning": 3, "OutputPrimitive": 3,
                                               "OutputControlPoints": 16}),
        ("semantic.domain-location.ds", "ds", "BezierEvalDS", 60, 5, {"Domain": 3,
                                                                     "InputControlPoints": 16}),
        ("meshshading.ext.amplification.payload", "as", "main", 68, 7, {}),
    ]:
        args = [SPIRV / (name + ".hlsl"), model, 3, "--full", "--allow-warnings",
                "--stage", stage, "--entry", entry]
        for lane in check(*args):
            require(lane["Entries"][0], Stage=expected)
            for key, value in properties.items():
                assert named(lane, key, "Properties")["Values"][0] == value, key
            if stage == "as":
                assert lane["Entries"][0]["PayloadBytes"] == 4
    # A pointer-keyed group traversal used to reorder Location decorations
    # between compilations of the very same library.
    for name in ["implicit.location.lib", "spirv.interface.multiple.entries",
                 "spirv.interface.multiple.entries.vk.1p2",
                 "spv.constant-folding.template.int64"]:
        flags = ["--16bit"] if "int64" in name else []
        args = [SPIRV / (name + ".hlsl"), 68 if flags else 66, 2, "--full", "--library", *flags]
        first, = check(*args)
        second, = check(*args)
        assert first["BytecodeDigest"] == second["BytecodeDigest"]
    for lane in check(TEST / "ok_mesh.hlsl", 65, 3):
        require(lane["Entries"][0], Stage=6, ThreadsX=3)
        require(named(lane, "OutputTopology", "Properties"), Values=[2])
        assert any(s["Direction"] == 4 for s in lane["Signatures"])
    for name, launch in [("node.group-shared", 1), ("node.increment-output-count.thread", 3)]:
        for lane in check(SPIRV / (name + ".hlsl"), 68, 3, "--vulkan13", "--full",
                          "--allow-warnings"):
            require(lane["Entries"][0], Stage=14)
            require(named(lane, "NodeLaunch", "Properties"), Values=[launch])
            assert lane["NodeRecords"]
            if launch == 1:
                require(lane["Entries"][0], GroupSharedBytes=2048)
                record = lane["NodeRecords"][0]
                require(lane["Types"][record["TypeIndex"]], Name="Record", Size=4)

    def node(name):
        dx, sp = check(SPIRV / ("node." + name + ".hlsl"), 68, 3, "--vulkan13", "--full",
                       "--allow-warnings", "--dump-prefix", tmp / "node")
        imported, = check(tmp / "node.SPIRV.0.spv", "--import", "--vulkan13")
        assert imported["NodeRecords"] == sp["NodeRecords"]
        return [dx, sp, imported]

    for name, offset in [("input-record.dispatch-grid.nested", 8),
                         ("input-record.dispatch-grid.array", 0),
                         ("max-dispatch-grid", 0)]:
        for lane in node(name):
            record, = lane["NodeRecords"]
            require(record, Direction=0, DispatchGridType=5, DispatchGridOffset=offset,
                    DispatchGridComponents=3)
    for lane in node("max-records"):
        assert len(lane["NodeRecords"]) == 3
        outputs = {r["NodeName"]: r for r in lane["NodeRecords"] if r["Direction"] == 1}
        require(outputs["Output1"], Index=0, MaxRecords=5)
        require(outputs["Output2"], Index=1, SharedWith=0)
    for lane in node("share-input"):
        assert len(lane["NodeRecords"]) == len(lane["Entries"]) == 3
        assert {r["EntryIndex"] for r in lane["NodeRecords"]} == {0, 1, 2}
        names = {(p["Text"], p["Values"][0]) for p in lane["Properties"]
                 if p["Name"] == "NodeSharesInputWith"}
        assert names == {("firstNode", 0), ("firstNode", 3)}
        if lane["Target"]:
            assert all(r["NativeId"] == UNKNOWN for r in lane["NodeRecords"])
            assert len([p for p in lane["Properties"] if p["Name"] == "NodeInputCandidates"]) == 3

    namespaces = write_shader(tmp, "namespaces", """
        namespace N { [[vk::binding(1,0)]] RWStructuredBuffer<uint> Output : register(u0); }
        namespace M { [[vk::binding(2,0)]] RWStructuredBuffer<float> Output : register(u1); }
        [shader("compute")][numthreads(1,1,1)]
        void main(uint i : SV_GroupIndex) { N::Output[i] = i; M::Output[i] = float(i); }
    """)
    for lane in check(namespaces, 65, 3):
        require(named(lane, "N::Output"), DeclarationRegisterNumber=0, ScalarKind=3)
        require(named(lane, "M::Output"), DeclarationRegisterNumber=1, ScalarKind=1)
    for lane in check(TEST / "neg_two_policies.hlsl", 65, 3, "--full", warning=2105):
        assert len(lane["Roots"]) == 2
        assert lane["Entries"][0]["RootIndex"] != lane["Entries"][1]["RootIndex"]
    for lane in check(TEST / "ok_compute.hlsl", 65, 3, "--full", "--library"):
        assert len(lane["RootConstants"]) == 1
        assert {lane["Parameters"][u["ParameterIndex"]]["Kind"] for u in lane["Uses"]} == {0, 1, 2}
    for lane in check(DATA / "multi.hlsl", 63, 3, "--full", "--library"):
        assert len(lane["Modules"]) == 1
        require(named(lane, "First", "Entries"), GroupSharedBytes=32)
        require(named(lane, "Second", "Entries"), GroupSharedBytes=0)
        resources = {(lane["Entries"][u["EntryIndex"]]["Name"],
                      lane["Bindings"][u["BindingIndex"]]["Name"]) for u in lane["Uses"]}
        assert resources == {("First", "A"), ("Second", "B")}
    for lane in check(DATA / "multi.hlsl", 63, 3, "--full", "--stage", "cs", "--entry", "First"):
        assert [b["Name"] for b in lane["Bindings"]] == ["A"]
    for lane in check(SPIRV / "raytracing.nv.library.hlsl", 63, 3, "--full",
                      "--dump-prefix", tmp / "ray"):
        assert sorted(e["Stage"] for e in lane["Entries"]) == sorted(list(range(8, 14)) * 2)
        assert len(lane["Uses"]) == 2
        for entry in lane["Entries"]:
            if entry["Stage"] in (10, 11):
                # These hit shaders don't use the incoming attributes. DXIL
                # retains their ABI size, SPIR-V only keeps ReportHit's data.
                require(entry, PayloadBytes=16, AttributeBytes=8 if not lane["Target"] else UNKNOWN)
            if entry["Stage"] == 9 and lane["Target"]:
                require(entry, AttributeBytes=8)
        assert any(s["Direction"] == 7 and s["TypeIndex"] != UNKNOWN for s in lane["Signatures"])
    module = tmp / "ray.SPIRV.0.spv"
    check(module, "--import-raygeneration", error=2130)
    single, = check(module, "--import-raygeneration", "--entry", "MyRayGenMain2")
    assert len(single["Entries"]) == 1 and not single["Bindings"]
    all_exports, = check(module, "--import")
    assert len(all_exports["Entries"]) == 12
    subobjects = TEST.parent / "HLSLFileCheck/shader_targets/raytracing/subobjects.hlsl"
    dx, = check(subobjects, 63, 1, "--full", "--library", "--allow-warnings")
    assert not dx["Entries"] and len(dx["Subobjects"]) == 11
    assert len(dx["Roots"]) == 2 and len(dx["Associations"]) == 12
    ordinary = write_shader(tmp, "export", """
        export int add(int x, uint y) { return x + y; }
        struct Info { float4 data; uint k; };
        export Info pack(float4 x, uint i, inout float g) {
            Info p = { x, i };
            g *= i;
            return p;
        }
    """)
    dx, = check(ordinary, 63, 1, "--full", "--library")
    assert all(e["Stage"] == 15 for e in dx["Entries"])
    exports = {e["UnmangledName"]: [s for s in dx["Signatures"] if s["EntryIndex"] == index]
               for index, e in enumerate(dx["Entries"])}
    result, x, y = exports["add"]
    require(result, Direction=15, ScalarKind=2)
    require(x, Direction=14, ParameterOrdinal=0, ScalarKind=2, NativeComponentType=4)
    require(y, Direction=14, ParameterOrdinal=1, ScalarKind=3, NativeComponentType=5)
    result, x, i, g = exports["pack"]
    require(result, Direction=15, ParameterOrdinal=0)
    require(dx["Types"][result["TypeIndex"]], Kind=4, Name="Info", Size=20)
    require(g, ParameterQualifier=2, ParameterOrdinal=3)
    payload = write_shader(tmp, "payload", """
        struct [raypayload] Payload {
            float value : read(caller) : write(miss);
            uint index : write(caller) : read(miss);
        };
        [shader("miss")] void Miss(inout Payload p) { p.value = p.index; }
    """)
    dx, sp = check(payload, 67, 3, "--full", "--library", "--allow-warnings",
                   "--dump-prefix", tmp / "payload")
    raw, = check(tmp / "payload.SPIRV.0.spv", "--import")
    for lane, origin in [(dx, 3), (sp, 6)]:
        require(named(lane, "value", "Types"), PayloadAccess=0x201, PayloadAccessOrigin=origin)
        require(named(lane, "index", "Types"), PayloadAccess=0x102, PayloadAccessOrigin=origin)
    require(named(raw, "index", "Types"), PayloadAccessOrigin=0)
    cbuffer = write_shader(tmp, "cbuffer", """
        cbuffer Test : register(b2) { uint A; uint B; uint C; };
        [shader("pixel")] float4 main(): SV_Target { return float4(A,0,C,0); }
    """)
    dx, = check(cbuffer, 60, 1)
    assert [named(dx, f, "Types")["CBufferUsed"] for f in "ABC"] == [1, 0, 1]
    empty = write_shader(tmp, "empty", "int add(int x, int y) { return x + y; }")
    dx, = check(empty, 63, 1, "--full", "--library")
    assert not dx["Entries"] and not dx["Bindings"] and len(dx["Modules"]) == 1
    require(dx["Modules"][0], Profile="lib_6_3", HlslVersion=2021)
    for lane in check(TEST / "ok_compute.hlsl", 66, 3, "--hlsl", "202x"):
        require(lane["Modules"][0], HlslVersion=2029)
    check(TEST / "ok_compute.hlsl", 66, 3, "--hlsl", 2015, error=2000)
    # Only the global entry matches -E, even with a same-named class method.
    shadow = TEST.parent / "HLSLFileCheck/hlsl/functions/attribute/attributeAddition2.hlsl"
    dx, = check(shadow, 66, 1, "--full", "--allow-warnings", "--stage", "cs", "--entry", "mymain")
    entry, = dx["Entries"]
    require(entry, Stage=2, Name="mymain")



# Test a configuration that the HLSL front end cannot express.
def specialization_shader(tmp):
    code = [0x07230203, 0x00010600, 0, 32, 0]

    def op(opcode, *operands):
        code.extend([((len(operands) + 1) << 16) | opcode, *operands])

    op(17, 1)                         # Shader
    op(17, 11)                        # Int64
    op(14, 0, 1)                      # Logical GLSL450
    op(15, 5, 20, 0x6e69616d, 0, 19)  # GLCompute "main"
    op(331, 20, 38, 5, 6, 6)          # LocalSizeId %5 %6 %6
    for target, spec in [(5, 1), (7, 2), (8, 3), (9, 4)]:
        op(71, target, 1, spec)
    op(71, 14, 2)                    # Block
    op(72, 14, 0, 35, 0)             # Offset
    op(71, 19, 34, 0)                # DescriptorSet
    op(71, 19, 33, 1)                # Binding
    op(19, 1)                        # void
    op(21, 2, 32, 0)                 # uint
    op(21, 3, 64, 0)                 # uint64
    op(20, 4)                        # bool
    op(50, 2, 5, 8)
    op(43, 2, 6, 1)
    op(50, 3, 7, 9, 1)
    op(49, 4, 8)                     # spec false
    op(50, 2, 9, 3)                  # descriptor count
    op(23, 10, 2, 2)
    op(51, 10, 11, 5, 6)             # spec composite
    op(52, 2, 12, 81, 11, 0)         # spec composite extract, index 0
    op(43, 2, 13, 0)
    op(30, 14, 2)
    op(28, 15, 14, 9)                # array of storage buffers
    op(32, 16, 12, 15)
    op(32, 17, 12, 2)
    op(33, 18, 1)
    op(59, 16, 19, 12)
    op(54, 1, 20, 0, 18)
    op(248, 21)
    op(113, 2, 22, 7)                # UConvert
    op(169, 2, 23, 8, 22, 12)        # Select
    op(65, 17, 24, 19, 13, 13)
    op(62, 24, 23)
    op(253)
    op(56)
    path = tmp / "spec.spv"
    path.write_bytes(struct.pack("<%dI" % len(code), *code))
    return path


def check_extensions(tmp):
    spec = specialization_shader(tmp)
    check(spec, "--import", error=2130)
    sp, = check(spec, "--import", "--vulkan13")
    require(sp["Entries"][0], ThreadsX=8, ThreadsY=1, ThreadsZ=1)
    require(sp["Modes"][0], Mode=38, IdOperands=1, Operands=[5, 6, 6])
    require(sp["Bindings"][0], Count=0, Dimensions=[2, 9, UNKNOWN])
    values = {s["NativeId"]: s for s in sp["Specializations"]}
    require(values[7], SpecId=2, BitWidth=64, DefaultWords=[9, 1])
    require(values[8], SpecId=3, ScalarKind=4, DefaultWords=[0])
    require(values[11], Dependencies=[5, 6])
    require(values[12], Dependencies=[11], Operands=[81, 11, 0])

    def upstream(name, stage="ps", entry="main", *extra):
        path = SPIRV / (name + ".hlsl")
        args = ["--stage", stage, "--entry", entry] if stage else []
        model = 63 if name.startswith("vk.shader-record-") else 67
        lane, = check(path, model, 2, "--full", "--allow-warnings", *args, *extra)
        return lane

    for side, base in [("front", 5079), ("back", 5082)]:
        for offset, variant in enumerate(["unchanged", "greater-equal", "less-equal"]):
            lane = upstream(f"vk.early-and-lates-tests.stencil-ref-{variant}-{side}")
            assert lane["Entries"][0]["Flags"] & 128
            assert base + offset in {m["Mode"] for m in lane["Modes"]}
    lane = upstream("vk.early-and-lates-tests.depth-unchanged")
    assert lane["Entries"][0]["Flags"] & 64
    for suffix in ["nv", "ext"]:
        lane = upstream("vk.shader-record-" + suffix, None)
        sig, = [s for s in lane["Signatures"] if s["Direction"] == 10]
        require(lane["Types"][sig["TypeIndex"]], Name="S")
        assert not lane["Bindings"]
    lane = upstream("vk.buffer-pointer.alias", "ps", "MainPs", "--no-opt")
    assert any(d["Decoration"] == 5356 for d in lane["Decorations"])
    require(named(lane, "m_nBufferDeviceAddress", "Types"), Kind=6, BitWidth=64)
    lane = upstream("vk.buffer-pointer.linked-list", "ps", "MainPs", "--no-opt")
    link = named(lane, "next", "Types")
    require(link, Kind=6, StorageClass=5349, TypeIndex=link["ParentIndex"])
    lane = upstream("inline-spirv/spv.inline.executionmode")
    assert {15, 4446} <= {m["Mode"] for m in lane["Modes"]}
    lane = upstream("inline-spirv/spv.inline.decorate.member")
    assert any(d["Decoration"] == 5635 and d["Text"] == "raster_order_group_0"
               for d in lane["Decorations"])
    assert any(d["Decoration"] == 35 and d["Operands"] == [16] for d in lane["Decorations"])
    lane = upstream("inline-spirv/ext_builtin_input.lib", None)
    assert any(s["Direction"] == 0 and s["BuiltIn"] == 23 for s in lane["Signatures"])
    lane = upstream("inline-spirv/spv.inline.builtin.output")
    assert any(s["Direction"] == 1 and s["BuiltIn"] == 5014 for s in lane["Signatures"])
    lane = upstream("inline-spirv/spv.intrinsicInstruction", "vs")
    assert any(r["Extension"] == "SPV_KHR_shader_clock" for r in lane["Requirements"])
    assert any(r["Capability"] == 5055 for r in lane["Requirements"])
    assert any(p["Name"] == "ExtendedInstruction" and p["Text"] == "GLSL.std.450"
               and p["Values"] == [13] for p in lane["Properties"])
    # ext_type_def, ext_literal and ext_reference contribute their live effects.
    lane = upstream("inline-spirv/spv.intrinsicTypeInteger")
    require(lane["Signatures"][0], Direction=1, BitWidth=32)
    lane = upstream("inline-spirv/spv.intrinsicLiteral", "vs")
    assert {s["Direction"] for s in lane["Signatures"]} == {0, 1}

    builtin = write_shader(tmp, "builtin", """
        float main([[vk::builtin("DeviceIndex")]] int id : A) : OUTPUT { return float(id); }
    """)
    lane, = check(builtin, 60, 2, "--full", "--stage", "vs", "--entry", "main")
    assert any(s["BuiltIn"] == 4438 for s in lane["Signatures"])
    extra = write_shader(tmp, "extra", """
        [[vk::ext_storage_class(4)]] static uint sharedVal[8];
        RWStructuredBuffer<uint> Out;
        [shader("compute")][numthreads(8, 1, 1)]
        void main(uint k : SV_GroupIndex) {
            [[vk::ext_decorate_id(27, 3)]] uint x = 2;
            sharedVal[k] = k + x;
            GroupMemoryBarrierWithGroupSync();
            Out[k] = sharedVal[7 - k];
        }
    """)
    lane, = check(extra, 66, 2, "--full", "--no-opt")
    require(lane["Entries"][0], GroupSharedBytes=32)
    assert any(s["StorageClass"] == 4 for s in lane["Signatures"])
    uniform, = [d for d in lane["Decorations"] if d["Decoration"] == 27]
    assert any(c["NativeId"] == uniform["Operands"][0] and c["DefaultWords"] == [3]
               for c in lane["Specializations"])


def main():
    with tempfile.TemporaryDirectory(prefix="radray-schema12-") as directory:
        tmp = Path(directory)
        check_resources(tmp)
        check_layouts(tmp)
        check_dxil_properties(tmp)
        check_stages(tmp)
        check_extensions(tmp)
    print("Passed schema 12 reflection and import checks")


if __name__ == "__main__":
    main()
