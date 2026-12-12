// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Reflection of validated, final SPIR-V. Both HLSL compilation and ImportSpirv
// enter here. No instrumentation, stripping or rewriting of the module.
#include "dxcradraymetadata.h"
#include "dxc/DXIL/DxilConstants.h"
#include "llvm/ADT/StringRef.h"
#include "source/opt/build_module.h"
#include "source/opt/ir_context.h"
#include "spirv-tools/libspirv.hpp"

#include <algorithm>
#include <cstring>
#include <set>
#include <tuple>
#include <unordered_set>

namespace radray_dxc {
namespace {
using spv::Decoration;
using spv::ExecutionMode;
using spv::ExecutionModel;
using spv::Op;
using spv::StorageClass;
using spvtools::opt::Instruction;
using Kind = MetadataBindingKind;
using Direction = wire::Direction;
using IdSet = std::unordered_set<uint32_t>;

uint32_t Word(const Instruction &i, uint32_t index) {
  return i.GetSingleWordInOperand(index);
}

vector<uint32_t> Operands(const Instruction &i, uint32_t index) {
  vector<uint32_t> words;
  for (; index < i.NumInOperands(); ++index) {
    const auto &op = i.GetInOperand(index);
    words.insert(words.end(), op.words.begin(), op.words.end());
  }
  return words;
}

uint32_t Size(uint64_t value) {
  return value < NotApplicable ? uint32_t(value) : Unknown;
}
uint32_t Add(uint32_t a, uint32_t b) { return Size(uint64_t(a) + b); }

ShaderStage Stage(ExecutionModel model) {
  switch (model) {
  case ExecutionModel::Vertex:
    return ShaderStage::Vertex;
  case ExecutionModel::Fragment:
    return ShaderStage::Pixel;
  case ExecutionModel::GLCompute:
    return ShaderStage::Compute;
  case ExecutionModel::Geometry:
    return ShaderStage::Geometry;
  case ExecutionModel::TessellationControl:
    return ShaderStage::Hull;
  case ExecutionModel::TessellationEvaluation:
    return ShaderStage::Domain;
  case ExecutionModel::MeshEXT:
  case ExecutionModel::MeshNV:
    return ShaderStage::Mesh;
  case ExecutionModel::TaskEXT:
  case ExecutionModel::TaskNV:
    return ShaderStage::Amplification;
  case ExecutionModel::RayGenerationKHR:
    return ShaderStage::RayGeneration;
  case ExecutionModel::IntersectionKHR:
    return ShaderStage::Intersection;
  case ExecutionModel::AnyHitKHR:
    return ShaderStage::AnyHit;
  case ExecutionModel::ClosestHitKHR:
    return ShaderStage::ClosestHit;
  case ExecutionModel::MissKHR:
    return ShaderStage::Miss;
  case ExecutionModel::CallableKHR:
    return ShaderStage::Callable;
  default:
    return ShaderStage::All;
  }
}

void Semantic(const string &value, MetadataSignatureFact &sig) {
  if (value.empty())
    return;
  size_t end = value.find_last_not_of("0123456789") + 1;
  if (end == 0)
    end = value.size();
  sig.Semantic = value.substr(0, end);
  uint32_t index = 0;
  for (; end < value.size() && index != Unknown; ++end)
    index = Size(uint64_t(index) * 10 + (value[end] - '0'));
  sig.SemanticIndex = index;
  sig.SemanticOrigin = uint32_t(wire::Origin::Bytecode);
}

bool IsArray(const Instruction &type) {
  return type.opcode() == Op::OpTypeArray ||
         type.opcode() == Op::OpTypeRuntimeArray;
}

bool IsSpec(Op op) {
  return op == Op::OpSpecConstant || op == Op::OpSpecConstantTrue ||
         op == Op::OpSpecConstantFalse || op == Op::OpSpecConstantComposite ||
         op == Op::OpSpecConstantOp || op == Op::OpSpecConstantStringAMDX;
}

// EmitVisitor spells DXC user types as "texture2dms:<uint4,4>" or
// "texture2dms:<vector<unsigned int,4>,4>". A user type is optional.
// Only supplement facts absent from OpTypeImage when the shape and scalar
// category agree. Opaque typedefs and unfamiliar spellings remain raw text.
void ImageHints(MetadataBindingFact &b) {
  if (b.UserType.empty())
    return;
  llvm::StringRef text(b.UserType);
  const auto split = text.split(":<");
  auto name = split.first;
  auto args = split.second;
  if (args.empty() || !args.endswith(">"))
    return;
  args = args.drop_back().trim();
  string expected;
  switch (wire::Dimension(b.Dimension)) {
  case wire::Dimension::D1:
    expected = "texture1d";
    break;
  case wire::Dimension::D2:
    expected = "texture2d";
    break;
  case wire::Dimension::D3:
    expected = "texture3d";
    break;
  case wire::Dimension::Cube:
    expected = "texturecube";
    break;
  case wire::Dimension::Buffer:
    expected = "buffer";
    break;
  case wire::Dimension::SubpassData:
    expected = "subpassinput";
    break;
  default:
    return;
  }
  if (b.Multisampled)
    expected += "ms";
  if (b.Arrayed)
    expected += "array";
  if (b.Sampled == 2 && b.Dimension != uint32_t(wire::Dimension::SubpassData)) {
    if (name == "rasterizerordered" + expected) {
      b.Access |= wire::RasterizerOrdered;
      b.KnownAccess |= wire::RasterizerOrdered;
    } else if (name != "rw" + expected)
      return;
  } else if (name != expected && name != "sampled" + expected)
    return;

  uint32_t samples = Unknown;
  if (b.Multisampled) {
    const auto elements = args.rsplit(',');
    if (!elements.second.empty() &&
        elements.second.find('>') == llvm::StringRef::npos) {
      if (elements.second.trim().getAsInteger(10, samples))
        return;
      args = elements.first.trim();
    }
  }
  uint32_t components = 1;
  if (args.startswith("vector<") && args.endswith(">")) {
    const auto element = args.drop_front(7).drop_back().split(',');
    if (element.second.trim().getAsInteger(10, components) || !components ||
        components > 4)
      return;
    args = element.first.trim();
  } else if (!args.empty() && args.back() >= '1' && args.back() <= '4') {
    components = args.back() - '0';
    args = args.drop_back();
  }
  uint32_t scalar = kMetadataScalarNone;
  if (args == "float" || args == "double" || args == "half" ||
      args == "float16_t" || args == "float32_t" || args == "float64_t" ||
      args == "min16float" || args == "min10float")
    scalar = kMetadataScalarFloat;
  else if (args == "uint" || args == "unsigned int" || args == "uint16_t" ||
           args == "uint32_t" || args == "uint64_t" || args == "min16uint")
    scalar = kMetadataScalarUint;
  else if (args == "int" || args == "int16_t" || args == "int32_t" ||
           args == "int64_t" || args == "min16int" || args == "min12int")
    scalar = kMetadataScalarSint;
  if (!scalar || scalar != b.ScalarKind)
    return;
  b.Components = components;
  if (b.SampleCount == Unknown && samples && samples < NotApplicable)
    b.SampleCount = samples;
}

class ModuleReflection {
  spvtools::opt::IRContext &ir;
  const VertexSemantics &semantics;
  const SpirvBitFields &bitFields;
  MetadataFacts &facts;
  std::map<uint32_t, vector<MetadataDecorationFact>> decorations;
  // A single scalar or element type can appear under different strides
  // and matrix decorations. Packed payloads also use a distinct layout.
  using TypeKey = std::tuple<uint32_t, bool, uint32_t, uint32_t, uint32_t>;
  std::map<TypeKey, uint32_t> typeIndices;
  std::map<uint32_t, uint32_t> bindings;
  std::map<uint32_t, std::set<uint32_t>> users;
  IdSet active, nonUniform, comparison, ordinary, constantDependencies;
  IdSet ambiguousNodeInputs;
  bool hlsl = false;

  const Instruction &Def(uint32_t id) const {
    return *ir.get_def_use_mgr()->GetDef(id);
  }
  string Name(uint32_t id) const {
    for (const auto &pair : ir.GetNames(id))
      if (pair.second->opcode() == Op::OpName)
        return pair.second->GetInOperand(1).AsString();
    return {};
  }

  // Include string and ID decorations, including their promoted core forms.
  // Expand decoration groups for querying without modifying the input.
  void ReadDecorations() {
    for (const auto &i : ir.module()->annotations()) {
      const auto op = i.opcode();
      const bool member = op == Op::OpMemberDecorate ||
                          op == Op::OpMemberDecorateString ||
                          op == Op::OpMemberDecorateIdEXT;
      if (!member && op != Op::OpDecorate && op != Op::OpDecorateString &&
          op != Op::OpDecorateId)
        continue;
      MetadataDecorationFact d;
      d.NativeId = Word(i, 0);
      d.Opcode = uint32_t(op);
      if (member)
        d.Member = Word(i, 1);
      const uint32_t slot = member ? 2 : 1;
      d.Decoration = Word(i, slot);
      d.Operands = Operands(i, slot + 1);
      for (uint32_t k = slot + 1; k < i.NumInOperands(); ++k)
        if (i.GetInOperand(k).type == SPV_OPERAND_TYPE_LITERAL_STRING)
          d.Text = i.GetInOperand(k).AsString();
      decorations[d.NativeId].push_back(std::move(d));
    }
    for (const auto &i : ir.module()->annotations()) {
      const bool member = i.opcode() == Op::OpGroupMemberDecorate;
      if (!member && i.opcode() != Op::OpGroupDecorate)
        continue;
      const auto group = decorations[Word(i, 0)];
      for (uint32_t k = 1; k < i.NumInOperands(); k += member ? 2 : 1)
        for (auto d : group) {
          d.NativeId = Word(i, k);
          if (member)
            d.Member = Word(i, k + 1);
          decorations[d.NativeId].push_back(std::move(d));
        }
    }
  }

  const MetadataDecorationFact *Find(uint32_t id, Decoration kind,
                                     uint32_t member = NotApplicable) const {
    auto found = decorations.find(id);
    if (found != decorations.end())
      for (const auto &d : found->second)
        if (d.Decoration == uint32_t(kind) && d.Member == member)
          return &d;
    return nullptr;
  }
  uint32_t Value(uint32_t id, Decoration kind, uint32_t member = NotApplicable,
                 uint32_t fallback = Unknown) const {
    auto *d = Find(id, kind, member);
    return d && !d->Operands.empty() ? d->Operands.front() : fallback;
  }
  string Text(uint32_t id, Decoration kind,
              uint32_t member = NotApplicable) const {
    auto *d = Find(id, kind, member);
    return d ? d->Text : string{};
  }

  uint32_t Scalar(const Instruction &type, uint32_t &width) const {
    if (type.opcode() == Op::OpTypeBool) {
      width = 1;
      return kMetadataScalarBool;
    }
    if (type.opcode() == Op::OpTypeFloat) {
      width = Word(type, 0);
      return kMetadataScalarFloat;
    }
    if (type.opcode() == Op::OpTypeInt) {
      width = Word(type, 0);
      return Word(type, 1) ? kMetadataScalarSint : kMetadataScalarUint;
    }
    width = Unknown;
    return kMetadataScalarNone;
  }

  uint32_t Literal(uint32_t id) const {
    const auto &i = Def(id);
    if ((i.opcode() == Op::OpConstant || i.opcode() == Op::OpSpecConstant) &&
        i.GetInOperand(0).words.size() == 1)
      return Word(i, 0);
    if (i.opcode() == Op::OpConstantTrue ||
        i.opcode() == Op::OpSpecConstantTrue)
      return 1;
    if (i.opcode() == Op::OpConstantFalse ||
        i.opcode() == Op::OpSpecConstantFalse)
      return 0;
    return Unknown;
  }

  // Triples in declaration order: extent kind, length (or expression ID),
  // byte stride. Runtime and specialization dimensions never become count 1.
  const Instruction &Dimensions(const Instruction &input,
                                vector<uint32_t> &dims, uint32_t &count) const {
    const Instruction *type = &input;
    count = 1;
    while (IsArray(*type)) {
      auto kind = wire::ExtentKind::Runtime;
      uint32_t value = 0;
      if (type->opcode() == Op::OpTypeArray) {
        const uint32_t id = Word(*type, 1);
        if (IsSpec(Def(id).opcode())) {
          kind = wire::ExtentKind::Specialization;
          value = id;
        } else {
          value = Literal(id);
          kind = value == Unknown ? wire::ExtentKind::Unresolved
                                  : wire::ExtentKind::Fixed;
        }
      }
      dims.insert(dims.end(),
                  {uint32_t(kind), value,
                   Value(type->result_id(), Decoration::ArrayStride)});
      if (kind == wire::ExtentKind::Fixed)
        count = Size(uint64_t(count) * value);
      else
        count = 0;
      type = &Def(Word(*type, 0));
    }
    return *type;
  }

  static string TypeName(string name) {
    // DXC wraps buffer block type names. Preserve named nested structures.
    for (const char *prefix : {"type.ConstantBuffer.", "type.TextureBuffer.",
                               "type.PushConstant.", "type.", "struct."})
      if (name.compare(0, std::strlen(prefix), prefix) == 0)
        return name.substr(std::strlen(prefix));
    return name;
  }

  MetadataTypeFact Describe(const Instruction &input, uint32_t owner,
                            uint32_t member, bool packed, unsigned depth) {
    MetadataTypeFact t;
    t.NativeId = input.result_id();
    t.Member = member;
    t.Access = Access(owner, member) | Access(input.result_id());
    t.Alignment = Value(owner, Decoration::Alignment, member);
    const auto &element = Dimensions(input, t.Dimensions, t.ElementCount);
    const auto op = element.opcode();
    t.NativeOpcode = uint32_t(op);
    if (op == Op::OpTypeStruct) {
      t.ElementKind = uint32_t(wire::TypeKind::Struct);
      t.RowCount = t.ColumnCount = 0;
      t.TypeIndex = Type(element, packed, depth + 1);
      t.ElementSize = Unknown;
      if (t.TypeIndex != Unknown) {
        const auto &child = facts.Types[t.TypeIndex];
        t.UnderlyingType = child.Name;
        t.ElementSize = child.Size;
      }
    } else if (op == Op::OpTypePointer || op == Op::OpTypeUntypedPointerKHR) {
      t.ElementKind = uint32_t(wire::TypeKind::Pointer);
      t.StorageClass = Word(element, 0);
      t.ElementSize =
          t.StorageClass == uint32_t(StorageClass::PhysicalStorageBuffer)
              ? 8
              : Unknown;
      t.BitWidth = t.ElementSize == 8 ? 64 : Unknown;
      if (op == Op::OpTypePointer)
        t.TypeIndex = Type(Def(Word(element, 1)), false, depth + 1);
    } else {
      const bool matrix = op == Op::OpTypeMatrix;
      const auto &column = matrix ? Def(Word(element, 0)) : element;
      const bool vec = column.opcode() == Op::OpTypeVector;
      const auto &scalar = vec ? Def(Word(column, 0)) : column;
      t.ColumnCount = vec ? Word(column, 1) : 1;
      t.ScalarKind = Scalar(scalar, t.BitWidth);
      t.ElementKind = uint32_t(matrix         ? wire::TypeKind::Matrix
                               : vec          ? wire::TypeKind::Vector
                               : t.ScalarKind ? wire::TypeKind::Scalar
                                              : wire::TypeKind::Opaque);
      if (t.ElementKind == uint32_t(wire::TypeKind::Opaque))
        t.NativeOperands = Operands(element, 0);
      const uint32_t bytes =
          t.BitWidth == Unknown ? Unknown : (t.BitWidth + 7) / 8;
      t.ElementSize = Size(uint64_t(bytes) * t.ColumnCount);
      if (matrix) {
        const bool row = Find(owner, Decoration::RowMajor, member) != nullptr;
        const bool col = Find(owner, Decoration::ColMajor, member) != nullptr;
        const uint32_t rows = Word(column, 1), columns = Word(element, 1);
        t.MatrixStride = Value(owner, Decoration::MatrixStride, member);
        // DXC transposes HLSL matrices in SPIR-V. Reverse both shape and
        // orientation together only when the module identifies HLSL.
        t.RowCount = hlsl ? columns : rows;
        t.ColumnCount = hlsl ? rows : columns;
        if (hlsl ? col : row)
          t.Flags |= wire::RowMajor;
        if (!row && !col)
          t.Flags |= wire::MatrixOrientationUnknown;
        const auto major = row ? rows : columns, minor = row ? columns : rows;
        const uint32_t stride = packed && t.MatrixStride == Unknown
                                    ? Size(uint64_t(minor) * bytes)
                                    : t.MatrixStride;
        t.ElementSize =
            stride == Unknown
                ? Unknown
                : Size(uint64_t(major - 1) * stride + uint64_t(minor) * bytes);
        t.AllocationSize = Size(uint64_t(major) * stride);
      }
    }
    t.Kind =
        t.Dimensions.empty() ? t.ElementKind : uint32_t(wire::TypeKind::Array);
    t.Size = t.ElementSize;
    if (t.AllocationSize == Unknown)
      t.AllocationSize = t.Size;
    for (size_t end = t.Dimensions.size(); end; end -= 3) {
      const uint32_t n = t.Dimensions[end - 2];
      uint32_t stride = t.Dimensions[end - 1];
      if (packed && stride == Unknown)
        stride = t.Size;
      t.Stride = stride;
      if (t.Dimensions[end - 3] != uint32_t(wire::ExtentKind::Fixed) || !n ||
          stride == Unknown) {
        t.Size = t.AllocationSize = Unknown;
      } else {
        t.Size = Size(uint64_t(n - 1) * stride + t.Size);
        t.AllocationSize = Size(uint64_t(n) * stride);
      }
    }
    return t;
  }

  uint32_t Type(const Instruction &type, bool packed = false,
                unsigned depth = 0, uint32_t allocation = Unknown,
                uint32_t owner = Unknown, uint32_t member = NotApplicable) {
    const uint32_t id = type.result_id();
    if (owner == Unknown)
      owner = id;
    const TypeKey key{id, packed, allocation, owner, member};
    auto existing = typeIndices.find(key);
    if (existing != typeIndices.end())
      return existing->second;
    if (depth > 256)
      return Unknown;
    // Reserve the parent before following any pointer. Physical storage
    // buffers can describe linked lists and other recursive structures.
    const auto index = uint32_t(facts.Types.size());
    typeIndices[key] = index;
    facts.Types.emplace_back();
    MetadataTypeFact root;
    if (type.opcode() != Op::OpTypeStruct) {
      root = Describe(type, owner, member, packed, depth);
      root.Member = Unknown;
    } else {
      root.NativeId = id;
      root.NativeOpcode = uint32_t(type.opcode());
      root.Access = Access(id);
      root.Kind = root.ElementKind = uint32_t(wire::TypeKind::Struct);
      root.RowCount = root.ColumnCount = 0;
      root.Alignment = Value(id, Decoration::Alignment);
    }
    root.Name = TypeName(Name(id));
    facts.Types[index] = std::move(root);
    if (type.opcode() == Op::OpTypeStruct) {
      uint32_t span = 0, allocated = 0;
      for (uint32_t j = 0; j < type.NumInOperands(); ++j) {
        auto field = Describe(Def(Word(type, j)), id, j, packed, depth);
        if (auto *name = ir.GetMemberName(id, j))
          field.Name = name->GetInOperand(2).AsString();
        field.ParentIndex = index;
        field.Offset =
            Value(id, Decoration::Offset, j, packed ? span : Unknown);
        span = std::max(span, Add(field.Offset, field.Size));
        allocated =
            std::max(allocated, Add(field.Offset, field.AllocationSize));
        // Multiple HLSL bitfields can share one final SPIR-V member. Use
        // the lowerer's actual grouping only when the member still matches.
        auto bits = bitFields.find({Name(id), j});
        if (bits != bitFields.end() && !bits->second.empty() &&
            bits->second.front().Name == field.Name &&
            field.BitWidth != Unknown &&
            bits->second.back().Offset + bits->second.back().Width <=
                field.BitWidth) {
          for (const auto &bit : bits->second) {
            auto logical = field;
            logical.Name = bit.Name;
            logical.Flags |= wire::BitField;
            logical.BitOffset = bit.Offset;
            logical.BitCount = bit.Width;
            facts.Types.push_back(std::move(logical));
          }
        } else
          facts.Types.push_back(std::move(field));
      }
      facts.Types[index].Size = facts.Types[index].ElementSize = span;
      facts.Types[index].AllocationSize = allocated;
    }
    if (allocation != Unknown)
      facts.Types[index].AllocationSize = allocation;
    return index;
  }

  uint32_t Access(uint32_t id, uint32_t member = NotApplicable) const {
    uint32_t access = 0;
    const auto add = [&](Decoration d, uint32_t flag) {
      if (Find(id, d, member))
        access |= flag;
    };
    add(Decoration::NonReadable, wire::NonReadable);
    add(Decoration::NonWritable, wire::NonWritable);
    add(Decoration::Coherent, wire::Coherent);
    add(Decoration::Volatile, wire::Volatile);
    add(Decoration::Restrict, wire::Restrict);
    add(Decoration::Aliased, wire::Aliased);
    add(Decoration::AliasedPointer, wire::AliasedPointer);
    add(Decoration::RestrictPointer, wire::RestrictPointer);
    add(Decoration::NonUniform, wire::NonUniform);
    return access;
  }

  void Resource(const Instruction &var, const Instruction &pointee,
                StorageClass storage, uint32_t mask) {
    const auto id = var.result_id();
    MetadataBindingFact b;
    b.Name = Name(id);
    b.NativeId = id;
    b.StorageClass = uint32_t(storage);
    b.UserType = Text(id, Decoration::UserTypeGOOGLE);
    if (!b.UserType.empty())
      b.UserTypeOrigin = uint32_t(wire::Origin::Bytecode);
    b.Semantic = Text(id, Decoration::UserSemantic);
    b.StageMask = mask;
    b.Group = b.DescriptorSet = Value(id, Decoration::DescriptorSet);
    b.Binding = b.DescriptorBinding = Value(id, Decoration::Binding);
    b.BindingOrigin = uint32_t(wire::Origin::Bytecode);
    const auto &type = Dimensions(pointee, b.Dimensions, b.Count);
    b.NativeType = type.result_id();
    b.Access = Access(id) | Access(type.result_id());
    if (nonUniform.count(id))
      b.Access |= wire::NonUniform;
    b.KnownAccess = wire::NonReadable | wire::NonWritable | wire::Coherent |
                    wire::Volatile | wire::Restrict | wire::Aliased |
                    wire::AliasedPointer | wire::RestrictPointer |
                    wire::NonUniform;
    Kind kind = Kind::Unknown;
    const bool combined = type.opcode() == Op::OpTypeSampledImage;
    const auto &image = combined ? Def(Word(type, 0)) : type;
    if (image.opcode() == Op::OpTypeImage) {
      b.Dimension = Word(image, 1);
      b.Depth = Word(image, 2) == 2 ? Unknown : Word(image, 2);
      b.Arrayed = Word(image, 3);
      b.Multisampled = Word(image, 4);
      b.SampleCount = b.Multisampled ? Unknown : 1;
      b.Sampled = Word(image, 5);
      b.ImageFormat = Word(image, 6);
      b.ScalarKind = Scalar(Def(Word(image, 0)), b.BitWidth);
      ImageHints(b);
      const bool writable = b.Sampled == 2;
      if (combined)
        kind = Kind::CombinedImageSampler;
      else if (b.Dimension == uint32_t(spv::Dim::SubpassData)) {
        kind = Kind::InputAttachment;
        b.InputAttachmentIndex = Value(id, Decoration::InputAttachmentIndex);
        b.InputScalarKind = b.ScalarKind;
        b.MultisampledInput = b.Multisampled;
      } else if (b.Dimension == uint32_t(spv::Dim::Buffer))
        kind = writable ? Kind::RWTypedBuffer : Kind::TypedBuffer;
      else
        kind = writable ? Kind::RWTexture : Kind::Texture;
    } else if (type.opcode() == Op::OpTypeSampler) {
      kind = Kind::Sampler;
    } else if (type.opcode() == Op::OpTypeAccelerationStructureKHR) {
      kind = Kind::AccelerationStructure;
    } else if (type.opcode() == Op::OpTypeStruct) {
      const bool uniform = storage == StorageClass::Uniform &&
                           Find(type.result_id(), Decoration::Block);
      if (uniform) {
        kind = Kind::CBuffer;
        b.TypeIndex = Type(type);
        const auto size = facts.Types[b.TypeIndex].Size;
        if (size < UINT32_MAX - 15)
          b.BufferByteSize = (size + 15u) & ~15u;
      } else {
        // A single runtime array is the physical representation shared by
        // raw and structured buffers. Do not guess from debug names.
        const bool one = type.NumInOperands() == 1;
        if (type.NumInOperands()) {
          uint32_t common = Access(type.result_id(), 0);
          for (uint32_t k = 1; k < type.NumInOperands(); ++k)
            common &= Access(type.result_id(), k);
          b.Access |= common;
        }
        const bool writable = !(b.Access & wire::NonWritable);
        kind = writable ? Kind::RWStorageBuffer : Kind::StorageBuffer;
        // Only unwrap an actual DXC-style runtime array at offset zero.
        // A fixed-size array or a nonzero offset is part of a block layout.
        if (one && Def(Word(type, 0)).opcode() == Op::OpTypeRuntimeArray &&
            Value(type.result_id(), Decoration::Offset, 0) == 0) {
          const auto &array = Def(Word(type, 0));
          b.ElementStride = Value(array.result_id(), Decoration::ArrayStride);
          const auto &element = Def(Word(array, 0));
          b.TypeIndex =
              Type(element, false, 0, b.ElementStride, type.result_id(), 0);
          const auto &t = facts.Types[b.TypeIndex];
          b.ScalarKind = t.ScalarKind;
          b.BitWidth = t.BitWidth;
          b.Components = t.ColumnCount ? t.ColumnCount : Unknown;
        } else {
          b.TypeIndex = Type(type);
        }
        const auto source = b.UserType.substr(0, b.UserType.find(':'));
        if (source == "rasterizerorderedstructuredbuffer" ||
            source == "rasterizerorderedbyteaddressbuffer") {
          b.Access |= wire::RasterizerOrdered;
          b.KnownAccess |= wire::RasterizerOrdered;
          kind = source == "rasterizerorderedstructuredbuffer"
                     ? Kind::RWStructuredBuffer
                     : Kind::RWRawBuffer;
        }
        if (source == "byteaddressbuffer")
          kind = Kind::RawBuffer;
        if (source == "rwbyteaddressbuffer")
          kind = Kind::RWRawBuffer;
        if (source == "structuredbuffer")
          kind = Kind::StructuredBuffer;
        if (source == "rwstructuredbuffer" ||
            source == "appendstructuredbuffer" ||
            source == "consumestructuredbuffer")
          kind = Kind::RWStructuredBuffer;
        if (source == "appendstructuredbuffer")
          b.Counter = uint32_t(wire::CounterKind::Append);
        if (source == "consumestructuredbuffer")
          b.Counter = uint32_t(wire::CounterKind::Consume);
        if (source == "texturebuffer" || source == "tbuffer")
          kind = Kind::TextureBuffer;
      }
    }

    if (kind == Kind::Sampler || combined) {
      b.Comparison = Unknown;
      if (comparison.count(id) != ordinary.count(id))
        b.Comparison = comparison.count(id) ? 1 : 0;
      if (b.Comparison == Unknown && !comparison.count(id) &&
          !ordinary.count(id)) {
        if (b.UserType == "samplercomparisonstate")
          b.Comparison = 1;
        else if (b.UserType == "samplerstate")
          b.Comparison = 0;
      }
    }
    const bool storageResource =
        kind == Kind::RWTexture || kind == Kind::RWTypedBuffer ||
        kind == Kind::RWStorageBuffer || kind == Kind::RWRawBuffer ||
        kind == Kind::RWStructuredBuffer;
    if (kind != Kind::Unknown) {
      b.KnownAccess |= wire::Read | wire::Write;
      if (!(b.Access & wire::NonReadable))
        b.Access |= wire::Read;
      if (storageResource && !(b.Access & wire::NonWritable))
        b.Access |= wire::Write;
    }
    b.Type = uint32_t(kind);
    const auto index = uint32_t(facts.Bindings.size());
    bindings[id] = index;
    facts.Bindings.push_back(std::move(b));
    for (auto entry : users[id])
      facts.Uses.push_back({entry, index});
  }

  void LinkCounters() {
    for (const auto &pair : bindings) {
      const auto other =
          bindings.find(Value(pair.first, Decoration::CounterBuffer));
      if (other == bindings.end() || pair.first == other->first)
        continue;
      auto &owner = facts.Bindings[pair.second];
      auto &counter = facts.Bindings[other->second];
      owner.CounterIndex = other->second;
      if (owner.Counter == Unknown)
        owner.Counter = uint32_t(wire::CounterKind::Counter);
      counter.OwnerIndex = pair.second;
      counter.Type = uint32_t(Kind::CounterBuffer);
    }
  }

  void Signature(uint32_t entry, uint32_t id, const Instruction &input,
                 Direction direction, StorageClass storage, uint32_t owner,
                 uint32_t member = NotApplicable, vector<uint32_t> outer = {}) {
    MetadataSignatureFact sig;
    sig.EntryIndex = entry;
    sig.Direction = uint32_t(direction);
    sig.NativeId = id;
    sig.StorageClass = uint32_t(storage);
    sig.Name = Name(id);
    sig.Member = member;
    if (member != NotApplicable)
      if (auto *n = ir.GetMemberName(owner, member))
        sig.Name = n->GetInOperand(2).AsString();
    sig.Dimensions = std::move(outer);
    uint32_t count;
    const auto &type = Dimensions(input, sig.Dimensions, count);
    const bool io =
        direction == Direction::Input || direction == Direction::Output;
    if (io && member == NotApplicable && type.opcode() == Op::OpTypeStruct) {
      for (uint32_t m = 0; m < type.NumInOperands(); ++m)
        Signature(entry, id, Def(Word(type, m)), direction, storage,
                  type.result_id(), m, sig.Dimensions);
      return;
    }
    const auto value = [&](Decoration kind, uint32_t fallback) {
      return Value(owner, kind, member,
                   Value(id, kind, NotApplicable, fallback));
    };
    sig.Location = value(Decoration::Location, Unknown);
    sig.Component = value(Decoration::Component, 0);
    sig.Index = value(Decoration::Index, 0);
    sig.Stream = value(Decoration::Stream, 0);
    sig.BuiltIn = value(Decoration::BuiltIn, NotApplicable);
    Semantic(Text(owner, Decoration::UserSemantic, member), sig);
    auto flag = [&](Decoration d, uint32_t f) {
      if (Find(id, d) || Find(owner, d, member))
        sig.Flags |= f;
    };
    flag(Decoration::Flat, wire::Flat);
    flag(Decoration::NoPerspective, wire::NoPerspective);
    flag(Decoration::Centroid, wire::Centroid);
    flag(Decoration::Sample, wire::Sample);
    flag(Decoration::Patch, wire::Patch);
    flag(Decoration::PerPrimitiveEXT, wire::PerPrimitive);
    flag(Decoration::Invariant, wire::Invariant);
    flag(Decoration::PerViewNV, wire::PerView);
    flag(Decoration::PerTaskNV, wire::PerTask);
    if (sig.Flags & wire::Patch)
      sig.Direction =
          uint32_t(direction == Direction::Input ? Direction::PatchInput
                                                 : Direction::PatchOutput);
    if (direction == Direction::Output && (sig.Flags & wire::PerPrimitive))
      sig.Direction = uint32_t(Direction::PrimitiveOutput);
    auto &ep = facts.Entries[entry];
    if (ep.Stage == uint32_t(ShaderStage::Pixel) &&
        (sig.Flags & wire::Sample ||
         sig.BuiltIn == uint32_t(spv::BuiltIn::SampleId) ||
         sig.BuiltIn == uint32_t(spv::BuiltIn::SamplePosition)))
      ep.Flags |= wire::SampleFrequency;
    if (!io || type.opcode() == Op::OpTypeStruct) {
      sig.TypeIndex = Type(type, direction != Direction::ShaderRecord);
      const auto &t = facts.Types[sig.TypeIndex];
      const uint32_t bytes = Size(uint64_t(t.Size) * count);
      if (direction == Direction::HitAttribute)
        ep.AttributeBytes = bytes;
      if (direction == Direction::IncomingRayPayload ||
          direction == Direction::TaskPayload ||
          direction == Direction::IncomingCallableData)
        ep.PayloadBytes = bytes;
      if (direction == Direction::Workgroup)
        ep.GroupSharedBytes = count ? Add(ep.GroupSharedBytes, bytes) : Unknown;
    }
    const bool matrix = type.opcode() == Op::OpTypeMatrix;
    const auto &column = matrix ? Def(Word(type, 0)) : type;
    const bool vec = column.opcode() == Op::OpTypeVector;
    sig.ScalarKind = Scalar(vec ? Def(Word(column, 0)) : column, sig.BitWidth);
    if (sig.ScalarKind) {
      sig.ComponentCount = vec ? Word(column, 1) : 1;
      if (sig.ComponentCount <= 4 && sig.Component < 4)
        sig.Mask = ((1u << sig.ComponentCount) - 1u) << sig.Component;
    }
    const uint32_t columns = matrix ? Word(type, 1) : 1;
    const uint32_t step = sig.BitWidth == 64 && sig.ComponentCount > 2 ? 2 : 1;
    for (uint32_t col = 0; col < columns; ++col) {
      auto s = sig;
      if (s.Location != Unknown)
        s.Location = Add(sig.Location, col * step);
      if (s.SemanticIndex != Unknown)
        s.SemanticIndex = Add(sig.SemanticIndex, col);
      if (ep.Stage == uint32_t(ShaderStage::Vertex) && io &&
          direction == Direction::Input && s.Location != Unknown) {
        const auto mapping = semantics.find(s.Location);
        if (mapping != semantics.end()) {
          s.Semantic = mapping->second.first;
          s.SemanticIndex = mapping->second.second;
          s.SemanticOrigin = uint32_t(wire::Origin::Mapping);
        } else if (s.Semantic.empty()) {
          s.Semantic = "TEXCOORD";
          s.SemanticIndex = s.Location;
          s.SemanticOrigin = uint32_t(wire::Origin::Fallback);
        }
      }
      facts.Signatures.push_back(std::move(s));
    }
  }

  void Variable(const Instruction &var) {
    const auto storage = static_cast<StorageClass>(Word(var, 0));
    const auto id = var.result_id();
    const auto &pointer = Def(var.type_id());
    const bool untyped = var.opcode() == Op::OpUntypedVariableKHR;
    const auto &type = untyped && var.NumInOperands() == 1
                           ? pointer
                           : Def(Word(untyped ? var : pointer, 1));
    uint32_t mask = 0;
    for (auto entry : users[id])
      mask |=
          wire::StageBit(static_cast<ShaderStage>(facts.Entries[entry].Stage));
    Direction dir = Direction::Other;
    switch (storage) {
    case StorageClass::UniformConstant:
    case StorageClass::Uniform:
    case StorageClass::StorageBuffer:
    case StorageClass::Image:
      return Resource(var, type, storage, mask);
    case StorageClass::PushConstant: {
      MetadataRootConstantFact push;
      push.Name = Name(id);
      push.TypeIndex = Type(type);
      push.Size = facts.Types[push.TypeIndex].Size;
      push.NativeId = id;
      push.StageMask = mask;
      push.Flags = 1;
      uint32_t index = uint32_t(facts.RootConstants.size());
      facts.RootConstants.push_back(std::move(push));
      for (auto entry : users[id])
        facts.Uses.push_back({entry, Unknown, index});
      return;
    }
    case StorageClass::Input:
      dir = Direction::Input;
      break;
    case StorageClass::Output:
      dir = Direction::Output;
      break;
    case StorageClass::Workgroup:
      dir = Direction::Workgroup;
      break;
    case StorageClass::RayPayloadKHR:
      dir = Direction::RayPayload;
      break;
    case StorageClass::IncomingRayPayloadKHR:
      dir = Direction::IncomingRayPayload;
      break;
    case StorageClass::HitAttributeKHR:
      dir = Direction::HitAttribute;
      break;
    case StorageClass::CallableDataKHR:
      dir = Direction::CallableData;
      break;
    case StorageClass::IncomingCallableDataKHR:
      dir = Direction::IncomingCallableData;
      break;
    case StorageClass::ShaderRecordBufferKHR:
      dir = Direction::ShaderRecord;
      break;
    case StorageClass::TaskPayloadWorkgroupEXT:
      dir = Direction::TaskPayload;
      break;
    case StorageClass::NodePayloadAMDX: // Handled with the node array type.
    case StorageClass::Private:
    case StorageClass::Function:
      return;
    default:
      break;
    }
    for (auto entry : users[id])
      Signature(entry, id, type, dir, storage, id);
  }

  bool Node(uint32_t function) const {
    for (const auto &i : ir.module()->execution_modes())
      if (Word(i, 0) == function &&
          (Word(i, 1) == uint32_t(ExecutionMode::ShaderIndexAMDX) ||
           Word(i, 1) == uint32_t(ExecutionMode::CoalescingAMDX) ||
           Word(i, 1) == uint32_t(ExecutionMode::IsApiEntryAMDX)))
        return true;
    return false;
  }

  void Modes(uint32_t index, vector<uint32_t> &pending) {
    auto &e = facts.Entries[index];
    using Mode = ExecutionMode;
    using namespace hlsl::DXIL;
    const auto stage = static_cast<ShaderStage>(e.Stage);
    const auto propertyValue = [&](const char *name, auto value) {
      facts.Properties.push_back({index, name, {uint32_t(value)}});
    };
    auto primitive = TessellatorOutputPrimitive::Undefined;
    bool pointMode = false;
    for (const auto &i : ir.module()->execution_modes()) {
      if (Word(i, 0) != e.FunctionId)
        continue;
      const bool ids = i.opcode() == Op::OpExecutionModeId;
      auto values = Operands(i, 2);
      facts.Modes.push_back({index, Word(i, 1), uint32_t(ids), values});
      if (ids)
        for (auto &v : values) {
          pending.push_back(v);
          constantDependencies.insert(v);
          v = Literal(v);
        }
      const auto property = [&](const char *name) {
        facts.Properties.push_back({index, name, values});
      };
      switch (static_cast<Mode>(Word(i, 1))) {
      case Mode::LocalSize:
      case Mode::LocalSizeId:
        if (values.size() == 3) {
          e.ThreadsX = values[0];
          e.ThreadsY = values[1];
          e.ThreadsZ = values[2];
        }
        break;
      case Mode::SubgroupSize:
        if (!values.empty())
          e.WaveMin = e.WaveMax = e.WavePreferred = values[0];
        break;
      case Mode::EarlyFragmentTests:
        e.Flags |= wire::EarlyDepth;
        break;
      case Mode::EarlyAndLateFragmentTestsAMD:
        e.Flags |= wire::EarlyAndLate;
        break;
      case Mode::PostDepthCoverage:
        e.Flags |= wire::PostDepthCoverage;
        break;
      case Mode::DepthReplacing:
        e.Flags |= wire::DepthReplacing;
        break;
      case Mode::DepthGreater:
        e.Flags |= wire::DepthGreater;
        break;
      case Mode::DepthLess:
        e.Flags |= wire::DepthLess;
        break;
      case Mode::DepthUnchanged:
        e.Flags |= wire::DepthUnchanged;
        break;
      case Mode::ShaderIndexAMDX:
        property("NodeIndex");
        break;
      case Mode::IsApiEntryAMDX:
        property("NodeIsProgramEntry");
        break;
      case Mode::CoalescingAMDX:
        property("NodeCoalescing");
        break;
      case Mode::MaxNodeRecursionAMDX:
        property("NodeMaxRecursionDepth");
        break;
      case Mode::StaticNumWorkgroupsAMDX:
        property("NodeDispatchGrid");
        break;
      case Mode::MaxNumWorkgroupsAMDX:
        property("NodeMaxDispatchGrid");
        break;
      case Mode::SharesInputWithAMDX:
        if (ids && values.size() == 2) {
          const auto &name = Def(Word(i, 2));
          if (name.opcode() == Op::OpConstantStringAMDX ||
              name.opcode() == Op::OpSpecConstantStringAMDX)
            facts.Properties.push_back({index,
                                        "NodeSharesInputWith",
                                        {values[1]},
                                        name.GetInOperand(0).AsString()});
        }
        break;
      case Mode::InputPoints:
        propertyValue("InputPrimitive", InputPrimitive::Point);
        break;
      case Mode::InputLines:
        propertyValue("InputPrimitive", InputPrimitive::Line);
        break;
      case Mode::InputLinesAdjacency:
        propertyValue("InputPrimitive", InputPrimitive::LineWithAdjacency);
        break;
      case Mode::InputTrianglesAdjacency:
        propertyValue("InputPrimitive", InputPrimitive::TriangleWithAdjacency);
        break;
      case Mode::Triangles:
        if (stage == ShaderStage::Geometry)
          propertyValue("InputPrimitive", InputPrimitive::Triangle);
        else
          propertyValue("Domain", TessellatorDomain::Tri);
        break;
      case Mode::Quads:
        propertyValue("Domain", TessellatorDomain::Quad);
        break;
      case Mode::Isolines:
        propertyValue("Domain", TessellatorDomain::IsoLine);
        primitive = TessellatorOutputPrimitive::Line;
        break;
      case Mode::PointMode:
        pointMode = true;
        break;
      case Mode::VertexOrderCw:
      case Mode::VertexOrderCcw:
        if (primitive != TessellatorOutputPrimitive::Line)
          primitive = Word(i, 1) == uint32_t(Mode::VertexOrderCw)
                          ? TessellatorOutputPrimitive::TriangleCW
                          : TessellatorOutputPrimitive::TriangleCCW;
        break;
      case Mode::SpacingEqual:
        propertyValue("Partitioning", TessellatorPartitioning::Integer);
        break;
      case Mode::SpacingFractionalEven:
        propertyValue("Partitioning", TessellatorPartitioning::FractionalEven);
        break;
      case Mode::SpacingFractionalOdd:
        propertyValue("Partitioning", TessellatorPartitioning::FractionalOdd);
        break;
      case Mode::OutputPoints:
        propertyValue("StreamTopologies", PrimitiveTopology::PointList);
        break;
      case Mode::OutputLineStrip:
        propertyValue("StreamTopologies", PrimitiveTopology::LineStrip);
        break;
      case Mode::OutputTriangleStrip:
        propertyValue("StreamTopologies", PrimitiveTopology::TriangleStrip);
        break;
      case Mode::OutputLinesEXT:
        propertyValue("OutputTopology", MeshOutputTopology::Line);
        break;
      case Mode::OutputTrianglesEXT:
        propertyValue("OutputTopology", MeshOutputTopology::Triangle);
        break;
      case Mode::OutputVertices:
        property(stage == ShaderStage::Hull ? "OutputControlPoints"
                                            : "OutputVertices");
        break;
      case Mode::OutputPrimitivesEXT:
        property("OutputPrimitives");
        break;
      case Mode::Invocations:
        property("Invocations");
        break;
      default:
        break; // Always preserved as an unabridged execution mode.
      }
    }
    if (pointMode)
      primitive = TessellatorOutputPrimitive::Point;
    if (primitive != TessellatorOutputPrimitive::Undefined)
      propertyValue("OutputPrimitive", primitive);
  }

  // Follow only the image/pointer path, never the indices, coordinates or
  // comparison values. Propagating through all operands marks unrelated
  // buffers.
  void MarkBase(uint32_t id, IdSet &marked) {
    vector<uint32_t> pending{id};
    while (!pending.empty()) {
      uint32_t next = pending.back();
      pending.pop_back();
      if (!marked.insert(next).second)
        continue;
      const auto &i = Def(next);
      switch (i.opcode()) {
      case Op::OpSampledImage:
        pending.push_back(Word(i, 1));
        [[fallthrough]];
      case Op::OpLoad:
      case Op::OpCopyObject:
      case Op::OpAccessChain:
      case Op::OpInBoundsAccessChain:
      case Op::OpPtrAccessChain:
      case Op::OpInBoundsPtrAccessChain:
      case Op::OpImage:
      case Op::OpImageTexelPointer:
        pending.push_back(Word(i, 0));
        break;
      case Op::OpUntypedAccessChainKHR:
      case Op::OpUntypedInBoundsAccessChainKHR:
      case Op::OpUntypedPtrAccessChainKHR:
      case Op::OpUntypedInBoundsPtrAccessChainKHR:
        pending.push_back(Word(i, 1));
        break;
      case Op::OpSelect:
        pending.push_back(Word(i, 1));
        pending.push_back(Word(i, 2));
        break;
      case Op::OpPhi:
        for (uint32_t n = 0; n < i.NumInOperands(); n += 2)
          pending.push_back(Word(i, n));
        break;
      default:
        break;
      }
    }
  }

  void NodeInput(uint32_t entry, const vector<uint32_t> &inputs,
                 vector<uint32_t> &pending) {
    if (inputs.empty())
      return;
    if (inputs.size() == 1) {
      pending.push_back(inputs.front());
      return;
    }
    // Some libraries list every node's input in every OpEntryPoint. Prefer
    // actual uses. If none survive, only publish a common, unambiguous ABI.
    const IdSet used(pending.begin(), pending.end());
    for (auto id : inputs)
      if (used.count(id))
        return;

    vector<uint32_t> candidates;
    for (auto id : inputs) {
      const auto &pointer = Def(Def(id).type_id());
      if (pointer.opcode() != Op::OpTypePointer)
        return;
      const auto type = Word(pointer, 1);
      if (Def(type).opcode() != Op::OpTypeNodePayloadArrayAMDX)
        return;
      candidates.push_back(type);
      active.insert(type);
    }
    facts.Properties.push_back({entry, "NodeInputCandidates", candidates});
    const auto first = candidates.front();
    const auto &base = decorations[first];
    for (auto other : candidates) {
      if (Word(Def(first), 0) != Word(Def(other), 0) ||
          base.size() != decorations[other].size() ||
          !std::equal(base.begin(), base.end(), decorations[other].begin(),
                      [](const MetadataDecorationFact &a,
                         const MetadataDecorationFact &b) {
                        return std::tie(a.Opcode, a.Decoration, a.Operands) ==
                               std::tie(b.Opcode, b.Decoration, b.Operands);
                      }))
        return;
    }
    ambiguousNodeInputs.insert(entry);
    pending.push_back(inputs.front());
  }

  void Reachable(uint32_t index, const Instruction &point) {
    auto &entry = facts.Entries[index];
    const uint32_t function = entry.FunctionId;
    vector<uint32_t> pending;
    Modes(index, pending);
    vector<uint32_t> nodeInputs;
    // Linkage and payload variables in the final OpEntryPoint are part of
    // its ABI even when the function does not load the value. For descriptors
    // and private globals use actual reachability, not the 1.4+ interface list.
    for (uint32_t j = 3; j < point.NumInOperands(); ++j) {
      const auto id = Word(point, j);
      const auto &var = Def(id);
      switch (StorageClass(Word(var, 0))) {
      case StorageClass::NodePayloadAMDX:
        nodeInputs.push_back(id);
        break;
      case StorageClass::Input:
      case StorageClass::Output:
      case StorageClass::IncomingRayPayloadKHR:
      case StorageClass::IncomingCallableDataKHR:
      case StorageClass::HitAttributeKHR:
      case StorageClass::TaskPayloadWorkgroupEXT:
        pending.push_back(id);
        break;
      default:
        break;
      }
    }
    IdSet functions;
    std::set<std::pair<uint32_t, uint32_t>> instructions;
    ir.CollectCallTreeFromRoots(function, &functions);
    for (auto id : functions) {
      active.insert(id);
      if (id != function)
        facts.Associations.push_back(
            {entry.Name, Name(id), "ReachableFunction"});
      ir.GetFunction(id)->ForEachInst([&](Instruction *i) {
        if (i->result_id())
          active.insert(i->result_id());
        if (i->type_id())
          pending.push_back(i->type_id());
        i->ForEachInId(
            [&](const uint32_t *operand) { pending.push_back(*operand); });
        if (i->result_id() && Find(i->result_id(), Decoration::NonUniform))
          MarkBase(i->result_id(), nonUniform);
        switch (i->opcode()) {
        case Op::OpExtInst:
          instructions.emplace(Word(*i, 0), Word(*i, 1));
          break;
        case Op::OpImageSampleDrefImplicitLod:
        case Op::OpImageSampleDrefExplicitLod:
        case Op::OpImageSampleProjDrefImplicitLod:
        case Op::OpImageSampleProjDrefExplicitLod:
        case Op::OpImageDrefGather:
        case Op::OpImageSparseSampleDrefImplicitLod:
        case Op::OpImageSparseSampleDrefExplicitLod:
        case Op::OpImageSparseDrefGather:
          MarkBase(Word(*i, 0), comparison);
          break;
        case Op::OpImageSampleImplicitLod:
        case Op::OpImageSampleExplicitLod:
        case Op::OpImageSampleProjImplicitLod:
        case Op::OpImageSampleProjExplicitLod:
        case Op::OpImageGather:
        case Op::OpImageSparseSampleImplicitLod:
        case Op::OpImageSparseSampleExplicitLod:
        case Op::OpImageSparseGather:
          MarkBase(Word(*i, 0), ordinary);
          break;
        default:
          break;
        }
      });
    }
    for (const auto &ext : instructions)
      facts.Properties.push_back({index,
                                  "ExtendedInstruction",
                                  {ext.second},
                                  Def(ext.first).GetInOperand(0).AsString(),
                                  ext.first});
    const auto stage = static_cast<ShaderStage>(entry.Stage);
    if (stage == ShaderStage::Compute || stage == ShaderStage::Mesh ||
        stage == ShaderStage::Amplification || stage == ShaderStage::Node) {
      entry.GroupSharedBytes = 0;
      for (const auto &i : ir.module()->types_values()) {
        if (Value(i.result_id(), Decoration::BuiltIn) !=
                uint32_t(spv::BuiltIn::WorkgroupSize) ||
            i.NumInOperands() != 3)
          continue;
        pending.push_back(i.result_id());
        entry.ThreadsX = Literal(Word(i, 0));
        entry.ThreadsY = Literal(Word(i, 1));
        entry.ThreadsZ = Literal(Word(i, 2));
        facts.Properties.push_back(
            {index, "WorkgroupSize", Operands(i, 0), {}, i.result_id()});
      }
    }
    NodeInput(index, nodeInputs, pending);
    // Include global initializers, array-length expressions, ID decorations
    // and execution-mode dependencies, even if they never occur as operands
    // of an instruction in the function body.
    IdSet visited;
    while (!pending.empty()) {
      const uint32_t id = pending.back();
      pending.pop_back();
      if (!visited.insert(id).second)
        continue;
      const auto *inst = ir.get_def_use_mgr()->GetDef(id);
      if (!inst)
        continue;
      active.insert(id);
      const auto op = inst->opcode();
      if (op == Op::OpVariable || op == Op::OpUntypedVariableKHR ||
          IsSpec(op) || op == Op::OpConstant || op == Op::OpConstantComposite ||
          op == Op::OpConstantTrue || op == Op::OpConstantFalse ||
          op == Op::OpConstantNull || op == Op::OpConstantStringAMDX ||
          op == Op::OpTypeNodePayloadArrayAMDX)
        users[id].insert(index);
      if (inst->type_id())
        pending.push_back(inst->type_id());
      if (op != Op::OpFunction)
        inst->ForEachInId(
            [&](const uint32_t *operand) { pending.push_back(*operand); });
      const auto found = decorations.find(id);
      if (found != decorations.end())
        for (const auto &d : found->second)
          if (d.Opcode == uint32_t(Op::OpDecorateId) ||
              d.Opcode == uint32_t(Op::OpMemberDecorateIdEXT))
            for (uint32_t dep : d.Operands) {
              pending.push_back(dep);
              constantDependencies.insert(dep);
            }
    }
  }

  // PayloadDispatchIndirectAMDX decorates the member that carries
  // SV_DispatchGrid, which may be a nested field or an array of scalars.
  void DispatchGrid(MetadataNodeRecordFact &record) const {
    vector<std::pair<uint32_t, uint32_t>> pending{{record.TypeIndex, 0}};
    IdSet visited;
    while (!pending.empty()) {
      const auto item = pending.back();
      pending.pop_back();
      const auto parent = item.first;
      if (!visited.insert(parent).second)
        continue;
      for (const auto &field : facts.Types) {
        if (field.ParentIndex != parent)
          continue;
        const auto offset = Add(item.second, field.Offset);
        if (field.ElementKind == uint32_t(wire::TypeKind::Struct) &&
            field.TypeIndex != Unknown)
          pending.emplace_back(field.TypeIndex, offset);
        if (!Find(facts.Types[parent].NativeId,
                  Decoration::PayloadDispatchIndirectAMDX, field.Member))
          continue;
        record.DispatchGridOffset = offset;
        if (field.ElementCount)
          record.DispatchGridComponents =
              Size(uint64_t(field.ElementCount) * field.ColumnCount);
        if (field.ScalarKind == kMetadataScalarUint) {
          if (field.BitWidth == 16)
            record.DispatchGridType = uint32_t(hlsl::DXIL::ComponentType::U16);
          else if (field.BitWidth == 32)
            record.DispatchGridType = uint32_t(hlsl::DXIL::ComponentType::U32);
        }
        return;
      }
    }
  }

  void NodeRecords() {
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> outputs;
    for (const auto &type : ir.module()->types_values()) {
      const uint32_t id = type.result_id();
      if (type.opcode() != Op::OpTypeNodePayloadArrayAMDX || !users.count(id))
        continue;
      const auto resolved = [&](Decoration kind) {
        const auto ref = Value(id, kind);
        return ref == Unknown ? Unknown : Literal(ref);
      };
      const auto name = Value(id, Decoration::PayloadNodeNameAMDX);
      const auto &record = Def(Word(type, 0));
      for (auto entry : users[id]) {
        MetadataNodeRecordFact r;
        r.EntryIndex = entry;
        r.NativeId = id;
        r.Direction =
            uint32_t(name == Unknown ? Direction::Input : Direction::Output);
        for (const auto &other : facts.NodeRecords)
          if (other.EntryIndex == entry && other.Direction == r.Direction)
            ++r.Index;
        if (name != Unknown &&
            (Def(name).opcode() == Op::OpConstantStringAMDX ||
             Def(name).opcode() == Op::OpSpecConstantStringAMDX))
          r.NodeName = Def(name).GetInOperand(0).AsString();
        r.NodeIndex = resolved(Decoration::PayloadNodeBaseIndexAMDX);
        r.MaxRecords = resolved(Decoration::NodeMaxPayloadsAMDX);
        if (r.Direction == uint32_t(Direction::Output))
          outputs[{entry, id}] = r.Index;
        else if (ambiguousNodeInputs.count(entry))
          r.NativeId = Unknown;
        r.ArraySize = resolved(Decoration::PayloadNodeArraySizeAMDX);
        r.AllowSparse = resolved(Decoration::PayloadNodeSparseArrayAMDX);
        r.TypeIndex = Type(record, true);
        r.Size = facts.Types[r.TypeIndex].Size;
        r.Alignment = facts.Types[r.TypeIndex].Alignment;
        DispatchGrid(r);
        facts.NodeRecords.push_back(std::move(r));
      }
    }
    // Like DXIL, SharedWith is an output ordinal local to the entry.
    // Resolve after all records so that forward references are valid.
    for (auto &r : facts.NodeRecords) {
      const auto ref =
          Value(r.NativeId, Decoration::NodeSharesPayloadLimitsWithAMDX);
      const auto it = outputs.find({r.EntryIndex, ref});
      if (it != outputs.end())
        r.SharedWith = it->second;
    }
  }

  void Constants() {
    vector<uint32_t> pending(constantDependencies.begin(),
                             constantDependencies.end());
    for (const auto &i : ir.module()->types_values())
      if (active.count(i.result_id()) && IsSpec(i.opcode()))
        pending.push_back(i.result_id());
    IdSet needed;
    while (!pending.empty()) {
      const auto id = pending.back();
      pending.pop_back();
      if (!needed.insert(id).second)
        continue;
      auto *i = ir.get_def_use_mgr()->GetDef(id);
      if (i && i->opcode() != Op::OpVariable)
        i->ForEachInId(
            [&](const uint32_t *operand) { pending.push_back(*operand); });
    }
    for (const auto &i : ir.module()->types_values()) {
      const auto id = i.result_id();
      if (!needed.count(id) || !active.count(id) || !users.count(id))
        continue;
      if (!IsSpec(i.opcode()) && i.opcode() != Op::OpConstant &&
          i.opcode() != Op::OpConstantComposite &&
          i.opcode() != Op::OpConstantNull &&
          i.opcode() != Op::OpConstantTrue &&
          i.opcode() != Op::OpConstantFalse &&
          i.opcode() != Op::OpConstantStringAMDX)
        continue;
      MetadataSpecFact s;
      s.NativeId = id;
      s.Name = Name(id);
      s.SpecId = Value(id, Decoration::SpecId);
      s.TypeId = i.type_id();
      s.Opcode = uint32_t(i.opcode());
      s.Operands = Operands(i, 0);
      if (s.TypeId) {
        const auto &type = Def(s.TypeId);
        s.ScalarKind = Scalar(
            type.opcode() == Op::OpTypeVector ? Def(Word(type, 0)) : type,
            s.BitWidth);
      }
      i.ForEachInId(
          [&](const uint32_t *dep) { s.Dependencies.push_back(*dep); });
      switch (i.opcode()) {
      case Op::OpConstant:
      case Op::OpSpecConstant:
      case Op::OpConstantStringAMDX:
      case Op::OpSpecConstantStringAMDX:
        s.DefaultWords = s.Operands;
        break;
      case Op::OpConstantTrue:
      case Op::OpSpecConstantTrue:
        s.DefaultWords = {1};
        break;
      case Op::OpConstantFalse:
      case Op::OpSpecConstantFalse:
        s.DefaultWords = {0};
        break;
      default:
        break;
      }
      const auto n = uint32_t(facts.Specializations.size());
      facts.Specializations.push_back(std::move(s));
      for (auto entry : users[id])
        facts.Uses.push_back({entry, Unknown, Unknown, n});
    }
  }

public:
  ModuleReflection(spvtools::opt::IRContext &context, const VertexSemantics &s,
                   MetadataFacts &out, const SpirvBitFields &bits)
      : ir(context), semantics(s), bitFields(bits), facts(out) {}

  bool Collect(ShaderStage stage, const string &name, uint32_t environment,
               string &error) {
    auto &module = facts.Module();
    auto *m = ir.module();
    module.Profile = "spirv";
    module.Version = m->version();
    module.Environment = environment;
    module.Generator = m->generator();
    module.AddressingModel = Word(*m->GetMemoryModel(), 0);
    module.MemoryModel = Word(*m->GetMemoryModel(), 1);
    for (const auto &i : m->debugs1()) {
      if (i.opcode() == Op::OpSource) {
        module.SourceLanguage = Word(i, 0);
        module.SourceVersion = Word(i, 1);
        hlsl = module.SourceLanguage == uint32_t(spv::SourceLanguage::HLSL);
      } else if (i.opcode() == Op::OpSourceExtension) {
        facts.Properties.push_back(
            {Unknown, "SourceExtension", {}, i.GetInOperand(0).AsString()});
      }
    }
    for (const auto &i : m->capabilities())
      facts.Requirements.push_back({Word(i, 0), {}});
    for (const auto &i : m->extensions())
      facts.Requirements.push_back(
          {NotApplicable, i.GetInOperand(0).AsString()});

    ReadDecorations();
    vector<const Instruction *> selected;
    const bool all = stage == ShaderStage::All && name.empty();
    for (const auto &e : m->entry_points()) {
      const auto model = static_cast<ExecutionModel>(Word(e, 0));
      const auto id = Word(e, 1);
      auto actual = Stage(model);
      if (actual == ShaderStage::Compute && Node(id))
        actual = ShaderStage::Node;
      const auto entryName = e.GetInOperand(2).AsString();
      if ((stage != ShaderStage::All && stage != actual) ||
          (!name.empty() && name != entryName))
        continue;
      if (actual == ShaderStage::All) {
        error = "unsupported SPIR-V execution model";
        return false;
      }
      if (!all && !facts.Entries.empty()) {
        error = "ambiguous SPIR-V stage entry point";
        return false;
      }
      MetadataEntryFact entry;
      entry.Name = entryName;
      entry.Stage = uint32_t(actual);
      entry.FunctionId = id;
      entry.ExecutionModel = uint32_t(model);
      selected.push_back(&e);
      facts.Entries.push_back(std::move(entry));
    }
    if (facts.Entries.empty()) {
      error = "no matching SPIR-V stage entry point";
      return false;
    }
    for (uint32_t k = 0; k < facts.Entries.size(); ++k)
      Reachable(k, *selected[k]);
    for (const auto &i : m->types_values())
      if ((i.opcode() == Op::OpVariable ||
           i.opcode() == Op::OpUntypedVariableKHR) &&
          users.count(i.result_id()))
        Variable(i);
    LinkCounters();
    NodeRecords();
    Constants();
    for (const auto &d : decorations)
      if (active.count(d.first))
        facts.Decorations.insert(facts.Decorations.end(), d.second.begin(),
                                 d.second.end());
    std::sort(
        facts.Associations.begin(), facts.Associations.end(),
        [](const MetadataAssociationFact &a, const MetadataAssociationFact &b) {
          return std::tie(a.From, a.Relation, a.To) <
                 std::tie(b.From, b.Relation, b.To);
        });
    return true;
  }
};
} // namespace

bool ReflectSpirv(const vector<uint8_t> &bytes, ShaderStage stage,
                  const string &entry, const VertexSemantics &semantics,
                  uint32_t environment, MetadataFacts &facts, string &error,
                  const SpirvBitFields &bitFields) {
  if (bytes.size() < 20 || bytes.size() % 4 ||
      wire::ReadU32(bytes.data()) != spv::MagicNumber) {
    error = "invalid SPIR-V module header or size";
    return false;
  }
  vector<uint32_t> words(bytes.size() / 4);
  std::memcpy(words.data(), bytes.data(), bytes.size());
  const auto env = environment ? SPV_ENV_VULKAN_1_3 : SPV_ENV_VULKAN_1_2;
  const auto diagnostic = [&](spv_message_level_t, const char *,
                              const spv_position_t &pos, const char *message) {
    error = "SPIR-V at word " + std::to_string(pos.index) + ": " + message;
  };
  spvtools::SpirvTools validator(env);
  validator.SetMessageConsumer(diagnostic);
  if (!validator.Validate(words))
    return false;
  auto ir =
      spvtools::BuildModule(env, diagnostic, words.data(), words.size(), false);
  return ir && ModuleReflection(*ir, semantics, facts, bitFields)
                   .Collect(stage, entry, environment, error);
}
} // namespace radray_dxc
