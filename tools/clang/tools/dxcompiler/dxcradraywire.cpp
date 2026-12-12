// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Schema 12 serialization and interface compatibility checks.
#include "dxcradraymetadata.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <set>
#include <tuple>

namespace radray_dxc {
namespace {

uint32_t Bits(float value) {
  uint32_t result;
  std::memcpy(&result, &value, sizeof(result));
  return result;
}

bool SamePayload(const MetadataFacts &a, uint32_t ai, const MetadataFacts &b,
                 uint32_t bi) {
  if (ai == Unknown || bi == Unknown)
    return true; // A policy-only root has no live payload to compare.
  vector<std::pair<uint32_t, uint32_t>> pending{{ai, bi}};
  std::set<std::pair<uint32_t, uint32_t>> visited;
  while (!pending.empty()) {
    auto pair = pending.back();
    pending.pop_back();
    if (!visited.insert(pair).second)
      continue;
    if (pair.first >= a.Types.size() || pair.second >= b.Types.size())
      return false;
    const auto &left = a.Types[pair.first], &right = b.Types[pair.second];
    auto shape = [](const MetadataTypeFact &t) {
      return std::tie(t.Kind, t.ElementCount, t.Offset, t.Size, t.Stride,
                      t.Flags, t.RowCount, t.ColumnCount, t.ElementKind,
                      t.ElementSize, t.MatrixStride, t.BitWidth, t.BitOffset,
                      t.BitCount, t.Dimensions);
    };
    // DXC lowers boolean buffer fields to u32 in SPIR-V. Only normalize
    // verified HLSL booleans with identical physical widths.
    const auto scalar = [](const MetadataTypeFact &t) {
      return t.SourceScalarKind == kMetadataScalarBool && t.BitWidth == 32 &&
                     t.ScalarKind == kMetadataScalarUint
                 ? kMetadataScalarBool
                 : t.ScalarKind;
    };
    if (scalar(left) != scalar(right) || shape(left) != shape(right))
      return false;
    if ((left.TypeIndex == Unknown) != (right.TypeIndex == Unknown))
      return false;
    if (left.TypeIndex != Unknown)
      pending.emplace_back(left.TypeIndex, right.TypeIndex);
    if (left.Kind != uint32_t(wire::TypeKind::Struct) ||
        left.ParentIndex != Unknown)
      continue;
    uint32_t x = 0, y = 0;
    for (;;) {
      while (x < a.Types.size() && a.Types[x].ParentIndex != pair.first)
        ++x;
      while (y < b.Types.size() && b.Types[y].ParentIndex != pair.second)
        ++y;
      if (x == a.Types.size() || y == b.Types.size()) {
        if (x != a.Types.size() || y != b.Types.size())
          return false;
        break;
      }
      if (a.Types[x].Name != b.Types[y].Name)
        return false;
      pending.emplace_back(x++, y++);
    }
  }
  return true;
}

// Hash interface fields in logical order, without section offsets, source
// annotations, debug names of native IDs or module bytecode. Physical binding
// shape, attachment indices, usage, signature details and layouts all matter.
void AppendInterface(vector<uint8_t> &bytes, MetadataFacts &facts) {
  const auto words = [&](std::initializer_list<uint32_t> values) {
    for (auto v : values)
      AppendU32(bytes, v);
  };
  const auto list = [&](const vector<uint32_t> &values) {
    AppendU32(bytes, static_cast<uint32_t>(values.size()));
    for (auto v : values)
      AppendU32(bytes, v);
  };
  AppendU32(bytes, static_cast<uint32_t>(facts.Entries.size()));
  for (const auto &e : facts.Entries) {
    AppendString(bytes, e.Name);
    words({e.Stage, e.RootIndex, e.Flags, e.ThreadsX, e.ThreadsY, e.ThreadsZ,
           e.PayloadBytes, e.AttributeBytes});
  }
  AppendU32(bytes, static_cast<uint32_t>(facts.Bindings.size()));
  for (const auto &b : facts.Bindings) {
    AppendString(bytes, b.Name);
    words({b.Group,
           b.Binding,
           b.RegisterClass,
           b.Type,
           b.Count,
           b.StageMask,
           b.Flags,
           b.Placement,
           b.SamplerIndex,
           b.TypeIndex,
           b.BufferByteSize,
           b.InputAttachmentIndex,
           b.InputScalarKind,
           b.MultisampledInput,
           b.Dimension,
           b.Arrayed,
           b.Multisampled,
           b.SampleCount,
           b.Depth,
           b.ImageFormat,
           b.Sampled,
           b.ScalarKind,
           b.NativeComponentType,
           b.BitWidth,
           b.Components,
           b.ElementStride,
           b.Comparison,
           b.Access,
           b.Counter,
           b.CounterIndex,
           b.OwnerIndex,
           b.FeedbackType});
    list(b.Dimensions);
  }
  // These records contain only interface data except for the original IDs.
  const auto records = [&](auto &rows) {
    AppendU32(bytes, static_cast<uint32_t>(rows.size()));
    for (auto &r : rows)
      wire::VisitFields(r, [&](wire::FieldKind, const char *name, auto &value) {
        using T = std::decay_t<decltype(value)>;
        if (std::strcmp(name, "NativeId") == 0 ||
            std::strcmp(name, "SemanticOrigin") == 0 ||
            std::strcmp(name, "PayloadAccessOrigin") == 0 ||
            std::strcmp(name, "CBufferUsed") == 0 ||
            std::strcmp(name, "Precise") == 0 ||
            std::strcmp(name, "NativeOperands") == 0 ||
            std::strcmp(name, "SourceScalarKind") == 0 ||
            std::strcmp(name, "SourceBitCount") == 0)
          return;
        if constexpr (std::is_same_v<T, string>)
          AppendString(bytes, value);
        else if constexpr (std::is_same_v<T, vector<uint32_t>>)
          list(value);
        else if constexpr (std::is_same_v<T, vector<uint8_t>>) {
          AppendU32(bytes, static_cast<uint32_t>(value.size()));
          AppendBytes(bytes, value);
        } else if constexpr (std::is_same_v<T, float>)
          AppendU32(bytes, Bits(value));
        else
          AppendU32(bytes, value);
      });
  };
  records(facts.Types);
  records(facts.RootConstants);
  records(facts.Signatures);
  records(facts.Uses);
  records(facts.Roots);
  records(facts.Parameters);
  records(facts.Samplers);
  records(facts.NodeRecords);
  records(facts.Subobjects);
  records(facts.Associations);
  AppendU32(bytes, static_cast<uint32_t>(facts.Specializations.size()));
  for (const auto &s : facts.Specializations)
    words({s.SpecId, s.ScalarKind, s.BitWidth, s.Opcode});
}

struct SectionData {
  uint32_t Stride = 0;
  uint32_t Base = 0;
  vector<uint8_t> Bytes;
};

class Encoder {
  using Section = wire::Section;
  std::array<SectionData, wire::SectionCount> data;
  std::map<string, uint32_t> strings;
  bool valid = true;
  SectionData &table(Section section) {
    return data[static_cast<uint32_t>(section)];
  }

  static uint32_t size(const vector<uint8_t> &bytes) {
    return static_cast<uint32_t>(bytes.size());
  }

  void field(vector<uint8_t> &out, wire::FieldKind kind, uint32_t value) {
    const auto ref = wire::ReferencedTable(kind);
    if (ref != Section::Count && value != Unknown) {
      const uint32_t base = table(ref).Base;
      if (value >= Unknown - base)
        valid = false;
      value += base;
    }
    AppendU32(out, value);
  }
  void field(vector<uint8_t> &out, wire::FieldKind, float value) {
    AppendU32(out, Bits(value));
  }
  void field(vector<uint8_t> &out, wire::FieldKind, const string &text) {
    auto &pool = table(Section::Bytes).Bytes;
    auto it = strings.emplace(text, size(pool));
    if (it.second)
      pool.insert(pool.end(), text.begin(), text.end());
    AppendU32(out, it.first->second);
    AppendU32(out, static_cast<uint32_t>(text.size()));
  }
  void field(vector<uint8_t> &out, wire::FieldKind, const vector<uint32_t> &v) {
    auto &pool = table(Section::Words).Bytes;
    AppendU32(out, size(pool) / 4);
    AppendU32(out, static_cast<uint32_t>(v.size()));
    for (uint32_t word : v)
      AppendU32(pool, word);
  }
  void field(vector<uint8_t> &out, wire::FieldKind, const vector<uint8_t> &v) {
    auto &pool = table(Section::Bytes).Bytes;
    AppendU32(out, size(pool));
    AppendU32(out, size(v));
    AppendBytes(pool, v);
  }

  template <typename T> void append(vector<T> &rows) {
    auto &out = table(T::Table).Bytes;
    for (auto &row : rows)
      wire::VisitFields(row, [&](wire::FieldKind kind, const char *,
                                 auto &value) { field(out, kind, value); });
  }

public:
  Encoder() {
    wire::VisitTables([&](auto row) { table(row.Table).Stride = sizeof(row); });
    table(Section::Words).Stride = 4;
    table(Section::Bytes).Stride = table(Section::Bytecode).Stride = 1;
  }

  bool encode(const Hash128 &contract, uint32_t target, uint32_t flags,
              vector<StageOutput> &modules, vector<uint8_t> &out) {
    uint32_t mask = 0;
    vector<uint8_t> layout;
    AppendString(layout, "RadRay.GPU.Interface");
    AppendU32(layout, 2);
    AppendU32(layout, static_cast<uint32_t>(modules.size()));
    auto &code = table(Section::Bytecode).Bytes;
    for (auto &module : modules) {
      auto &facts = module.Facts;
      if (module.Bytecode.empty() ||
          module.Bytecode.size() > UINT32_MAX - code.size() ||
          facts.Modules.size() != 1)
        return false;
      facts.Module().BytecodeOffset = size(code);
      facts.Module().BytecodeSize = size(module.Bytecode);
      AppendBytes(code, module.Bytecode);
      for (const auto &e : facts.Entries) {
        if (e.Stage >= static_cast<uint32_t>(ShaderStage::Count))
          return false;
        mask |= wire::StageBit(static_cast<ShaderStage>(e.Stage));
      }
      AppendInterface(layout, facts);
      for (auto &t : data) {
        if (t.Bytes.size() > UINT32_MAX)
          return false;
        t.Base = size(t.Bytes) / t.Stride;
      }
      facts.VisitTables([&](auto &rows) { append(rows); });
    }

    constexpr uint32_t start =
        wire::HeaderSize + wire::DirectoryStride * wire::SectionCount;
    uint64_t total = start;
    for (const auto &section : data) {
      total += section.Bytes.size();
      if (!valid || total > UINT32_MAX || section.Bytes.size() % section.Stride)
        return false;
    }
    out.clear();
    out.reserve(static_cast<size_t>(total));
    for (uint32_t word :
         {radray::shader::kRadRayDxcShaderWireMagic,
          wire::HeaderSize << 16 |
              radray::shader::kRadRayDxcMetadataSchemaVersion,
          static_cast<uint32_t>(total), target, mask, flags, wire::SectionCount,
          wire::HeaderSize, uint32_t(kMetadataToolchainIdentity),
          uint32_t(kMetadataToolchainIdentity >> 32)})
      AppendU32(out, word);
    const auto hash = [&](const Hash128 &value) {
      out.insert(out.end(), value.Bytes, value.Bytes + 16);
    };
    hash(contract);
    hash(Digest(code, 0x42495445ull));
    hash(Digest(layout, 0x4c41594f5554ull + target));
    AppendBytes(layout, code);
    hash(Digest(layout, 0x475055ull + target));
    out.resize(wire::HeaderSize, 0);
    uint32_t offset = start;
    for (uint32_t id = 0; id < data.size(); ++id) {
      auto &section = data[id];
      AppendU32(out, id);
      AppendU32(out, offset);
      AppendU32(out, section.Stride);
      AppendU32(out, size(section.Bytes) / section.Stride);
      offset += size(section.Bytes);
    }
    for (const auto &section : data)
      if (&section.Bytes != &code)
        AppendBytes(out, section.Bytes);
    // Cover the complete header with the reflection digest field zeroed,
    // directory and all reflection data. Bytecode is bound via its digest.
    auto reflection = Digest(out, 0x5245464cull);
    std::memcpy(out.data() + 104, reflection.Bytes, 16);
    AppendBytes(out, code);
    wire::Reader reader;
    return out.size() == total && reader.Open({out.data(), size(out)});
  }
};
} // namespace

bool CheckLayouts(const vector<StageOutput> &left,
                  const vector<StageOutput> &right, bool crossTarget, bool full,
                  vector<Diagnostic> &diagnostics) {
  const auto before = diagnostics.size();
  std::set<std::pair<uint32_t, string>> reported;
  const auto report = [&](uint32_t code, string message) {
    if (reported.emplace(code, message).second)
      diagnostics.push_back({code, std::move(message)});
  };
  for (size_t i = 0; i < left.size(); ++i) {
    const auto &a = left[i].Facts;
    for (size_t j = crossTarget ? 0 : i + 1; j < right.size(); ++j) {
      const auto &b = right[j].Facts;
      if (!crossTarget && a.HasRootSignature && b.HasRootSignature &&
          !(a.RootSignatureHash == b.RootSignatureHash))
        report(2105,
               "stages disagree on the [RootSignature] policy they declare");
      const auto compare = [&](uint32_t x, uint32_t y, const string &name) {
        if (!SamePayload(a, x, b, y))
          report(crossTarget ? 2108 : 2107,
                 (crossTarget
                      ? "DXIL and SPIR-V disagree on type metadata for '"
                      : "frontend stages disagree on type metadata for '") +
                     name + "'");
      };
      for (const auto &x : a.Bindings)
        for (const auto &y : b.Bindings) {
          if (x.Name.empty() || x.Name != y.Name)
            continue;
          if (!crossTarget &&
              std::tie(x.Group, x.Binding, x.RegisterClass, x.Type, x.Count,
                       x.Placement, x.SamplerIndex, x.InputAttachmentIndex,
                       x.InputScalarKind, x.MultisampledInput, x.BufferByteSize,
                       x.DeclarationRegisterSpace,
                       x.DeclarationRegisterNumber) !=
                  std::tie(y.Group, y.Binding, y.RegisterClass, y.Type, y.Count,
                           y.Placement, y.SamplerIndex, y.InputAttachmentIndex,
                           y.InputScalarKind, y.MultisampledInput,
                           y.BufferByteSize, y.DeclarationRegisterSpace,
                           y.DeclarationRegisterNumber))
            report(2109, "frontend stages disagree on a resource binding '" +
                             x.Name + "'");
          if (!crossTarget || full ||
              x.Type == uint32_t(MetadataBindingKind::CBuffer))
            compare(x.TypeIndex, y.TypeIndex, x.Name);
          if (full && x.ElementStride != y.ElementStride &&
              x.ElementStride < NotApplicable &&
              y.ElementStride < NotApplicable)
            report(2108, "element strides differ for '" + x.Name + "' (" +
                             std::to_string(x.ElementStride) + " and " +
                             std::to_string(y.ElementStride) + ")");
        }
      for (const auto &x : a.RootConstants) {
        for (const auto &y : b.RootConstants) {
          if (x.Name == y.Name) {
            compare(x.TypeIndex, y.TypeIndex, x.Name);
            if (!crossTarget &&
                (x.Size != y.Size || x.Offset != y.Offset ||
                 x.Flags != y.Flags || x.Register != y.Register ||
                 x.RegisterSpace != y.RegisterSpace))
              report(2124, "frontend stages disagree on a push constant block");
          } else if (!crossTarget && !a.HasRootSignature && !b.HasRootSignature)
            report(2103,
                   "SPIR-V source contains multiple push constant blocks");
        }
      }
      if (crossTarget)
        for (const auto &x : a.Bindings)
          for (const auto &y : b.RootConstants)
            if (x.Name == y.Name)
              compare(x.TypeIndex, y.TypeIndex, x.Name);
    }
  }
  return full || diagnostics.size() == before;
}

bool BuildMetadata(const Hash128 &contract, uint32_t target, uint32_t flags,
                   vector<StageOutput> &modules,
                   vector<Diagnostic> &diagnostics, vector<uint8_t> &metadata) {
  if (!(flags & wire::Imported) &&
      !CheckLayouts(modules, modules, false,
                    (flags & wire::FullReflection) != 0, diagnostics))
    return false;
  if (Encoder().encode(contract, target, flags, modules, metadata))
    return true;
  diagnostics.push_back(
      {2125, "invalid metadata reference or overflowing schema 12 range"});
  return false;
}

} // namespace radray_dxc
