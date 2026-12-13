# RadRay shader metadata, schema 12

The `1.10.2611.radray.4` SDK compiles HLSL to DXIL, SPIR-V or both.
`ImportSpirv` accepts complete SPIR-V modules. Each result describes live
interfaces in the final output and any source facts that can be associated
with them. A declaration removed by the compiler does not create a binding.
A declared root parameter is still part of the root signature even when no
entry uses its slot.

## Adopting the SDK

- Keep the existing COM class, interfaces, UUIDs and method signatures. Check
  **both** `AbiVersion == 6` and `MetadataSchemaVersion == 12` using
  `IRadRayDxcCompiler::GetAbiInfo` before sending requests.
- Upgrade the request builder, result reader, compiler and tools together.
  The new compiler only accepts the versions below. Applications that read
  schemas 10 or 11 need to keep their matching older SDK until migrated.
- Invalidate old caches. The metadata toolchain identity is
  `0x00000000010a021b`. Retain the full 16-byte COM toolchain identity in
  cache keys. Use a separate key for each target and compilation policy.
- Read `Modules` and `Entries` independently. A stage bit no longer uniquely
  identifies an entry. Resource indices belong to a target lane. Never use
  array order to associate DXIL entries or types with SPIR-V entries or types.
- To avoid the Win32 `RegisterClass` macro, use `metadata::RegisterKind` and
  the `RegisterKind` field on `Binding`, `Alias` and `Parameter`. The field
  name also changes in visitors and probe output. The schema 12 binary
  layout and register values are unchanged.

| Blob | Magic as u32 | Version | C++17 API in `namespace radray::shader` |
| --- | --- | --- | --- |
| Discovery request | `0x44524452` | 4 | `RadRaySourceRequest::Discovery()` |
| Compile request | `0x59524452` | 3 | `RadRaySourceRequest::Compile()` |
| Import request | `0x56505352` | 2 | `RadRaySpirvRequest::Import()` |
| Source contract | `0x54434452` | 2 | `RadRaySourceContract::Open()` |
| Lane metadata | `0x59524452` | 12 | `metadata::Reader::Open()` |

Include `dxc/radray_requests.h` to build requests or `dxc/radray_metadata.h`
to read results. They include the COM declarations from
`dxc/dxcapi_radrayext.h`. The SDK ships the generated C++17 headers
`dxc/radray_records.h` and `dxc/radray_visitors.h`. A client needs only the
installed include directory. Generation and LLVM dependencies stay in the DXC
build. The installed `share/doc/RadRayDXC/RadRayRecords.md` lists every
table, field offset, kind, default and reference target.

### Build the installed example

Unpack the archive to a new prefix and set `SDK` to its absolute path.
Run these commands from a C++ development shell. In PowerShell use `$env:SDK`
for an environment variable or assign `$SDK` directly.

```sh
cmake -S "$SDK/share/RadRayDXC/sample" -B sample-build -DCMAKE_PREFIX_PATH="$SDK"
cmake --build sample-build --config Release
ctest --test-dir sample-build -C Release --output-on-failure
```

The example discovers an HLSL contract, compiles both targets, reads the
first binding, then imports the returned SPIR-V and compares its bytes.
`find_package(RadRayDXC CONFIG REQUIRED COMPONENTS Compiler Headers Validator Probe)`
provides `RadRayDXC::Compiler`, `RadRayDXC::Headers`, `RadRayDXC::Validator` and
`RadRayDXC::Probe`. The CLI is available as `RadRayDXC::CLI`. The package
exports `RadRayDXC_VERSION`, `RadRayDXC_ABI` and `RadRayDXC_METADATA_SCHEMA`.

### Inspect a shader

The probe lives in `bin`. It checks the ABI, validates the metadata and its
digests, compares the metadata bytecode pool with the COM lane, runs each
request twice, and compares the resulting metadata byte for byte. On import
it also compares the returned code against the original input.

```sh
radray_wire_probe shader.hlsl 66 3 --discover --json
radray_wire_probe shader.hlsl 66 3 --keyword QUALITY=2 --dump-prefix result --json
radray_wire_probe bare.hlsl 62 3 --full --stage cs --entry main --16bit --json
radray_wire_probe exports.hlsl 68 3 --library --full --vulkan13 --allow-warnings --json
radray_wire_probe result.SPIRV.0.spv --import --json
radray_wire_probe vs.spv --import-vertex --map 4 POSITION 0 --json
radray_wire_probe first.spv --import --module second.spv --json
radray_wire_probe rays.spv --import-miss --entry MissMain --json
```

The positional numbers are shader model and target mask. For example,
`66` means SM 6.6 and `610` means SM 6.10. Mask `1` selects DXIL, `2` selects
SPIR-V and `3` selects both. Defaults are `60` and `3`. Use `--define NAME=VALUE`
for preprocessor definitions and `--keyword NAME=VALUE` for each group
declared by `#pragma radray_keyword_group NAME "1" "2"`. The probe treats
warnings as errors unless `--allow-warnings` is present. Other source options
include `--include path`, `--hlsl 2021`, `--debug-info`, `--no-opt` and
`--all-resources-bound`. The probe automatically searches the source directory.
HLSL 2016, 2017, 2018, 2021 (default) and the experimental `--hlsl 202x` are
supported. The last one uses `kRadRayDxcHlsl202x` (2029) in the wire API.

`--dump-prefix X` writes `X.contract`, `X.DXIL.rrmd`, `X.SPIRV.rrmd` and
one `X.DXIL.N.dxil` or `X.SPIRV.N.spv` file per requested module. JSON includes
`SourceContract` on success, numeric `Status`, `Diagnostics`, `Deterministic`
and the requested `Lanes`. Embedded byte ranges use hexadecimal strings.
`--discover` returns the contract alone with an empty lane list.

## Request policy and entry selection

First call `DiscoverSourceContract`. Decode its contract, choose one valid
value for each keyword, then set `ExpectedContract` to the returned hash
before `CompileVariant`. A zero expected hash skips the caller's hash check.
The compiler still checks that the variant and both requested targets agree
on the contract. Include paths are separate length-delimited UTF-8 views.
The logical source name is relative. All request memory is borrowed for one
call. A successful HRESULT delivers a result object. Check `GetStatus` and
read all diagnostics before consuming any lane.

| Status | Meaning |
| --- | --- |
| 0 | Success, possibly with advisory diagnostics |
| 1 | Invalid request, contract discovery or import input |
| 2 | Contract mismatch |
| 3 | Target compilation, policy or metadata failure |

`RadRayReflectionMode::Strict` is the default. It checks explicit `register`
on live DXIL resources, `vk::binding` on ordinary live SPIR-V descriptors,
root coverage and visibility, and compatible constant-buffer and push
layouts. The compiler can still allocate auxiliary counters and heap arrays.
Structured element strides can legitimately differ between targets.

`FullReflection` allows automatic binding, per-entry policies and divergent
layouts. Inspect diagnostics even on success. An advisory such as `2108`
preserves both layouts. Native compiler errors, SPIR-V validation failures,
malformed requests and inconsistent source contracts still fail. The mode
does not modify shader source or disable backend validation.

- Leave `Stage = Stage::All` and `Entry` empty to discover `[shader]` and
  exported functions. Distinct graphics stages normally produce separate
  modules. Repeated stages, mixed compute/graphics contracts, ray tracing,
  nodes and ordinary exports use a library profile where supported. SM 6.0
  discovery can use a syntax-only `lib_6_1` profile. Stage code is still
  generated for the requested model.
- Set `Stage = Stage::Library` with no entry to request one library module.
  Only profiles accepted by native DXC with validation enabled can produce
  a library. A DXIL library containing only state subobjects or no exported functions
  has zero entries and a zero stage mask.
- For HLSL without `[shader]` set `Mode = FullReflection`, choose one of
  `vs ps cs gs hs ds ms as` and supply its function name. Ray and node
  functions use library attributes. A backend may support only some of
  the stage, shader model and target environment combinations.
- On import, each module has its own optional stage and entry selector.
  Empty selectors return every recognized entry. A nonempty selection must
  match exactly one entry. The probe applies the same selector to each file.
  Precompiled DXIL has no import request.

Stage bits use `1u << Stage`. The names in increasing bit order are

| 0–3 | 4–7 | 8–11 | 12–15 |
| --- | --- | --- | --- |
| 0 Vertex | 4 Hull | 8 RayGeneration | 12 Miss |
| 1 Pixel | 5 Domain | 9 Intersection | 13 Callable |
| 2 Compute | 6 Mesh | 10 AnyHit | 14 Node |
| 3 Geometry | 7 Amplification | 11 ClosestHit | 15 Library export |

### SPIR-V import and GOOGLE annotations

The default validation environment is Vulkan 1.2. Select `Vulkan13` for
modules using Vulkan 1.3 features such as `LocalSizeId`. Both HLSL compilation
and import walk the validated final SPIR-V. A capability or extension describes
the entire module, even when a selector restricts which entries are reflected.

HLSL compilation does not add `-fspv-reflect`. Imported SPIR-V may contain
`SPV_GOOGLE_hlsl_functionality1`, `SPV_GOOGLE_user_type`,
`SPV_GOOGLE_decorate_string` or their promoted decorations. `UserSemantic`,
`UserTypeGOOGLE` and `CounterBuffer` supply optional evidence. They do not
replace the physical descriptor locations, types, offsets or execution modes.
`Binding.UserTypeOrigin` distinguishes a source declaration from a bytecode
annotation. For example, `texture2dmsarray:<uint4,4>` can supply both the
four-component width and the declared sample count. These values are read
only when the image shape and scalar category agree. A conflicting spelling
is preserved in `UserType` and leaves the supplemental fields unknown.
No annotations are stripped and no IDs or instructions are rewritten.
`ImportSpirv` returns every original module in request order, including
unselected entry code. The application must ensure its device accepts that
bytecode before creating a pipeline. Successful reflection alone cannot
establish device support.

A vertex-location mapping takes precedence over an embedded user semantic.
The fallback for an unmapped vertex input location `n` is `TEXCOORDn` with
`SemanticOrigin = Fallback`. Other missing semantics are left empty. A plain
array of `uint` with stride four does not distinguish a byte-address buffer
from a structured buffer. An unannotated storage buffer keeps its physical
storage kind. A second buffer at a nearby binding never establishes counter
ownership on its own.

## Reading a lane

A `metadata::Reader` borrows the blob from `IRadRayDxcResult`. Keep the result
or an immutable copy alive for the lifetime of the reader and its returned
views. `Open` checks the schema, directory, ranges, references, module
ownership and stage masks. `VerifyDigests` additionally checks the reflection
and bytecode digests. `Get` copies one record into host-endian fields.
Use `String`, `Bytes` and `Word` to resolve its variable-length fields.
Indices are zero-based across a lane. Native IDs are local to a module.

```cpp
namespace md = radray::shader::metadata;
md::Reader reader;
if (!reader.Open(lane.Metadata) || !reader.VerifyDigests())
  return false;

for (uint32_t i = 0; i < reader.Count<md::Use>(); ++i) {
  md::Use use;
  md::Entry entry;
  md::Module module;
  if (!reader.Get(i, use) || !reader.Get(use.EntryIndex, entry) ||
      !reader.Get(entry.ModuleIndex, module))
    return false;
  auto bytecode = reader.Bytecode(module);
  if (use.BindingIndex != md::Unknown) {
    md::Binding binding;
    if (!reader.Get(use.BindingIndex, binding))
      return false;
    auto name = reader.String(binding.Name);
    // Use the binding's physical coordinates for this target.
  }
}
```

Each `Use` points to exactly one binding, push block or specialization.
`Use.ParameterIndex` indexes the lane's `Parameters` table.
`Parameter.ParameterIndex` is the native D3D root parameter ordinal.
`Use.SamplerIndex` resolves a static or immutable sampler for that entry.
For a library with differing policies, use these per-entry links. An
aggregate binding placement or sampler index can be unknown. Enumerate
`Entries` separately to include resource-free functions.

`Unknown` is `0xffffffff` and `NotApplicable` is `0xfffffffe` for optional
numeric fields. Native enums, bit masks, sentinel values such as D3D's
append offset and raw words keep their native encodings. Zero can be a real
binding, location, offset, spec ID or attachment index. Strings use empty
views when unavailable. `Origin` distinguishes `Unknown`, `Explicit`,
`Automatic`, `Bytecode`, `Mapping`, `Fallback` and `Source` in that order.

### Tables and layout conventions

| Tables | How to interpret the fields |
| --- | --- |
| `Modules` | Profile, requested shader model when known, version, code slice and features. DXIL version and validator version use major in the high 16 bits. The native shader hash is separate from the SDK digests. SPIR-V exposes the header version, generator, memory model, addressing model, requested validation environment and source language/version when present. |
| `Entries` | Stage, exported and unmangled names, native execution model or RDAT function index, thread dimensions, waves, group shared bytes, payload and attribute bytes, root and feature flags. RDAT `AllowedStages` uses native DXIL shader-kind bits. |
| `Bindings` | `Group` and `Binding` are register space and number in DXIL, set and binding in SPIR-V. DXIL additionally needs `RegisterKind`. Use `HasDeclarationRegister` and the origin fields to distinguish authored coordinates from actual assignments. A library resource may still be unallocated. |
| `Uses`, `Aliases` | Entry-specific references and HLSL aliases of a physical combined image/sampler slot. A SPIR-V counter occupies its own slot when present. Follow `CounterIndex` and `OwnerIndex` only when known. A DXIL counter does not require a second descriptor. |
| `Types` | `ParentIndex` attaches a member to a structure. `TypeIndex` refers to a nested definition or pointee. Pointers can introduce cycles. Traverse with a visited set. `Member` is the physical member index. Multiple logical bitfields can share one member. |
| `Signatures` | Inputs, outputs, patch and primitive data, ray payloads, hit attributes, callable data, shader records, task payloads and workgroup variables. DXIL row, stream and interpolation are native values. SPIR-V location, component, dual-source index and storage class are native values. `BuiltIn` uses DXIL SemanticKind or SPIR-V BuiltIn according to target. |
| `RootConstants` | Active DXIL root constants and SPIR-V push blocks. Flag bit 0 indicates a push block without a matching root policy. A policy-only range remains in `Parameters`. |
| `Roots`, `Parameters`, `Samplers` | Ordered parameters and table ranges, visibility, register counts, offsets, flags and original D3D sampler settings alongside translated state. Standalone DXIL carries a serialized root container, library roots carry signature bytes. The SPIR-V lane publishes the decoded source policy. |
| `Specializations` | SPIR-V constant graph reachable from the selected entries, including ordinary constants needed by expressions, modes and ID decorations. `SpecId` identifies externally configurable values. `NativeId` and `Dependencies` refer to module IDs. `DefaultWords` preserves literal bits in little-endian word order. Expressions and composites retain opcode and operands without pretending they are scalar literals. |
| `Modes`, `Requirements`, `Decorations` | Native execution modes, module capabilities and extensions, and active decorations including member, string and ID variants. `IdOperands` distinguishes execution-mode IDs from literals. Decoration groups are expanded at their targets. |
| `Properties` | Named stage data such as `Domain`, `Partitioning`, `OutputTopology`, `StreamTopologies`, `NodeLaunch` or `DescriptorHeapAccess`. Normalized topology and tessellation values follow DXIL enums. `MaxTessFactor` holds float bits. `ExtendedInstruction` carries the set name and instruction number. Source-only properties have `Origin = Source`. |
| `Subobjects`, `Associations` | DXIL state object flags, local and global root references, shader and pipeline configurations, hit group type and exports. Relations include `AnyHit`, `ClosestHit`, `Intersection`, `Subobject`, `Export`, `FunctionDependency`, `Calls` and `ReachableFunction`. |
| `NodeRecords` | Entry, direction, record ordinal, native flags, target node, size, alignment, limits, sharing, sparse arrays, dispatch grid field and available type. A backend can omit individual fields. |

The public enums define binding kinds, scalar kinds and flag bits. `KnownAccess`
selects the access bits for which the reader has evidence. `Read` and `Write`
describe permitted access, while `NonUniform` records a use seen in the code.
Image dimensions and image-array state describe one descriptor. Descriptor
array dimensions are independent. `Count = 0` marks a variable count.
`Dimensions` holds outer-to-inner triples of extent kind, extent value and
byte stride. The value is a length for `Fixed`, zero for `Runtime`, a native
expression ID for `Specialization`, or unknown for `Unresolved`.

`Size` spans the bytes reached by a value, including holes between elements.
`AllocationSize` includes known trailing padding. Use `ElementStride` for
structured buffer addressing. For a 2 by 3 column-major HLSL float matrix
with stride 16 the span is 40 bytes and the allocation is 48 bytes. A
structure containing a float4 and a uint can have a 20-byte DXIL stride
and a 32-byte SPIR-V stride. Keep the two layouts independent. SPIR-V
identifying HLSL in `OpSource` is converted back to HLSL matrix shape and
orientation together. Without that evidence the native orientation is used.
`SourceScalarKind` and `SourceBitCount` can retain the source declaration
alongside a lowered field. A device attachment format, actual dynamic
sampler state and runtime view sample count require application data.

When present, `NativeComponentType` is the DXIL component type in the
native type, binding or signature. It retains distinctions such as normalized
and unnormalized values. `CBufferUsed` is only reported where the final DXIL
contains top-level constant-buffer variable usage. All members needed to
describe the layout of a live block retain their offsets, including padding
around unused members. `Precise` describes the DXIL field annotation.

`Type.PayloadAccess` uses one nibble per DXR stage, from least to most
significant in caller, closest-hit, miss and any-hit order. Values 0, 1, 2
and 3 mean no access, read, write and read/write. Check `PayloadAccessOrigin`
before consuming this value. Embedded DXIL annotations have priority.
SPIR-V from source can associate a payload with a declaration, while a
plain imported SPIR-V module may have no corresponding annotation.

Ordinary functions in a DXIL library have `Stage::Library`. Enumerate
`FunctionParameter` and `FunctionReturn` signatures for the lowered ABI.
`ParameterOrdinal` is the zero-based DXIL argument number, including the
hidden first argument of a struct return. It is `NotApplicable` for a
direct return. `ParameterQualifier` is DxilParamInputQual when available
(0 input, 1 output, 2 in/out). `Linkage` preserves the LLVM linkage value.
Use the mangled name for identity, particularly with overloaded functions.

An input or output listed in the final SPIR-V `OpEntryPoint` can still be
a linkage or payload requirement if its function never loads that value.
Descriptor usage follows references from the selected functions and their
callees. For work graphs, `NodeRecord.Index` and `SharedWith` are local
ordinals in the input or output list. `SharedWith` references another
output. `NativeId` is the SPIR-V node payload array type ID. If a module
lists multiple possible input records for a node, actual uses take
precedence. When no uses remain, `NodeInputCandidates` retains the type
IDs. Only a common layout is published, with an unknown native ID.
`DispatchGridType` uses the DXIL component enum on both targets. The byte
offset includes enclosing structure offsets. For SPIR-V payloads and
workgroup storage without explicit offsets or strides, the reader reports
a packed logical span. A driver can allocate additional padding.

### DXIL execution properties

For single-stage shaders, `SignatureVectors` gives the input vector count,
four output counts in stream order, and the patch or primitive vector count.
`ViewIDToOutput` and `ViewIDToPatchOrPrimitive` store a stream index, output
vector count and a packed mask with one bit per output component.
`InputToOutput`, `InputToPatch` and `PatchToOutput` start with stream, input
vector count and output vector count. A mask follows for each input component
in register order. Each mask occupies `ceil(outputVectors / 8)` words. The
low bit describes component x of the first vector. `ExpectedWaveLaneCount`
retains the two native bounds when present. Use the entry's `WaveMin`,
`WaveMax` and `WavePreferred` for the HLSL wave declaration. Library
`ShaderFlags` and `ExtendedShaderFlags` retain RDAT values.

Shader model 6.10 can publish linear algebra requirements through PSV or
RDAT. Each property is entry-specific and can appear more than once. Types
are native DXIL component types. Each trailing shape is a triple `M, N, K`
with zero for an unused dimension.

| Property | Values |
| --- | --- |
| `LinAlgMatrixConstruction` | Matrix type followed by shapes |
| `LinAlgThreadMatrixVectorMultiply` | Result, matrix and vector types, flags |
| `LinAlgWaveMatrixMultiply`, `LinAlgThreadGroupMatrixMultiply` | Accumulator, A and B types followed by shapes |
| `LinAlgOuterProduct` | Result and vector input types |
| `LinAlgAccumulateStore` | Accumulator type and flags |

### Vulkan HLSL attributes

These groups cover the 36 `vk::` spellings in this fork. Reflection follows
their observable effects in the selected interface. The SDK does not export
a syntax tree, dead declarations or an instruction trace.

| Attribute names | Where to read the effect |
| --- | --- |
| `binding`, `counter_binding`, `combinedImageSampler` | `Bindings`, `Aliases`, `Uses` |
| `input_attachment_index`, `image_format` | `Binding.InputAttachmentIndex`, `InputScalarKind`, `MultisampledInput`, `ImageFormat` |
| `push_constant`, `offset` | `RootConstants`, `Types`, `Decorations` |
| `location`, `index`, `builtin`, `ext_builtin_input`, `ext_builtin_output` | `Signatures` and native decorations |
| `constant_id` | `Specializations` and entry uses |
| `post_depth_coverage`, `early_and_late_tests`, `depth_unchanged` | Entry flags and native modes |
| `stencil_ref_unchanged_front`, `stencil_ref_greater_equal_front`, `stencil_ref_less_equal_front`, `stencil_ref_unchanged_back`, `stencil_ref_greater_equal_back`, `stencil_ref_less_equal_back` | Native front/back execution modes |
| `spvexecutionmode`, `ext_capability`, `ext_extension` | `Modes` and `Requirements` |
| `ext_decorate`, `ext_decorate_id`, `ext_decorate_string`, `ext_storage_class`, `aliased_pointer` | `Decorations`, storage classes, pointer types and access flags |
| `shader_record_nv`, `shader_record_ext` | Signature direction `ShaderRecord` with a type index |
| `ext_instruction`, `ext_literal`, `ext_reference`, `ext_type_def` | Resulting live types, interfaces, requirements and used extended instruction sets. Literal and reference annotations used to emit an instruction have no independent runtime record. |

## Binary format

All integers are unsigned little-endian unless a field specifies floating
point. Requests start with u32 magic and u16 version. Strings and byte
sequences have a u32 byte length and no terminator. Collections have a u32
item count. A name/value pair consists of two strings. Reserved bytes must
be zero. Use the builders to avoid depending on host structure padding.

- Source requests contain two strings for source name and source bytes,
  u8 target mask, u32 shader model, four u8 options for optimization,
  debug, all-resources-bound and warnings-as-errors, u32 Vulkan environment
  (0 for 1.2 or 1 for 1.3), u32 HLSL year, u8 mode, u8 native 16-bit
  enable, u8 stage (255 for all), one reserved byte and an entry string.
  Compilation adds a 16-byte expected contract hash here. Both forms then
  carry a collection of defines. Compilation ends with keyword assignments.
- Import requests contain a reserved u16, u32 Vulkan environment, module and
  mapping counts, then mappings of u32 location, u32 semantic index and name.
  Each module stores a u8 stage, entry string and bytecode sequence.
- A contract carries u8 kind, three reserved bytes, keyword groups (name and
  collection of values), entries (name, u8 stage and three reserved bytes)
  and a 16-byte hash. That hash covers the contract, independently of code.

### Lane header and sections

| Byte offset | Contents |
| --- | --- |
| 0 | u32 magic, u16 schema, u16 header size (128) |
| 8 | u32 total size, u32 target (0 DXIL, 1 SPIR-V) |
| 16 | u32 stage mask, u32 flags (bit 0 full reflection, bit 1 imported) |
| 24 | u32 section count (22), u32 directory offset (128) |
| 32 | u64 toolchain identity |
| 40 | 16-byte contract hash |
| 56 | 16-byte digest of concatenated bytecode |
| 72 | 16-byte base pipeline layout digest |
| 88 | 16-byte GPU artifact digest |
| 104 | 16-byte reflection digest |
| 120 | Eight reserved bytes |

The directory has one 16-byte record per `metadata::Section` in enum order.
Each contains u32 section ID, absolute byte offset, stride in bytes and
record count. The 19 record tables follow their explicit numeric IDs in
`include/dxc/RadRayMetadata.td`. Each record follows its ordered field list.
Each scalar or index occupies four bytes. F32 values use IEEE single
precision. A range is two u32 fields, offset and size, relative to its own
pool. The final three sections are `Words` (units of four bytes), `Bytes`
(strings and binary payloads) and `Bytecode` (concatenated module bytes).
The byte pools need not be naturally aligned.

The base layout digest covers the target's interface projection including
binding shapes, attachment indices, types, signatures, usage and root
policies. The GPU artifact also covers module code. The reflection digest
covers the header with its own digest zeroed, the directory and all sections
before bytecode. It includes the separate bytecode digest. These are cache
identifiers and integrity checks, with no cryptographic authenticity
guarantee. Verify the distributed archive separately with its SHA-256 file.
