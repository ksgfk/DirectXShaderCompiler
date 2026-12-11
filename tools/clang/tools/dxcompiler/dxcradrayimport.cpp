#include "dxcradraymetadata.h"

#include "source/opt/build_module.h"
#include "source/opt/ir_context.h"
#include "spirv-tools/libspirv.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace radray_dxc {
namespace {

using spvtools::opt::Instruction;
using spv::Decoration;
using spv::Op;
using spv::StorageClass;

uint32_t Word(const Instruction &i, uint32_t index) {
  return i.GetSingleWordInOperand(index);
}

class StageReflection {
public:
  StageReflection(spvtools::opt::IRContext &context, ShaderStage stage,
                  const VertexSemantics &semantics, MetadataFacts &facts)
      : ir(context), stage(stage), semantics(semantics), facts(facts) {}

  bool Collect(string &name, string &error) {
    for (auto &ext : ir.module()->extensions()) {
      if (ext.GetInOperand(0).AsString().compare(0, 11, "SPV_GOOGLE_") == 0) {
        error = "SPV_GOOGLE extensions are not accepted for import";
        return false;
      }
    }
    const auto model = stage == ShaderStage::Vertex ? spv::ExecutionModel::Vertex :
                       stage == ShaderStage::Pixel ? spv::ExecutionModel::Fragment :
                                                     spv::ExecutionModel::GLCompute;
    const Instruction *entry = nullptr;
    for (const auto &e : ir.module()->entry_points()) {
      if (Word(e, 0) != static_cast<uint32_t>(model) ||
          (!name.empty() && name != e.GetInOperand(2).AsString()))
        continue;
      if (entry) {
        error = "ambiguous SPIR-V stage entry point";
        return false;
      }
      entry = &e;
    }
    if (!entry) {
      error = "no matching SPIR-V stage entry point";
      return false;
    }
    name = entry->GetInOperand(2).AsString();
    std::unordered_set<uint32_t> funcs, used;
    ir.CollectCallTreeFromRoots(Word(*entry, 1), &funcs);
    for (uint32_t id : funcs)
      ir.GetFunction(id)->ForEachInst([&](Instruction *i) {
        i->ForEachInId([&](const uint32_t *operand) { used.insert(*operand); });
      });
    for (const auto &var : ir.module()->types_values()) {
      if (var.opcode() != Op::OpVariable || !used.count(var.result_id()))
        continue;
      if (!Variable(var)) {
        error = "cannot represent SPIR-V interface variable '" + Name(var.result_id()) +
                "' in schema 10";
        return false;
      }
    }
    return true;
  }

private:
  const Instruction &Def(uint32_t id) { return *ir.get_def_use_mgr()->GetDef(id); }

  string Name(uint32_t id) {
    for (auto &pair : ir.GetNames(id))
      if (pair.second->opcode() == Op::OpName)
        return pair.second->GetInOperand(1).AsString();
    return {};
  }

  bool Decorated(uint32_t id, Decoration d, uint32_t *value = nullptr,
                 uint32_t member = UINT32_MAX) {
    for (auto *inst : ir.get_decoration_mgr()->GetDecorationsFor(id, false)) {
      uint32_t slot = 1;
      if (inst->opcode() == Op::OpMemberDecorate) {
        if (Word(*inst, 1) != member)
          continue;
        slot = 2;
      } else if (member != UINT32_MAX || inst->opcode() != Op::OpDecorate) {
        continue;
      }
      if (Word(*inst, slot) == static_cast<uint32_t>(d)) {
        if (value)
          *value = Word(*inst, slot + 1);
        return true;
      }
    }
    return false;
  }

  uint32_t ArrayLength(const Instruction &type) {
    const auto &length = Def(Word(type, 1));
    return length.opcode() == Op::OpConstant && length.NumInOperands() == 1
               ? Word(length, 0) : 0;
  }

  uint32_t Scalar(const Instruction &type) {
    if (type.opcode() == Op::OpTypeBool)
      return kMetadataScalarBool;
    if (type.opcode() == Op::OpTypeFloat && Word(type, 0) == 32)
      return kMetadataScalarFloat;
    if (type.opcode() == Op::OpTypeInt && Word(type, 0) == 32)
      return Word(type, 1) ? kMetadataScalarSint : kMetadataScalarUint;
    return kMetadataScalarNone;
  }

  bool Field(const Instruction &structure, uint32_t index, const string &owner,
             MetadataTypeFact &f) {
    auto *memberName = ir.GetMemberName(structure.result_id(), index);
    f.Name = memberName ? memberName->GetInOperand(2).AsString() : std::to_string(index);
    if (!Decorated(structure.result_id(), Decoration::Offset, &f.Offset, index))
      return false;
    const Instruction *type = &Def(Word(structure, index));
    const bool array = type->opcode() == Op::OpTypeArray;
    if (array) {
      f.ElementCount = ArrayLength(*type);
      if (!f.ElementCount || !Decorated(type->result_id(), Decoration::ArrayStride, &f.Stride))
        return false;
      type = &Def(Word(*type, 0));
    }
    if (type->opcode() == Op::OpTypeStruct) {
      f.ElementKind = 4;
      f.TypeIndex = Struct(*type, owner + "." + f.Name);
      if (f.TypeIndex == kMetadataNoType)
        return false;
      f.UnderlyingType = facts.Types[f.TypeIndex].Name;
      f.ElementSize = facts.Types[f.TypeIndex].Size;
      f.RowCount = f.ColumnCount = 0;
    } else {
      if (type->opcode() == Op::OpTypeMatrix) {
        f.ElementKind = 3;
        f.ColumnCount = Word(*type, 1);
        const auto &column = Def(Word(*type, 0));
        f.RowCount = Word(column, 1);
        const bool row = Decorated(structure.result_id(), Decoration::RowMajor, nullptr, index);
        if (!Decorated(structure.result_id(), Decoration::MatrixStride, &f.MatrixStride, index))
          return false;
        if (row) f.Flags |= kMetadataTypeFlagRowMajor;
        const uint64_t span = uint64_t((row ? f.RowCount : f.ColumnCount) - 1) *
                                  f.MatrixStride + 4 * (row ? f.ColumnCount : f.RowCount);
        if (span > UINT32_MAX)
          return false;
        f.ElementSize = static_cast<uint32_t>(span);
        type = &Def(Word(column, 0));
      } else if (type->opcode() == Op::OpTypeVector) {
        f.ElementKind = 2;
        f.ColumnCount = Word(*type, 1);
        f.ElementSize = 4 * f.ColumnCount;
        type = &Def(Word(*type, 0));
      } else {
        f.ElementKind = 1;
        f.ElementSize = 4;
      }
      f.ScalarKind = Scalar(*type);
      if (!f.ScalarKind)
        return false;
    }
    if (array && f.Stride < f.ElementSize)
      return false;
    f.Kind = array ? 5 : f.ElementKind;
    const uint64_t span = uint64_t(f.ElementCount - 1) * f.Stride + f.ElementSize;
    if (!span || span + f.Offset > UINT32_MAX)
      return false;
    f.Size = static_cast<uint32_t>(span);
    return true;
  }

  uint32_t Struct(const Instruction &type, const string &fallback) {
    const auto known = structs.find(type.result_id());
    if (known != structs.end())
      return known->second;
    string name = Name(type.result_id());
    if (name.empty()) name = fallback;
    vector<MetadataTypeFact> fields;
    MetadataTypeFact root;
    root.Name = name;
    root.Kind = root.ElementKind = 4;
    root.RowCount = root.ColumnCount = 0;
    for (uint32_t index = 0; index < type.NumInOperands(); ++index) {
      MetadataTypeFact field;
      if (!Field(type, index, name, field))
        return kMetadataNoType;
      root.Size = std::max(root.Size, field.Offset + field.Size);
      fields.push_back(std::move(field));
    }
    root.ElementSize = root.Size;
    const uint32_t owner = static_cast<uint32_t>(facts.Types.size());
    facts.Types.push_back(std::move(root));
    for (auto &field : fields) {
      field.ParentIndex = owner;
      facts.Types.push_back(std::move(field));
    }
    structs.emplace(type.result_id(), owner);
    return owner;
  }

  bool Variable(const Instruction &var) {
    const auto storage = static_cast<StorageClass>(Word(var, 0));
    const auto id = var.result_id();
    const auto &pointer = Def(var.type_id());
    const Instruction *type = &Def(Word(pointer, 1));
    if (storage == StorageClass::Input && stage == ShaderStage::Vertex) {
      if (Decorated(id, Decoration::BuiltIn)) return true;
      uint32_t location;
      if (!Decorated(id, Decoration::Location, &location)) return false;
      uint32_t components = 1;
      if (type->opcode() == Op::OpTypeVector) {
        components = Word(*type, 1);
        type = &Def(Word(*type, 0));
      }
      auto scalar = Scalar(*type);
      if (!scalar || scalar == kMetadataScalarBool) return false;
      const auto mapping = semantics.find(location);
      facts.VertexInputs.push_back({mapping == semantics.end() ? "TEXCOORD" : mapping->second.first,
                                    mapping == semantics.end() ? location : mapping->second.second,
                                    location, scalar, components, 0});
      return true;
    }
    if (storage != StorageClass::Uniform && storage != StorageClass::StorageBuffer &&
        storage != StorageClass::UniformConstant && storage != StorageClass::PushConstant)
      return true;
    uint32_t count = 1;
    while (type->opcode() == Op::OpTypeArray) {
      const auto length = ArrayLength(*type);
      if (!length || count > UINT32_MAX / length) return false;
      count *= length;
      type = &Def(Word(*type, 0));
    }
    using Kind = MetadataBindingKind;
    Kind kind = Kind::Unknown;
    uint32_t typeIndex = kMetadataNoType;
    string name = Name(id);
    if (storage == StorageClass::PushConstant ||
        (storage == StorageClass::Uniform && Decorated(type->result_id(), Decoration::Block))) {
      if (type->opcode() != Op::OpTypeStruct) return false;
      string block = Name(type->result_id());
      if (!block.empty()) name = std::move(block);
      if (name.empty()) return false;
      typeIndex = Struct(*type, name);
      if (typeIndex == kMetadataNoType) return false;
      if (storage == StorageClass::PushConstant) {
        facts.RootConstants.push_back({name, 0, 0, 0, facts.Types[typeIndex].Size,
                                       MetadataStageBitFor(stage), 0, typeIndex});
        return true;
      }
      kind = Kind::CBuffer;
    } else if (storage == StorageClass::StorageBuffer ||
               (storage == StorageClass::Uniform && Decorated(type->result_id(), Decoration::BufferBlock))) {
      if (type->opcode() != Op::OpTypeStruct || !type->NumInOperands()) return false;
      bool readOnly = Decorated(id, Decoration::NonWritable) || Decorated(type->result_id(), Decoration::NonWritable);
      if (!readOnly) {
        readOnly = true;
        for (uint32_t i = 0; i < type->NumInOperands(); ++i)
          readOnly &= Decorated(type->result_id(), Decoration::NonWritable, nullptr, i);
      }
      const auto &payload = Def(Word(*type, 0));
      uint32_t stride;
      const bool raw = type->NumInOperands() == 1 && payload.opcode() == Op::OpTypeRuntimeArray &&
                       Decorated(payload.result_id(), Decoration::ArrayStride, &stride) && stride == 4 &&
                       Scalar(Def(Word(payload, 0))) == kMetadataScalarUint;
      kind = raw ? (readOnly ? Kind::RawBuffer : Kind::RWRawBuffer)
                 : (readOnly ? Kind::StructuredBuffer : Kind::RWStructuredBuffer);
    } else if (type->opcode() == Op::OpTypeImage &&
               Word(*type, 1) == static_cast<uint32_t>(spv::Dim::SubpassData)) {
      if (stage != ShaderStage::Pixel || count != 1) return false;
      kind = Kind::InputAttachment;
    } else if (type->opcode() == Op::OpTypeImage) {
      bool writable = Word(*type, 5) == 2;
      bool buffer = Word(*type, 1) == static_cast<uint32_t>(spv::Dim::Buffer);
      kind = buffer ? (writable ? Kind::RWTypedBuffer : Kind::TypedBuffer)
                    : (writable ? Kind::RWTexture : Kind::Texture);
    } else if (type->opcode() == Op::OpTypeSampler) {
      kind = Kind::Sampler;
    }
    uint32_t group, binding;
    if (name.empty() || kind == Kind::Unknown || !Decorated(id, Decoration::DescriptorSet, &group) ||
        !Decorated(id, Decoration::Binding, &binding)) return false;
    auto *fact = AddMetadataBinding(facts, name, group, binding, kind, count, stage);
    fact->TypeIndex = typeIndex;
    if (kind == Kind::InputAttachment) {
      if (!Decorated(id, Decoration::InputAttachmentIndex, &fact->InputAttachmentIndex)) return false;
      fact->InputScalarKind = Scalar(Def(Word(*type, 0)));
      fact->MultisampledInput = Word(*type, 4) != 0;
      if (!fact->InputScalarKind) return false;
    }
    if (kind == Kind::CBuffer) {
      auto size = facts.Types[typeIndex].Size;
      if (size > UINT32_MAX - 15u) return false;
      fact->BufferByteSize = (size + 15u) & ~15u;
    }
    return true;
  }

  spvtools::opt::IRContext &ir;
  ShaderStage stage;
  const VertexSemantics &semantics;
  MetadataFacts &facts;
  std::map<uint32_t, uint32_t> structs;
};
} // namespace

bool ImportSpirvStage(const vector<uint8_t> &bytes, ShaderStage stage,
                      string &entry, const VertexSemantics &semantics,
                      MetadataFacts &facts, string &error) {
  if (bytes.size() < 20 || bytes.size() % 4) {
    error = "invalid SPIR-V module size";
    return false;
  }
  vector<uint32_t> words(bytes.size() / 4);
  std::memcpy(words.data(), bytes.data(), bytes.size());
  constexpr auto env = SPV_ENV_VULKAN_1_2;
  const auto diagnostic = [&](spv_message_level_t, const char *,
                              const spv_position_t &pos, const char *message) {
    error = "SPIR-V at word " + std::to_string(pos.index) + ": " + message;
  };
  spvtools::SpirvTools validator(env);
  validator.SetMessageConsumer(diagnostic);
  if (!validator.Validate(words))
    return false;
  auto ir = spvtools::BuildModule(env, diagnostic, words.data(), words.size(), false);
  return ir && StageReflection(*ir, stage, semantics, facts).Collect(entry, error);
}
} // namespace radray_dxc
