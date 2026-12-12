// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Public, header-only reader for RadRay schema 12 (C++17).
#pragma once

#include "dxc/dxcapi_radrayext.h"
#include "dxc/radray_visitors.h"
#include <array>
#include <cstddef>
#include <cstring>
#include <string_view>
#include <type_traits>

namespace radray::shader::metadata {

inline constexpr uint32_t HeaderSize = 128;
inline constexpr uint32_t DirectoryStride = 16;

enum class Stage : uint8_t {
  Vertex,
  Pixel,
  Compute,
  Geometry,
  Hull,
  Domain,
  Mesh,
  Amplification,
  RayGeneration,
  Intersection,
  AnyHit,
  ClosestHit,
  Miss,
  Callable,
  Node,
  Library,
  Count,
  All = 0xff
};
inline constexpr const char *StageNames[] = {
    "vertex",        "pixel",        "compute", "geometry",
    "hull",          "domain",       "mesh",    "amplification",
    "raygeneration", "intersection", "anyhit",  "closesthit",
    "miss",          "callable",     "node",    "library"};
inline constexpr const char *Profiles[] = {
    "vs",  "ps",  "cs",  "gs",  "hs",  "ds",  "ms",  "as",
    "lib", "lib", "lib", "lib", "lib", "lib", "lib", "lib"};
constexpr uint32_t StageBit(Stage stage) {
  return stage < Stage::Count ? 1u << static_cast<uint8_t>(stage) : 0;
}

enum class BindingKind : uint32_t {
  Unknown,
  CBuffer,
  TypedBuffer,
  RWTypedBuffer,
  StructuredBuffer,
  RWStructuredBuffer,
  RawBuffer,
  RWRawBuffer,
  Texture,
  RWTexture,
  Sampler,
  InputAttachment,
  TextureBuffer,
  AccelerationStructure,
  FeedbackTexture,
  CombinedImageSampler,
  CounterBuffer,
  StorageBuffer,
  RWStorageBuffer
};
enum class Placement : uint32_t { Table, RootDescriptor, StaticSampler };
enum class RegisterClass : uint32_t { CBV, SRV, UAV, Sampler };
enum class Scalar : uint32_t { Unknown, Float, Sint, Uint, Bool };
enum class TypeKind : uint32_t {
  Unknown,
  Scalar,
  Vector,
  Matrix,
  Struct,
  Array,
  Pointer,
  Opaque
};
enum class Origin : uint32_t {
  Unknown,
  Explicit,
  Automatic,
  Bytecode,
  Mapping,
  Fallback,
  Source
};
enum class Direction : uint32_t {
  Input,
  Output,
  PatchInput,
  PatchOutput,
  PrimitiveOutput,
  RayPayload,
  IncomingRayPayload,
  HitAttribute,
  CallableData,
  IncomingCallableData,
  ShaderRecord,
  TaskPayload,
  Workgroup,
  Other,
  FunctionParameter,
  FunctionReturn
};
enum class ParameterKind : uint32_t {
  Table,
  RootDescriptor,
  RootConstants,
  StaticSampler
};
enum class Dimension : uint32_t {
  D1,
  D2,
  D3,
  Cube,
  Rect,
  Buffer,
  SubpassData,
  TileImage
};
enum class CounterKind : uint32_t { None, Counter, Append, Consume };
enum class ExtentKind : uint32_t { Fixed, Runtime, Specialization, Unresolved };
enum AccessFlags : uint32_t {
  Read = 1,
  Write = 2,
  GloballyCoherent = 4,
  ReorderCoherent = 8,
  RasterizerOrdered = 16,
  NonReadable = 32,
  NonWritable = 64,
  Coherent = 128,
  Volatile = 256,
  Restrict = 512,
  Aliased = 1024,
  NonUniform = 2048,
  Heap = 4096,
  AliasedPointer = 8192,
  RestrictPointer = 16384
};
enum TypeFlags : uint32_t {
  RowMajor = 1,
  MatrixOrientationUnknown = 2,
  BitField = 4
};
enum SignatureFlags : uint32_t {
  Flat = 1,
  NoPerspective = 2,
  Centroid = 4,
  Sample = 8,
  Patch = 16,
  PerPrimitive = 32,
  Invariant = 64,
  PerView = 128,
  PerTask = 256
};
enum EntryFlags : uint32_t {
  EarlyDepth = 1,
  SampleFrequency = 2,
  PostDepthCoverage = 4,
  DepthReplacing = 8,
  DepthGreater = 16,
  DepthLess = 32,
  DepthUnchanged = 64,
  EarlyAndLate = 128,
  ResourceHeap = 256,
  SamplerHeap = 512
};
enum HeaderFlags : uint32_t { FullReflection = 1, Imported = 2 };

struct Header {
  uint32_t TotalSize{}, Target{}, StageMask{}, Flags{};
  uint64_t ToolchainIdentity{};
  RadRayDxcHash128 Contract{}, BytecodeDigest{}, BasePipelineLayoutDigest{},
      GpuArtifact{}, ReflectionDigest{};
};

inline uint32_t ReadU32(const uint8_t *p) noexcept {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 |
         uint32_t(p[3]) << 24;
}

class Reader {
  struct TableInfo {
    uint32_t Offset, Stride, Count;
  };
  std::array<TableInfo, SectionCount> tables{};
  RadRayDxcBlobView blob{};
  Header header{};

  const TableInfo &table(Section id) const {
    return tables[static_cast<uint32_t>(id)];
  }

  bool contains(Section id, Range range) const {
    const uint32_t length = Count(id);
    return range.Offset <= length && range.Size <= length - range.Offset;
  }

  // Every record other than Module ends in a module index. Validate the
  // strides of *all* tables before following any cross-table references.
  bool sameModule(Section id, uint32_t index, uint32_t module) const {
    const auto &t = table(id);
    return index < t.Count &&
           ReadU32(blob.Data + t.Offset + (index + 1) * t.Stride - 4) == module;
  }

  template <typename T> bool validRow(const T &r) const {
    if constexpr (std::is_same_v<T, Use>) {
      if (unsigned(r.BindingIndex != Unknown) +
              unsigned(r.PushIndex != Unknown) +
              unsigned(r.SpecIndex != Unknown) !=
          1)
        return false;
      Entry entry;
      if (!Get(r.EntryIndex, entry))
        return false;
      if (r.ParameterIndex != Unknown) {
        Parameter param;
        if (!Get(r.ParameterIndex, param) || param.RootIndex != entry.RootIndex)
          return false;
      }
      const uint32_t bit = StageBit(static_cast<Stage>(entry.Stage));
      if (r.BindingIndex != Unknown) {
        Binding b;
        return Get(r.BindingIndex, b) && (b.StageMask & bit);
      }
      if (r.PushIndex != Unknown) {
        Push p;
        return Get(r.PushIndex, p) && (p.StageMask & bit);
      }
    }
    if constexpr (std::is_same_v<T, Binding> || std::is_same_v<T, Push>) {
      if (!r.StageMask || (r.StageMask & ~header.StageMask))
        return false;
    }
    if constexpr (std::is_same_v<T, Type> || std::is_same_v<T, Binding> ||
                  std::is_same_v<T, Signature>) {
      if (r.Dimensions.Size % 3)
        return false;
    }
    if constexpr (std::is_same_v<T, Entry>)
      return r.Stage < static_cast<uint32_t>(Stage::Count);
    return true;
  }

  bool open(RadRayDxcBlobView data) {
    constexpr uint32_t start = HeaderSize + DirectoryStride * SectionCount;
    if (!data.Data || data.Size < start)
      return false;
    const auto *p = data.Data;
    if (ReadU32(p) != kRadRayDxcShaderWireMagic ||
        ReadU32(p + 4) !=
            (HeaderSize << 16 | kRadRayDxcMetadataSchemaVersion) ||
        ReadU32(p + 8) != data.Size || ReadU32(p + 12) > 1 ||
        (ReadU32(p + 20) & ~(FullReflection | Imported)) ||
        ReadU32(p + 24) != SectionCount || ReadU32(p + 28) != HeaderSize ||
        ReadU32(p + 120) || ReadU32(p + 124))
      return false;
    header.TotalSize = data.Size;
    header.Target = ReadU32(p + 12);
    header.StageMask = ReadU32(p + 16);
    header.Flags = ReadU32(p + 20);
    header.ToolchainIdentity = ReadU32(p + 32) | uint64_t(ReadU32(p + 36))
                                                     << 32;
    std::memcpy(header.Contract.Bytes, p + 40, 16);
    std::memcpy(header.BytecodeDigest.Bytes, p + 56, 16);
    std::memcpy(header.BasePipelineLayoutDigest.Bytes, p + 72, 16);
    std::memcpy(header.GpuArtifact.Bytes, p + 88, 16);
    std::memcpy(header.ReflectionDigest.Bytes, p + 104, 16);
    uint64_t cursor = start;
    for (uint32_t i = 0; i < SectionCount; ++i) {
      const auto *d = p + HeaderSize + DirectoryStride * i;
      TableInfo &t = tables[i];
      t = {ReadU32(d + 4), ReadU32(d + 8), ReadU32(d + 12)};
      if (ReadU32(d) != i || t.Offset != cursor || !t.Stride ||
          uint64_t(t.Count) * t.Stride > data.Size - cursor)
        return false;
      cursor += uint64_t(t.Count) * t.Stride;
    }
    if (cursor != data.Size || table(Section::Words).Stride != 4 ||
        table(Section::Bytes).Stride != 1 ||
        table(Section::Bytecode).Stride != 1 || !Count(Section::Module) ||
        (!Count(Section::Entry) && header.Target != 0))
      return false;
    blob = data;
    bool valid = true;
    VisitTables([&](auto row) {
      using T = decltype(row);
      if constexpr (!std::is_same_v<T, Module>)
        static_assert(offsetof(T, ModuleIndex) + 4 == sizeof(T));
      valid &= table(row.Table).Stride == sizeof(T);
    });
    if (!valid)
      return false;
    VisitTables([&](auto row) {
      for (uint32_t n = 0; valid && n < Count(row.Table); ++n)
        valid = Get(n, row);
    });
    uint32_t end = 0;
    for (uint32_t i = 0; valid && i < Count(Section::Module); ++i) {
      Module m;
      if (!Get(i, m) || m.BytecodeOffset != end || !m.BytecodeSize ||
          !contains(Section::Bytecode, {end, m.BytecodeSize}) ||
          (!Count(Section::Entry) && String(m.Profile).substr(0, 4) != "lib_"))
        return false;
      end += m.BytecodeSize;
    }
    uint32_t mask = 0;
    for (uint32_t i = 0; valid && i < Count(Section::Entry); ++i) {
      Entry e;
      if (!Get(i, e) || e.Stage >= static_cast<uint32_t>(Stage::Count))
        return false;
      mask |= StageBit(static_cast<Stage>(e.Stage));
    }
    return valid && mask == header.StageMask && end == Count(Section::Bytecode);
  }

public:
  // A Reader borrows the result blob. Keep the IRadRayDxcResult alive.
  bool Open(RadRayDxcBlobView data) {
    Reader candidate;
    bool ok = candidate.open(data);
    *this = ok ? candidate : Reader{};
    return ok;
  }
  // Optional integrity check for a cached result, independent of structural
  // validation. These are non-cryptographic cache digests.
  bool VerifyDigests() const {
    if (!blob.Data)
      return false;
    const auto verify = [&](uint32_t begin, uint32_t end, uint64_t salt,
                            const RadRayDxcHash128 &expected) {
      uint64_t first = 1469598103934665603ull ^ salt;
      uint64_t second = 1099511628211ull + salt;
      for (uint32_t i = begin; i < end; ++i) {
        const uint8_t byte = i >= 104 && i < 120 ? 0 : blob.Data[i];
        first = (first ^ byte) * 1099511628211ull;
        second =
            (second ^ (byte + 0x9e3779b97f4a7c15ull)) * 14029467366897019727ull;
      }
      for (unsigned i = 0; i < 8; ++i)
        if (uint8_t(first >> (8 * i)) != expected.Bytes[i] ||
            uint8_t(second >> (8 * i)) != expected.Bytes[8 + i])
          return false;
      return true;
    };
    const uint32_t offset = table(Section::Bytecode).Offset;
    return verify(0, offset, 0x5245464cull, header.ReflectionDigest) &&
           verify(offset, blob.Size, 0x42495445ull, header.BytecodeDigest);
  }
  const Header &Info() const { return header; }
  uint32_t Count(Section id) const {
    return id < Section::Count ? table(id).Count : 0;
  }
  template <typename T> uint32_t Count() const { return Count(T::Table); }
  template <typename T> bool Get(uint32_t index, T &result) const {
    if (!blob.Data || index >= Count<T>() ||
        sizeof(T) != table(T::Table).Stride)
      return false;
    const TableInfo &t = table(T::Table);
    const uint8_t *p = blob.Data + t.Offset + index * t.Stride;
    bool valid = true;
    T row;
    uint32_t module = index;
    if constexpr (!std::is_same_v<T, Module>)
      module = ReadU32(p + t.Stride - 4);
    VisitFields(row, [&](FieldKind kind, const char *, auto &value) {
      using V = std::decay_t<decltype(value)>;
      uint32_t word = ReadU32(p);
      p += 4;
      if constexpr (std::is_same_v<V, Range>) {
        value = Range{word, ReadU32(p)};
        p += 4;
        valid &= contains(
            kind == FieldKind::Words ? Section::Words : Section::Bytes, value);
      } else if constexpr (std::is_same_v<V, float>) {
        static_assert(sizeof(float) == 4, "schema 12 needs 32-bit floats");
        std::memcpy(&value, &word, 4);
      } else {
        value = word;
        const auto ref = ReferencedTable(kind);
        if (ref == Section::Module) {
          valid &= word < Count(ref);
        } else if (ref != Section::Count) {
          if (word != Unknown)
            valid &= sameModule(ref, word, module);
          else if ((ref == Section::Entry && !std::is_same_v<T, Property>) ||
                   (std::is_same_v<T, Parameter> && ref == Section::Root) ||
                   std::is_same_v<T, Alias>)
            valid = false;
        }
      }
    });
    if (!valid || !validRow(row))
      return false;
    result = row;
    return true;
  }
  std::string_view String(Range r) const {
    if (!blob.Data || !contains(Section::Bytes, r))
      return {};
    return {reinterpret_cast<const char *>(
                blob.Data + table(Section::Bytes).Offset + r.Offset),
            r.Size};
  }
  RadRayDxcBlobView Bytes(Range r) const {
    if (!blob.Data || !contains(Section::Bytes, r))
      return {};
    return {blob.Data + table(Section::Bytes).Offset + r.Offset, r.Size};
  }
  bool Word(Range r, uint32_t i, uint32_t &word) const {
    if (!blob.Data || i >= r.Size || !contains(Section::Words, r))
      return false;
    word =
        ReadU32(blob.Data + table(Section::Words).Offset + 4 * (r.Offset + i));
    return true;
  }
  RadRayDxcBlobView Bytecode(const Module &m) const {
    if (!blob.Data ||
        !contains(Section::Bytecode, {m.BytecodeOffset, m.BytecodeSize}))
      return {};
    return {blob.Data + table(Section::Bytecode).Offset + m.BytecodeOffset,
            m.BytecodeSize};
  }
};
} // namespace radray::shader::metadata
