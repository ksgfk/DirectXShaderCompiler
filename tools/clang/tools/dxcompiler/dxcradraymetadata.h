#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace radray_dxc {
using std::string;
using std::vector;

constexpr uint32_t kMetadataScalarNone = 0;
constexpr uint32_t kMetadataScalarFloat = 1;
constexpr uint32_t kMetadataScalarSint = 2;
constexpr uint32_t kMetadataScalarUint = 3;
constexpr uint32_t kMetadataScalarBool = 4;
constexpr uint32_t kMetadataTypeFlagRowMajor = 0x1u;
struct Hash128 {
  uint8_t Bytes[16]{};
};

enum class ShaderStage : uint8_t { Vertex = 0, Pixel = 1, Compute = 2 };
constexpr uint32_t kMetadataNoParent = 0xffffffffu;
constexpr uint32_t kMetadataNoType = 0xffffffffu;

// Logical resource kind. Derived from the HLSL declaration type in the AST, so
// both lanes publish the same kind for the same declaration by construction; a
// lane's lowered form is only used to cross-check this value.
enum class MetadataBindingKind : uint32_t {
  Unknown = 0,
  CBuffer = 1,
  TypedBuffer = 2,
  RWTypedBuffer = 3,
  StructuredBuffer = 4,
  RWStructuredBuffer = 5,
  RawBuffer = 6,
  RWRawBuffer = 7,
  Texture = 8,
  RWTexture = 9,
  Sampler = 10,
  InputAttachment = 11,
};

// Where the RootSignature policy places a declaration. Table is also the value
// published when the source declares no policy at all.
enum class MetadataBindingPlacement : uint32_t {
  Table = 0,
  RootDescriptor = 1,
  StaticSampler = 2,
};

constexpr uint32_t kMetadataNoSampler = 0xffffffffu;

struct MetadataBindingFact {
  string Name;
  uint32_t Group{0};
  uint32_t Binding{0};
  uint32_t RegisterClass{0};
  uint32_t Type{0};
  uint32_t Count{1};
  uint32_t StageMask{0};
  uint32_t Flags{0};
  uint32_t Placement{static_cast<uint32_t>(MetadataBindingPlacement::Table)};
  // Index into MetadataFacts::Samplers. Only the SPIR-V lane fills it: a D3
  // static sampler stays inside the serialized RootSignature carrier.
  uint32_t SamplerIndex{kMetadataNoSampler};
  // Lane-local root struct that owns this declaration's CPU payload.
  uint32_t TypeIndex{kMetadataNoType};
  // The declaration's D3 register, recorded on both lanes. It is not published
  // on the wire; it exists so the cross-stage merge can reject a declaration
  // whose register depends on the stage, which would make one name describe
  // different resources on the two targets.
  bool HasDeclarationRegister{false};
  uint32_t DeclarationRegisterSpace{0};
  uint32_t DeclarationRegisterNumber{0};
  uint32_t BufferByteSize{0};
  uint32_t InputAttachmentIndex{0}, InputScalarKind{0};
  bool MultisampledInput{false};
};

// Immutable sampler state in Vulkan semantics. The numeric values mirror the
// Vulkan enums so the consumer needs no translation table; the D3 static
// sampler state is translated here because the policy mapping is compiler
// owned.
struct MetadataSamplerFact {
  uint32_t MagFilter{0};
  uint32_t MinFilter{0};
  uint32_t MipmapMode{0};
  uint32_t AddressModeU{0};
  uint32_t AddressModeV{0};
  uint32_t AddressModeW{0};
  float MipLodBias{0.0f};
  uint32_t AnisotropyEnable{0};
  float MaxAnisotropy{0.0f};
  uint32_t CompareEnable{0};
  uint32_t CompareOp{0};
  float MinLod{0.0f};
  float MaxLod{0.0f};
  uint32_t BorderColor{0};
  uint32_t ReductionMode{0};
  uint32_t Flags{0};
};

struct MetadataTypeFact {
  string Name;
  uint32_t ParentIndex{kMetadataNoParent};
  uint32_t Kind{0};
  uint32_t ElementCount{1};
  uint32_t Offset{0};
  uint32_t Size{0};
  uint32_t Stride{0};
  uint32_t Flags{0};
  uint32_t TypeIndex{kMetadataNoType};
  string UnderlyingType;
  uint32_t ScalarKind{kMetadataScalarNone};
  uint32_t RowCount{1};
  uint32_t ColumnCount{1};
  uint32_t ElementKind{0};
  uint32_t ElementSize{0};
  uint32_t MatrixStride{0};
};

struct MetadataRootConstantFact {
  // Canonical declaration name. Push handles are built from it, so it is part
  // of the wire payload rather than a compiler-internal label.
  string Name;
  uint32_t RegisterSpace{0};
  uint32_t Register{0};
  uint32_t Offset{0};
  uint32_t Size{0};
  uint32_t StageMask{0};
  uint32_t Flags{0};
  // Lane-local root struct for the payload, or no type for policy-only facts.
  uint32_t TypeIndex{kMetadataNoType};
};

struct MetadataVertexInputFact {
  string Semantic;
  uint32_t SemanticIndex{0};
  uint32_t Location{0};
  uint32_t ComponentType{0};
  uint32_t ComponentCount{0};
  uint32_t Flags{0};
};

struct MetadataFacts {
  vector<MetadataBindingFact> Bindings;
  vector<MetadataTypeFact> Types;
  vector<MetadataRootConstantFact> RootConstants;
  vector<MetadataVertexInputFact> VertexInputs;
  // Immutable sampler states, in RootSignature static sampler order. SPIR-V
  // only: the DXIL lane keeps the serialized carrier as its single authority.
  vector<MetadataSamplerFact> Samplers;
  vector<uint8_t> SerializedRootSignature;
  Hash128 RootSignatureHash{};
  bool HasRootSignature{false};
};

uint32_t MetadataStageBitFor(ShaderStage stage) noexcept;
MetadataBindingFact *AddMetadataBinding(MetadataFacts &facts, string name,
                                        uint32_t group, uint32_t binding,
                                        MetadataBindingKind kind,
                                        uint32_t count, ShaderStage stage,
                                        uint32_t flags = 0);
using VertexSemantics = std::map<uint32_t, std::pair<string, uint32_t>>;

bool ImportSpirvStage(const vector<uint8_t> &bytes, ShaderStage stage,
                      string &entry, const VertexSemantics &semantics,
                      MetadataFacts &facts, string &error);
} // namespace radray_dxc
