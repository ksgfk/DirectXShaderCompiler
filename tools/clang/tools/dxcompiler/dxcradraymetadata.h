// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "dxc/radray_metadata.h"
#include "dxc/radray_metadata_internal.h"
#include <map>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace llvm {
class Type;
}
namespace hlsl {
class DxilModule;
class DxilFieldAnnotation;
class CompType;
namespace DXIL {
enum class ResourceClass;
}
} // namespace hlsl
namespace radray_dxc {
using std::string;
using std::vector;
namespace wire = radray::shader::metadata;
using ShaderStage = wire::Stage;
using MetadataBindingKind = wire::BindingKind;
using MetadataBindingPlacement = wire::Placement;
using MetadataPolicyKind = wire::ParameterKind;
using wire::NotApplicable;
using wire::Unknown;

constexpr uint32_t kMetadataScalarNone = uint32_t(wire::Scalar::Unknown);
constexpr uint32_t kMetadataScalarFloat = uint32_t(wire::Scalar::Float);
constexpr uint32_t kMetadataScalarSint = uint32_t(wire::Scalar::Sint);
constexpr uint32_t kMetadataScalarUint = uint32_t(wire::Scalar::Uint);
constexpr uint32_t kMetadataScalarBool = uint32_t(wire::Scalar::Bool);
constexpr uint32_t kMetadataTypeFlagRowMajor = wire::RowMajor;
struct Hash128 {
  uint8_t Bytes[16]{};
};

using MetadataRootConstantFact = MetadataPushFact;
using MetadataPolicyParameter = MetadataParameterFact;

// References are module-local until the encoder joins the tables.
struct MetadataFacts : MetadataTables {
  MetadataFacts() { Modules.resize(1); }
  MetadataModuleFact &Module() { return Modules.front(); }

  vector<uint8_t> SerializedRootSignature;
  Hash128 RootSignatureHash{};
  bool HasRootSignature{false};
};

struct StageOutput {
  vector<uint8_t> Bytecode;
  vector<uint8_t> RootSignature;
  MetadataFacts Facts;
};

struct Diagnostic {
  uint32_t Code;
  string Message;
};

inline constexpr uint64_t kMetadataToolchainIdentity = 0x00000000010a021bull;
void AppendU32(vector<uint8_t> &output, uint32_t value);
void AppendString(vector<uint8_t> &output, std::string_view value);
void AppendBytes(vector<uint8_t> &output, const vector<uint8_t> &bytes);
uint32_t MetadataStageBitFor(ShaderStage stage) noexcept;
using VertexSemantics = std::map<uint32_t, std::pair<string, uint32_t>>;

uint32_t ScalarKindFromCompType(const hlsl::CompType &compType) noexcept;
uint32_t DxilRegisterClass(hlsl::DXIL::ResourceClass resourceClass) noexcept;
using DxilTypeIndex =
    std::function<uint32_t(llvm::Type *, const hlsl::DxilFieldAnnotation *)>;
void CollectDxilEntries(hlsl::DxilModule &dxil, MetadataFacts &facts,
                        const DxilTypeIndex &typeIndex);
bool FinishDxil(StageOutput &out, bool library,
                vector<Diagnostic> &diagnostics);
struct SpirvBitField {
  string Name;
  uint32_t Offset;
  uint32_t Width;
};
using SpirvBitFields =
    std::map<std::pair<string, uint32_t>, vector<SpirvBitField>>;
bool ReflectSpirv(const vector<uint8_t> &bytes, ShaderStage stage,
                  const string &entry, const VertexSemantics &semantics,
                  uint32_t environment, MetadataFacts &facts, string &error,
                  const SpirvBitFields &bitFields = {});
bool operator==(const Hash128 &lhs, const Hash128 &rhs) noexcept;
Hash128 Digest(const vector<uint8_t> &bytes, uint64_t salt) noexcept;
bool BuildMetadata(const Hash128 &contract, uint32_t target, uint32_t flags,
                   vector<StageOutput> &modules,
                   vector<Diagnostic> &diagnostics, vector<uint8_t> &metadata);
bool CheckLayouts(const vector<StageOutput> &left,
                  const vector<StageOutput> &right, bool crossTarget, bool full,
                  vector<Diagnostic> &diagnostics);
} // namespace radray_dxc
