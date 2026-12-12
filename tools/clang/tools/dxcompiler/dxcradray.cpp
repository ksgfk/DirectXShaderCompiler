///////////////////////////////////////////////////////////////////////////////
//                                                                           //
// dxcradray.cpp                                                             //
// Copyright (C) Microsoft Corporation. All rights reserved.                 //
//                                                                           //
// Implements the RadRay-owned DXC extension factory, wire parser, and       //
// compiler-owned result lifetime.                                           //
//                                                                           //
///////////////////////////////////////////////////////////////////////////////

#include "dxc/Support/Global.h"
#include "dxc/Support/Unicode.h"
#include "dxc/Support/microcom.h"
#include "dxc/dxcapi_radrayext.h"
#include "dxcompilerobj_radray.h"

#ifdef interface
#undef interface
#endif

#include "clang/AST/Attr.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/HlslTypes.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/DiagnosticIDs.h"
#include "clang/Basic/DiagnosticOptions.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/MultiplexConsumer.h"
#include "clang/Lex/LiteralSupport.h"
#include "clang/Lex/PPCallbacks.h"
#include "clang/Lex/Pragma.h"
#include "clang/Lex/Preprocessor.h"
#include "clang/Parse/ParseHLSL.h"

#include "dxc/DXIL/DxilCBuffer.h"
#include "dxc/DXIL/DxilModule.h"
#include "dxc/DXIL/DxilResource.h"
#include "dxc/DXIL/DxilSampler.h"
#include "dxc/DXIL/DxilShaderModel.h"
#include "dxc/DXIL/DxilSignature.h"
#include "dxc/DXIL/DxilSignatureElement.h"
#include "dxc/DXIL/DxilTypeSystem.h"
#include "dxc/DxilContainer/DxilContainer.h"
#include "dxc/DxilRootSignature/DxilRootSignature.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/Casting.h"

#ifdef ENABLE_SPIRV_CODEGEN
#include "DeclResultIdMapper.h"
#include "SpirvEmitter.h"
#include "StageVar.h"
#include "clang/SPIRV/SpirvInstruction.h"
#include "clang/SPIRV/SpirvModule.h"
#include "clang/SPIRV/SpirvType.h"
#endif

#include "dxcradraymetadata.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

HRESULT CreateDxcCompiler(REFIID riid, _Out_ LPVOID *ppv);
HRESULT CreateDxcUtils(REFIID riid, _Out_ LPVOID *ppv);

namespace radray_dxc {

using radray::shader::IRadRayDxcCompiler;
using radray::shader::IRadRayDxcResult;
using radray::shader::RadRayDxcAbiInfo;
using radray::shader::RadRayDxcBlobView;
using radray::shader::RadRayDxcCompileStatus;
using radray::shader::RadRayDxcDiagnosticView;
using radray::shader::RadRayDxcHash128;
using radray::shader::RadRayDxcIncludePathListView;
using radray::shader::RadRayDxcLaneView;
using radray::shader::RadRayDxcTarget;
using std::array;
using std::string;
using std::string_view;
using std::vector;
using std::wstring;

// Toolchain identity gates artifact trust on the RadRay side. Bump both values
// together whenever compiler output semantics change, then regenerate goldens.
constexpr uint8_t kToolchainIdentity[16] = {0x1b, 0x02, 0x0a, 0x01, 0x72, 0x61,
                                            0x64, 0x72, 0x61, 0x79, 0x2d, 0x31,
                                            0x2e, 0x31, 0x30, 0x00};
constexpr uint32_t kMaxCollectionCount = 4096;

bool operator==(const Hash128 &lhs, const Hash128 &rhs) noexcept {
  return std::memcmp(lhs.Bytes, rhs.Bytes, sizeof(lhs.Bytes)) == 0;
}

bool IsZero(const Hash128 &value) noexcept {
  for (const uint8_t byte : value.Bytes) {
    if (byte != 0)
      return false;
  }
  return true;
}

void HashByte(uint64_t &first, uint64_t &second, uint8_t value) noexcept {
  first ^= value;
  first *= 1099511628211ull;
  second ^= static_cast<uint64_t>(value) + 0x9e3779b97f4a7c15ull;
  second *= 14029467366897019727ull;
}

Hash128 Digest(const vector<uint8_t> &bytes, uint64_t salt) noexcept {
  uint64_t first = 1469598103934665603ull ^ salt;
  uint64_t second = 1099511628211ull + salt;
  for (const uint8_t byte : bytes)
    HashByte(first, second, byte);
  Hash128 result{};
  for (uint32_t index = 0; index < 8; ++index) {
    result.Bytes[index] = static_cast<uint8_t>(first >> (index * 8));
    result.Bytes[index + 8] = static_cast<uint8_t>(second >> (index * 8));
  }
  return result;
}

void AppendByte(vector<uint8_t> &output, uint8_t value) {
  output.push_back(value);
}

void AppendU16(vector<uint8_t> &output, uint16_t value) {
  AppendByte(output, static_cast<uint8_t>(value));
  AppendByte(output, static_cast<uint8_t>(value >> 8));
}

void AppendU32(vector<uint8_t> &output, uint32_t value) {
  AppendByte(output, static_cast<uint8_t>(value));
  AppendByte(output, static_cast<uint8_t>(value >> 8));
  AppendByte(output, static_cast<uint8_t>(value >> 16));
  AppendByte(output, static_cast<uint8_t>(value >> 24));
}

void AppendBytes(vector<uint8_t> &output, const vector<uint8_t> &value) {
  output.insert(output.end(), value.begin(), value.end());
}

void AppendString(vector<uint8_t> &output, string_view value) {
  AppendU32(output, static_cast<uint32_t>(value.size()));
  output.insert(output.end(), value.begin(), value.end());
}

class WireReader {
public:
  explicit WireReader(RadRayDxcBlobView view)
      : _data(view.Data), _size(view.Size) {}

  bool ReadU8(uint8_t &value) noexcept {
    if (_offset >= _size)
      return false;
    value = _data[_offset++];
    return true;
  }

  bool ReadU16(uint16_t &value) noexcept {
    uint8_t first = 0;
    uint8_t second = 0;
    if (!ReadU8(first) || !ReadU8(second))
      return false;
    value = static_cast<uint16_t>(first | (static_cast<uint16_t>(second) << 8));
    return true;
  }

  bool ReadU32(uint32_t &value) noexcept {
    uint8_t bytes[4]{};
    for (uint8_t &byte : bytes) {
      if (!ReadU8(byte))
        return false;
    }
    value = static_cast<uint32_t>(bytes[0]) |
            (static_cast<uint32_t>(bytes[1]) << 8) |
            (static_cast<uint32_t>(bytes[2]) << 16) |
            (static_cast<uint32_t>(bytes[3]) << 24);
    return true;
  }

  bool ReadBytes(vector<uint8_t> &value) {
    uint32_t size = 0;
    if (!ReadU32(size) || size > Remaining())
      return false;
    value.assign(_data + _offset, _data + _offset + size);
    _offset += size;
    return true;
  }

  bool ReadString(string &value) {
    uint32_t size = 0;
    if (!ReadU32(size) || size > Remaining())
      return false;
    value.assign(reinterpret_cast<const char *>(_data + _offset), size);
    _offset += size;
    return true;
  }

  bool ReadHash(Hash128 &value) noexcept {
    if (Remaining() < sizeof(value.Bytes))
      return false;
    std::memcpy(value.Bytes, _data + _offset, sizeof(value.Bytes));
    _offset += sizeof(value.Bytes);
    return true;
  }

  size_t Remaining() const noexcept { return _size - _offset; }

private:
  const uint8_t *_data{nullptr};
  size_t _size{0};
  size_t _offset{0};
};

bool IsLogicalSourceName(string_view value) noexcept {
  if (value.empty() || value.front() == '/' || value.front() == '\\' ||
      (value.size() > 1 && value[1] == ':')) {
    return false;
  }
  size_t begin = 0;
  while (begin < value.size()) {
    const size_t separator = value.find('/', begin);
    const size_t end =
        separator == string_view::npos ? value.size() : separator;
    const string_view segment = value.substr(begin, end - begin);
    if (segment.empty() || segment == "." || segment == ".." ||
        segment.find('\\') != string_view::npos) {
      return false;
    }
    if (separator == string_view::npos)
      break;
    begin = separator + 1;
  }
  return true;
}

struct NameValue {
  string Name;
  string Value;
};

struct DiscoveryRequest {
  string SourceName;
  vector<uint8_t> RootSource;
  vector<NameValue> Defines;
  uint8_t Targets{0};
  uint32_t ShaderModel{60};
  uint8_t Optimize{1};
  uint8_t DebugInfo{0};
  uint8_t AllResourcesBound{0};
  uint8_t WarningPolicy{0};
  uint32_t SpirvTargetEnv{0};
  uint32_t HlslVersion{2021};
  bool Full{false};
  bool Enable16BitTypes{false};
  ShaderStage Stage{ShaderStage::All};
  string Entry;
};

struct CompileRequest : DiscoveryRequest {
  vector<NameValue> Assignments;
  Hash128 ExpectedContract{};
};

bool ReadSelection(WireReader &reader, DiscoveryRequest &request) {
  uint8_t full, enable16, stage, reserved;
  if (!reader.ReadU8(full) || full > 1 || !reader.ReadU8(enable16) ||
      enable16 > 1 || !reader.ReadU8(stage) || !reader.ReadU8(reserved) ||
      reserved || !reader.ReadString(request.Entry) ||
      request.Entry.find(char(0)) != string::npos)
    return false;
  request.Full = full != 0;
  request.Enable16BitTypes = enable16 != 0;
  request.Stage = static_cast<ShaderStage>(stage);
  if (request.Stage == ShaderStage::All ||
      request.Stage == ShaderStage::Library)
    return request.Entry.empty();
  return request.Full && request.Stage <= ShaderStage::Amplification &&
         !request.Entry.empty();
}

bool ReadNameValues(WireReader &reader, vector<NameValue> &values) {
  uint32_t count = 0;
  if (!reader.ReadU32(count) || count > kMaxCollectionCount)
    return false;
  values.reserve(count);
  for (uint32_t index = 0; index < count; ++index) {
    NameValue value;
    if (!reader.ReadString(value.Name) || !reader.ReadString(value.Value) ||
        value.Name.empty()) {
      return false;
    }
    values.push_back(std::move(value));
  }
  return true;
}

bool HasDuplicateNames(const vector<NameValue> &values) noexcept {
  for (size_t left = 0; left < values.size(); ++left) {
    for (size_t right = left + 1; right < values.size(); ++right) {
      if (values[left].Name == values[right].Name)
        return true;
    }
  }
  return false;
}

const hlsl::ShaderModel *LookupShaderModel(const char *stage,
                                           uint32_t encoded) {
  // The wire stores the major digit followed by the decimal minor (69, 610).
  string version = std::to_string(encoded);
  version.insert(1, "_");
  return hlsl::ShaderModel::GetByName(string(stage) + "_" + version);
}

// Reject policy fields the compiler does not honor instead of silently
// ignoring them; every accepted value must change compiler behavior.
bool ValidateCompilePolicy(uint32_t shaderModel, uint8_t optimize,
                           uint8_t debugInfo, uint8_t allResourcesBound,
                           uint8_t warningPolicy, uint32_t spirvTargetEnv,
                           uint32_t hlslVersion, bool enable16, string &error) {
  // A concrete stage excludes the offline library profile, lib_6_x.
  if (!LookupShaderModel("cs", shaderModel)->IsValidForDxil()) {
    error = "compile policy requests an unsupported shader model";
    return false;
  }
  if (optimize > 1 || debugInfo > 1 || allResourcesBound > 1) {
    error = "compile policy boolean field is out of range";
    return false;
  }
  if (warningPolicy > 1) {
    error = "compile policy warning policy is out of range";
    return false;
  }
  if (spirvTargetEnv > 1) {
    error = "compile policy requests an unsupported SPIR-V target environment";
    return false;
  }
  if (hlslVersion != 2016 && hlslVersion != 2017 && hlslVersion != 2018 &&
      hlslVersion != 2021 &&
      hlslVersion != radray::shader::kRadRayDxcHlsl202x) {
    error = "compile policy requests an unsupported HLSL version";
    return false;
  }
  if (enable16 && (shaderModel < 62 || hlslVersion < 2018)) {
    error = "16-bit types require shader model 6.2 and HLSL 2018 or later";
    return false;
  }
  return true;
}

bool ReadCompileRequest(RadRayDxcBlobView view, CompileRequest &request,
                        string &error) {
  WireReader reader{view};
  uint32_t magic = 0;
  uint16_t schema = 0;
  if (!reader.ReadU32(magic) || !reader.ReadU16(schema) ||
      magic != radray::shader::kRadRayDxcShaderWireMagic ||
      schema != radray::shader::kRadRayDxcShaderWireSchemaVersion) {
    error = "compile request wire header is invalid";
    return false;
  }
  if (!reader.ReadString(request.SourceName) ||
      !reader.ReadBytes(request.RootSource) ||
      !IsLogicalSourceName(request.SourceName) || request.RootSource.empty()) {
    error = "compile request source identity or root source is invalid";
    return false;
  }
  if (!reader.ReadU8(request.Targets) || request.Targets == 0 ||
      (request.Targets & ~uint8_t{3}) != 0 ||
      !reader.ReadU32(request.ShaderModel) ||
      !reader.ReadU8(request.Optimize) || !reader.ReadU8(request.DebugInfo) ||
      !reader.ReadU8(request.AllResourcesBound) ||
      !reader.ReadU8(request.WarningPolicy) ||
      !reader.ReadU32(request.SpirvTargetEnv) ||
      !reader.ReadU32(request.HlslVersion) || !ReadSelection(reader, request) ||
      !reader.ReadHash(request.ExpectedContract) ||
      !ReadNameValues(reader, request.Defines) ||
      !ReadNameValues(reader, request.Assignments) || reader.Remaining() != 0) {
    error = "compile request policy or collection payload is invalid";
    return false;
  }
  if (HasDuplicateNames(request.Defines) ||
      HasDuplicateNames(request.Assignments)) {
    error = "compile request contains duplicate define or assignment names";
    return false;
  }
  if (!ValidateCompilePolicy(request.ShaderModel, request.Optimize,
                             request.DebugInfo, request.AllResourcesBound,
                             request.WarningPolicy, request.SpirvTargetEnv,
                             request.HlslVersion, request.Enable16BitTypes,
                             error)) {
    return false;
  }
  return true;
}

bool ReadDiscoveryRequest(RadRayDxcBlobView view, DiscoveryRequest &request,
                          string &error) {
  WireReader reader{view};
  uint32_t magic = 0;
  uint16_t schema = 0;
  if (!reader.ReadU32(magic) || !reader.ReadU16(schema) ||
      magic != radray::shader::kRadRayDxcDiscoveryWireMagic ||
      schema != radray::shader::kRadRayDxcDiscoveryWireSchemaVersion ||
      !reader.ReadString(request.SourceName) ||
      !reader.ReadBytes(request.RootSource) ||
      !IsLogicalSourceName(request.SourceName) || request.RootSource.empty() ||
      !reader.ReadU8(request.Targets) || request.Targets == 0 ||
      (request.Targets & ~uint8_t{3}) != 0 ||
      !reader.ReadU32(request.ShaderModel) ||
      !reader.ReadU8(request.Optimize) || !reader.ReadU8(request.DebugInfo) ||
      !reader.ReadU8(request.AllResourcesBound) ||
      !reader.ReadU8(request.WarningPolicy) ||
      !reader.ReadU32(request.SpirvTargetEnv) ||
      !reader.ReadU32(request.HlslVersion) || !ReadSelection(reader, request) ||
      !ReadNameValues(reader, request.Defines) || reader.Remaining() != 0) {
    error = "discovery request wire payload is invalid";
    return false;
  }
  if (HasDuplicateNames(request.Defines)) {
    error = "discovery request contains duplicate define names";
    return false;
  }
  if (!ValidateCompilePolicy(request.ShaderModel, request.Optimize,
                             request.DebugInfo, request.AllResourcesBound,
                             request.WarningPolicy, request.SpirvTargetEnv,
                             request.HlslVersion, request.Enable16BitTypes,
                             error)) {
    return false;
  }
  return true;
}

DiscoveryRequest MakeDiscoveryRequest(const CompileRequest &request) {
  return request;
}

enum class ShaderKind : uint8_t { Graphics = 0, Compute = 1, Library = 2 };

struct KeywordGroup {
  string Name;
  vector<string> Values;
};

struct EntryPoint {
  string Name;
  ShaderStage Stage{ShaderStage::Vertex};
};

struct ContractData {
  ShaderKind Kind{ShaderKind::Graphics};
  vector<KeywordGroup> KeywordGroups;
  vector<EntryPoint> EntryPoints;
  Hash128 Hash{};
};

// Source-only information, joined to live target resources after lowering.
struct MetadataDeclarationFact {
  string Name, BaseName, UserType;
  uint32_t Kind{0}, Count{1};
  bool HasRegister{false};
  uint32_t RegisterSpace{0}, RegisterNumber{0};
  bool HasVkPushConstant{false}, Combined{false};
  uint32_t InputAttachmentIndex{Unknown};
  uint32_t Set{Unknown}, Binding{Unknown}, CounterBinding{Unknown};
  uint32_t Components{Unknown}, SampleCount{Unknown};
  uint32_t ScalarKind{0}, BitWidth{Unknown}, Access{0};
  vector<uint32_t> Dimensions;
};

struct SourceSlot {
  string Name, NativeName;
  uint32_t Set, Binding;
  bool Counter, Heap;
};

struct SourceSemantic {
  string Entry, Name, Semantic;
  uint32_t Storage, Location, Component, Index, Builtin, SemanticIndex;
};

struct TypeShape {
  uint32_t ScalarKind{kMetadataScalarNone};
  uint32_t RowCount{1};
  uint32_t ColumnCount{1};
  uint32_t Flags{0};
};

struct MetadataFieldDeclarationFact {
  string Parent;
  string Name;
  vector<uint32_t> Extents;
  uint32_t ScalarKind = kMetadataScalarNone;
  uint32_t BitCount = NotApplicable;
  uint32_t PayloadAccess = NotApplicable;
};

Hash128 MakeContractHash(const ContractData &contract);

class RadRayContractCollector;

class RadRayContractPPCallbacks final : public clang::PPCallbacks {
public:
  explicit RadRayContractPPCallbacks(RadRayContractCollector &collector)
      : _collector(collector) {}

  void If(clang::SourceLocation, clang::SourceRange,
          ConditionValueKind) override;
  void Ifdef(clang::SourceLocation, const clang::Token &,
             const clang::MacroDefinition &) override;
  void Ifndef(clang::SourceLocation, const clang::Token &,
              const clang::MacroDefinition &) override;
  void Endif(clang::SourceLocation, clang::SourceLocation) override;

private:
  RadRayContractCollector &_collector;
};

class RadRayKeywordPragmaHandler final : public clang::PragmaHandler {
public:
  explicit RadRayKeywordPragmaHandler(RadRayContractCollector &collector)
      : clang::PragmaHandler("radray_keyword_group"), _collector(collector) {}

  void HandlePragma(clang::Preprocessor &pp,
                    clang::PragmaIntroducerKind introducer,
                    clang::Token &firstToken) override;

private:
  RadRayContractCollector &_collector;
};

// Captures the RootSignature parser's messages instead of letting them reach
// the compile. The DXIL lane already reports them through codegen, so routing
// them here keeps one stable RadRay diagnostic code per failure and avoids a
// duplicate message, while still surfacing the parser's detail.
class RadRayRootSignatureDiagnosticConsumer final
    : public clang::DiagnosticConsumer {
public:
  void HandleDiagnostic(clang::DiagnosticsEngine::Level level,
                        const clang::Diagnostic &info) override {
    clang::DiagnosticConsumer::HandleDiagnostic(level, info);
    if (level != clang::DiagnosticsEngine::Error &&
        level != clang::DiagnosticsEngine::Fatal)
      return;
    llvm::SmallString<256> text;
    info.FormatDiagnostic(text);
    if (!_message.empty())
      _message += "; ";
    _message.append(text.begin(), text.end());
  }

  const string &Message() const noexcept { return _message; }

private:
  string _message;
};

class RadRayContractAstVisitor
    : public clang::RecursiveASTVisitor<RadRayContractAstVisitor> {
public:
  explicit RadRayContractAstVisitor(RadRayContractCollector &collector)
      : _collector(collector) {}

  bool VisitFunctionDecl(clang::FunctionDecl *decl);
  bool VisitVarDecl(clang::VarDecl *decl);
  bool VisitFieldDecl(clang::FieldDecl *decl);
  bool VisitHLSLBufferDecl(clang::HLSLBufferDecl *decl);

private:
  RadRayContractCollector &_collector;
  vector<const clang::FunctionDecl *> _seen;
};

class RadRayContractConsumer final : public clang::ASTConsumer {
public:
  explicit RadRayContractConsumer(RadRayContractCollector &collector)
      : _collector(collector) {}

  void HandleTranslationUnit(clang::ASTContext &context) override;

private:
  RadRayContractCollector &_collector;
};

class RadRayContractCollector final {
public:
  explicit RadRayContractCollector(
      string sourceName, RadRayDxcTarget target = RadRayDxcTarget::DXIL,
      ShaderStage stage = ShaderStage::Vertex, bool full = false,
      string entry = {}, bool syntaxOnly = false)
      : _sourceName(std::move(sourceName)), _target(target), _stage(stage),
        _full(full), _selected(std::move(entry)), _syntaxOnly(syntaxOnly) {}

  void Install(clang::Preprocessor &pp) {
    _sourceManager = &pp.getSourceManager();
    pp.AddPragmaHandler(new RadRayKeywordPragmaHandler(*this));
    pp.addPPCallbacks(std::make_unique<RadRayContractPPCallbacks>(*this));
  }

  void AddKeywordGroup(KeywordGroup group, clang::SourceLocation location,
                       bool isMainFile, uint32_t conditionDepth);
  void AddEntry(clang::FunctionDecl &decl, string stage);
  void RecordDeclaration(const clang::NamedDecl &decl, MetadataBindingKind kind,
                         uint32_t count);
  void RecordField(const clang::NamedDecl &decl, clang::QualType type,
                   string parent);
  void RecordRootSignature(const clang::FunctionDecl &decl,
                           const clang::HLSLRootSignatureAttr &attribute);
  const MetadataDeclarationFact *FindDeclaration(string_view name) const {
    for (const MetadataDeclarationFact &declaration : _declarations)
      if (declaration.Name == name)
        return &declaration;
    return nullptr;
  }
  bool HasRootSignaturePolicy() const noexcept { return _hasRootSignature; }
  const vector<uint8_t> &SerializedRootSignature() const noexcept {
    return _rootSignatureBytes;
  }
  void EnterCondition(clang::SourceLocation location) {
    _conditionStarts.push_back(location);
    ++_conditionDepth;
  }
  void LeaveCondition(clang::SourceLocation location) {
    if (!_conditionStarts.empty()) {
      _conditions.emplace_back(_conditionStarts.back(), location);
      _conditionStarts.pop_back();
    }
    if (_conditionDepth != 0)
      --_conditionDepth;
  }
  uint32_t ConditionDepth() const noexcept { return _conditionDepth; }
  bool IsInCondition(clang::SourceLocation location) const;
  void AddDiagnostic(uint32_t code, string message) {
    const bool advisory =
        _full && (code == 2104 || code == 2105 || code == 2117 ||
                  (code >= 2120 && code <= 2124));
    (advisory ? _warnings : _diagnostics).push_back({code, std::move(message)});
  }

  void AttachFieldDeclarations() {
    // A bare member name isn't sufficient to identify its declaration.
    // Leave ambiguous source attributes unknown.
    std::map<std::pair<string, string>, const MetadataFieldDeclarationFact *>
        byName;
    for (const auto &field : _fields) {
      auto it =
          byName.emplace(std::make_pair(field.Parent, field.Name), &field);
      if (!it.second)
        it.first->second = nullptr;
    }
    for (auto &type : _metadata.Types) {
      if (type.ParentIndex == Unknown || type.Name.empty())
        continue;
      const auto &owner = _metadata.Types[type.ParentIndex];
      auto it = byName.find({owner.Name, type.Name});
      if (it != byName.end() && it->second) {
        type.SourceScalarKind = it->second->ScalarKind;
        type.SourceBitCount = it->second->BitCount;
        if (type.PayloadAccess == NotApplicable &&
            it->second->PayloadAccess != NotApplicable) {
          type.PayloadAccess = it->second->PayloadAccess;
          type.PayloadAccessOrigin = uint32_t(wire::Origin::Source);
        }
      }
    }
  }

  void VisitAst(clang::ASTContext &context) {
    RadRayContractAstVisitor visitor(*this);
    visitor.TraverseDecl(context.getTranslationUnitDecl());
  }

  bool Finalize(ContractData &contract, vector<Diagnostic> &diagnostics) const;

  void PublishRootSignatures();

  bool AppendDiagnostics(vector<Diagnostic> &diagnostics) const {
    diagnostics.insert(diagnostics.end(), _warnings.begin(), _warnings.end());
    diagnostics.insert(diagnostics.end(), _diagnostics.begin(),
                       _diagnostics.end());
    return _diagnostics.empty();
  }

  const MetadataFacts &Metadata() const noexcept { return _metadata; }
  void CollectDxilModule(llvm::Module &module);
#ifdef ENABLE_SPIRV_CODEGEN
  void CollectSpirvAction(clang::EmitSpirvAction &action);
  bool FinishSpirv(const vector<uint8_t> &bytes, uint32_t environment);
#endif

private:
  friend class RadRayContractPPCallbacks;
  friend class RadRayKeywordPragmaHandler;
  friend class RadRayContractAstVisitor;

  bool
  FlattenRootSignaturePolicy(const hlsl::DxilVersionedRootSignatureDesc &desc);
  string _sourceName;
  vector<KeywordGroup> _keywordGroups;
  vector<EntryPoint> _entryPoints;
  vector<Diagnostic> _diagnostics, _warnings;
  std::map<string, vector<uint8_t>> _entryRoots;
  clang::SourceManager *_sourceManager{nullptr};
  vector<clang::SourceLocation> _conditionStarts;
  vector<std::pair<clang::SourceLocation, clang::SourceLocation>> _conditions;
  uint32_t _conditionDepth{0};
  RadRayDxcTarget _target{RadRayDxcTarget::DXIL};
  ShaderStage _stage{ShaderStage::Vertex};
  bool _full;
  string _selected;
  bool _syntaxOnly;
  MetadataFacts _metadata;
  // AST-owned policy frontend state. Both lanes read exactly these facts, so a
  // lane never needs a second compile to learn the policy.
  vector<MetadataDeclarationFact> _declarations;
  vector<MetadataFieldDeclarationFact> _fields;
  vector<MetadataPolicyParameter> _policy;
  vector<MetadataSamplerFact> _policySamplers;
  string _rootSignatureSource;
  vector<uint8_t> _rootSignatureBytes;
  Hash128 _rootSignatureHash{};
  bool _hasRootSignatureSource{false};
  bool _hasRootSignature{false};
#ifdef ENABLE_SPIRV_CODEGEN
  std::map<string, vector<MetadataPropertyFact>> _entryProperties;
  SpirvBitFields _bitFields;
  vector<SourceSlot> _slots;
  vector<SourceSemantic> _semantics;
#endif
};

void RadRayContractPPCallbacks::If(clang::SourceLocation location,
                                   clang::SourceRange, ConditionValueKind) {
  _collector.EnterCondition(location);
}

void RadRayContractPPCallbacks::Ifdef(clang::SourceLocation location,
                                      const clang::Token &,
                                      const clang::MacroDefinition &) {
  _collector.EnterCondition(location);
}

void RadRayContractPPCallbacks::Ifndef(clang::SourceLocation location,
                                       const clang::Token &,
                                       const clang::MacroDefinition &) {
  _collector.EnterCondition(location);
}

void RadRayContractPPCallbacks::Endif(clang::SourceLocation location,
                                      clang::SourceLocation) {
  _collector.LeaveCondition(location);
}

void RadRayKeywordPragmaHandler::HandlePragma(clang::Preprocessor &pp,
                                              clang::PragmaIntroducerKind,
                                              clang::Token &firstToken) {
  const clang::SourceLocation location = firstToken.getLocation();
  const bool isMainFile = pp.getSourceManager().isWrittenInMainFile(location);
  const uint32_t conditionDepth = _collector.ConditionDepth();

  clang::Token token;
  pp.LexUnexpandedToken(token);
  if (token.isNot(clang::tok::identifier)) {
    _collector.AddDiagnostic(3, "keyword group pragma is malformed");
    pp.DiscardUntilEndOfDirective();
    return;
  }

  KeywordGroup group;
  group.Name = token.getIdentifierInfo()->getName().str();
  while (true) {
    pp.LexUnexpandedToken(token);
    if (token.is(clang::tok::eod))
      break;
    if (token.isNot(clang::tok::string_literal)) {
      _collector.AddDiagnostic(3, "keyword group pragma is malformed");
      pp.DiscardUntilEndOfDirective();
      return;
    }
    clang::StringLiteralParser parser(llvm::ArrayRef<clang::Token>(&token, 1),
                                      pp);
    if (parser.hadError || !parser.isAscii() || parser.GetString().empty()) {
      _collector.AddDiagnostic(3, "keyword group pragma is malformed");
      pp.DiscardUntilEndOfDirective();
      return;
    }
    group.Values.emplace_back(parser.GetString().str());
  }

  if (group.Name.empty() || group.Values.empty()) {
    _collector.AddDiagnostic(3, "keyword group pragma is malformed");
    return;
  }
  _collector.AddKeywordGroup(std::move(group), location, isMainFile,
                             conditionDepth);
}

// Resource object type name, matching the keyword table clang itself uses to
// assign a resource class (CGHLSLMS KeywordToClass): the canonical record name
// for a plain object, the template name for a templated one.
string HlslResourceTypeName(clang::QualType type) {
  type = type.getCanonicalType();
  if (const clang::RecordType *record = type->getAsStructureType())
    return record->getDecl()->getName().str();
  if (const clang::RecordType *record = type->getAs<clang::RecordType>())
    if (const auto *specialization =
            llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(
                record->getDecl()))
      return specialization->getName().str();
  return string();
}

// Logical kind for a declaration type name. Object types outside the RadRay
// contract stay Unknown: they only become a diagnostic if the declaration turns
// out to be live, so an unused exotic declaration is not a contract failure.
MetadataBindingKind HlslResourceKindFromTypeName(const string &name) {
  if (name == "SubpassInput" || name == "SubpassInputMS")
    return MetadataBindingKind::InputAttachment;
  if (name == "SamplerState" || name == "SamplerComparisonState")
    return MetadataBindingKind::Sampler;
  if (name == "TextureBuffer")
    return MetadataBindingKind::TextureBuffer;
  if (name == "RaytracingAccelerationStructure")
    return MetadataBindingKind::AccelerationStructure;
  if (name == "FeedbackTexture2D" || name == "FeedbackTexture2DArray")
    return MetadataBindingKind::FeedbackTexture;
  if (name == "ConstantBuffer")
    return MetadataBindingKind::CBuffer;
  if (name == "Buffer")
    return MetadataBindingKind::TypedBuffer;
  if (name == "RWBuffer" || name == "RasterizerOrderedBuffer")
    return MetadataBindingKind::RWTypedBuffer;
  if (name == "StructuredBuffer")
    return MetadataBindingKind::StructuredBuffer;
  if (name == "RWStructuredBuffer" || name == "AppendStructuredBuffer" ||
      name == "ConsumeStructuredBuffer" ||
      name == "RasterizerOrderedStructuredBuffer")
    return MetadataBindingKind::RWStructuredBuffer;
  if (name == "ByteAddressBuffer")
    return MetadataBindingKind::RawBuffer;
  if (name == "RWByteAddressBuffer" ||
      name == "RasterizerOrderedByteAddressBuffer")
    return MetadataBindingKind::RWRawBuffer;
  static const char *const kShapes[] = {"1D",      "1DArray", "2D",
                                        "2DArray", "2DMS",    "2DMSArray",
                                        "3D",      "Cube",    "CubeArray"};
  for (const char *shape : kShapes) {
    if (name == string("Texture") + shape)
      return MetadataBindingKind::Texture;
    if (name == string("RWTexture") + shape ||
        name == string("RasterizerOrderedTexture") + shape)
      return MetadataBindingKind::RWTexture;
  }
  return MetadataBindingKind::Unknown;
}

// Flattened declaration array count, 0 for an unbounded or non-constant extent.
uint32_t HlslResourceArrayCount(const clang::ASTContext &context,
                                clang::QualType &type) {
  uint32_t count = 1;
  while (const clang::ArrayType *array = context.getAsArrayType(type)) {
    const auto *constant = llvm::dyn_cast<clang::ConstantArrayType>(array);
    if (constant == nullptr) {
      count = 0;
    } else if (count != 0) {
      const uint64_t extent = constant->getSize().getZExtValue();
      const uint64_t total = static_cast<uint64_t>(count) * extent;
      count =
          total == 0 || total > UINT32_MAX ? 0u : static_cast<uint32_t>(total);
    }
    type = array->getElementType();
  }
  return count;
}

bool RadRayContractAstVisitor::VisitFieldDecl(clang::FieldDecl *decl) {
  _collector.RecordField(*decl, decl->getType(),
                         decl->getParent()->getName().str());
  return true;
}

void RadRayContractCollector::RecordField(const clang::NamedDecl &decl,
                                          clang::QualType type, string parent) {
  MetadataFieldDeclarationFact fact;
  fact.Parent = std::move(parent);
  fact.Name = decl.getName().str();
  const clang::ASTContext &context = decl.getASTContext();
  while (const auto *array = context.getAsArrayType(type)) {
    const auto *constant = llvm::dyn_cast<clang::ConstantArrayType>(array);
    fact.Extents.push_back(
        constant ? uint32_t(constant->getSize().getLimitedValue(UINT_MAX)) : 0);
    type = array->getElementType();
  }
  if (!type->isDependentType()) {
    if (hlsl::IsHLSLVecType(type))
      type = hlsl::GetHLSLVecElementType(type);
    else if (hlsl::IsHLSLMatType(type))
      type = hlsl::GetHLSLMatElementType(type);
    if (type->isArithmeticType())
      fact.ScalarKind = type->isBooleanType()         ? kMetadataScalarBool
                        : type->isFloatingType()      ? kMetadataScalarFloat
                        : type->isSignedIntegerType() ? kMetadataScalarSint
                                                      : kMetadataScalarUint;
    if (const auto *field = llvm::dyn_cast<clang::FieldDecl>(&decl))
      if (field->isBitField() && !field->isInvalidDecl() &&
          !field->getBitWidth()->isValueDependent())
        fact.BitCount = field->getBitWidthValue(context);
  }
  for (const auto *a : decl.getUnusualAnnotations()) {
    if (const auto *payload =
            llvm::dyn_cast<hlsl::PayloadAccessAnnotation>(a)) {
      if (fact.PayloadAccess == NotApplicable)
        fact.PayloadAccess = 0;
      for (const auto stage : payload->ShaderStages)
        if (stage != hlsl::DXIL::PayloadAccessShaderStage::Invalid)
          fact.PayloadAccess |=
              uint32_t(payload->qualifier)
              << hlsl::DxilPayloadFieldAnnotation::GetBitOffsetForShaderStage(
                     stage);
    }
  }
  _fields.push_back(std::move(fact));
}

bool RadRayContractAstVisitor::VisitVarDecl(clang::VarDecl *decl) {
  if (const auto *buffer =
          llvm::dyn_cast<clang::HLSLBufferDecl>(decl->getDeclContext()))
    _collector.RecordField(*decl, decl->getType(), buffer->getName().str());
  if (!decl->isFileVarDecl())
    return true;
  const clang::ASTContext &context = decl->getASTContext();
  clang::QualType type = decl->getType();
  const uint32_t count = HlslResourceArrayCount(context, type);
  if (!hlsl::IsHLSLResourceType(type) &&
      !decl->hasAttr<clang::VKInputAttachmentIndexAttr>() &&
      !decl->hasAttr<clang::VKPushConstantAttr>() &&
      !decl->hasAttr<clang::VKBindingAttr>())
    return true;
  _collector.RecordDeclaration(
      *decl, HlslResourceKindFromTypeName(HlslResourceTypeName(type)), count);
  return true;
}

bool RadRayContractAstVisitor::VisitHLSLBufferDecl(
    clang::HLSLBufferDecl *decl) {
  _collector.RecordDeclaration(*decl,
                               decl->isCBuffer()
                                   ? MetadataBindingKind::CBuffer
                                   : MetadataBindingKind::TextureBuffer,
                               1);
  return true;
}

bool RadRayContractAstVisitor::VisitFunctionDecl(clang::FunctionDecl *decl) {
  const clang::HLSLShaderAttr *attribute =
      decl->getAttr<clang::HLSLShaderAttr>();
  if (!decl->hasBody() || !decl->getIdentifier())
    return true;
  const bool selected =
      !_collector._selected.empty() &&
      decl->getDeclContext()->getRedeclContext()->isTranslationUnit() &&
      decl->getName() == _collector._selected;
  const bool exported = decl->hasAttr<clang::HLSLExportAttr>();
  if (_collector._full && !_collector._selected.empty() && !selected)
    return true;
  if (!attribute && !exported && !selected)
    return true;

  const clang::FunctionDecl *canonical = decl->getCanonicalDecl();
  if (std::find(_seen.begin(), _seen.end(), canonical) != _seen.end())
    return true;
  _seen.push_back(canonical);
  if (selected && _collector._full)
    _collector.AddEntry(*decl, wire::StageNames[uint8_t(_collector._stage)]);
  else if (attribute)
    _collector.AddEntry(*decl, attribute->getStage().str());
  else if (exported)
    _collector.AddEntry(*decl, "library");
  // The policy is a translation-unit fact: every stage compile of the same
  // Variant parses the same attribute, so the lanes cannot drift apart.
  if (const clang::HLSLRootSignatureAttr *rootSignature =
          decl->getAttr<clang::HLSLRootSignatureAttr>())
    _collector.RecordRootSignature(*decl, *rootSignature);
  return true;
}

void RadRayContractConsumer::HandleTranslationUnit(clang::ASTContext &context) {
  _collector.VisitAst(context);
}

class RadRayContractAction final : public clang::WrapperFrontendAction {
public:
  RadRayContractAction(std::unique_ptr<clang::FrontendAction> action,
                       RadRayContractCollector &collector)
      : clang::WrapperFrontendAction(action.release()), _collector(collector) {}

protected:
  bool BeginSourceFileAction(clang::CompilerInstance &compiler,
                             clang::StringRef filename) override {
    _collector.Install(compiler.getPreprocessor());
    return clang::WrapperFrontendAction::BeginSourceFileAction(compiler,
                                                               filename);
  }

  std::unique_ptr<clang::ASTConsumer>
  CreateASTConsumer(clang::CompilerInstance &compiler,
                    clang::StringRef filename) override {
    std::unique_ptr<clang::ASTConsumer> wrapped =
        clang::WrapperFrontendAction::CreateASTConsumer(compiler, filename);
    if (!wrapped)
      return nullptr;
    vector<std::unique_ptr<clang::ASTConsumer>> consumers;
    consumers.push_back(std::move(wrapped));
    consumers.push_back(std::make_unique<RadRayContractConsumer>(_collector));
    return std::make_unique<clang::MultiplexConsumer>(std::move(consumers));
  }

private:
  RadRayContractCollector &_collector;
};

class RadRayFrontendObserver final : public RadRayCompilerObserver {
public:
  explicit RadRayFrontendObserver(
      string sourceName, RadRayDxcTarget target = RadRayDxcTarget::DXIL,
      ShaderStage stage = ShaderStage::Vertex, bool syntaxOnly = false,
      string entryPointName = {}, bool full = false)
      : _collector(std::move(sourceName), target, stage, full, entryPointName,
                   syntaxOnly),
        _syntaxOnly(syntaxOnly) {}

  std::unique_ptr<clang::FrontendAction>
  WrapAction(std::unique_ptr<clang::FrontendAction> action) override {
    return std::make_unique<RadRayContractAction>(std::move(action),
                                                  _collector);
  }

  bool UseSyntaxOnly() const override { return _syntaxOnly; }

  void OnDxilModule(llvm::Module &module) override {
    _collector.CollectDxilModule(module);
  }

#ifdef ENABLE_SPIRV_CODEGEN
  void OnSpirvActionComplete(clang::EmitSpirvAction &action) override {
    _collector.CollectSpirvAction(action);
  }
  bool FinishSpirv(const vector<uint8_t> &bytes, uint32_t environment) {
    return _collector.FinishSpirv(bytes, environment);
  }
#endif

  bool Finalize(ContractData &contract, vector<Diagnostic> &diagnostics) const {
    return _collector.Finalize(contract, diagnostics);
  }

  bool AppendDiagnostics(vector<Diagnostic> &diagnostics) const {
    return _collector.AppendDiagnostics(diagnostics);
  }

  const MetadataFacts &Metadata() const noexcept {
    return _collector.Metadata();
  }

private:
  RadRayContractCollector _collector;
  bool _syntaxOnly{false};
};

bool EndsWith(string_view value, string_view suffix) noexcept {
  return value.size() >= suffix.size() &&
         value.compare(value.size() - suffix.size(), suffix.size(), suffix) ==
             0;
}

bool ParseStage(string_view value, ShaderStage &stage) noexcept {
  for (uint8_t i = 0; i < static_cast<uint8_t>(ShaderStage::Count); ++i)
    if (value == wire::StageNames[i]) {
      stage = static_cast<ShaderStage>(i);
      return true;
    }
  return false;
}

void RadRayContractCollector::AddKeywordGroup(KeywordGroup group,
                                              clang::SourceLocation,
                                              bool isMainFile,
                                              uint32_t conditionDepth) {
  if (!isMainFile || EndsWith(_sourceName, ".hlsli") || conditionDepth != 0) {
    AddDiagnostic(
        6,
        "keyword group pragma must be in the root source outside conditions");
    return;
  }

  std::sort(group.Values.begin(), group.Values.end());
  for (const KeywordGroup &existing : _keywordGroups) {
    if (existing.Name == group.Name) {
      AddDiagnostic(4, "keyword group is declared more than once");
      return;
    }
    for (const string &left : existing.Values) {
      for (const string &right : group.Values) {
        if (left == right) {
          AddDiagnostic(15, "keyword value is repeated across groups");
          return;
        }
      }
    }
  }
  for (size_t index = 1; index < group.Values.size(); ++index) {
    if (group.Values[index - 1] == group.Values[index]) {
      AddDiagnostic(5, "keyword value is declared more than once");
      return;
    }
  }
  _keywordGroups.push_back(std::move(group));
}

bool RadRayContractCollector::IsInCondition(
    clang::SourceLocation location) const {
  if (!_sourceManager || location.isInvalid())
    return false;
  for (const auto &condition : _conditions) {
    if (condition.first.isInvalid() || condition.second.isInvalid())
      continue;
    if (!_sourceManager->isBeforeInTranslationUnit(location, condition.first) &&
        !_sourceManager->isBeforeInTranslationUnit(condition.second, location))
      return true;
  }
  return false;
}

void RadRayContractCollector::AddEntry(clang::FunctionDecl &decl,
                                       string stageName) {
  ShaderStage stage{};
  if (!ParseStage(stageName, stage)) {
    AddDiagnostic(9, "shader stage is not supported");
    return;
  }
  if (decl.getName().empty()) {
    AddDiagnostic(8, "stage entry function name is invalid");
    return;
  }
  if (!_full && IsInCondition(decl.getLocation())) {
    AddDiagnostic(7, "stage entry is inside conditional compilation");
    return;
  }
  _entryPoints.push_back({decl.getName().str(), stage});
#ifdef ENABLE_SPIRV_CODEGEN
  if (_syntaxOnly || _target != RadRayDxcTarget::SPIRV)
    return;

  // Some HLSL attributes are not expressible in SPIR-V. These are source
  // annotations only, never evidence of a requirement in the final module.
  const auto property = [&](const char *name, vector<uint32_t> values,
                            string text = {}) {
    MetadataPropertyFact p{Unknown, name, std::move(values), std::move(text)};
    p.Origin = uint32_t(wire::Origin::Source);
    _entryProperties[decl.getName().str()].push_back(std::move(p));
  };
  if (const auto *a = decl.getAttr<clang::HLSLWaveSizeAttr>())
    property("WaveSize", {uint32_t(a->getMin()), uint32_t(a->getMax()),
                          uint32_t(a->getPreferred())});
  if (decl.hasAttr<clang::HLSLWaveOpsIncludeHelperLanesAttr>())
    property("WaveOpsIncludeHelperLanes", {1});
  if (const auto *a = decl.getAttr<clang::HLSLPatchConstantFuncAttr>())
    property("PatchConstantFunction", {}, a->getFunctionName().str());
  if (const auto *a = decl.getAttr<clang::HLSLMaxTessFactorAttr>()) {
    const float factor = float(a->getFactor());
    uint32_t bits;
    std::memcpy(&bits, &factor, sizeof(bits));
    property("MaxTessFactor", {bits});
  }
  if (stage == ShaderStage::Hull || stage == ShaderStage::Domain)
    for (const auto *param : decl.parameters()) {
      const auto type = param->getType();
      if (hlsl::IsHLSLInputPatchType(type))
        property("InputControlPoints", {hlsl::GetHLSLInputPatchCount(type)});
      if (hlsl::IsHLSLOutputPatchType(type))
        property("InputControlPoints", {hlsl::GetHLSLOutputPatchCount(type)});
    }
  if (stage == ShaderStage::Node) {
    if (const auto *a = decl.getAttr<clang::HLSLNodeLaunchAttr>())
      property("NodeLaunch",
               {uint32_t(hlsl::ShaderModel::NodeLaunchTypeFromName(
                   a->getLaunchType()))});
    if (const auto *a = decl.getAttr<clang::HLSLNodeIdAttr>())
      property("NodeID", {uint32_t(a->getArrayIndex())}, a->getName().str());
    if (decl.hasAttr<clang::HLSLNodeIsProgramEntryAttr>())
      property("NodeIsProgramEntry", {1});
    if (const auto *a =
            decl.getAttr<clang::HLSLNodeLocalRootArgumentsTableIndexAttr>())
      property("NodeLocalRootArgumentsTableIndex", {a->getIndex()});
  }
#endif
}

void RadRayContractCollector::RecordDeclaration(const clang::NamedDecl &decl,
                                                MetadataBindingKind kind,
                                                uint32_t count) {
  if (decl.getDeclName().isEmpty())
    return;
  MetadataDeclarationFact fact;
  fact.Name = decl.getQualifiedNameAsString();
  fact.BaseName = decl.getNameAsString();
  fact.Kind = static_cast<uint32_t>(kind);
  fact.Count = count;
  if (const auto *binding = decl.getAttr<clang::VKBindingAttr>()) {
    fact.Set = binding->getSet() == INT_MIN ? 0 : uint32_t(binding->getSet());
    fact.Binding = binding->getBinding();
  }
  if (const auto *counter = decl.getAttr<clang::VKCounterBindingAttr>())
    fact.CounterBinding = counter->getBinding();
  fact.Combined = decl.hasAttr<clang::VKCombinedImageSamplerAttr>();
  if (decl.hasAttr<clang::HLSLGloballyCoherentAttr>())
    fact.Access |= wire::GloballyCoherent;
  if (decl.hasAttr<clang::HLSLReorderCoherentAttr>())
    fact.Access |= wire::ReorderCoherent;
  if (const auto *var = llvm::dyn_cast<clang::VarDecl>(&decl)) {
    const auto &context = decl.getASTContext();
    clang::QualType type = var->getType();
    while (const auto *array = context.getAsArrayType(type)) {
      const auto *constant = llvm::dyn_cast<clang::ConstantArrayType>(array);
      const uint32_t n =
          constant ? uint32_t(constant->getSize().getLimitedValue(UINT_MAX))
                   : 0;
      fact.Dimensions.insert(
          fact.Dimensions.end(),
          {uint32_t(n ? wire::ExtentKind::Fixed : wire::ExtentKind::Runtime), n,
           Unknown});
      type = array->getElementType();
    }
    fact.UserType = HlslResourceTypeName(type);
    if (fact.UserType.find("RasterizerOrdered") == 0)
      fact.Access |= wire::RasterizerOrdered;
    if (const auto *record = type->getAs<clang::RecordType>()) {
      if (const auto *specialization =
              llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(
                  record->getDecl())) {
        const auto &args = specialization->getTemplateArgs();
        if (args.size() && args[0].getKind() == clang::TemplateArgument::Type) {
          auto element = args[0].getAsType();
          if (hlsl::IsHLSLVecType(element)) {
            fact.Components = hlsl::GetHLSLVecSize(element);
            element = hlsl::GetHLSLVecElementType(element);
          } else if (element->isArithmeticType())
            fact.Components = 1;
          if (element->isArithmeticType() && !element->isDependentType()) {
            fact.BitWidth = uint32_t(context.getTypeSize(element));
            fact.ScalarKind = element->isBooleanType()    ? kMetadataScalarBool
                              : element->isFloatingType() ? kMetadataScalarFloat
                              : element->isSignedIntegerType()
                                  ? kMetadataScalarSint
                                  : kMetadataScalarUint;
          }
        }
        if (args.size() >= 2 &&
            fact.UserType.find("Texture2DMS") != string::npos &&
            args[1].getKind() == clang::TemplateArgument::Integral) {
          const auto n = args[1].getAsIntegral().getLimitedValue(UINT_MAX);
          if (n)
            fact.SampleCount = uint32_t(n);
        }
      }
    }
  }
  for (const hlsl::UnusualAnnotation *annotation :
       decl.getUnusualAnnotations()) {
    const auto *assignment =
        llvm::dyn_cast<hlsl::RegisterAssignment>(annotation);
    if (assignment == nullptr || assignment->RegisterType == 0)
      continue;
    fact.HasRegister = true;
    fact.RegisterNumber = assignment->RegisterNumber;
    fact.RegisterSpace = assignment->RegisterSpace.hasValue()
                             ? assignment->RegisterSpace.getValue()
                             : 0u;
  }
  // Only observable on the SPIR-V lane, where the attribute is in the language;
  // the DXIL lane associates a push declaration through its register instead.
  fact.HasVkPushConstant = decl.hasAttr<clang::VKPushConstantAttr>();
  if (const auto *attr = decl.getAttr<clang::VKInputAttachmentIndexAttr>())
    fact.InputAttachmentIndex = attr->getIndex();
  if (FindDeclaration(fact.Name))
    return;
  _declarations.push_back(std::move(fact));
}

bool RadRayContractCollector::Finalize(ContractData &contract,
                                       vector<Diagnostic> &diagnostics) const {
  diagnostics.insert(diagnostics.end(), _diagnostics.begin(),
                     _diagnostics.end());
  if (!_diagnostics.empty())
    return false;

  contract = {};
  contract.KeywordGroups = _keywordGroups;
  contract.EntryPoints = _entryPoints;

  if (contract.EntryPoints.empty() && _stage != ShaderStage::Library) {
    diagnostics.push_back(
        {10, _selected.empty() ? "source has no [shader] or exported entry"
                               : "selected entry was not found in the source"});
    return false;
  }
  if (contract.EntryPoints.size() > kMaxCollectionCount) {
    diagnostics.push_back({10, "source exceeds the entry limit"});
    return false;
  }
  uint32_t mask = 0;
  bool library = _stage == ShaderStage::Library;
  for (const auto &entry : contract.EntryPoints) {
    const auto bit = MetadataStageBitFor(entry.Stage);
    library |= entry.Stage >= ShaderStage::RayGeneration || (mask & bit) != 0;
    mask |= bit;
  }
  const auto compute = MetadataStageBitFor(ShaderStage::Compute);
  library |= (mask & compute) != 0 && mask != compute;
  contract.Kind = library           ? ShaderKind::Library
                  : mask == compute ? ShaderKind::Compute
                                    : ShaderKind::Graphics;
  std::sort(contract.KeywordGroups.begin(), contract.KeywordGroups.end(),
            [](const KeywordGroup &lhs, const KeywordGroup &rhs) {
              return lhs.Name < rhs.Name;
            });
  std::sort(contract.EntryPoints.begin(), contract.EntryPoints.end(),
            [](const EntryPoint &lhs, const EntryPoint &rhs) {
              return std::make_pair(lhs.Stage, lhs.Name) <
                     std::make_pair(rhs.Stage, rhs.Name);
            });
  contract.Hash = MakeContractHash(contract);
  return true;
}

uint32_t MetadataStageBitFor(ShaderStage stage) noexcept {
  return wire::StageBit(stage);
}

// D3D register class of a logical kind: b, t, u or s. Read-write kinds live in
// the u namespace, read-only ones in t.
uint32_t MetadataRegisterNamespace(MetadataBindingKind kind) noexcept {
  switch (kind) {
  case MetadataBindingKind::CBuffer:
    return 0;
  case MetadataBindingKind::TypedBuffer:
  case MetadataBindingKind::StructuredBuffer:
  case MetadataBindingKind::RawBuffer:
  case MetadataBindingKind::InputAttachment:
  case MetadataBindingKind::TextureBuffer:
  case MetadataBindingKind::AccelerationStructure:
  case MetadataBindingKind::CombinedImageSampler:
  case MetadataBindingKind::StorageBuffer:
  case MetadataBindingKind::Texture:
    return 1;
  case MetadataBindingKind::RWTypedBuffer:
  case MetadataBindingKind::RWStructuredBuffer:
  case MetadataBindingKind::RWRawBuffer:
  case MetadataBindingKind::RWTexture:
  case MetadataBindingKind::FeedbackTexture:
  case MetadataBindingKind::CounterBuffer:
  case MetadataBindingKind::RWStorageBuffer:
    return 2;
  case MetadataBindingKind::Sampler:
    return 3;
  case MetadataBindingKind::Unknown:
    break;
  }
  return 0xffffffffu;
}

uint32_t DxilScalarByteSize(const llvm::Type *type) noexcept {
  if (type == nullptr)
    return 0;
  if (type->isIntegerTy())
    return std::max(1u, type->getIntegerBitWidth() / 8u);
  if (type->isHalfTy())
    return 2;
  if (type->isFloatTy())
    return 4;
  if (type->isDoubleTy())
    return 8;
  return 0;
}

uint32_t ScalarKindFromCompType(const hlsl::CompType &compType) noexcept {
  if (compType.IsFloatTy() || compType.IsSNorm() || compType.IsUNorm())
    return kMetadataScalarFloat;
  if (compType.IsBoolTy())
    return kMetadataScalarBool;
  if (compType.IsUIntTy())
    return kMetadataScalarUint;
  if (compType.IsSIntTy() || compType.IsIntTy())
    return kMetadataScalarSint;
  return kMetadataScalarNone;
}

uint32_t ScalarKindFromLlvmType(const llvm::Type *type) noexcept {
  if (type == nullptr)
    return kMetadataScalarNone;
  if (type->isFloatingPointTy())
    return kMetadataScalarFloat;
  if (type->isIntegerTy(1))
    return kMetadataScalarBool;
  if (type->isIntegerTy())
    return kMetadataScalarSint;
  return kMetadataScalarNone;
}

TypeShape DxilTypeShape(const llvm::Type *type,
                        const hlsl::DxilFieldAnnotation &annotation) noexcept {
  TypeShape shape;
  const llvm::Type *element = type;
  if (const auto *array = llvm::dyn_cast_or_null<llvm::ArrayType>(element))
    element = array->getElementType();
  if (annotation.HasMatrixAnnotation()) {
    const hlsl::DxilMatrixAnnotation &matrix = annotation.GetMatrixAnnotation();
    shape.RowCount = matrix.Rows;
    shape.ColumnCount = matrix.Cols;
    if (matrix.Orientation == hlsl::MatrixOrientation::RowMajor)
      shape.Flags = kMetadataTypeFlagRowMajor;
  } else if (const auto *vector =
                 llvm::dyn_cast_or_null<llvm::VectorType>(element)) {
    shape.RowCount = 1u;
    shape.ColumnCount = static_cast<uint32_t>(vector->getNumElements());
    element = vector->getElementType();
  } else if (annotation.GetVectorSize() > 1u) {
    shape.RowCount = 1u;
    shape.ColumnCount = annotation.GetVectorSize();
  }
  if (annotation.HasCompType()) {
    shape.ScalarKind = ScalarKindFromCompType(annotation.GetCompType());
  } else {
    const llvm::Type *scalar = element;
    if (const auto *vector = llvm::dyn_cast_or_null<llvm::VectorType>(scalar))
      scalar = vector->getElementType();
    shape.ScalarKind = ScalarKindFromLlvmType(scalar);
  }
  return shape;
}

void ApplyTypeShape(MetadataTypeFact &fact, const TypeShape &shape) noexcept {
  fact.Flags = shape.Flags;
  fact.ScalarKind = shape.ScalarKind;
  fact.RowCount = shape.RowCount;
  fact.ColumnCount = shape.ColumnCount;
}

string DxilStructName(const llvm::StructType *type) {
  string name = type->getName().str();
  for (const string_view prefix :
       {string_view{"hostlayout.struct."}, string_view{"struct."},
        string_view{"hostlayout."}}) {
    if (name.compare(0, prefix.size(), prefix) == 0) {
      name.erase(0, prefix.size());
      break;
    }
  }
  return name;
}

class DxilLayoutReader {
  const hlsl::DxilTypeSystem &annotations;
  const llvm::DataLayout &layout;
  const vector<MetadataFieldDeclarationFact> &fields;
  MetadataFacts &facts;
  std::map<std::pair<const llvm::StructType *, bool>, uint32_t> structures;

  static uint32_t Size(uint64_t n) {
    return n >= NotApplicable ? Unknown : uint32_t(n);
  }
  static uint32_t RoundRegister(uint32_t n) {
    return Size((uint64_t(n) + 15) & ~uint64_t(15));
  }

  MetadataTypeFact Field(llvm::Type *type, const hlsl::DxilFieldAnnotation &a,
                         const string &owner, bool legacy) {
    MetadataTypeFact t;
    if (a.HasFieldName())
      t.Name = a.GetFieldName();
    const auto source =
        std::find_if(fields.begin(), fields.end(),
                     [&](const MetadataFieldDeclarationFact &field) {
                       return field.Parent == owner && field.Name == t.Name;
                     });
    vector<uint32_t> extents;
    if (source != fields.end())
      extents = source->Extents;
    llvm::Type *element = type;
    vector<uint32_t> strides;
    while (auto *array = llvm::dyn_cast<llvm::ArrayType>(element)) {
      if (a.HasMatrixAnnotation() && strides.size() >= extents.size())
        break;
      element = array->getElementType();
      if (strides.size() >= extents.size())
        extents.push_back(Size(array->getNumElements()));
      strides.push_back(element->isSized()
                            ? Size(layout.getTypeAllocSize(element))
                            : Unknown);
    }
    if (auto *nested = llvm::dyn_cast<llvm::StructType>(element);
        nested && !a.HasMatrixAnnotation()) {
      t.ElementKind = uint32_t(wire::TypeKind::Struct);
      t.RowCount = t.ColumnCount = 0;
      t.TypeIndex = Struct(nested, legacy);
      t.UnderlyingType = facts.Types[t.TypeIndex].Name;
      t.ElementSize = facts.Types[t.TypeIndex].Size;
      t.AllocationSize = facts.Types[t.TypeIndex].AllocationSize;
      t.Alignment = facts.Types[t.TypeIndex].Alignment;
    } else {
      ApplyTypeShape(t, DxilTypeShape(element, a));
      llvm::Type *scalar = element;
      while (scalar->isArrayTy() || scalar->isVectorTy())
        scalar = scalar->isArrayTy() ? scalar->getArrayElementType()
                                     : scalar->getVectorElementType();
      uint32_t bytes = DxilScalarByteSize(scalar);
      if (a.HasCompType() && !a.GetCompType().IsInvalid()) {
        const auto comp = a.GetCompType();
        t.NativeComponentType = uint32_t(comp.GetKind());
        if (!bytes || a.HasMatrixAnnotation())
          bytes = comp.IsBoolTy() ? 4 : std::max(1u, comp.GetSizeInBits() / 8u);
      }
      if (t.ScalarKind == kMetadataScalarBool)
        bytes = 4;
      t.Alignment = bytes ? bytes : Unknown;
      t.BitWidth = bytes ? bytes * 8 : Unknown;
      t.ElementKind = uint32_t(a.HasMatrixAnnotation() ? wire::TypeKind::Matrix
                               : t.ColumnCount > 1 ? wire::TypeKind::Vector
                                                   : wire::TypeKind::Scalar);
      if (!bytes) {
        t.ElementKind = uint32_t(wire::TypeKind::Opaque);
        t.ElementSize = element->isSized()
                            ? Size(layout.getTypeStoreSize(element))
                            : Unknown;
      } else if (a.HasMatrixAnnotation()) {
        const bool rowMajor = (t.Flags & wire::RowMajor) != 0;
        const uint32_t major = rowMajor ? t.RowCount : t.ColumnCount;
        const uint32_t minor = rowMajor ? t.ColumnCount : t.RowCount;
        t.MatrixStride = legacy ? RoundRegister(minor * bytes) : minor * bytes;
        t.ElementSize =
            major ? (major - 1) * t.MatrixStride + minor * bytes : 0;
        t.AllocationSize = major * t.MatrixStride;
      } else {
        t.ElementSize = Size(uint64_t(bytes) * t.ColumnCount);
      }
      if (t.AllocationSize == Unknown)
        t.AllocationSize = t.ElementSize;
    }
    t.Kind = extents.empty() ? t.ElementKind : uint32_t(wire::TypeKind::Array);
    t.Size = t.ElementSize;
    t.Dimensions.resize(3 * extents.size());
    for (size_t n = extents.size(); n; --n) {
      const uint32_t count = extents[n - 1];
      uint32_t stride = legacy                ? RoundRegister(t.Size)
                        : n <= strides.size() ? strides[n - 1]
                                              : t.AllocationSize;
      t.Dimensions[3 * (n - 1)] =
          uint32_t(count ? wire::ExtentKind::Fixed : wire::ExtentKind::Runtime);
      t.Dimensions[3 * (n - 1) + 1] = count;
      t.Dimensions[3 * (n - 1) + 2] = stride;
      t.Stride = stride;
      t.ElementCount = Size(uint64_t(t.ElementCount) * count);
      t.Size = count ? Size(uint64_t(count - 1) * stride + t.Size) : Unknown;
      t.AllocationSize = count ? Size(uint64_t(count) * stride) : Unknown;
    }
    return t;
  }

public:
  DxilLayoutReader(const hlsl::DxilTypeSystem &annotations,
                   const llvm::DataLayout &layout,
                   const vector<MetadataFieldDeclarationFact> &fields,
                   MetadataFacts &facts)
      : annotations(annotations), layout(layout), fields(fields), facts(facts) {
  }

  uint32_t Struct(llvm::StructType *type, bool legacy) {
    const auto key = std::make_pair(type, legacy);
    auto it = structures.find(key);
    if (it != structures.end())
      return it->second;
    MetadataTypeFact root;
    root.Name = DxilStructName(type);
    root.Kind = root.ElementKind = uint32_t(wire::TypeKind::Struct);
    root.RowCount = root.ColumnCount = 0;
    const uint32_t index = uint32_t(facts.Types.size());
    structures.emplace(key, index);
    facts.Types.push_back(root);
    const auto *annotation = annotations.GetStructAnnotation(type);
    const auto *payload = annotations.GetPayloadAnnotation(type);
    const auto *offsets =
        type->isSized() ? layout.getStructLayout(type) : nullptr;
    uint32_t size = 0;
    for (uint32_t n = 0; n < type->getNumElements(); ++n) {
      hlsl::DxilFieldAnnotation empty;
      const auto &a = annotation && n < annotation->GetNumFields()
                          ? annotation->GetFieldAnnotation(n)
                          : empty;
      auto t = Field(type->getElementType(n), a, root.Name, legacy);
      t.Member = n;
      t.ParentIndex = index;
      if (annotation && n < annotation->GetNumFields())
        t.Precise = a.IsPrecise();
      if (payload && n < payload->GetNumFields()) {
        t.PayloadAccess =
            payload->GetFieldAnnotation(n).GetPayloadFieldQualifierMask();
        t.PayloadAccessOrigin = uint32_t(wire::Origin::Bytecode);
      }
      t.Offset = legacy && a.HasCBufferOffset() ? a.GetCBufferOffset()
                 : offsets ? Size(offsets->getElementOffset(n))
                           : Unknown;
      size = std::max(size, Size(uint64_t(t.Offset) + t.Size));
      if (a.HasBitFields()) {
        uint32_t bitOffset = 0;
        for (const auto &bit : a.GetBitFields()) {
          auto field = t;
          if (bit.HasFieldName())
            field.Name = bit.GetFieldName();
          if (bit.HasCompType()) {
            field.ScalarKind = ScalarKindFromCompType(bit.GetCompType());
            field.NativeComponentType = uint32_t(bit.GetCompType().GetKind());
          }
          field.Flags |= wire::BitField;
          field.BitOffset = bitOffset;
          field.BitCount = bit.GetBitFieldWidth();
          bitOffset += field.BitCount;
          facts.Types.push_back(std::move(field));
        }
      } else {
        facts.Types.push_back(std::move(t));
      }
    }
    auto &record = facts.Types[index];
    record.Size = record.ElementSize = size;
    record.AllocationSize = legacy    ? RoundRegister(size)
                            : offsets ? Size(offsets->getSizeInBytes())
                                      : Unknown;
    record.Alignment = legacy    ? 16u
                       : offsets ? layout.getABITypeAlignment(type)
                                 : Unknown;
    return index;
  }

  uint32_t Element(llvm::Type *element, bool legacy,
                   const MetadataBindingFact &b,
                   const hlsl::DxilFieldAnnotation *annotation = nullptr) {
    if (auto *structure = llvm::dyn_cast<llvm::StructType>(element))
      return Struct(structure, legacy);
    hlsl::DxilFieldAnnotation none;
    auto t = Field(element, annotation ? *annotation : none, {}, legacy);
    if (annotation)
      t.Precise = annotation->IsPrecise();
    if (b.ScalarKind) {
      t.ScalarKind = b.ScalarKind;
      t.NativeComponentType = b.NativeComponentType;
    }
    const auto index = uint32_t(facts.Types.size());
    facts.Types.push_back(std::move(t));
    return index;
  }
};

uint32_t DxilRegisterClass(hlsl::DXIL::ResourceClass resourceClass) noexcept {
  switch (resourceClass) {
  case hlsl::DXIL::ResourceClass::CBuffer:
    return 0;
  case hlsl::DXIL::ResourceClass::SRV:
    return 1;
  case hlsl::DXIL::ResourceClass::UAV:
    return 2;
  case hlsl::DXIL::ResourceClass::Sampler:
    return 3;
  case hlsl::DXIL::ResourceClass::Invalid:
    return Unknown;
  }
  return 0xffffffffu;
}

// Logical kind implied by the DXIL lowering. The declaration is the contract's
// authority; this is the cross-check that catches a lowering which disagrees
// with the declared type, and the fallback for a resource with no declaration.
MetadataBindingKind DxilBindingKind(const hlsl::DxilResourceBase &resource) {
  if (resource.GetClass() == hlsl::DXIL::ResourceClass::CBuffer)
    return MetadataBindingKind::CBuffer;
  if (resource.GetClass() == hlsl::DXIL::ResourceClass::Sampler)
    return MetadataBindingKind::Sampler;
  const hlsl::DXIL::ResourceKind kind = resource.GetKind();
  const bool rw = resource.GetClass() == hlsl::DXIL::ResourceClass::UAV;
  switch (kind) {
  case hlsl::DXIL::ResourceKind::TBuffer:
    return MetadataBindingKind::TextureBuffer;
  case hlsl::DXIL::ResourceKind::RTAccelerationStructure:
    return MetadataBindingKind::AccelerationStructure;
  case hlsl::DXIL::ResourceKind::FeedbackTexture2D:
  case hlsl::DXIL::ResourceKind::FeedbackTexture2DArray:
    return MetadataBindingKind::FeedbackTexture;
  case hlsl::DXIL::ResourceKind::TypedBuffer:
    return rw ? MetadataBindingKind::RWTypedBuffer
              : MetadataBindingKind::TypedBuffer;
  case hlsl::DXIL::ResourceKind::StructuredBuffer:
    return rw ? MetadataBindingKind::RWStructuredBuffer
              : MetadataBindingKind::StructuredBuffer;
  case hlsl::DXIL::ResourceKind::RawBuffer:
    return rw ? MetadataBindingKind::RWRawBuffer
              : MetadataBindingKind::RawBuffer;
  default:
    break;
  }
  if (hlsl::DxilResource::IsAnyTexture(kind))
    return rw ? MetadataBindingKind::RWTexture : MetadataBindingKind::Texture;
  return MetadataBindingKind::Unknown;
}

MetadataBindingFact *
AddDxilResourceFact(const hlsl::DxilResourceBase &resource,
                    const MetadataDeclarationFact *declaration,
                    MetadataFacts &facts, ShaderStage stage,
                    vector<Diagnostic> &diagnostics, bool full) {
  const uint32_t registerClass = DxilRegisterClass(resource.GetClass());
  if (registerClass == 0xffffffffu)
    return nullptr;
  const string name =
      declaration ? declaration->Name : resource.GetGlobalName();
  const MetadataBindingKind lowered = DxilBindingKind(resource);
  const MetadataBindingKind kind =
      declaration != nullptr && declaration->Kind
          ? static_cast<MetadataBindingKind>(declaration->Kind)
          : lowered;
  if (!full && kind == MetadataBindingKind::Unknown) {
    diagnostics.push_back(
        {2118,
         "resource '" + name +
             "' has a declaration type outside the RadRay shader contract"});
    return nullptr;
  }
  if (lowered != MetadataBindingKind::Unknown && lowered != kind &&
      kind != MetadataBindingKind::TextureBuffer) {
    diagnostics.push_back(
        {2119, "resource '" + name +
                   "' logical kind disagrees with its DXIL lowering"});
    return nullptr;
  }
  const uint32_t binding = resource.GetLowerBound();
  const uint32_t count =
      resource.GetRangeSize() == UINT_MAX ? 0 : resource.GetRangeSize();
  facts.Bindings.emplace_back();
  auto *fact = &facts.Bindings.back();
  fact->Name = name;
  fact->Group = resource.GetSpaceID();
  fact->Binding = binding;
  fact->Type = uint32_t(kind);
  fact->StageMask = MetadataStageBitFor(stage);
  fact->Count = count;
  fact->RegisterClass = registerClass;
  fact->RegisterOrigin = uint32_t(declaration && declaration->HasRegister
                                      ? wire::Origin::Explicit
                                      : wire::Origin::Automatic);
  fact->NativeId = resource.GetID();
  fact->NativeType = uint32_t(resource.GetKind());
  if (declaration)
    fact->Dimensions = declaration->Dimensions;
  if (fact->Dimensions.empty() && count != 1)
    fact->Dimensions = {
        uint32_t(count ? wire::ExtentKind::Fixed : wire::ExtentKind::Runtime),
        count, Unknown};
  fact->Access = wire::Read;
  fact->KnownAccess = wire::Read | wire::Write;
  return fact;
}

uint32_t DxilRootRangeClass(hlsl::DxilDescriptorRangeType type) noexcept {
  switch (type) {
  case hlsl::DxilDescriptorRangeType::CBV:
    return 0;
  case hlsl::DxilDescriptorRangeType::SRV:
    return 1;
  case hlsl::DxilDescriptorRangeType::UAV:
    return 2;
  case hlsl::DxilDescriptorRangeType::Sampler:
    return 3;
  default:
    return 0xffffffffu;
  }
}

uint32_t
RootVisibilityStageMask(hlsl::DxilShaderVisibility visibility) noexcept {
  using V = hlsl::DxilShaderVisibility;
  switch (visibility) {
  case V::Vertex:
    return wire::StageBit(ShaderStage::Vertex);
  case V::Pixel:
    return wire::StageBit(ShaderStage::Pixel);
  case V::Geometry:
    return wire::StageBit(ShaderStage::Geometry);
  case V::Hull:
    return wire::StageBit(ShaderStage::Hull);
  case V::Domain:
    return wire::StageBit(ShaderStage::Domain);
  case V::Amplification:
    return wire::StageBit(ShaderStage::Amplification);
  case V::Mesh:
    return wire::StageBit(ShaderStage::Mesh);
  case V::All:
    return (1u << uint32_t(ShaderStage::Count)) - 1u;
  default:
    return 0;
  }
}

// Vulkan-semantics translation of a D3D static sampler. The stored numbers are
// the official Vulkan enumerant values so the backend can consume them without
// a second mapping table; the RadRay side static_asserts them against volk.
MetadataSamplerFact
MetadataSamplerFromStatic(const hlsl::DxilStaticSamplerDesc &desc) {
  const auto addressMode = [](hlsl::DxilTextureAddressMode mode) -> uint32_t {
    switch (mode) {
    case hlsl::DxilTextureAddressMode::Wrap:
      return 0; // VK_SAMPLER_ADDRESS_MODE_REPEAT
    case hlsl::DxilTextureAddressMode::Mirror:
      return 1; // VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
    case hlsl::DxilTextureAddressMode::Clamp:
      return 2; // VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
    case hlsl::DxilTextureAddressMode::Border:
      return 3; // VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER
    case hlsl::DxilTextureAddressMode::MirrorOnce:
      return 4; // VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE
    default:
      return 0;
    }
  };
  const auto borderColor = [](hlsl::DxilStaticBorderColor color) -> uint32_t {
    switch (color) {
    case hlsl::DxilStaticBorderColor::TransparentBlack:
      return 0; // VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
    case hlsl::DxilStaticBorderColor::OpaqueBlack:
      return 2; // VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
    case hlsl::DxilStaticBorderColor::OpaqueWhite:
      return 4; // VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
    case hlsl::DxilStaticBorderColor::OpaqueBlackUint:
      return 3; // VK_BORDER_COLOR_INT_OPAQUE_BLACK
    case hlsl::DxilStaticBorderColor::OpaqueWhiteUint:
      return 5; // VK_BORDER_COLOR_INT_OPAQUE_WHITE
    default:
      return 0;
    }
  };
  // D3D filter bit layout: mip at bit 0, mag at bit 2, min at bit 4, the
  // anisotropic bit at 0x40 and the reduction type at bits 7-8.
  const uint32_t filter = static_cast<uint32_t>(desc.Filter);
  const bool anisotropic = (filter & 0x40u) != 0u;
  const uint32_t reduction = (filter >> 7) & 0x3u;
  const auto filterType = [&](uint32_t shift) -> uint32_t {
    return anisotropic || ((filter >> shift) & 0x3u) != 0u ? 1u : 0u;
  };

  MetadataSamplerFact fact;
  fact.MipmapMode = filterType(0);
  fact.MagFilter = filterType(2);
  fact.MinFilter = filterType(4);
  fact.AddressModeU = addressMode(desc.AddressU);
  fact.AddressModeV = addressMode(desc.AddressV);
  fact.AddressModeW = addressMode(desc.AddressW);
  fact.MipLodBias = desc.MipLODBias;
  fact.AnisotropyEnable = anisotropic ? 1u : 0u;
  // Vulkan requires maxAnisotropy >= 1.0 whenever the feature is enabled and
  // ignores it otherwise.
  fact.MaxAnisotropy =
      anisotropic ? std::max(1.0f, static_cast<float>(desc.MaxAnisotropy))
                  : 1.0f;
  fact.CompareEnable = reduction == 1u ? 1u : 0u;
  fact.CompareOp = desc.ComparisonFunc == hlsl::DxilComparisonFunc::None
                       ? 0u
                       : static_cast<uint32_t>(desc.ComparisonFunc) - 1u;
  fact.MinLod = desc.MinLOD;
  // An open-ended D3D clamp becomes VK_LOD_CLAMP_NONE.
  fact.MaxLod = desc.MaxLOD >= DxilFloat32Max ? 1000.0f : desc.MaxLOD;
  fact.BorderColor = borderColor(desc.BorderColor);
  fact.ReductionMode = reduction == 2u ? 1u : reduction == 3u ? 2u : 0u;
  fact.Flags = 0u;
  fact.D3DFilter = uint32_t(desc.Filter);
  fact.D3DBorderColor = uint32_t(desc.BorderColor);
  fact.D3DMaxAnisotropy = desc.MaxAnisotropy;
  return fact;
}

uint32_t
MetadataRootDescriptorClass(hlsl::DxilRootParameterType type) noexcept {
  switch (type) {
  case hlsl::DxilRootParameterType::CBV:
    return 0;
  case hlsl::DxilRootParameterType::SRV:
    return 1;
  case hlsl::DxilRootParameterType::UAV:
    return 2;
  default:
    return 0xffffffffu;
  }
}

// True when a policy parameter covers a single register slot. Unbounded ranges
// (NumDescriptors == UINT_MAX) cover everything from the base upwards.
bool MetadataPolicyCovers(const MetadataPolicyParameter &parameter,
                          uint32_t registerClass, uint32_t registerSpace,
                          uint32_t registerNumber) noexcept {
  if (parameter.RegisterClass != registerClass ||
      parameter.RegisterSpace != registerSpace ||
      registerNumber < parameter.BaseRegister)
    return false;
  if (parameter.RegisterCount == UINT_MAX)
    return true;
  return registerNumber - parameter.BaseRegister < parameter.RegisterCount;
}

bool MetadataPolicyOverlaps(const MetadataPolicyParameter &lhs,
                            const MetadataPolicyParameter &rhs) noexcept {
  if (lhs.RegisterClass != rhs.RegisterClass ||
      lhs.RegisterSpace != rhs.RegisterSpace)
    return false;
  const auto last = [](const MetadataPolicyParameter &value) -> uint64_t {
    if (value.RegisterCount == UINT_MAX || value.RegisterCount == 0)
      return UINT_MAX;
    return static_cast<uint64_t>(value.BaseRegister) + value.RegisterCount - 1;
  };
  return lhs.BaseRegister <= last(rhs) && rhs.BaseRegister <= last(lhs);
}

void RadRayContractCollector::RecordRootSignature(
    const clang::FunctionDecl &decl,
    const clang::HLSLRootSignatureAttr &attribute) {
  if (_syntaxOnly && _full)
    return;
  if (!_syntaxOnly && _stage == ShaderStage::Library &&
      _target == RadRayDxcTarget::DXIL)
    return; // Each library export has its own final serialized signature.
  const string source = attribute.getSignatureName().str();
  if (_hasRootSignatureSource && _stage != ShaderStage::Library) {
    // Every stage compile of one Variant sees the whole translation unit, so
    // the policy has to be a single translation-unit fact for the lanes to
    // agree.
    if (source != _rootSignatureSource)
      AddDiagnostic(2105, "translation unit declares more than one distinct "
                          "[RootSignature] policy");
    return;
  }
  _hasRootSignatureSource = true;
  _rootSignatureSource = source;

  clang::ASTContext &context = decl.getASTContext();
  const hlsl::DxilRootSignatureVersion version =
      context.getLangOpts().RootSigMinor == 0
          ? hlsl::DxilRootSignatureVersion::Version_1_0
          : hlsl::DxilRootSignatureVersion::Version_1_1;
  // A private engine: on the DXIL lane codegen parses the same attribute and
  // would report the identical message, so routing the parser here keeps one
  // stable RadRay code per failure instead of a duplicated clang error.
  RadRayRootSignatureDiagnosticConsumer consumer;
  llvm::IntrusiveRefCntPtr<clang::DiagnosticIDs> ids(
      new clang::DiagnosticIDs());
  llvm::IntrusiveRefCntPtr<clang::DiagnosticOptions> options(
      new clang::DiagnosticOptions());
  clang::DiagnosticsEngine diagnostics(ids, options.get(), &consumer, false);
  diagnostics.setSourceManager(&context.getSourceManager());
  hlsl::RootSignatureHandle handle;
  clang::CompileRootSignature(
      source, diagnostics, decl.getLocation(), version,
      hlsl::DxilRootSignatureCompilationFlags::GlobalRootSignature, &handle);
  if (handle.IsEmpty() || diagnostics.hasErrorOccurred()) {
    AddDiagnostic(2117, "[RootSignature] could not be compiled: " +
                            (consumer.Message().empty()
                                 ? string("unknown root signature error")
                                 : consumer.Message()));
    return;
  }
  handle.EnsureSerializedAvailable();
  const uint8_t *serialized = handle.GetSerializedBytes();
  const uint32_t serializedSize = handle.GetSerializedSize();
  if (serialized == nullptr || serializedSize == 0) {
    AddDiagnostic(2117, "[RootSignature] produced no serialized payload");
    return;
  }
  const hlsl::DxilVersionedRootSignatureDesc *desc = handle.GetDesc();
  if (desc == nullptr) {
    AddDiagnostic(2117, "[RootSignature] produced no decoded description");
    return;
  }
  if (_stage == ShaderStage::Library) {
    _entryRoots[decl.getNameAsString()].assign(serialized,
                                               serialized + serializedSize);
    return;
  }
  if (!FlattenRootSignaturePolicy(*desc))
    return;
  _rootSignatureBytes.assign(serialized, serialized + serializedSize);
  _rootSignatureHash = Digest(_rootSignatureBytes, 0x52534947ull);
  _hasRootSignature = true;
}

bool RadRayContractCollector::FlattenRootSignaturePolicy(
    const hlsl::DxilVersionedRootSignatureDesc &root) {
  _policy.clear();
  _policySamplers.clear();
  bool ok = true;
  const auto addRange = [&](uint32_t rangeType, uint32_t baseRegister,
                            uint32_t registerSpace, uint32_t numDescriptors,
                            uint32_t stageMask) {
    const uint32_t registerClass = DxilRootRangeClass(
        static_cast<hlsl::DxilDescriptorRangeType>(rangeType));
    if (registerClass == 0xffffffffu) {
      AddDiagnostic(2117,
                    "[RootSignature] descriptor range type is outside the "
                    "RadRay shader contract");
      ok = false;
      return;
    }
    MetadataPolicyParameter parameter;
    parameter.Kind = static_cast<uint32_t>(MetadataPolicyKind::Table);
    parameter.RegisterClass = registerClass;
    parameter.RegisterSpace = registerSpace;
    parameter.BaseRegister = baseRegister;
    parameter.RegisterCount = numDescriptors;
    parameter.StageMask = stageMask;
    _policy.push_back(parameter);
  };
  const auto addParameters = [&](const auto *parameters,
                                 uint32_t numParameters) {
    for (uint32_t index = 0; index < numParameters; ++index) {
      const auto &parameter = parameters[index];
      const uint32_t stageMask =
          RootVisibilityStageMask(parameter.ShaderVisibility);
      if (parameter.ParameterType ==
          hlsl::DxilRootParameterType::DescriptorTable) {
        for (uint32_t rangeIndex = 0;
             rangeIndex < parameter.DescriptorTable.NumDescriptorRanges;
             ++rangeIndex) {
          const auto &range =
              parameter.DescriptorTable.pDescriptorRanges[rangeIndex];
          addRange(static_cast<uint32_t>(range.RangeType),
                   range.BaseShaderRegister, range.RegisterSpace,
                   range.NumDescriptors, stageMask);
          if (!ok)
            return;
          auto &p = _policy.back();
          p.ParameterIndex = index;
          p.Visibility = uint32_t(parameter.ShaderVisibility);
          p.RangeIndex = rangeIndex;
          p.RangeOffset = range.OffsetInDescriptorsFromTableStart;
          if constexpr (std::is_same_v<std::decay_t<decltype(range)>,
                                       hlsl::DxilDescriptorRange1>)
            p.Flags = uint32_t(range.Flags);
        }
        continue;
      }
      if (parameter.ParameterType ==
          hlsl::DxilRootParameterType::Constants32Bit) {
        MetadataPolicyParameter constants;
        constants.Kind =
            static_cast<uint32_t>(MetadataPolicyKind::RootConstants);
        constants.RegisterClass = 0u;
        constants.RegisterSpace = parameter.Constants.RegisterSpace;
        constants.BaseRegister = parameter.Constants.ShaderRegister;
        constants.RegisterCount = 1u;
        constants.StageMask = stageMask;
        constants.Num32BitValues = parameter.Constants.Num32BitValues;
        constants.ParameterIndex = index;
        constants.Visibility = uint32_t(parameter.ShaderVisibility);
        _policy.push_back(constants);
        continue;
      }
      const uint32_t registerClass =
          MetadataRootDescriptorClass(parameter.ParameterType);
      if (registerClass == 0xffffffffu) {
        AddDiagnostic(2117,
                      "[RootSignature] root parameter type is outside the "
                      "RadRay shader contract");
        ok = false;
        continue;
      }
      MetadataPolicyParameter descriptor;
      descriptor.Kind =
          static_cast<uint32_t>(MetadataPolicyKind::RootDescriptor);
      descriptor.RegisterClass = registerClass;
      descriptor.RegisterSpace = parameter.Descriptor.RegisterSpace;
      descriptor.BaseRegister = parameter.Descriptor.ShaderRegister;
      descriptor.RegisterCount = 1u;
      descriptor.StageMask = stageMask;
      descriptor.ParameterIndex = index;
      descriptor.Visibility = uint32_t(parameter.ShaderVisibility);
      if constexpr (std::is_same_v<std::decay_t<decltype(parameter)>,
                                   hlsl::DxilRootParameter1>)
        descriptor.Flags = uint32_t(parameter.Descriptor.Flags);
      _policy.push_back(descriptor);
    }
  };
  const auto addStaticSamplers =
      [&](const hlsl::DxilStaticSamplerDesc *samplers, uint32_t numSamplers) {
        for (uint32_t index = 0; index < numSamplers; ++index) {
          const hlsl::DxilStaticSamplerDesc &sampler = samplers[index];
          MetadataPolicyParameter parameter;
          parameter.Kind =
              static_cast<uint32_t>(MetadataPolicyKind::StaticSampler);
          parameter.RegisterClass = 3u;
          parameter.RegisterSpace = sampler.RegisterSpace;
          parameter.BaseRegister = sampler.ShaderRegister;
          parameter.RegisterCount = 1u;
          parameter.StageMask =
              RootVisibilityStageMask(sampler.ShaderVisibility);
          // The whole static sampler table is published, referenced or not, so
          // the sampler index of a given slot does not depend on shader
          // liveness.
          parameter.SamplerIndex =
              static_cast<uint32_t>(_policySamplers.size());
          parameter.Visibility = uint32_t(sampler.ShaderVisibility);
          _policySamplers.push_back(MetadataSamplerFromStatic(sampler));
          _policy.push_back(parameter);
        }
      };

  if (root.Version == hlsl::DxilRootSignatureVersion::Version_1_1) {
    addParameters(root.Desc_1_1.pParameters, root.Desc_1_1.NumParameters);
    addStaticSamplers(root.Desc_1_1.pStaticSamplers,
                      root.Desc_1_1.NumStaticSamplers);
  } else {
    addParameters(root.Desc_1_0.pParameters, root.Desc_1_0.NumParameters);
    addStaticSamplers(root.Desc_1_0.pStaticSamplers,
                      root.Desc_1_0.NumStaticSamplers);
  }

  // Overlapping register ranges would make the placement of a binding
  // ambiguous. D3D12 rejects them too, so this only ever fires before the
  // runtime would.
  for (size_t left = 0; left + 1 < _policy.size(); ++left)
    for (size_t right = left + 1; right < _policy.size(); ++right)
      if ((_policy[left].StageMask & _policy[right].StageMask) &&
          MetadataPolicyOverlaps(_policy[left], _policy[right])) {
        AddDiagnostic(2104, "[RootSignature] covers the same register range "
                            "more than once");
        return _full;
      }
  return ok;
}

void ApplySourceInfo(MetadataBindingFact &b, const MetadataDeclarationFact &d) {
  if (!d.UserType.empty()) {
    b.UserType = d.UserType;
    b.UserTypeOrigin = uint32_t(wire::Origin::Source);
  }
  b.Access |= d.Access;
  b.KnownAccess |=
      wire::GloballyCoherent | wire::ReorderCoherent | wire::RasterizerOrdered;
  if (b.RegisterClass == Unknown)
    b.RegisterClass =
        MetadataRegisterNamespace(static_cast<MetadataBindingKind>(b.Type));
  if (d.HasRegister) {
    b.HasDeclarationRegister = 1;
    b.DeclarationRegisterSpace = d.RegisterSpace;
    b.DeclarationRegisterNumber = d.RegisterNumber;
    b.RegisterOrigin = uint32_t(wire::Origin::Explicit);
  }
  if (d.Binding != Unknown && b.DescriptorBinding == Unknown) {
    b.BindingOrigin = uint32_t(wire::Origin::Explicit);
    b.DescriptorSet = d.Set;
    b.DescriptorBinding = d.Binding;
  }
  if (d.Components != Unknown)
    b.Components = d.Components;
  if (d.SampleCount != Unknown)
    b.SampleCount = d.SampleCount;
  if (!b.ScalarKind)
    b.ScalarKind = d.ScalarKind;
  if (b.BitWidth == Unknown)
    b.BitWidth = d.BitWidth;
  if (d.UserType == "AppendStructuredBuffer")
    b.Counter = uint32_t(wire::CounterKind::Append);
  if (d.UserType == "ConsumeStructuredBuffer")
    b.Counter = uint32_t(wire::CounterKind::Consume);
  if (d.Kind == uint32_t(MetadataBindingKind::Sampler))
    b.Comparison = d.UserType == "SamplerComparisonState";
}

void RadRayContractCollector::PublishRootSignatures() {
  const bool dxil = _target == RadRayDxcTarget::DXIL;
  const bool library = _stage == ShaderStage::Library;
  if (library && !dxil) {
    for (auto &e : _metadata.Entries) {
      const auto it = _entryRoots.find(e.Name);
      if (it != _entryRoots.end()) {
        e.RootIndex = uint32_t(_metadata.Roots.size());
        _metadata.Roots.push_back({e.Name, 0, 0, 0, it->second});
      }
    }
  } else if (_hasRootSignature) {
    _metadata.RootSignatureHash = _rootSignatureHash;
    _metadata.HasRootSignature = true;
    _metadata.SerializedRootSignature = _rootSignatureBytes;
    _metadata.Roots.push_back({{}, 0, 0, 0, _rootSignatureBytes});
    for (auto &entry : _metadata.Entries)
      entry.RootIndex = 0;
  }

  // Preserve exact parameter/range order and raw D3D state alongside the
  // portable sampler translation. Library signatures may be global or local.
  for (uint32_t i = 0; i < _metadata.Roots.size(); ++i) {
    auto &root = _metadata.Roots[i];
    hlsl::RootSignatureHandle handle;
    handle.LoadSerialized(root.Serialized.data(),
                          uint32_t(root.Serialized.size()));
    handle.Deserialize();
    const auto *desc = handle.GetDesc();
    if (!desc) {
      AddDiagnostic(2117, "cannot decode serialized root signature");
      continue;
    }
    root.Version = uint32_t(desc->Version);
    root.Flags = desc->Version == hlsl::DxilRootSignatureVersion::Version_1_1
                     ? uint32_t(desc->Desc_1_1.Flags)
                     : uint32_t(desc->Desc_1_0.Flags);
    if (!dxil)
      root.Serialized.clear();
    if (library && !FlattenRootSignaturePolicy(*desc))
      continue;
    const uint32_t base = uint32_t(_metadata.Samplers.size());
    for (auto parameter : _policy) {
      parameter.RootIndex = i;
      if (parameter.SamplerIndex != Unknown)
        parameter.SamplerIndex += base;
      _metadata.Parameters.push_back(parameter);
    }
    _metadata.Samplers.insert(_metadata.Samplers.end(), _policySamplers.begin(),
                              _policySamplers.end());
  }
}

// Final RDAT resources may be shared by several exports, each with a
// different root signature. Resolve usage only after entry attribution.
bool ResolveRootParameters(MetadataFacts &facts, bool dxil, bool full,
                           vector<Diagnostic> &diagnostics) {
  const size_t before = diagnostics.size();
  const auto report = [&](uint32_t code, string message) {
    diagnostics.push_back({code, std::move(message)});
  };
  vector<bool> placed(facts.Bindings.size());
  vector<uint32_t> masks(facts.Bindings.size());
  for (auto &use : facts.Uses) {
    const auto &entry = facts.Entries[use.EntryIndex];
    const uint32_t bit = MetadataStageBitFor(ShaderStage(entry.Stage));
    const auto find = [&](uint32_t cls, uint32_t space, uint32_t reg) {
      if (reg == Unknown || entry.RootIndex == Unknown)
        return Unknown;
      uint32_t fallback = Unknown;
      for (uint32_t i = 0; i < facts.Parameters.size(); ++i) {
        const auto &p = facts.Parameters[i];
        if (p.RootIndex != entry.RootIndex ||
            !MetadataPolicyCovers(p, cls, space, reg))
          continue;
        if (p.StageMask & bit)
          return i;
        fallback = i;
      }
      return fallback;
    };
    if (use.PushIndex != Unknown && entry.RootIndex != Unknown) {
      auto &push = facts.RootConstants[use.PushIndex];
      use.ParameterIndex = find(0, push.RegisterSpace, push.Register);
      if (use.ParameterIndex == Unknown ||
          facts.Parameters[use.ParameterIndex].Kind !=
              uint32_t(MetadataPolicyKind::RootConstants))
        report(2124, "push constant block '" + push.Name +
                         "' is not declared as RootConstants by the policy");
      else {
        const auto &p = facts.Parameters[use.ParameterIndex];
        if (!(p.StageMask & bit) || push.Size > p.Num32BitValues * 4u)
          report(2124,
                 "push constant block '" + push.Name +
                     "' is outside the RootConstants range or visibility");
        else
          push.Flags = 0;
      }
      continue;
    }
    if (use.BindingIndex == Unknown)
      continue;
    auto &b = facts.Bindings[use.BindingIndex];
    const uint32_t space = dxil ? b.Group : b.DeclarationRegisterSpace;
    const uint32_t reg = dxil ? b.Binding : b.DeclarationRegisterNumber;
    use.ParameterIndex = find(b.RegisterClass, space, reg);
    uint32_t placement = uint32_t(MetadataBindingPlacement::Table);
    if (use.ParameterIndex == Unknown) {
      if (dxil && entry.RootIndex != Unknown)
        report(2121, "resource '" + b.Name +
                         "' is not covered by the [RootSignature] policy");
    } else if (!(facts.Parameters[use.ParameterIndex].StageMask & bit)) {
      report(2123, "resource '" + b.Name +
                       "' is used by a stage the [RootSignature] policy "
                       "does not make it visible to");
    } else {
      const auto &p = facts.Parameters[use.ParameterIndex];
      const auto kind = MetadataBindingKind(b.Type);
      switch (MetadataPolicyKind(p.Kind)) {
      case MetadataPolicyKind::RootConstants:
        if (!dxil) {
          report(2124, "'" + b.Name +
                           "' is root constants in the policy, so it needs "
                           "[[vk::push_constant]] to lower the same way on "
                           "both targets");
        } else {
          const uint32_t bytes = p.Num32BitValues * 4u;
          if (b.Count != 1 || (b.TypeIndex != Unknown &&
                               facts.Types[b.TypeIndex].Size > bytes)) {
            report(2124, "constant buffer '" + b.Name +
                             "' is outside the RootConstants range");
            break;
          }
          auto it = std::find_if(
              facts.RootConstants.begin(), facts.RootConstants.end(),
              [&](const MetadataPushFact &push) {
                return push.NativeId == b.NativeId && push.Size == bytes;
              });
          if (it == facts.RootConstants.end()) {
            MetadataPushFact push;
            push.Name = b.Name;
            push.RegisterSpace = space;
            push.Register = reg;
            push.Size = bytes;
            push.TypeIndex = b.TypeIndex;
            push.NativeId = b.NativeId;
            facts.RootConstants.push_back(std::move(push));
            it = facts.RootConstants.end() - 1;
          }
          use.PushIndex = uint32_t(it - facts.RootConstants.begin());
          use.BindingIndex = Unknown;
          it->StageMask |= bit;
          continue;
        }
        break;
      case MetadataPolicyKind::StaticSampler:
        if (kind != MetadataBindingKind::Sampler)
          report(2122, "resource '" + b.Name +
                           "' is not a sampler but the policy places it in a "
                           "static sampler slot");
        else {
          if (dxil)
            placement = uint32_t(MetadataBindingPlacement::StaticSampler);
          use.SamplerIndex = p.SamplerIndex;
        }
        break;
      case MetadataPolicyKind::RootDescriptor:
        if (b.Count != 1 ||
            (kind != MetadataBindingKind::CBuffer &&
             kind != MetadataBindingKind::StructuredBuffer &&
             kind != MetadataBindingKind::RWStructuredBuffer &&
             kind != MetadataBindingKind::RawBuffer &&
             kind != MetadataBindingKind::RWRawBuffer &&
             kind != MetadataBindingKind::AccelerationStructure)) {
          report(2122, "resource '" + b.Name +
                           "' cannot be a root descriptor: only a single "
                           "buffer or constant buffer can be bound by address");
        } else
          placement = uint32_t(MetadataBindingPlacement::RootDescriptor);
        break;
      case MetadataPolicyKind::Table:
        if (p.RegisterCount != UINT_MAX &&
            (!b.Count || uint64_t(reg) + b.Count >
                             uint64_t(p.BaseRegister) + p.RegisterCount))
          report(2121, "resource range '" + b.Name +
                           "' exceeds the [RootSignature] descriptor range");
        break;
      }
    }
    if (!dxil && b.Type == uint32_t(MetadataBindingKind::CombinedImageSampler))
      for (const auto &a : facts.Aliases)
        if (a.BindingIndex == use.BindingIndex &&
            a.Type == uint32_t(MetadataBindingKind::Sampler)) {
          const auto id = find(a.RegisterClass, a.RegisterSpace, a.Register);
          if (id != Unknown && (facts.Parameters[id].StageMask & bit))
            use.SamplerIndex = facts.Parameters[id].SamplerIndex;
        }
    if (!placed[use.BindingIndex]) {
      placed[use.BindingIndex] = true;
      b.Placement = placement;
      b.SamplerIndex = use.SamplerIndex;
    } else {
      if (b.Placement != placement)
        b.Placement = Unknown;
      if (b.SamplerIndex != use.SamplerIndex)
        b.SamplerIndex = Unknown;
    }
    masks[use.BindingIndex] |= bit;
  }
  if (dxil) {
    // A cbuffer used exclusively as root constants no longer has a
    // descriptor. Compact bindings and rebase only surviving uses.
    uint32_t count = 0;
    vector<uint32_t> indices(masks.size(), Unknown);
    for (uint32_t i = 0; i < masks.size(); ++i) {
      if (!masks[i])
        continue;
      if (i != count)
        facts.Bindings[count] = std::move(facts.Bindings[i]);
      facts.Bindings[count].StageMask = masks[i];
      indices[i] = count++;
    }
    facts.Bindings.resize(count);
    for (auto &use : facts.Uses)
      if (use.BindingIndex != Unknown)
        use.BindingIndex = indices[use.BindingIndex];
  }
  return full || diagnostics.size() == before;
}

void RadRayContractCollector::CollectDxilModule(llvm::Module &module) {
  hlsl::DxilModule &dxil = module.GetOrCreateDxilModule();
  // DxilCondenseResources already removed unused symbols and assigned bindings.
  // Read the final table as-is, including resources used by
  // createHandleFromBinding. The AST records which of these bindings were
  // authored explicitly.
  const auto declaration = [&](const hlsl::DxilResourceBase &res) {
    // DXIL can omit namespaces. Resolve explicit resources by class and
    // register before trying a unique, implicitly bound declaration.
    const MetadataDeclarationFact *implicit = nullptr;
    bool ambiguous = false;
    const string name = res.GetGlobalName();
    for (const auto &d : _declarations) {
      if (d.BaseName != name && d.Name != name)
        continue;
      if (d.Kind && MetadataRegisterNamespace(MetadataBindingKind(d.Kind)) !=
                        DxilRegisterClass(res.GetClass()))
        continue;
      if (d.HasRegister && d.RegisterSpace == res.GetSpaceID() &&
          d.RegisterNumber == res.GetLowerBound())
        return &d;
      if (!d.HasRegister) {
        ambiguous |= implicit != nullptr;
        implicit = &d;
      }
    }
    return ambiguous ? nullptr : implicit;
  };
  const auto requireExplicitBinding =
      [&](const hlsl::DxilResourceBase &resource) {
        if (_full)
          return true;
        const auto *source = declaration(resource);
        const string name = resource.GetGlobalName();
        if (!source || !source->HasRegister)
          AddDiagnostic(2111,
                        "DXIL resource '" + name +
                            "' is missing an explicit register() binding");
        else if (resource.GetLowerBound() == UINT_MAX)
          AddDiagnostic(2116, "DXIL live resource '" + name +
                                  "' has no assigned register");
        else
          return true;
        return false;
      };
  DxilLayoutReader layout(dxil.GetTypeSystem(), module.getDataLayout(), _fields,
                          _metadata);
  const auto addResource =
      [&](const hlsl::DxilResourceBase &resource) -> MetadataBindingFact * {
    const auto *source = declaration(resource);
    auto *binding = AddDxilResourceFact(resource, source, _metadata, _stage,
                                        _diagnostics, _full);
    if (binding && source)
      ApplySourceInfo(*binding, *source);
    return binding;
  };
  for (const auto &resource : dxil.GetCBuffers()) {
    if (!requireExplicitBinding(*resource))
      continue;
    MetadataBindingFact *fact = addResource(*resource);
    llvm::Type *resourceType = resource->GetHLSLType();
    if (resourceType != nullptr && resourceType->isPointerTy())
      resourceType = resourceType->getPointerElementType();
    while (const auto *array =
               llvm::dyn_cast_or_null<llvm::ArrayType>(resourceType))
      resourceType = array->getElementType();
    bool unwrapped = false;
    if (const auto *wrapper =
            llvm::dyn_cast_or_null<llvm::StructType>(resourceType)) {
      if (wrapper->getNumElements() == 1 &&
          llvm::isa<llvm::StructType>(wrapper->getElementType(0))) {
        unwrapped = true;
        resourceType = wrapper->getElementType(0);
      }
    }
    auto *type = llvm::dyn_cast_or_null<llvm::StructType>(resourceType);
    const uint32_t typeIndex =
        type == nullptr ? Unknown : layout.Struct(type, true);
    if (fact != nullptr) {
      fact->TypeIndex = typeIndex;
      // Only top-level cbuffer variables have independent usage metadata.
      // A single live ConstantBuffer<T> does not imply all members of T are
      // read.
      unsigned major = 0, minor = 0;
      dxil.GetValidatorVersion(major, minor);
      if (type && !unwrapped &&
          hlsl::DXIL::CompareVersions(major, minor, 1, 5) >= 0)
        if (const auto *ann = dxil.GetTypeSystem().GetStructAnnotation(type))
          for (auto &field : _metadata.Types)
            if (field.ParentIndex == typeIndex &&
                field.Member < ann->GetNumFields())
              field.CBufferUsed =
                  type->getNumElements() < 2 ||
                  ann->GetFieldAnnotation(field.Member).IsCBVarUsed();
      const uint64_t bytes =
          (uint64_t(resource->GetSize()) + 15u) & ~uint64_t(15u);
      if (bytes > UINT_MAX)
        _diagnostics.push_back({2107, "DXIL constant buffer size overflows"});
      else
        fact->BufferByteSize = static_cast<uint32_t>(bytes);
    }
    if (fact != nullptr && typeIndex == Unknown)
      _diagnostics.push_back(
          {2107, "DXIL constant buffer has no valid root type metadata"});
  }
  for (const auto &resource : dxil.GetSamplers())
    if (requireExplicitBinding(*resource))
      if (auto *b = addResource(*resource))
        b->Comparison = resource->IsCompSampler();

  const auto bufferOrImage = [&](const hlsl::DxilResource &r) {
    if (!requireExplicitBinding(r))
      return;
    auto *b = addResource(r);
    if (!b)
      return;
    using RK = hlsl::DXIL::ResourceKind;
    if (r.IsRW())
      b->Access |= wire::Write;
    if (r.IsGloballyCoherent())
      b->Access |= wire::GloballyCoherent;
    if (r.IsReorderCoherent())
      b->Access |= wire::ReorderCoherent;
    if (r.IsROV())
      b->Access |= wire::RasterizerOrdered;
    b->KnownAccess |= wire::GloballyCoherent | wire::ReorderCoherent |
                      wire::RasterizerOrdered;
    if (b->Counter == Unknown)
      b->Counter = uint32_t(r.HasCounter() ? wire::CounterKind::Counter
                                           : wire::CounterKind::None);
    if (r.IsAnyTexture() || r.IsFeedbackTexture() || r.IsTypedBuffer()) {
      b->Arrayed = r.IsArrayKind();
      b->Multisampled =
          r.GetKind() == RK::Texture2DMS || r.GetKind() == RK::Texture2DMSArray;
      b->SampleCount = b->Multisampled
                           ? (r.GetSampleCount() ? r.GetSampleCount() : Unknown)
                           : 1;
      b->Sampled = r.IsRW() ? 2 : 1;
      b->Depth = Unknown;
      b->ImageFormat = Unknown;
      switch (r.GetKind()) {
      case RK::Texture1D:
      case RK::Texture1DArray:
        b->Dimension = uint32_t(wire::Dimension::D1);
        break;
      case RK::Texture3D:
        b->Dimension = uint32_t(wire::Dimension::D3);
        break;
      case RK::TextureCube:
      case RK::TextureCubeArray:
        b->Dimension = uint32_t(wire::Dimension::Cube);
        break;
      case RK::TypedBuffer:
        b->Dimension = uint32_t(wire::Dimension::Buffer);
        break;
      default:
        b->Dimension = uint32_t(wire::Dimension::D2);
        break;
      }
    }
    if (r.IsFeedbackTexture())
      b->FeedbackType = uint32_t(r.GetSamplerFeedbackType());
    if (!r.GetCompType().IsInvalid()) {
      b->ScalarKind = ScalarKindFromCompType(r.GetCompType());
      b->NativeComponentType = uint32_t(r.GetCompType().GetKind());
      b->BitWidth = r.GetCompType().GetSizeInBits();
    }
    if (r.IsStructuredBuffer() || r.IsRawBuffer())
      b->ElementStride = r.IsRawBuffer() ? 4u : r.GetElementStride();
    llvm::Type *ty = r.GetHLSLType();
    if (!ty || !ty->isPointerTy())
      return;
    ty = ty->getPointerElementType();
    while (ty->isArrayTy())
      ty = ty->getArrayElementType();
    auto *wrapper = llvm::dyn_cast<llvm::StructType>(ty);
    if (!wrapper || !wrapper->getNumElements())
      return;
    if (r.IsStructuredBuffer() || r.IsTBuffer() ||
        b->Type == uint32_t(MetadataBindingKind::TextureBuffer)) {
      llvm::Type *element =
          r.IsStructuredBuffer() || (wrapper->getNumElements() == 1 &&
                                     wrapper->getElementType(0)->isStructTy())
              ? wrapper->getElementType(0)
              : wrapper;
      b->TypeIndex = layout.Element(element, r.IsTBuffer(), *b);
      auto &t = _metadata.Types[b->TypeIndex];
      if (r.IsStructuredBuffer())
        t.AllocationSize = b->ElementStride;
      if (r.IsTBuffer())
        b->BufferByteSize = t.AllocationSize;
    } else if (r.IsTypedBuffer()) {
      b->TypeIndex = layout.Element(wrapper->getElementType(0), false, *b);
    }
  };
  for (const auto &resource : dxil.GetSRVs())
    bufferOrImage(*resource);
  for (const auto &resource : dxil.GetUAVs())
    bufferOrImage(*resource);

  CollectDxilEntries(
      dxil, _metadata,
      [&](llvm::Type *type, const hlsl::DxilFieldAnnotation *annotation) {
        return layout.Element(type, false, {}, annotation);
      });

  // The frontend already parsed the policy off the AST. Codegen serializes the
  // same attribute independently, so requiring the two blobs to match is what
  // makes the AST-side policy trustworthy for the SPIR-V lane as well.
  const vector<uint8_t> &serializedRoot = dxil.GetSerializedRootSignature();
  if (!serializedRoot.empty()) {
    if (_hasRootSignature) {
      if (serializedRoot != _rootSignatureBytes)
        AddDiagnostic(2106, "DXIL RootSignature does not match the "
                            "[RootSignature] the frontend parsed");
    } else if (!_hasRootSignatureSource) {
      AddDiagnostic(2106,
                    "DXIL emitted a RootSignature the frontend never saw");
    }
  }
  AttachFieldDeclarations();
  PublishRootSignatures();
}

#ifdef ENABLE_SPIRV_CODEGEN
void RadRayContractCollector::CollectSpirvAction(
    clang::EmitSpirvAction &action) {
  auto *emitter = action.getSpirvEmitter();
  if (!emitter || emitter->getDiagnosticsEngine().hasErrorOccurred())
    return;
  auto *module = emitter->getSpirvBuilder().getModule();
  if (!module)
    return;
  // Never derive liveness from this pre-legalization IR. All pointers are
  // borrowed until this callback returns, so copy only source associations.
  using namespace clang::spirv;
  vector<const SpirvType *> pending;
  for (auto *var : module->getVariables())
    pending.push_back(var->getResultType());
  std::set<const SpirvType *> visited;
  while (!pending.empty()) {
    const auto *type = pending.back();
    pending.pop_back();
    if (!type || !visited.insert(type).second)
      continue;
    if (const auto *p = llvm::dyn_cast<SpirvPointerType>(type))
      pending.push_back(p->getPointeeType());
    else if (const auto *a = llvm::dyn_cast<ArrayType>(type))
      pending.push_back(a->getElementType());
    else if (const auto *a = llvm::dyn_cast<RuntimeArrayType>(type))
      pending.push_back(a->getElementType());
    else if (const auto *s = llvm::dyn_cast<StructType>(type)) {
      for (const auto &f : s->getFields()) {
        pending.push_back(f.type);
        if (f.bitfield)
          _bitFields[{s->getStructName().str(), f.fieldIndex}].push_back(
              {f.name, f.bitfield->offsetInBits, f.bitfield->sizeInBits});
      }
    }
  }
  const auto &mapper = emitter->getDeclResultIdMapper();
  for (const auto &r : mapper.getResourceVarsForRadRay()) {
    const auto *v = r.getSpirvInstr();
    if (!v || v->getDescriptorSetNo() < 0 || v->getBindingNo() < 0)
      continue;
    const auto *decl =
        llvm::dyn_cast_or_null<clang::NamedDecl>(r.getDeclaration());
    _slots.push_back(
        {decl ? decl->getQualifiedNameAsString() : string{},
         v->getDebugName().str(), uint32_t(v->getDescriptorSetNo()),
         uint32_t(v->getBindingNo()), r.isCounter(),
         decl &&
             (r.isResourceDescriptorHeap() || r.isSamplerDescriptorHeap())});
  }
  for (const auto &stageVar : mapper.getStageVarsForRadRay()) {
    const auto *v = stageVar.getSpirvInstr();
    const auto &semantic = stageVar.getSemanticInfo();
    if (!v || semantic.name.empty())
      continue;
    SourceSemantic hint{stageVar.getEntryPoint()
                            ? stageVar.getEntryPoint()->getFunctionName().str()
                            : string{},
                        v->getDebugName().str(),
                        semantic.name.str(),
                        uint32_t(stageVar.getStorageClass()),
                        Unknown,
                        0,
                        0,
                        NotApplicable,
                        semantic.index};
    for (auto *d : module->getDecorationsForRadRay()) {
      if (!d || d->getTarget() != v || d->getParams().empty())
        continue;
      const auto value = d->getParams().front();
      switch (d->getDecoration()) {
      case spv::Decoration::Location:
        hint.Location = value;
        break;
      case spv::Decoration::Component:
        hint.Component = value;
        break;
      case spv::Decoration::Index:
        hint.Index = value;
        break;
      case spv::Decoration::BuiltIn:
        hint.Builtin = value;
        break;
      default:
        break;
      }
    }
    for (uint32_t k = 0; k < std::max(1u, stageVar.getLocationCount()); ++k) {
      _semantics.push_back(hint);
      ++hint.SemanticIndex;
      if (hint.Location != Unknown)
        ++hint.Location;
    }
  }
}

bool RadRayContractCollector::FinishSpirv(const vector<uint8_t> &bytes,
                                          uint32_t environment) {
  string error;
  const auto stage = _stage == ShaderStage::Library ? ShaderStage::All : _stage;
  if (!ReflectSpirv(bytes, stage, _selected, {}, environment, _metadata, error,
                    _bitFields)) {
    AddDiagnostic(2130,
                  error.empty() ? "cannot reflect emitted SPIR-V" : error);
    return false;
  }
  for (uint32_t index = 0; index < _metadata.Entries.size(); ++index) {
    auto it = _entryProperties.find(_metadata.Entries[index].Name);
    if (it != _entryProperties.end())
      for (auto &p : it->second) {
        p.EntryIndex = index;
        _metadata.Properties.push_back(std::move(p));
      }
  }
  for (auto &sig : _metadata.Signatures) {
    const auto &entry = _metadata.Entries[sig.EntryIndex];
    const SourceSemantic *match = nullptr;
    for (const auto &s : _semantics) {
      if (sig.StorageClass != s.Storage || sig.Location != s.Location ||
          sig.Component != s.Component || sig.Index != s.Index ||
          sig.BuiltIn != s.Builtin)
        continue;
      if (!s.Entry.empty() && s.Entry != entry.Name &&
          _metadata.Entries.size() > 1 && sig.Name != s.Name)
        continue;
      if (match && match->Entry == entry.Name)
        continue;
      match = &s;
    }
    if (match) {
      sig.Semantic = match->Semantic;
      sig.SemanticIndex = match->SemanticIndex;
      sig.SemanticOrigin = uint32_t(wire::Origin::Source);
    }
  }
  std::map<string, uint32_t> owners, counters;
  for (uint32_t i = 0; i < _metadata.Bindings.size(); ++i) {
    auto &b = _metadata.Bindings[i];
    const SourceSlot *slot = nullptr;
    for (const auto &s : _slots)
      if (s.Set == b.Group && s.Binding == b.Binding &&
          (!slot || s.NativeName == b.Name))
        slot = &s;
    const auto *source = slot ? FindDeclaration(slot->Name) : nullptr;
    if (!source)
      source = FindDeclaration(b.Name);
    const bool combined =
        b.Type == uint32_t(MetadataBindingKind::CombinedImageSampler);
    for (const auto &d : _declarations) {
      if (d.Set != b.Group || d.Binding != b.Binding)
        continue;
      if (combined && d.Combined) {
        _metadata.Aliases.push_back(
            {i, d.Name, d.Kind,
             MetadataRegisterNamespace(
                 static_cast<MetadataBindingKind>(d.Kind)),
             d.HasRegister ? d.RegisterSpace : Unknown,
             d.HasRegister ? d.RegisterNumber : Unknown});
        if (d.Kind == uint32_t(MetadataBindingKind::Sampler)) {
          b.Comparison = d.UserType == "SamplerComparisonState";
          continue;
        }
      }
      if (!source || d.Name == b.Name || d.BaseName == b.Name ||
          (combined && d.Combined))
        source = &d;
    }
    const bool heap = slot && slot->Heap;
    const bool counter = slot && slot->Counter;
    const bool explicitBinding =
        source && (counter ? source->CounterBinding != Unknown
                           : source->Binding != Unknown);
    b.BindingOrigin = uint32_t(explicitBinding ? wire::Origin::Explicit
                                               : wire::Origin::Automatic);
    if (heap) {
      b.Access |= wire::Heap;
      b.KnownAccess |= wire::Heap;
      for (const auto &use : _metadata.Uses)
        if (use.BindingIndex == i)
          _metadata.Entries[use.EntryIndex].Flags |=
              b.Type == uint32_t(MetadataBindingKind::Sampler)
                  ? wire::SamplerHeap
                  : wire::ResourceHeap;
    }
    if (!_full && !explicitBinding && !heap && !counter)
      AddDiagnostic(2113,
                    "SPIR-V resource '" + b.Name +
                        "' is missing an explicit [[vk::binding]] binding");
    if (counter) {
      b.Type = uint32_t(MetadataBindingKind::CounterBuffer);
      counters[slot->Name] = i;
      continue;
    }
    if (!source)
      continue;
    owners[source->Name] = i;
    if (!combined && source->Kind != uint32_t(MetadataBindingKind::Unknown))
      b.Type = source->Kind;
    b.Name = source->Name;
    ApplySourceInfo(b, *source);
    if (b.Type == uint32_t(MetadataBindingKind::InputAttachment) &&
        (b.InputAttachmentIndex != source->InputAttachmentIndex ||
         b.StageMask != MetadataStageBitFor(ShaderStage::Pixel)))
      AddDiagnostic(
          2119,
          "input attachment requires an explicit fragment-stage input index");
  }
  for (const auto &counter : counters) {
    const auto it = owners.find(counter.first);
    if (it == owners.end())
      continue;
    auto &owner = _metadata.Bindings[it->second];
    owner.CounterIndex = counter.second;
    if (owner.Counter == Unknown || !owner.Counter)
      owner.Counter = uint32_t(wire::CounterKind::Counter);
    _metadata.Bindings[counter.second].OwnerIndex = it->second;
  }
  for (auto &push : _metadata.RootConstants) {
    const auto *source = FindDeclaration(push.Name);
    if (!source)
      for (const auto &d : _declarations)
        if (d.HasVkPushConstant)
          source = &d;
    if (source && source->HasRegister) {
      push.Name = source->Name;
      push.Register = source->RegisterNumber;
      push.RegisterSpace = source->RegisterSpace;
    } else if (!_full) {
      AddDiagnostic(
          2120,
          "push constant block '" + push.Name +
              "' needs a register() annotation to be placed on both targets");
    }
  }
  AttachFieldDeclarations();
  PublishRootSignatures();
  return true;
}
#endif

Hash128 MakeContractHash(const ContractData &contract) {
  uint64_t first = 1469598103934665603ull;
  uint64_t second = 1099511628211ull;
  auto addText = [&](string_view value) {
    for (const char character : value)
      HashByte(first, second, static_cast<uint8_t>(character));
    HashByte(first, second, 0xff);
  };
  addText(contract.Kind == ShaderKind::Library    ? "library"
          : contract.Kind == ShaderKind::Graphics ? "graphics"
                                                  : "compute");
  for (const KeywordGroup &group : contract.KeywordGroups) {
    addText(group.Name);
    for (const string &value : group.Values)
      addText(value);
  }
  for (const EntryPoint &entry : contract.EntryPoints) {
    addText(entry.Name);
    HashByte(first, second, static_cast<uint8_t>(entry.Stage));
  }
  Hash128 hash{};
  for (uint32_t index = 0; index < 8; ++index) {
    hash.Bytes[index] = static_cast<uint8_t>(first >> (index * 8));
    hash.Bytes[index + 8] = static_cast<uint8_t>(second >> (index * 8));
  }
  return hash;
}

vector<uint8_t> EncodeContract(const ContractData &contract) {
  vector<uint8_t> bytes;
  AppendU32(bytes, radray::shader::kRadRayDxcContractWireMagic);
  AppendU16(bytes, radray::shader::kRadRayDxcContractWireSchemaVersion);
  AppendByte(bytes, static_cast<uint8_t>(contract.Kind));
  AppendByte(bytes, 0);
  AppendU16(bytes, 0);
  AppendU32(bytes, static_cast<uint32_t>(contract.KeywordGroups.size()));
  for (const KeywordGroup &group : contract.KeywordGroups) {
    AppendString(bytes, group.Name);
    AppendU32(bytes, static_cast<uint32_t>(group.Values.size()));
    for (const string &value : group.Values)
      AppendString(bytes, value);
  }
  AppendU32(bytes, static_cast<uint32_t>(contract.EntryPoints.size()));
  for (const EntryPoint &entry : contract.EntryPoints) {
    AppendString(bytes, entry.Name);
    AppendByte(bytes, static_cast<uint8_t>(entry.Stage));
    AppendByte(bytes, 0);
    AppendU16(bytes, 0);
  }
  bytes.insert(bytes.end(), contract.Hash.Bytes,
               contract.Hash.Bytes + sizeof(contract.Hash.Bytes));
  return bytes;
}

wstring ProfileName(const char *stage, uint32_t shaderModel) {
  llvm::StringRef name = LookupShaderModel(stage, shaderModel)->GetName();
  return wstring(name.begin(), name.end());
}

wstring ProfileForStage(ShaderStage stage, uint32_t shaderModel) {
  return stage < ShaderStage::Count
             ? ProfileName(wire::Profiles[uint8_t(stage)], shaderModel)
             : wstring{};
}

bool ToWide(string_view value, wstring &result) {
  if (value.size() >= static_cast<size_t>(std::numeric_limits<int>::max()))
    return false;
  return Unicode::UTF8ToWideString(value.data(), value.size(), &result);
}

bool AppendIncludePathArguments(RadRayDxcIncludePathListView includePaths,
                                vector<wstring> &arguments, string &error) {
  if (includePaths.Count > kMaxCollectionCount ||
      (includePaths.Count != 0 && includePaths.Paths == nullptr)) {
    error = "include path list is invalid";
    return false;
  }
  arguments.reserve(arguments.size() +
                    static_cast<size_t>(includePaths.Count) * 2);
  for (uint32_t index = 0; index < includePaths.Count; ++index) {
    const RadRayDxcBlobView path = includePaths.Paths[index];
    if (path.Data == nullptr || path.Size == 0 ||
        path.Size >= static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
        std::memchr(path.Data, 0, path.Size) != nullptr) {
      error = "include path contains an invalid UTF-8 blob";
      return false;
    }
    const auto *data = reinterpret_cast<const char *>(path.Data);
    wstring widePath;
    if (!ToWide(string_view{data, path.Size}, widePath)) {
      error = "include path is not valid UTF-8";
      return false;
    }
    arguments.emplace_back(L"-I");
    arguments.push_back(std::move(widePath));
  }
  return true;
}

bool CheckDxcResult(const CComPtr<IDxcResult> &result, uint32_t errorCode,
                    string_view fallback, vector<Diagnostic> &diagnostics) {
  HRESULT status = E_FAIL;
  if (FAILED(result->GetStatus(&status)) || FAILED(status)) {
    CComPtr<IDxcBlobUtf8> errors;
    if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors),
                                    nullptr)) &&
        errors != nullptr && errors->GetStringLength() != 0) {
      const char *text = static_cast<const char *>(errors->GetBufferPointer());
      diagnostics.push_back(
          {errorCode, string{text, text + errors->GetStringLength()}});
    } else {
      diagnostics.push_back({errorCode, string{fallback}});
    }
    return false;
  }
  return true;
}

bool CollectContractWithFrontend(const DiscoveryRequest &request,
                                 RadRayDxcTarget target,
                                 RadRayDxcIncludePathListView includePaths,
                                 ContractData &contract,
                                 vector<Diagnostic> &diagnostics) {
  CComPtr<IDxcUtils> utils;
  if (FAILED(CreateDxcUtils(IID_PPV_ARGS(&utils)))) {
    diagnostics.push_back({2002, "fork DXC utils instance creation failed"});
    return false;
  }

  vector<wstring> argumentStorage;
  argumentStorage.emplace_back(L"-HV");
  argumentStorage.push_back(request.HlslVersion ==
                                    radray::shader::kRadRayDxcHlsl202x
                                ? L"202x"
                                : std::to_wstring(request.HlslVersion));
  argumentStorage.emplace_back(L"-T");
  // Use the concrete profile for explicit selection. For auto-discovery the
  // only syntax profile capable of seeing all exports is a library.
  if (request.Stage != ShaderStage::All &&
      request.Stage != ShaderStage::Library) {
    argumentStorage.push_back(
        ProfileForStage(request.Stage, request.ShaderModel));
    argumentStorage.emplace_back(L"-E");
    wstring entry;
    if (!ToWide(request.Entry, entry)) {
      diagnostics.push_back({2000, "entry name is not valid UTF-8"});
      return false;
    }
    argumentStorage.push_back(std::move(entry));
  } else {
    argumentStorage.push_back(ProfileName(
        "lib", request.ShaderModel == 60 ? 61 : request.ShaderModel));
    // Syntax-only discovery emits no object. DXC rejects lib_6_1/2 unless
    // validation is disabled for that parse. Emitting compiles always validate.
    if (request.ShaderModel < 63)
      argumentStorage.emplace_back(L"-Vd");
  }
  if (request.Enable16BitTypes)
    argumentStorage.emplace_back(L"-enable-16bit-types");
  if (request.AllResourcesBound != 0)
    argumentStorage.emplace_back(L"-all_resources_bound");
  if (request.WarningPolicy != 0)
    argumentStorage.emplace_back(L"-WX");
  if (target == RadRayDxcTarget::DXIL) {
    // Discovery parses the same source as the stage compiles, so it has to
    // tolerate the [[vk::*]] authorization attributes this lane ignores.
    argumentStorage.emplace_back(L"-Wno-ignored-attributes");
  }
  if (target == RadRayDxcTarget::SPIRV) {
    argumentStorage.emplace_back(L"-spirv");
    argumentStorage.emplace_back(request.SpirvTargetEnv
                                     ? L"-fspv-target-env=vulkan1.3"
                                     : L"-fspv-target-env=vulkan1.2");
  }
  for (const NameValue &define : request.Defines) {
    const string argument = "-D" + define.Name + "=" + define.Value;
    wstring wideArgument;
    if (!ToWide(argument, wideArgument)) {
      diagnostics.push_back({2000, "define argument is not valid UTF-8"});
      return false;
    }
    argumentStorage.push_back(std::move(wideArgument));
  }
  string pathError;
  if (!AppendIncludePathArguments(includePaths, argumentStorage, pathError)) {
    diagnostics.push_back({2000, std::move(pathError)});
    return false;
  }

  vector<LPCWSTR> arguments;
  arguments.reserve(argumentStorage.size());
  for (const wstring &argument : argumentStorage)
    arguments.push_back(argument.c_str());

  wstring sourceNameWide;
  if (!ToWide(request.SourceName, sourceNameWide)) {
    diagnostics.push_back({2000, "source name is not valid UTF-8"});
    return false;
  }
  CComPtr<IDxcCompilerArgs> compilerArgs;
  if (FAILED(utils->BuildArguments(sourceNameWide.c_str(), nullptr, nullptr,
                                   arguments.data(),
                                   static_cast<uint32_t>(arguments.size()),
                                   nullptr, 0, &compilerArgs))) {
    diagnostics.push_back({2003, "fork DXC argument construction failed"});
    return false;
  }

  CComPtr<IDxcIncludeHandler> includeHandler;
  if (FAILED(utils->CreateDefaultIncludeHandler(&includeHandler))) {
    diagnostics.push_back(
        {2003, "fork DXC default include handler creation failed"});
    return false;
  }

  DxcBuffer sourceBuffer{};
  sourceBuffer.Ptr = request.RootSource.data();
  sourceBuffer.Size = request.RootSource.size();
  sourceBuffer.Encoding = DXC_CP_UTF8;
  RadRayFrontendObserver observer(request.SourceName, target, request.Stage,
                                  true, request.Entry, request.Full);
  CComPtr<IDxcResult> result;
  if (FAILED(CompileDxcWithRadRayObserver(
          &sourceBuffer, compilerArgs->GetArguments(), compilerArgs->GetCount(),
          includeHandler.p, &observer, IID_PPV_ARGS(&result)))) {
    diagnostics.push_back({2003, "fork DXC frontend contract call failed"});
    return false;
  }
  if (!CheckDxcResult(result, 2004,
                      "fork DXC rejected the frontend contract request",
                      diagnostics))
    return false;
  return observer.Finalize(contract, diagnostics);
}

bool CompileStage(const CompileRequest &request, RadRayDxcTarget target,
                  const EntryPoint &entry,
                  RadRayDxcIncludePathListView includePaths,
                  StageOutput &output, vector<Diagnostic> &diagnostics) {
  CComPtr<IDxcUtils> utils;
  if (FAILED(CreateDxcUtils(IID_PPV_ARGS(&utils)))) {
    diagnostics.push_back({2002, "fork DXC utils instance creation failed"});
    return false;
  }
  vector<wstring> argumentStorage;
  argumentStorage.emplace_back(L"-HV");
  argumentStorage.push_back(request.HlslVersion ==
                                    radray::shader::kRadRayDxcHlsl202x
                                ? L"202x"
                                : std::to_wstring(request.HlslVersion));
  if (request.Enable16BitTypes)
    argumentStorage.emplace_back(L"-enable-16bit-types");
  argumentStorage.emplace_back(request.Optimize != 0 ? L"-O3" : L"-Od");
  if (request.DebugInfo != 0)
    argumentStorage.emplace_back(L"-Zi");
  if (request.AllResourcesBound != 0)
    argumentStorage.emplace_back(L"-all_resources_bound");
  if (request.WarningPolicy != 0)
    argumentStorage.emplace_back(L"-WX");
  if (target == RadRayDxcTarget::DXIL) {
    if (entry.Stage != ShaderStage::Library)
      argumentStorage.emplace_back(L"-Qstrip_rootsignature");
    // A push block is authorized with [[vk::push_constant]], which this lane
    // ignores by design. Without this the warning becomes an error under -WX
    // and the same source could not compile for both targets.
    argumentStorage.emplace_back(L"-Wno-ignored-attributes");
  }
  if (target == RadRayDxcTarget::SPIRV) {
    argumentStorage.emplace_back(L"-spirv");
    argumentStorage.emplace_back(request.SpirvTargetEnv
                                     ? L"-fspv-target-env=vulkan1.3"
                                     : L"-fspv-target-env=vulkan1.2");
  }
  for (const NameValue &define : request.Defines) {
    const string argument = "-D" + define.Name + "=" + define.Value;
    wstring wideArgument;
    if (!ToWide(argument, wideArgument)) {
      diagnostics.push_back({2000, "define argument is not valid UTF-8"});
      return false;
    }
    argumentStorage.push_back(std::move(wideArgument));
  }
  for (const NameValue &assignment : request.Assignments) {
    const string argument = "-D" + assignment.Name + "=" + assignment.Value;
    wstring wideArgument;
    if (!ToWide(argument, wideArgument)) {
      diagnostics.push_back(
          {2000, "keyword assignment argument is not valid UTF-8"});
      return false;
    }
    argumentStorage.push_back(std::move(wideArgument));
  }
  string pathError;
  if (!AppendIncludePathArguments(includePaths, argumentStorage, pathError)) {
    diagnostics.push_back({2000, std::move(pathError)});
    return false;
  }
  vector<LPCWSTR> arguments;
  arguments.reserve(argumentStorage.size());
  for (const wstring &argument : argumentStorage)
    arguments.push_back(argument.c_str());

  wstring sourceName;
  wstring entryName;
  if (!ToWide(request.SourceName, sourceName) ||
      !ToWide(entry.Name, entryName)) {
    diagnostics.push_back({2000, "source or entry name is not valid UTF-8"});
    return false;
  }
  if (!LookupShaderModel(wire::Profiles[uint8_t(entry.Stage)],
                         request.ShaderModel)
           ->IsValidForDxil()) {
    diagnostics.push_back(
        {2004, "requested stage is unavailable at this shader model"});
    return false;
  }
  const wstring stageProfile =
      ProfileForStage(entry.Stage, request.ShaderModel);
  CComPtr<IDxcCompilerArgs> compilerArgs;
  if (FAILED(utils->BuildArguments(
          sourceName.c_str(), entryName.empty() ? nullptr : entryName.c_str(),
          stageProfile.c_str(), arguments.data(),
          static_cast<uint32_t>(arguments.size()), nullptr, 0,
          &compilerArgs))) {
    diagnostics.push_back({2003, "fork DXC argument construction failed"});
    return false;
  }
  CComPtr<IDxcIncludeHandler> includeHandler;
  if (FAILED(utils->CreateDefaultIncludeHandler(&includeHandler))) {
    diagnostics.push_back(
        {2003, "fork DXC default include handler creation failed"});
    return false;
  }
  DxcBuffer source{};
  source.Ptr = request.RootSource.data();
  source.Size = request.RootSource.size();
  source.Encoding = DXC_CP_UTF8;
  RadRayFrontendObserver observer(request.SourceName, target, entry.Stage,
                                  false, entry.Name, request.Full);
  CComPtr<IDxcResult> result;
  if (FAILED(CompileDxcWithRadRayObserver(
          &source, compilerArgs->GetArguments(), compilerArgs->GetCount(),
          includeHandler.p, &observer, IID_PPV_ARGS(&result)))) {
    diagnostics.push_back({2003, "fork DXC Compile call failed"});
    return false;
  }
  if (!CheckDxcResult(result, 2004,
                      "fork DXC rejected the typed compile request",
                      diagnostics)) {
    return false;
  }
  CComPtr<IDxcBlob> object;
  if (FAILED(
          result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr)) ||
      object == nullptr || object->GetBufferSize() == 0) {
    diagnostics.push_back({2005, "fork DXC returned no object blob"});
    return false;
  }
  const auto *data = static_cast<const uint8_t *>(object->GetBufferPointer());
  output.Bytecode.assign(data, data + object->GetBufferSize());

#ifdef ENABLE_SPIRV_CODEGEN
  if (target == RadRayDxcTarget::SPIRV &&
      !observer.FinishSpirv(output.Bytecode, request.SpirvTargetEnv)) {
    observer.AppendDiagnostics(diagnostics);
    return false;
  }
#endif
  output.Facts = observer.Metadata();
  output.Facts.Module().Profile =
      string(stageProfile.begin(), stageProfile.end());
  output.Facts.Module().ShaderModel = request.ShaderModel;
  output.Facts.Module().HlslVersion = request.HlslVersion;
  if (!observer.AppendDiagnostics(diagnostics))
    return false;
  if (target == RadRayDxcTarget::DXIL) {
    if (!FinishDxil(output, entry.Stage == ShaderStage::Library, diagnostics))
      return false;
    if (entry.Stage == ShaderStage::Library)
      return ResolveRootParameters(output.Facts, true, request.Full,
                                   diagnostics);
    CComPtr<IDxcBlob> rootSignature;
    if (SUCCEEDED(result->GetOutput(DXC_OUT_ROOT_SIGNATURE,
                                    IID_PPV_ARGS(&rootSignature), nullptr)) &&
        rootSignature != nullptr && rootSignature->GetBufferSize() != 0) {
      const auto *rootData =
          static_cast<const uint8_t *>(rootSignature->GetBufferPointer());
      output.RootSignature.assign(rootData,
                                  rootData + rootSignature->GetBufferSize());
    }
    // The frontend parsed the policy off the AST and already compared its
    // serialized form against the module's copy. This is the container-level
    // witness of the same invariant: the emitted container has to wrap exactly
    // the bytes the frontend produced.
    if (output.Facts.HasRootSignature != !output.RootSignature.empty()) {
      diagnostics.push_back(
          {2106,
           "DXIL RootSignature observer state does not match DXC output"});
      return false;
    }
    if (output.Facts.HasRootSignature) {
      const hlsl::DxilContainerHeader *container = hlsl::IsDxilContainerLike(
          output.RootSignature.data(), output.RootSignature.size());
      const hlsl::DxilPartHeader *part =
          container != nullptr && hlsl::IsValidDxilContainer(
                                      container, output.RootSignature.size())
              ? hlsl::GetDxilPartByType(container, hlsl::DFCC_RootSignature)
              : nullptr;
      if (part == nullptr) {
        diagnostics.push_back({2106, "DXIL RootSignature output is not a "
                                     "container with a policy part"});
        return false;
      }
      const auto *partData =
          reinterpret_cast<const uint8_t *>(hlsl::GetDxilPartData(part));
      if (part->PartSize != output.Facts.SerializedRootSignature.size() ||
          std::memcmp(partData, output.Facts.SerializedRootSignature.data(),
                      part->PartSize) != 0) {
        diagnostics.push_back({2106, "DXIL RootSignature container does not "
                                     "match the frontend's policy"});
        return false;
      }
      // The container is what the wire carries on this target; the hash keeps
      // identifying the policy, not the container that wraps it.
      output.Facts.Roots.front().Serialized = output.RootSignature;
    }
  }
  return ResolveRootParameters(output.Facts, target == RadRayDxcTarget::DXIL,
                               request.Full, diagnostics);
}

class RadRayDxcResult : public IRadRayDxcResult {
private:
  DXC_MICROCOM_TM_REF_FIELDS()

  struct LaneStorage {
    bool Present{false};
    vector<uint8_t> Bytecode;
    vector<uint8_t> Metadata;
  };

  struct DiagnosticStorage {
    uint32_t Code{0};
    string Message;
  };

  RadRayDxcCompileStatus _status{RadRayDxcCompileStatus::InvalidRequest};
  RadRayDxcAbiInfo _abi{};
  vector<uint8_t> _contract;
  LaneStorage _lanes[2];
  vector<DiagnosticStorage> _diagnostics;

public:
  DXC_MICROCOM_TM_ADDREF_RELEASE_IMPL()
  DXC_MICROCOM_TM_CTOR(RadRayDxcResult)

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid,
                                           void **ppvObject) override {
    return DoBasicQueryInterface<IRadRayDxcResult>(this, iid, ppvObject);
  }

  HRESULT STDMETHODCALLTYPE GetStatus(RadRayDxcCompileStatus *status) override {
    if (status == nullptr)
      return E_POINTER;
    *status = _status;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetAbiInfo(RadRayDxcAbiInfo *info) override {
    if (info == nullptr)
      return E_POINTER;
    *info = _abi;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetContractBlob(RadRayDxcBlobView *blob) override {
    if (blob == nullptr)
      return E_POINTER;
    blob->Data = _contract.empty() ? nullptr : _contract.data();
    blob->Size = static_cast<uint32_t>(_contract.size());
    return _contract.empty() ? E_BOUNDS : S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetTargetLane(RadRayDxcTarget target,
                                          RadRayDxcLaneView *lane) override {
    if (lane == nullptr)
      return E_POINTER;
    if (target != RadRayDxcTarget::DXIL && target != RadRayDxcTarget::SPIRV)
      return E_INVALIDARG;
    const LaneStorage &storage = _lanes[static_cast<uint32_t>(target)];
    if (!storage.Present)
      return E_BOUNDS;
    lane->Target = target;
    lane->Bytecode = {storage.Bytecode.data(),
                      static_cast<uint32_t>(storage.Bytecode.size())};
    lane->Metadata = {storage.Metadata.data(),
                      static_cast<uint32_t>(storage.Metadata.size())};
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetDiagnosticCount(uint32_t *count) override {
    if (count == nullptr)
      return E_POINTER;
    *count = static_cast<uint32_t>(_diagnostics.size());
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE
  GetDiagnostic(uint32_t index, RadRayDxcDiagnosticView *diagnostic) override {
    if (diagnostic == nullptr)
      return E_POINTER;
    if (index >= _diagnostics.size())
      return E_BOUNDS;
    const DiagnosticStorage &stored = _diagnostics[index];
    diagnostic->Code = stored.Code;
    diagnostic->MessageUtf8 = {
        reinterpret_cast<const uint8_t *>(stored.Message.data()),
        static_cast<uint32_t>(stored.Message.size())};
    return S_OK;
  }

  void SetStatus(RadRayDxcCompileStatus status) noexcept { _status = status; }

  void SetAbi() noexcept {
    _abi = {};
    _abi.AbiVersion = radray::shader::kRadRayDxcAbiVersion;
    _abi.MetadataSchemaVersion =
        radray::shader::kRadRayDxcMetadataSchemaVersion;
    _abi.ToolchainMajor = 1;
    _abi.ToolchainMinor = 10;
    std::memcpy(_abi.ToolchainIdentity.Bytes, kToolchainIdentity,
                sizeof(kToolchainIdentity));
  }

  void SetContract(vector<uint8_t> contract) {
    _contract = std::move(contract);
  }

  void SetLane(RadRayDxcTarget target, vector<uint8_t> bytecode,
               vector<uint8_t> metadata) {
    LaneStorage &storage = _lanes[static_cast<uint32_t>(target)];
    storage.Present = true;
    storage.Bytecode = std::move(bytecode);
    storage.Metadata = std::move(metadata);
  }

  void ClearLanes() noexcept {
    for (LaneStorage &lane : _lanes) {
      lane.Present = false;
      lane.Bytecode.clear();
      lane.Metadata.clear();
    }
  }

  void AddDiagnostic(uint32_t code, string message) {
    for (const auto &d : _diagnostics)
      if (d.Code == code && d.Message == message)
        return;
    _diagnostics.push_back({code, std::move(message)});
  }
};

template <typename T> CComPtr<T> AllocateComObject() {
  return CComPtr<T>(T::Alloc(DxcGetThreadMallocNoRef()));
}

HRESULT PublishResult(CComPtr<RadRayDxcResult> &result,
                      IRadRayDxcResult **output) {
  if (result.p == nullptr)
    return E_OUTOFMEMORY;
  return result->QueryInterface(radray::shader::IID_IRadRayDxcResult,
                                reinterpret_cast<void **>(output));
}

bool ValidateAssignments(const CompileRequest &request,
                         const ContractData &contract, string &error) {
  for (const NameValue &assignment : request.Assignments) {
    const auto group = std::find_if(contract.KeywordGroups.begin(),
                                    contract.KeywordGroups.end(),
                                    [&](const KeywordGroup &value) {
                                      return value.Name == assignment.Name;
                                    });
    if (group == contract.KeywordGroups.end()) {
      error = "keyword assignment names an unknown group";
      return false;
    }
    if (std::find(group->Values.begin(), group->Values.end(),
                  assignment.Value) == group->Values.end()) {
      error = "keyword assignment value is outside its declared domain";
      return false;
    }
  }
  for (const KeywordGroup &group : contract.KeywordGroups) {
    const size_t count = static_cast<size_t>(std::count_if(
        request.Assignments.begin(), request.Assignments.end(),
        [&](const NameValue &value) { return value.Name == group.Name; }));
    if (count != 1) {
      error =
          "concrete compile requires one assignment for every keyword group";
      return false;
    }
  }
  return true;
}

class RadRayDxcCompiler : public IRadRayDxcCompiler {
private:
  DXC_MICROCOM_TM_REF_FIELDS()

public:
  DXC_MICROCOM_TM_ADDREF_RELEASE_IMPL()
  DXC_MICROCOM_TM_CTOR(RadRayDxcCompiler)

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid,
                                           void **ppvObject) override {
    return DoBasicQueryInterface<IRadRayDxcCompiler>(this, iid, ppvObject);
  }

  HRESULT STDMETHODCALLTYPE GetAbiInfo(RadRayDxcAbiInfo *info) override {
    if (info == nullptr)
      return E_POINTER;
    *info = {};
    info->AbiVersion = radray::shader::kRadRayDxcAbiVersion;
    info->MetadataSchemaVersion =
        radray::shader::kRadRayDxcMetadataSchemaVersion;
    info->ToolchainMajor = 1;
    info->ToolchainMinor = 10;
    std::memcpy(info->ToolchainIdentity.Bytes, kToolchainIdentity,
                sizeof(kToolchainIdentity));
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE DiscoverSourceContract(
      RadRayDxcBlobView request, RadRayDxcIncludePathListView includePaths,
      IRadRayDxcResult **result) override {
    if (result == nullptr)
      return E_POINTER;
    *result = nullptr;
    if (request.Data == nullptr || request.Size == 0)
      return E_INVALIDARG;
    DxcThreadMalloc threadMalloc(m_pMalloc);
    CComPtr<RadRayDxcResult> output = AllocateComObject<RadRayDxcResult>();
    if (output.p == nullptr)
      return E_OUTOFMEMORY;
    output->SetAbi();
    DiscoveryRequest parsed;
    string error;
    ContractData contract;
    vector<Diagnostic> diagnostics;
    if (!ReadDiscoveryRequest(request, parsed, error)) {
      output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
      if (!error.empty())
        output->AddDiagnostic(2000, std::move(error));
      for (Diagnostic &diagnostic : diagnostics)
        output->AddDiagnostic(diagnostic.Code, std::move(diagnostic.Message));
      return PublishResult(output, result);
    }
    bool hasContract = false;
    if ((parsed.Targets & 1u) != 0) {
      if (!CollectContractWithFrontend(parsed, RadRayDxcTarget::DXIL,
                                       includePaths, contract, diagnostics)) {
        output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
        for (Diagnostic &diagnostic : diagnostics)
          output->AddDiagnostic(diagnostic.Code, std::move(diagnostic.Message));
        return PublishResult(output, result);
      }
      hasContract = true;
    }
    if ((parsed.Targets & 2u) != 0) {
      ContractData spirvContract;
      if (!CollectContractWithFrontend(parsed, RadRayDxcTarget::SPIRV,
                                       includePaths, spirvContract,
                                       diagnostics)) {
        output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
        for (Diagnostic &diagnostic : diagnostics)
          output->AddDiagnostic(diagnostic.Code, std::move(diagnostic.Message));
        return PublishResult(output, result);
      }
      if (hasContract &&
          EncodeContract(contract) != EncodeContract(spirvContract)) {
        output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
        output->AddDiagnostic(
            2011,
            "DXIL and SPIR-V frontends discovered different source contracts");
        return PublishResult(output, result);
      }
      if (!hasContract) {
        contract = std::move(spirvContract);
        hasContract = true;
      }
    }
    if (!hasContract) {
      output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
      output->AddDiagnostic(2000, "discovery request did not select a target");
      return PublishResult(output, result);
    }
    output->SetStatus(RadRayDxcCompileStatus::Success);
    output->SetContract(EncodeContract(contract));
    return PublishResult(output, result);
  }

  HRESULT STDMETHODCALLTYPE ImportSpirv(RadRayDxcBlobView request,
                                        IRadRayDxcResult **result) override {
    if (!result)
      return E_POINTER;
    *result = nullptr;
    if (!request.Data || !request.Size)
      return E_INVALIDARG;
    DxcThreadMalloc threadMalloc(m_pMalloc);
    auto output = AllocateComObject<RadRayDxcResult>();
    if (!output.p)
      return E_OUTOFMEMORY;
    output->SetAbi();
    const auto fail = [&](string message) {
      output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
      output->AddDiagnostic(2130, std::move(message));
      return PublishResult(output, result);
    };
#ifdef ENABLE_SPIRV_CODEGEN
    WireReader reader(request);
    uint32_t magic, mappingCount, count, environment;
    uint16_t version, reserved;
    if (!reader.ReadU32(magic) ||
        magic != radray::shader::kRadRayDxcSpirvImportWireMagic ||
        !reader.ReadU16(version) ||
        version != radray::shader::kRadRayDxcSpirvImportWireSchemaVersion ||
        !reader.ReadU16(reserved) || reserved || !reader.ReadU32(environment) ||
        environment > 1 || !reader.ReadU32(count) || !count ||
        count > kMaxCollectionCount || !reader.ReadU32(mappingCount) ||
        mappingCount > kMaxCollectionCount)
      return fail("invalid SPIR-V import header");
    VertexSemantics semantics;
    for (uint32_t i = 0; i < mappingCount; ++i) {
      uint32_t location, index;
      string name;
      if (!reader.ReadU32(location) || !reader.ReadU32(index) ||
          !reader.ReadString(name) || name.empty() ||
          name.find(char(0)) != string::npos ||
          !semantics.emplace(location, std::make_pair(std::move(name), index))
               .second)
        return fail("invalid or duplicate vertex semantic mapping");
    }
    ContractData contract;
    vector<StageOutput> stages(count);
    uint32_t mask = 0;
    bool library = false;
    for (auto &stage : stages) {
      uint8_t type;
      string entry, error;
      if (!reader.ReadU8(type) ||
          (type >= uint8_t(ShaderStage::Count) &&
           type != uint8_t(ShaderStage::All)) ||
          !reader.ReadString(entry) || entry.find(char(0)) != string::npos ||
          !reader.ReadBytes(stage.Bytecode))
        return fail("invalid SPIR-V module or entry selector");
      if (!ReflectSpirv(stage.Bytecode, static_cast<ShaderStage>(type), entry,
                        semantics, environment, stage.Facts, error))
        return fail(error.empty() ? "invalid SPIR-V module" : std::move(error));
      for (const auto &e : stage.Facts.Entries) {
        const auto kind = static_cast<ShaderStage>(e.Stage);
        const uint32_t bit = wire::StageBit(kind);
        library |= (mask & bit) != 0 || kind >= ShaderStage::RayGeneration;
        mask |= bit;
        contract.EntryPoints.push_back({e.Name, kind});
      }
      library |= stage.Facts.Entries.size() > 1;
    }
    if (reader.Remaining())
      return fail("trailing SPIR-V import bytes");
    constexpr uint32_t compute = wire::StageBit(ShaderStage::Compute);
    contract.Kind = library || ((mask & compute) && mask != compute)
                        ? ShaderKind::Library
                    : mask == compute ? ShaderKind::Compute
                                      : ShaderKind::Graphics;
    contract.Hash = MakeContractHash(contract);
    vector<Diagnostic> diagnostics;
    vector<uint8_t> metadata, bytecode;
    if (!BuildMetadata(contract.Hash, 1, wire::Imported, stages, diagnostics,
                       metadata)) {
      output->SetStatus(RadRayDxcCompileStatus::TargetFailure);
      for (auto &d : diagnostics)
        output->AddDiagnostic(d.Code, std::move(d.Message));
      return PublishResult(output, result);
    }
    for (auto &stage : stages)
      AppendBytes(bytecode, stage.Bytecode);
    output->SetContract(EncodeContract(contract));
    output->SetLane(RadRayDxcTarget::SPIRV, std::move(bytecode),
                    std::move(metadata));
    output->SetStatus(RadRayDxcCompileStatus::Success);
    return PublishResult(output, result);
#else
    return fail("compiler built without SPIR-V support");
#endif
  }

  HRESULT STDMETHODCALLTYPE CompileVariant(
      RadRayDxcBlobView request, RadRayDxcIncludePathListView includePaths,
      IRadRayDxcResult **result) override {
    if (result == nullptr)
      return E_POINTER;
    *result = nullptr;
    if (request.Data == nullptr || request.Size == 0)
      return E_INVALIDARG;
    DxcThreadMalloc threadMalloc(m_pMalloc);
    CComPtr<RadRayDxcResult> output = AllocateComObject<RadRayDxcResult>();
    if (output.p == nullptr)
      return E_OUTOFMEMORY;
    output->SetAbi();
    CompileRequest parsed;
    string error;
    if (!ReadCompileRequest(request, parsed, error)) {
      output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
      output->AddDiagnostic(2000, std::move(error));
      return PublishResult(output, result);
    }
    vector<wstring> validatedPathStorage;
    if (!AppendIncludePathArguments(includePaths, validatedPathStorage,
                                    error)) {
      output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
      output->AddDiagnostic(2000, std::move(error));
      return PublishResult(output, result);
    }
    ContractData contract;
    vector<Diagnostic> discoveryDiagnostics;
    const DiscoveryRequest discoveryRequest = MakeDiscoveryRequest(parsed);
    bool hasContract = false;
    if ((parsed.Targets & 1u) != 0) {
      if (!CollectContractWithFrontend(discoveryRequest, RadRayDxcTarget::DXIL,
                                       includePaths, contract,
                                       discoveryDiagnostics)) {
        output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
        for (Diagnostic &diagnostic : discoveryDiagnostics)
          output->AddDiagnostic(diagnostic.Code, std::move(diagnostic.Message));
        return PublishResult(output, result);
      }
      hasContract = true;
    }
    if ((parsed.Targets & 2u) != 0) {
      ContractData otherContract;
      if (!CollectContractWithFrontend(discoveryRequest, RadRayDxcTarget::SPIRV,
                                       includePaths, otherContract,
                                       discoveryDiagnostics)) {
        output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
        for (Diagnostic &diagnostic : discoveryDiagnostics)
          output->AddDiagnostic(diagnostic.Code, std::move(diagnostic.Message));
        return PublishResult(output, result);
      }
      if (hasContract &&
          EncodeContract(contract) != EncodeContract(otherContract)) {
        output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
        output->AddDiagnostic(
            2011,
            "DXIL and SPIR-V frontends discovered different source contracts");
        return PublishResult(output, result);
      }
      if (!hasContract) {
        contract = std::move(otherContract);
        hasContract = true;
      }
    }
    if (!hasContract) {
      output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
      output->AddDiagnostic(2000, "compile request did not select a target");
      return PublishResult(output, result);
    }
    output->SetContract(EncodeContract(contract));
    if (!ValidateAssignments(parsed, contract, error)) {
      output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
      output->AddDiagnostic(2010, std::move(error));
      return PublishResult(output, result);
    }
    if (!IsZero(parsed.ExpectedContract) &&
        !(parsed.ExpectedContract == contract.Hash)) {
      output->SetStatus(RadRayDxcCompileStatus::ContractMismatch);
      output->AddDiagnostic(
          2006,
          "expected ContractHash does not match discovered source contract");
      return PublishResult(output, result);
    }

    DiscoveryRequest concreteRequest = MakeDiscoveryRequest(parsed);
    concreteRequest.Defines.reserve(concreteRequest.Defines.size() +
                                    parsed.Assignments.size());
    for (const NameValue &assignment : parsed.Assignments)
      concreteRequest.Defines.push_back(assignment);
    for (const RadRayDxcTarget target :
         {RadRayDxcTarget::DXIL, RadRayDxcTarget::SPIRV}) {
      const uint8_t bit = target == RadRayDxcTarget::DXIL ? 1 : 2;
      if ((parsed.Targets & bit) == 0)
        continue;
      ContractData concreteContract;
      vector<Diagnostic> concreteDiagnostics;
      if (!CollectContractWithFrontend(concreteRequest, target, includePaths,
                                       concreteContract, concreteDiagnostics)) {
        output->SetStatus(RadRayDxcCompileStatus::InvalidRequest);
        for (Diagnostic &diagnostic : concreteDiagnostics)
          output->AddDiagnostic(diagnostic.Code, std::move(diagnostic.Message));
        return PublishResult(output, result);
      }
      if (EncodeContract(concreteContract) != EncodeContract(contract)) {
        output->SetStatus(RadRayDxcCompileStatus::ContractMismatch);
        output->AddDiagnostic(
            2007, "concrete assignments changed the frontend source contract");
        return PublishResult(output, result);
      }
    }

    vector<StageOutput> dxilModules;
    vector<EntryPoint> jobs = contract.EntryPoints;
    if (contract.Kind == ShaderKind::Library &&
        (parsed.ShaderModel >= 63 || parsed.Stage == ShaderStage::Library ||
         std::any_of(jobs.begin(), jobs.end(), [](const EntryPoint &e) {
           return e.Stage >= ShaderStage::RayGeneration;
         })))
      jobs = {{string(), ShaderStage::Library}};
    for (const RadRayDxcTarget target :
         {RadRayDxcTarget::DXIL, RadRayDxcTarget::SPIRV}) {
      const uint8_t bit = target == RadRayDxcTarget::DXIL ? 1 : 2;
      if ((parsed.Targets & bit) == 0)
        continue;
      vector<Diagnostic> compileDiagnostics;
      vector<StageOutput> stages;
      bool success = true;
      for (const EntryPoint &entry : jobs) {
        StageOutput stage;
        if (!CompileStage(parsed, target, entry, includePaths, stage,
                          compileDiagnostics)) {
          success = false;
          break;
        }
        stages.push_back(std::move(stage));
      }
      if (!success) {
        output->SetStatus(RadRayDxcCompileStatus::TargetFailure);
        output->ClearLanes();
        for (Diagnostic &diagnostic : compileDiagnostics)
          output->AddDiagnostic(diagnostic.Code, std::move(diagnostic.Message));
        return PublishResult(output, result);
      }
      vector<uint8_t> bytecode;
      for (const StageOutput &stage : stages)
        AppendBytes(bytecode, stage.Bytecode);
      vector<uint8_t> metadata;
      if (!BuildMetadata(contract.Hash, uint32_t(target),
                         parsed.Full ? uint32_t(wire::FullReflection) : 0u,
                         stages, compileDiagnostics, metadata)) {
        output->SetStatus(RadRayDxcCompileStatus::TargetFailure);
        output->ClearLanes();
        for (Diagnostic &diagnostic : compileDiagnostics)
          output->AddDiagnostic(diagnostic.Code, std::move(diagnostic.Message));
        return PublishResult(output, result);
      }
      if (target == RadRayDxcTarget::DXIL) {
        dxilModules = std::move(stages);
      } else if (!dxilModules.empty() &&
                 !CheckLayouts(dxilModules, stages, true, parsed.Full,
                               compileDiagnostics)) {
        output->SetStatus(RadRayDxcCompileStatus::TargetFailure);
        output->ClearLanes();
        for (auto &d : compileDiagnostics)
          output->AddDiagnostic(d.Code, std::move(d.Message));
        return PublishResult(output, result);
      }
      for (auto &d : compileDiagnostics)
        output->AddDiagnostic(d.Code, std::move(d.Message));
      output->SetLane(target, std::move(bytecode), std::move(metadata));
    }
    output->SetStatus(RadRayDxcCompileStatus::Success);
    return PublishResult(output, result);
  }
};

} // namespace radray_dxc

HRESULT CreateRadRayDxcCompiler(REFIID riid, LPVOID *ppv) {
  using radray_dxc::RadRayDxcCompiler;
  if (ppv == nullptr)
    return E_POINTER;
  *ppv = nullptr;

  try {
    CComPtr<RadRayDxcCompiler> result(
        RadRayDxcCompiler::Alloc(DxcGetThreadMallocNoRef()));
    IFROOM(result.p);
    return result.p->QueryInterface(riid, ppv);
  }
  CATCH_CPP_RETURN_HRESULT();
}
