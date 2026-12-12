// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// The final DXIL module owns type annotations and entry properties. The
// serialized container owns feature flags, PSV and library reachability.
#include "dxc/Support/Global.h"
#include "dxcradraymetadata.h"
#include "dxc/DXIL/DxilFunctionProps.h"
#include "dxc/DXIL/DxilInterpolationMode.h"
#include "dxc/DXIL/DxilModule.h"
#include "dxc/DXIL/DxilInstructions.h"
#include "dxc/DXIL/DxilOperations.h"
#include "dxc/DXIL/DxilResourceBinding.h"
#include "llvm/IR/Module.h"
#include "dxc/DXIL/DxilShaderModel.h"
#include "dxc/DXIL/DxilSignature.h"
#include "dxc/DXIL/DxilSignatureElement.h"
#include "dxc/DXIL/DxilSubobject.h"
#include "dxc/DXIL/DxilTypeSystem.h"
#include "dxc/DxilContainer/DxilContainer.h"
#include "dxc/DxilContainer/DxilPipelineStateValidation.h"
#include "dxc/DxilContainer/DxilRuntimeReflection.h"
#include "llvm/IR/Function.h"
#include <algorithm>
#include <cstring>
#include <set>

namespace radray_dxc {
namespace {
using Direction = wire::Direction;
using Kind = hlsl::DXIL::ShaderKind;

ShaderStage Stage(Kind kind) {
  switch (kind) {
  case Kind::Vertex:
    return ShaderStage::Vertex;
  case Kind::Pixel:
    return ShaderStage::Pixel;
  case Kind::Compute:
    return ShaderStage::Compute;
  case Kind::Geometry:
    return ShaderStage::Geometry;
  case Kind::Hull:
    return ShaderStage::Hull;
  case Kind::Domain:
    return ShaderStage::Domain;
  case Kind::Mesh:
    return ShaderStage::Mesh;
  case Kind::Amplification:
    return ShaderStage::Amplification;
  case Kind::RayGeneration:
    return ShaderStage::RayGeneration;
  case Kind::Intersection:
    return ShaderStage::Intersection;
  case Kind::AnyHit:
    return ShaderStage::AnyHit;
  case Kind::ClosestHit:
    return ShaderStage::ClosestHit;
  case Kind::Miss:
    return ShaderStage::Miss;
  case Kind::Callable:
    return ShaderStage::Callable;
  case Kind::Node:
    return ShaderStage::Node;
  default:
    return ShaderStage::Library;
  }
}

void Features(MetadataEntryFact &e, uint64_t flags) {
  e.FeaturesLow = uint32_t(flags);
  e.FeaturesHigh = uint32_t(flags >> 32);
  if (flags & hlsl::DXIL::ShaderFeatureInfo_ResourceDescriptorHeapIndexing)
    e.Flags |= wire::ResourceHeap;
  if (flags & hlsl::DXIL::ShaderFeatureInfo_SamplerDescriptorHeapIndexing)
    e.Flags |= wire::SamplerHeap;
}

void Signature(MetadataFacts &facts, uint32_t index,
               const hlsl::DxilSignature &signature, Direction direction) {
  auto &entry = facts.Entries[index];
  for (const auto &element : signature.GetElements()) {
    MetadataSignatureFact s;
    s.EntryIndex = index;
    s.Direction = uint32_t(direction);
    s.NativeId = element->GetID();
    s.Name = s.Semantic = element->GetSemanticName().str();
    s.SemanticOrigin = uint32_t(wire::Origin::Bytecode);
    const auto comp = element->GetCompType();
    s.ScalarKind = ScalarKindFromCompType(comp);
    s.NativeComponentType = uint32_t(comp.GetKind());
    s.BitWidth = comp.IsBoolTy() ? 1 : comp.GetSizeInBits();
    s.ComponentCount = element->GetCols();
    s.Component = uint32_t(element->GetStartCol());
    s.Mask = element->GetColsAsMask();
    s.UsageMask = element->GetUsageMask();
    s.Stream = element->GetOutputStream();
    if (!element->IsArbitrary())
      s.BuiltIn = uint32_t(element->GetKind());
    const auto *mode = element->GetInterpolationMode();
    if (mode) {
      s.Interpolation = uint32_t(mode->GetKind());
      if (mode->IsConstant())
        s.Flags |= wire::Flat;
      if (mode->IsAnyNoPerspective())
        s.Flags |= wire::NoPerspective;
      if (mode->IsAnyCentroid())
        s.Flags |= wire::Centroid;
      if (mode->IsAnySample())
        s.Flags |= wire::Sample;
    }
    if (direction == Direction::PatchInput ||
        direction == Direction::PatchOutput)
      s.Flags |= wire::Patch;
    if (direction == Direction::PrimitiveOutput)
      s.Flags |= wire::PerPrimitive;
    if (entry.Stage == uint32_t(ShaderStage::Pixel)) {
      if ((s.Flags & wire::Sample) ||
          element->GetKind() == hlsl::DXIL::SemanticKind::SampleIndex)
        entry.Flags |= wire::SampleFrequency;
      if (element->IsAnyDepth())
        entry.Flags |= wire::DepthReplacing;
      if (element->IsDepthGE())
        entry.Flags |= wire::DepthGreater;
      if (element->IsDepthLE())
        entry.Flags |= wire::DepthLess;
    }
    const auto &indices = element->GetSemanticIndexVec();
    for (uint32_t row = 0; row < element->GetRows(); ++row) {
      s.SemanticIndex = row < indices.size()
                            ? indices[row]
                            : element->GetSemanticStartIndex() + row;
      s.Location = element->GetStartRow() < 0
                       ? Unknown
                       : uint32_t(element->GetStartRow()) + row;
      facts.Signatures.push_back(s);
    }
  }
}

void NodeRecords(MetadataFacts &facts, uint32_t entry,
                 const vector<hlsl::NodeIOProperties> &nodes,
                 Direction direction) {
  uint32_t index = 0;
  for (const auto &n : nodes) {
    MetadataNodeRecordFact r;
    r.EntryIndex = entry;
    r.Direction = uint32_t(direction);
    r.Index = index++;
    r.NodeName = n.OutputID.Name;
    r.NodeIndex = n.OutputID.Index;
    r.Flags = uint32_t(n.Flags);
    r.Size = n.RecordType.size;
    r.Alignment = n.RecordType.alignment;
    r.MaxRecords = n.MaxRecords;
    r.SharedWith = uint32_t(n.MaxRecordsSharedWith);
    r.ArraySize = n.OutputArraySize;
    r.AllowSparse = n.AllowSparseNodes;
    if (n.RecordType.SV_DispatchGrid.NumComponents) {
      r.DispatchGridOffset = n.RecordType.SV_DispatchGrid.ByteOffset;
      r.DispatchGridType = uint32_t(n.RecordType.SV_DispatchGrid.ComponentType);
      r.DispatchGridComponents = n.RecordType.SV_DispatchGrid.NumComponents;
    }
    facts.NodeRecords.push_back(std::move(r));
  }
}

// DXIL represents some system values, heap indexing and opaque payloads
// solely by instructions. Work from each export's reachable functions.
class EntryUses {
  using Opcode = hlsl::DXIL::OpCode;
  using Semantic = hlsl::DXIL::SemanticKind;
  MetadataFacts &facts;
  uint32_t index;
  MetadataEntryFact &entry;
  const DxilTypeIndex &typeIndex;
  std::set<llvm::GlobalVariable *> shared;
  std::set<llvm::Function *> visited;
  const llvm::DataLayout &layout;

  void SystemValue(Semantic kind, const char *name, uint32_t components,
                   llvm::CallInst *call) {
    const auto scalar = kind == Semantic::DomainLocation ? kMetadataScalarFloat
                                                         : kMetadataScalarUint;
    uint32_t use = 1;
    if (components > 1 && call->getNumArgOperands() > 1) {
      const auto *c = llvm::dyn_cast<llvm::ConstantInt>(call->getArgOperand(1));
      use = c && c->getLimitedValue() < components ? 1u << c->getLimitedValue()
                                                   : (1u << components) - 1u;
    }
    for (auto &s : facts.Signatures)
      if (s.EntryIndex == index && s.Direction == uint32_t(Direction::Input) &&
          s.BuiltIn == uint32_t(kind)) {
        s.UsageMask |= use;
        return;
      }
    MetadataSignatureFact s;
    s.EntryIndex = index;
    s.Name = s.Semantic = name;
    s.SemanticIndex = 0;
    s.SemanticOrigin = uint32_t(wire::Origin::Bytecode);
    s.BuiltIn = uint32_t(kind);
    s.BitWidth = 32;
    s.ScalarKind = scalar;
    s.ComponentCount = components;
    s.Mask = (1u << components) - 1;
    s.UsageMask = use;
    facts.Signatures.push_back(std::move(s));
  }

  void Payload(llvm::Value *v, Direction dir) {
    auto *ty = v->getType();
    if (!ty->isPointerTy())
      return;
    ty = ty->getPointerElementType();
    const auto type = typeIndex(ty, nullptr);
    for (const auto &s : facts.Signatures)
      if (dir != Direction::Workgroup && s.EntryIndex == index &&
          s.Direction == uint32_t(dir) && s.TypeIndex == type)
        return;
    MetadataSignatureFact s;
    s.EntryIndex = index;
    s.Name = v->getName().str();
    s.Direction = uint32_t(dir);
    s.TypeIndex = type;
    facts.Signatures.push_back(std::move(s));
  }

  void Global(llvm::Value *v) {
    if (auto *expr = llvm::dyn_cast<llvm::ConstantExpr>(v)) {
      for (auto &op : expr->operands())
        Global(op.get());
      return;
    }
    auto *g = llvm::dyn_cast<llvm::GlobalVariable>(v);
    if (!g || g->getType()->getAddressSpace() != hlsl::DXIL::kTGSMAddrSpace ||
        !shared.insert(g).second)
      return;
    auto *ty = g->getType()->getElementType();
    if (!ty->isSized())
      return;
    uint64_t n = layout.getTypeAllocSize(ty);
    if (entry.GroupSharedBytes != Unknown) {
      n += entry.GroupSharedBytes;
      entry.GroupSharedBytes = n <= UINT32_MAX ? uint32_t(n) : Unknown;
    }
    Payload(g, Direction::Workgroup);
  }

  void NodeType(llvm::CallInst *call) {
    if (!call->getType()->isPointerTy())
      return;
    auto *handle = llvm::dyn_cast<llvm::CallInst>(call->getArgOperand(1));
    while (handle && hlsl::OP::IsDxilOpFunc(handle->getCalledFunction())) {
      const auto op = hlsl::OP::getOpCode(handle);
      if (op == Opcode::CreateNodeInputRecordHandle ||
          op == Opcode::CreateNodeOutputHandle) {
        const auto *n =
            llvm::dyn_cast<llvm::ConstantInt>(handle->getArgOperand(1));
        if (!n)
          return;
        const auto dir = op == Opcode::CreateNodeOutputHandle
                             ? Direction::Output
                             : Direction::Input;
        for (auto &r : facts.NodeRecords)
          if (r.EntryIndex == index && r.Direction == uint32_t(dir) &&
              r.Index == n->getLimitedValue())
            r.TypeIndex =
                typeIndex(call->getType()->getPointerElementType(), nullptr);
        break;
      }
      if (op != Opcode::AnnotateNodeRecordHandle &&
          op != Opcode::AllocateNodeOutputRecords &&
          op != Opcode::AnnotateNodeHandle && op != Opcode::IndexNodeHandle)
        break;
      handle = llvm::dyn_cast<llvm::CallInst>(handle->getArgOperand(1));
    }
  }

  void Operation(llvm::CallInst *call) {
    switch (hlsl::OP::getOpCode(call)) {
    case Opcode::ThreadId:
      return SystemValue(Semantic::DispatchThreadID, "SV_DispatchThreadID", 3,
                         call);
    case Opcode::ThreadIdInGroup:
      return SystemValue(Semantic::GroupThreadID, "SV_GroupThreadID", 3, call);
    case Opcode::GroupId:
      return SystemValue(Semantic::GroupID, "SV_GroupID", 3, call);
    case Opcode::FlattenedThreadIdInGroup:
      return SystemValue(Semantic::GroupIndex, "SV_GroupIndex", 1, call);
    case Opcode::SampleIndex:
      entry.Flags |= wire::SampleFrequency;
      return SystemValue(Semantic::SampleIndex, "SV_SampleIndex", 1, call);
    case Opcode::Coverage:
      return SystemValue(Semantic::Coverage, "SV_Coverage", 1, call);
    case Opcode::InnerCoverage:
      return SystemValue(Semantic::InnerCoverage, "SV_InnerCoverage", 1, call);
    case Opcode::ViewID:
      return SystemValue(Semantic::ViewID, "SV_ViewID", 1, call);
    case Opcode::PrimitiveID:
      return SystemValue(Semantic::PrimitiveID, "SV_PrimitiveID", 1, call);
    case Opcode::GSInstanceID:
      return SystemValue(Semantic::GSInstanceID, "SV_GSInstanceID", 1, call);
    case Opcode::OutputControlPointID:
      return SystemValue(Semantic::OutputControlPointID,
                         "SV_OutputControlPointID", 1, call);
    case Opcode::DomainLocation: {
      uint32_t channels = 3;
      for (const auto &p : facts.Properties)
        if (p.EntryIndex == index && p.Name == "Domain" && !p.Values.empty() &&
            p.Values[0] != uint32_t(hlsl::DXIL::TessellatorDomain::Tri))
          channels = 2;
      return SystemValue(Semantic::DomainLocation, "SV_DomainLocation",
                         channels, call);
    }
    case Opcode::TraceRay:
      return Payload(call->getArgOperand(call->getNumArgOperands() - 1),
                     Direction::RayPayload);
    case Opcode::CallShader:
      return Payload(call->getArgOperand(call->getNumArgOperands() - 1),
                     Direction::CallableData);
    case Opcode::ReportHit:
      return Payload(call->getArgOperand(call->getNumArgOperands() - 1),
                     Direction::HitAttribute);
    case Opcode::DispatchMesh:
      return Payload(call->getArgOperand(call->getNumArgOperands() - 1),
                     Direction::TaskPayload);
    case Opcode::GetMeshPayload:
      return Payload(call, Direction::TaskPayload);
    case Opcode::GetNodeRecordPtr:
      return NodeType(call);
    case Opcode::CreateHandle: {
      hlsl::DxilInst_CreateHandle h(call);
      const uint32_t cls = DxilRegisterClass(
          hlsl::DXIL::ResourceClass(h.get_resourceClass_val()));
      for (auto &b : facts.Bindings)
        if (b.RegisterClass == cls &&
            b.NativeId == uint32_t(h.get_rangeId_val())) {
          b.KnownAccess |= wire::NonUniform;
          if (h.get_nonUniformIndex_val())
            b.Access |= wire::NonUniform;
        }
      break;
    }
    case Opcode::CreateHandleFromBinding: {
      hlsl::DxilInst_CreateHandleFromBinding h(call);
      auto *value = llvm::dyn_cast<llvm::Constant>(h.get_bind());
      if (!value)
        break;
      const auto key = hlsl::resource_helper::loadBindingFromConstant(*value);
      const auto cls =
          DxilRegisterClass(hlsl::DXIL::ResourceClass(key.resourceClass));
      for (auto &b : facts.Bindings)
        if (b.RegisterClass == cls && b.Group == key.spaceID &&
            b.Binding == key.rangeLowerBound) {
          b.KnownAccess |= wire::NonUniform;
          if (h.get_nonUniformIndex_val())
            b.Access |= wire::NonUniform;
        }
      break;
    }
    case Opcode::CreateHandleFromHeap: {
      hlsl::DxilInst_CreateHandleFromHeap h(call);
      const bool sampler = h.get_samplerHeap_val();
      entry.Flags |= sampler ? wire::SamplerHeap : wire::ResourceHeap;
      const auto *literal = llvm::dyn_cast<llvm::ConstantInt>(h.get_index());
      facts.Properties.push_back(
          {index,
           "DescriptorHeapAccess",
           {uint32_t(sampler), uint32_t(h.get_nonUniformIndex_val()),
            literal ? uint32_t(literal->getLimitedValue()) : Unknown}});
      break;
    }
    default:
      break;
    }
  }

public:
  EntryUses(MetadataFacts &facts, uint32_t index,
            const DxilTypeIndex &typeIndex, const llvm::DataLayout &layout)
      : facts(facts), index(index), entry(facts.Entries[index]),
        typeIndex(typeIndex), layout(layout) {}

  void Collect(llvm::Function *fn, const hlsl::DxilFunctionProps &props) {
    if (props.IsRay()) {
      uint32_t arg = 0;
      for (auto &param : fn->args()) {
        const auto dir = props.IsCallable() ? Direction::IncomingCallableData
                         : arg == 0         ? Direction::IncomingRayPayload
                                            : Direction::HitAttribute;
        Payload(&param, dir);
        ++arg;
      }
    }
    if (entry.ThreadsX != NotApplicable || props.shaderKind == Kind::Library)
      entry.GroupSharedBytes = 0;
    vector<llvm::Function *> pending{fn};
    if (props.IsHS() && props.ShaderProps.HS.patchConstantFunc)
      pending.push_back(props.ShaderProps.HS.patchConstantFunc);
    while (!pending.empty()) {
      auto *current = pending.back();
      pending.pop_back();
      if (!visited.insert(current).second)
        continue;
      for (auto &block : *current) {
        for (auto &inst : block) {
          for (auto &operand : inst.operands())
            if (operand->getType()->isPointerTy())
              Global(operand.get());
          auto *call = llvm::dyn_cast<llvm::CallInst>(&inst);
          auto *callee = call ? call->getCalledFunction() : nullptr;
          if (!callee)
            continue;
          if (hlsl::OP::IsDxilOpFunc(callee))
            Operation(call);
          else if (!callee->isDeclaration()) {
            if (!visited.count(callee))
              pending.push_back(callee);
            facts.Associations.push_back(
                {current->getName().str(), callee->getName().str(), "Calls"});
          }
        }
      }
    }
  }
};

// RDAT lists all surviving function definitions, including ordinary library
// functions. These have a callable ABI instead of a stage signature.
void LibrarySignature(MetadataFacts &facts, uint32_t index, llvm::Function *fn,
                      const hlsl::DxilTypeSystem &annotations,
                      const DxilTypeIndex &typeIndex) {
  const auto *function = annotations.GetFunctionAnnotation(fn);
  const auto emit = [&](llvm::Type *type,
                        const hlsl::DxilParameterAnnotation *a,
                        Direction direction, string name, uint32_t ordinal) {
    if (type->isPointerTy())
      type = type->getPointerElementType();
    MetadataSignatureFact sig;
    sig.EntryIndex = index;
    sig.Direction = uint32_t(direction);
    sig.Name = std::move(name);
    sig.ParameterOrdinal = ordinal;
    sig.ParameterQualifier = a ? uint32_t(a->GetParamInputQual()) : Unknown;
    sig.TypeIndex = typeIndex(type, a);
    const auto &t = facts.Types[sig.TypeIndex];
    sig.ScalarKind = t.ScalarKind;
    sig.NativeComponentType = t.NativeComponentType;
    sig.BitWidth = t.BitWidth;
    sig.Dimensions = t.Dimensions;
    if (sig.ScalarKind)
      sig.ComponentCount = t.ColumnCount;
    if (a && a->HasSemanticString()) {
      sig.Semantic = a->GetSemanticString();
      sig.SemanticOrigin = uint32_t(wire::Origin::Bytecode);
      if (!a->GetSemanticIndexVec().empty())
        sig.SemanticIndex = a->GetSemanticIndexVec().front();
    }
    facts.Signatures.push_back(std::move(sig));
  };
  if (!fn->getReturnType()->isVoidTy())
    emit(fn->getReturnType(),
         function ? &function->GetRetTypeAnnotation() : nullptr,
         Direction::FunctionReturn, {}, NotApplicable);
  for (auto &arg : fn->args()) {
    const auto n = arg.getArgNo();
    const auto *a = function && n < function->GetNumParameters()
                        ? &function->GetParameterAnnotation(n)
                        : nullptr;
    emit(arg.getType(), a,
         arg.hasStructRetAttr() ? Direction::FunctionReturn
                                : Direction::FunctionParameter,
         arg.getName().str(), n);
  }
  facts.Properties.push_back({index, "Linkage", {uint32_t(fn->getLinkage())}});
}

void Function(MetadataFacts &facts, hlsl::DxilModule &dxil,
              const llvm::Function *fn, const hlsl::DxilFunctionProps &p,
              bool library) {
  const auto index = uint32_t(facts.Entries.size());
  facts.Entries.emplace_back();
  auto &e = facts.Entries.back();
  e.Name = library ? fn->getName().str() : dxil.GetEntryFunctionName();
  e.Stage = uint32_t(Stage(p.shaderKind));
  const auto property = [&](const char *name, vector<uint32_t> values,
                            string text = {}) {
    facts.Properties.push_back(
        {index, name, std::move(values), std::move(text)});
  };
  const auto attrs = fn->getAttributes();
  const auto fnIndex = llvm::AttributeSet::FunctionIndex;
  if (attrs.hasAttribute(fnIndex, hlsl::DXIL::kWaveOpsIncludeHelperLanesString))
    property("WaveOpsIncludeHelperLanes", {1});
  if (attrs.hasAttribute(fnIndex, hlsl::DXIL::kFP32DenormKindString))
    property("FP32DenormMode", {},
             attrs.getAttribute(fnIndex, hlsl::DXIL::kFP32DenormKindString)
                 .getValueAsString()
                 .str());
  if (p.IsCS() || p.IsMS() || p.IsAS() || p.IsNode()) {
    e.ThreadsX = p.numThreads[0];
    e.ThreadsY = p.numThreads[1];
    e.ThreadsZ = p.numThreads[2];
    if (p.groupSharedLimitBytes >= 0)
      property("GroupSharedLimitBytes", {uint32_t(p.groupSharedLimitBytes)});
  }
  if (p.WaveSize.IsDefined()) {
    e.WaveMin = p.WaveSize.Min;
    e.WaveMax = p.WaveSize.Max ? p.WaveSize.Max : p.WaveSize.Min;
    if (p.WaveSize.Preferred)
      e.WavePreferred = p.WaveSize.Preferred;
  }
  if (!library)
    Features(e, dxil.m_ShaderFlags.GetFeatureInfo());
  if (library && !p.serializedRootSignature.empty()) {
    e.RootIndex = uint32_t(facts.Roots.size());
    facts.Roots.push_back({e.Name, 0, 0, 0, p.serializedRootSignature});
  }
  if (p.IsPS() && p.ShaderProps.PS.EarlyDepthStencil)
    e.Flags |= wire::EarlyDepth;
  if (p.IsGS()) {
    const auto &gs = p.ShaderProps.GS;
    property("InputPrimitive", {uint32_t(gs.inputPrimitive)});
    property("OutputVertices", {gs.maxVertexCount});
    property("Invocations", {gs.instanceCount});
    vector<uint32_t> streams;
    for (auto topology : gs.streamPrimitiveTopologies)
      streams.push_back(uint32_t(topology));
    property("StreamTopologies", std::move(streams));
  }
  if (p.IsHS()) {
    const auto &hs = p.ShaderProps.HS;
    property("Domain", {uint32_t(hs.domain)});
    property("Partitioning", {uint32_t(hs.partition)});
    property("OutputPrimitive", {uint32_t(hs.outputPrimitive)});
    property("InputControlPoints", {hs.inputControlPoints});
    property("OutputControlPoints", {hs.outputControlPoints});
    uint32_t bits;
    std::memcpy(&bits, &hs.maxTessFactor, sizeof(bits));
    property("MaxTessFactor", {bits});
    if (hs.patchConstantFunc)
      property("PatchConstantFunction", {},
               hs.patchConstantFunc->getName().str());
  }
  if (p.IsDS()) {
    property("Domain", {uint32_t(p.ShaderProps.DS.domain)});
    property("InputControlPoints", {p.ShaderProps.DS.inputControlPoints});
  }
  if (p.IsMS()) {
    const auto &ms = p.ShaderProps.MS;
    property("OutputVertices", {ms.maxVertexCount});
    property("OutputPrimitives", {ms.maxPrimitiveCount});
    property("OutputTopology", {uint32_t(ms.outputTopology)});
    e.PayloadBytes = ms.payloadSizeInBytes;
  }
  if (p.IsAS())
    e.PayloadBytes = p.ShaderProps.AS.payloadSizeInBytes;
  if (p.IsRay()) {
    e.PayloadBytes = p.ShaderProps.Ray.payloadSizeInBytes;
    e.AttributeBytes = p.ShaderProps.Ray.attributeSizeInBytes;
  }
  if (p.IsNode()) {
    const auto &n = p.Node;
    property("NodeID", {p.NodeShaderID.Index}, p.NodeShaderID.Name);
    property("NodeLaunch", {uint32_t(n.LaunchType)});
    property("NodeIsProgramEntry", {uint32_t(n.IsProgramEntry)});
    property("NodeLocalRootArgumentsTableIndex",
             {uint32_t(n.LocalRootArgumentsTableIndex)});
    property("NodeMaxRecursionDepth", {n.MaxRecursionDepth});
    property("NodeDispatchGrid",
             {n.DispatchGrid[0], n.DispatchGrid[1], n.DispatchGrid[2]});
    property("NodeMaxDispatchGrid", {n.MaxDispatchGrid[0], n.MaxDispatchGrid[1],
                                     n.MaxDispatchGrid[2]});
    if (!p.NodeShaderSharedInput.Name.empty())
      property("NodeSharesInputWith", {p.NodeShaderSharedInput.Index},
               p.NodeShaderSharedInput.Name);
    NodeRecords(facts, index, p.InputNodes, Direction::Input);
    NodeRecords(facts, index, p.OutputNodes, Direction::Output);
  }
  if (dxil.HasDxilEntrySignature(fn)) {
    const auto &s = dxil.GetDxilEntrySignature(fn);
    Signature(facts, index, s.InputSignature, Direction::Input);
    Signature(facts, index, s.OutputSignature, Direction::Output);
    Signature(facts, index, s.PatchConstOrPrimSignature,
              p.IsMS()   ? Direction::PrimitiveOutput
              : p.IsDS() ? Direction::PatchInput
                         : Direction::PatchOutput);
  }
}

void Subobjects(MetadataFacts &facts, const hlsl::DxilSubobjects &objects) {
  using SK = hlsl::DXIL::SubobjectKind;
  for (const auto &it : objects.GetSubobjects()) {
    const auto &s = *it.second;
    MetadataSubobjectFact o;
    o.Kind = uint32_t(s.GetKind());
    o.Name = s.GetName().str();
    uint32_t a = 0, b = 0;
    switch (s.GetKind()) {
    case SK::StateObjectConfig:
      s.GetStateObjectConfig(a);
      o.Values = {a};
      break;
    case SK::GlobalRootSignature:
    case SK::LocalRootSignature: {
      const bool local = s.GetKind() == SK::LocalRootSignature;
      const void *data = nullptr;
      if (s.GetRootSignature(local, data, a) && data && a) {
        const uint8_t *p = static_cast<const uint8_t *>(data);
        o.RootIndex = uint32_t(facts.Roots.size());
        facts.Roots.push_back(
            {o.Name, 0, 0, uint32_t(local), vector<uint8_t>(p, p + a)});
      }
      break;
    }
    case SK::SubobjectToExportsAssociation: {
      llvm::StringRef object;
      const char *const *exports = nullptr;
      if (s.GetSubobjectToExportsAssociation(object, exports, a)) {
        facts.Associations.push_back({o.Name, object.str(), "Subobject"});
        for (uint32_t i = 0; i < a; ++i)
          facts.Associations.push_back({o.Name, exports[i], "Export"});
      }
      break;
    }
    case SK::RaytracingShaderConfig:
      s.GetRaytracingShaderConfig(a, b);
      o.Values = {a, b};
      break;
    case SK::RaytracingPipelineConfig:
      s.GetRaytracingPipelineConfig(a);
      o.Values = {a};
      break;
    case SK::RaytracingPipelineConfig1:
      s.GetRaytracingPipelineConfig1(a, b);
      o.Values = {a, b};
      break;
    case SK::HitGroup: {
      hlsl::DXIL::HitGroupType type;
      llvm::StringRef anyHit, closestHit, intersection;
      if (s.GetHitGroup(type, anyHit, closestHit, intersection)) {
        o.Values = {uint32_t(type)};
        if (!anyHit.empty())
          facts.Associations.push_back({o.Name, anyHit.str(), "AnyHit"});
        if (!closestHit.empty())
          facts.Associations.push_back(
              {o.Name, closestHit.str(), "ClosestHit"});
        if (!intersection.empty())
          facts.Associations.push_back(
              {o.Name, intersection.str(), "Intersection"});
      }
      break;
    }
    default:
      break;
    }
    facts.Subobjects.push_back(std::move(o));
  }
}

// Keep native component masks in packed signature order. A typeless output
// vector at this level can contain components from different HLSL semantics.
void PipelineState(const DxilPipelineStateValidation &psv,
                   MetadataFacts &facts) {
  auto &entry = facts.Entries.front();
  const auto property = [&](const char *name, vector<uint32_t> values) {
    facts.Properties.push_back({0, name, std::move(values)});
  };
  if (const auto *info = psv.GetPSVRuntimeInfo0()) {
    switch (ShaderStage(entry.Stage)) {
    case ShaderStage::Pixel:
      if (info->PS.DepthOutput)
        entry.Flags |= wire::DepthReplacing;
      if (info->PS.SampleFrequency)
        entry.Flags |= wire::SampleFrequency;
      break;
    case ShaderStage::Vertex:
      property("PositionOutput", {uint32_t(info->VS.OutputPositionPresent)});
      break;
    case ShaderStage::Domain:
      property("PositionOutput", {uint32_t(info->DS.OutputPositionPresent)});
      break;
    case ShaderStage::Geometry:
      property("PositionOutput", {uint32_t(info->GS.OutputPositionPresent)});
      property("OutputStreamMask", {info->GS.OutputStreamMask});
      break;
    case ShaderStage::Mesh:
      property("ViewIDGroupSharedBytes",
               {info->MS.GroupSharedBytesDependentOnViewID});
      break;
    default:
      break;
    }
    if (info->MinimumExpectedWaveLaneCount ||
        info->MaximumExpectedWaveLaneCount != UINT32_MAX)
      property("ExpectedWaveLaneCount", {info->MinimumExpectedWaveLaneCount,
                                         info->MaximumExpectedWaveLaneCount});
  }
  if (const auto *info = psv.GetPSVRuntimeInfo4()) {
    if (entry.ThreadsX != NotApplicable)
      entry.GroupSharedBytes = info->NumBytesGroupSharedMemory;
    if (info->Flags)
      property("PSVFlags", {info->Flags});
  }
  if (const auto *info = psv.GetPSVRuntimeInfo1()) {
    property("UsesViewID", {info->UsesViewID});
    vector<uint32_t> sizes{info->SigInputVectors};
    sizes.insert(sizes.end(), info->SigOutputVectors,
                 info->SigOutputVectors + PSV_GS_MAX_STREAMS);
    sizes.push_back((psv.IsHS() || psv.IsDS() || psv.IsMS())
                        ? uint32_t(info->SigPatchConstOrPrimVectors)
                        : 0u);
    property("SignatureVectors", std::move(sizes));
    const auto mask = [&](const char *name, uint32_t stream,
                          PSVComponentMask bits) {
      if (!bits.IsValid())
        return;
      vector<uint32_t> words{stream, bits.NumVectors};
      words.insert(words.end(), bits.Mask,
                   bits.Mask +
                       PSVComputeMaskDwordsFromVectors(bits.NumVectors));
      property(name, std::move(words));
    };
    const auto dependencies = [&](const char *name, uint32_t stream,
                                  PSVDependencyTable bits) {
      if (!bits.IsValid())
        return;
      vector<uint32_t> words{stream, bits.InputVectors, bits.OutputVectors};
      const auto count = PSVComputeInputOutputTableDwords(bits.InputVectors,
                                                          bits.OutputVectors);
      words.insert(words.end(), bits.Table, bits.Table + count);
      property(name, std::move(words));
    };
    for (uint32_t stream = 0; stream < PSV_GS_MAX_STREAMS; ++stream) {
      mask("ViewIDToOutput", stream, psv.GetViewIDOutputMask(stream));
      dependencies("InputToOutput", stream, psv.GetInputToOutputTable(stream));
    }
    mask("ViewIDToPatchOrPrimitive", 0, psv.GetViewIDPCOutputMask());
    dependencies("InputToPatch", 0, psv.GetInputToPCOutputTable());
    dependencies("PatchToOutput", 0, psv.GetPCInputToOutputTable());
  }
  // SM 6.10 uses the semantic index pool for lists of shape references.
  // Publish the dimensions directly, independent of the container encoding.
  const auto shapes = [&](PSVLinAlgMatrixShapeArrayReference ref,
                          vector<uint32_t> values) {
    const auto &indices = psv.GetSemanticIndexTable();
    if (ref.ShapesIndex <= indices.Entries &&
        ref.Count <= indices.Entries - ref.ShapesIndex)
      for (uint32_t i = 0; i < ref.Count; ++i)
        if (const auto *s = psv.GetPSVLinAlgMatrixOperationShape(
                indices.Table[ref.ShapesIndex + i]))
          values.insert(values.end(), {s->M, s->N, s->K});
    return values;
  };
  for (uint32_t i = 0; i < psv.GetPSVLinAlgMatrixConstructionCount(); ++i) {
    const auto *v = psv.GetPSVLinAlgMatrixConstruction(i);
    property("LinAlgMatrixConstruction",
             shapes(v->OperationShapes, {v->MatrixType}));
  }
  for (uint32_t i = 0; i < psv.GetPSVLinAlgThreadMatrixVectorMultiplyCount();
       ++i) {
    const auto *v = psv.GetPSVLinAlgThreadMatrixVectorMultiply(i);
    property("LinAlgThreadMatrixVectorMultiply",
             {v->ResultType, v->MatrixType, v->VectorInputType, v->Flags});
  }
  const auto multiply = [&](const char *name, const auto *v) {
    property(name,
             shapes(v->OperationShapes,
                    {v->AccumulatorType, v->MatrixAType, v->MatrixBType}));
  };
  for (uint32_t i = 0; i < psv.GetPSVLinAlgWaveMatrixMultiplyCount(); ++i)
    multiply("LinAlgWaveMatrixMultiply", psv.GetPSVLinAlgWaveMatrixMultiply(i));
  for (uint32_t i = 0; i < psv.GetPSVLinAlgThreadGroupMatrixMultiplyCount();
       ++i)
    multiply("LinAlgThreadGroupMatrixMultiply",
             psv.GetPSVLinAlgThreadGroupMatrixMultiply(i));
  for (uint32_t i = 0; i < psv.GetPSVLinAlgOuterProductCount(); ++i) {
    const auto *v = psv.GetPSVLinAlgOuterProduct(i);
    property("LinAlgOuterProduct", {v->ResultType, v->VectorInputType});
  }
  for (uint32_t i = 0; i < psv.GetPSVLinAlgAccumulateStoreCount(); ++i) {
    const auto *v = psv.GetPSVLinAlgAccumulateStore(i);
    property("LinAlgAccumulateStore", {v->AccumulatorType, v->Flags});
  }
}

void LibraryProperties(
    const hlsl::RDAT::RuntimeDataFunctionInfo_Reader &function, uint32_t index,
    MetadataFacts &facts) {
  using namespace hlsl::RDAT;
  const auto property = [&](const char *name, vector<uint32_t> values) {
    facts.Properties.push_back({index, name, std::move(values)});
  };
  // A derived reader is invalid when the RDAT record stride predates it.
  const RuntimeDataFunctionInfo2_Reader fn2(function);
  if (!fn2)
    return;
  property("ShaderFlags", {fn2.getShaderFlags()});
  if (fn2.getMinimumExpectedWaveLaneCount() ||
      fn2.getMaximumExpectedWaveLaneCount())
    property("ExpectedWaveLaneCount", {fn2.getMinimumExpectedWaveLaneCount(),
                                       fn2.getMaximumExpectedWaveLaneCount()});

  const RuntimeDataFunctionInfo3_Reader fn3(function);
  if (!fn3)
    return;
  const auto shapes = [](const auto &refs, vector<uint32_t> values) {
    for (uint32_t j = 0; j < refs.Count(); ++j) {
      const auto s = refs[j];
      values.insert(values.end(), {s.getM(), s.getN(), s.getK()});
    }
    return values;
  };
  const auto multiply = [&](const char *name, const auto &array) {
    for (uint32_t i = 0; i < array.Count(); ++i) {
      const auto v = array[i];
      property(name,
               shapes(v.getOperationShapes(), {uint32_t(v.getAccumulatorType()),
                                               uint32_t(v.getMatrixAType()),
                                               uint32_t(v.getMatrixBType())}));
    }
  };
  const auto props = fn3.getExtendedProperties();
  for (uint32_t p = 0; p < props.Count(); ++p) {
    const auto item = props[p];
    switch (item.getPropertyType()) {
    case FunctionPropertyType::Flags:
      property("ExtendedShaderFlags", {item.getFlags()});
      break;
    case FunctionPropertyType::LinAlgMatrixConstruction: {
      const auto array = item.getMatrixConstructionArray();
      for (uint32_t i = 0; i < array.Count(); ++i) {
        const auto v = array[i];
        property("LinAlgMatrixConstruction",
                 shapes(v.getOperationShapes(), {uint32_t(v.getMatrixType())}));
      }
      break;
    }
    case FunctionPropertyType::LinAlgThreadMatrixVectorMultiply: {
      const auto array = item.getLinAlgThreadMatrixVectorMultiplyArray();
      for (uint32_t i = 0; i < array.Count(); ++i) {
        const auto v = array[i];
        property("LinAlgThreadMatrixVectorMultiply",
                 {uint32_t(v.getResultType()), uint32_t(v.getMatrixType()),
                  uint32_t(v.getVectorInputType()), v.getFlags()});
      }
      break;
    }
    case FunctionPropertyType::LinAlgWaveMatrixMultiply:
      multiply("LinAlgWaveMatrixMultiply",
               item.getLinAlgWaveMatrixMultiplyArray());
      break;
    case FunctionPropertyType::LinAlgThreadGroupMatrixMultiply:
      multiply("LinAlgThreadGroupMatrixMultiply",
               item.getLinAlgThreadGroupMatrixMultiplyArray());
      break;
    case FunctionPropertyType::LinAlgOuterProduct: {
      const auto array = item.getLinAlgOuterProductArray();
      for (uint32_t i = 0; i < array.Count(); ++i)
        property("LinAlgOuterProduct",
                 {uint32_t(array[i].getResultType()),
                  uint32_t(array[i].getVectorInputType())});
      break;
    }
    case FunctionPropertyType::LinAlgAccumulateStore: {
      const auto array = item.getLinAlgAccumulateStoreArray();
      for (uint32_t i = 0; i < array.Count(); ++i)
        property(
            "LinAlgAccumulateStore",
            {uint32_t(array[i].getAccumulatorType()), array[i].getFlags()});
      break;
    }
    }
  }
}

bool Library(const hlsl::DxilPartHeader *part, MetadataFacts &facts) {
  hlsl::RDAT::DxilRuntimeData data;
  if (!part || !data.InitFromRDAT(hlsl::GetDxilPartData(part), part->PartSize))
    return false;
  for (auto &b : facts.Bindings)
    b.StageMask = 0;
  auto functions = data.GetFunctionTable();
  for (uint32_t f = 0; f < functions.Count(); ++f) {
    const auto fn = functions[f];
    auto it = std::find_if(
        facts.Entries.begin(), facts.Entries.end(),
        [&](const MetadataEntryFact &e) { return e.Name == fn.getName(); });
    uint32_t index = uint32_t(it - facts.Entries.begin());
    if (it == facts.Entries.end()) {
      MetadataEntryFact entry;
      entry.Name = fn.getName();
      entry.Stage = uint32_t(Stage(fn.getShaderKind()));
      facts.Entries.push_back(std::move(entry));
    }
    auto &e = facts.Entries[index];
    e.UnmangledName = fn.getUnmangledName();
    e.MinShaderTarget = fn.getMinShaderTarget();
    e.AllowedStages = uint32_t(fn.getShaderStageFlag());
    e.FunctionId = f;
    Features(e, fn.GetFeatureFlags());
    LibraryProperties(fn, index, facts);
    if (fn.getPayloadSizeInBytes())
      e.PayloadBytes = fn.getPayloadSizeInBytes();
    if (fn.getAttributeSizeInBytes())
      e.AttributeBytes = fn.getAttributeSizeInBytes();
    const auto deps = fn.getFunctionDependencies();
    for (uint32_t d = 0; d < deps.Count(); ++d)
      facts.Associations.push_back({e.Name, deps[d], "FunctionDependency"});
    const auto resources = fn.getResources();
    for (uint32_t r = 0; r < resources.Count(); ++r) {
      auto res = resources[r];
      const uint32_t cls = DxilRegisterClass(res.getClass());
      for (uint32_t j = 0; j < facts.Bindings.size(); ++j) {
        auto &b = facts.Bindings[j];
        if (b.RegisterClass != cls || res.getID() != b.NativeId)
          continue;
        b.StageMask |= wire::StageBit(static_cast<ShaderStage>(e.Stage));
        facts.Uses.push_back({index, j});
        break;
      }
    }
  }
  // A valid library may have no exports at the requested linkage. Keep
  // its module, even if no interface or state subobject survived.
  return true;
}
} // namespace

void CollectDxilEntries(hlsl::DxilModule &dxil, MetadataFacts &facts,
                        const DxilTypeIndex &typeIndex) {
  auto &m = facts.Module();
  unsigned major = 0, minor = 0;
  dxil.GetDxilVersion(major, minor);
  m.Version = (major << 16) | minor;
  dxil.GetValidatorVersion(major, minor);
  m.ValidatorVersion = (major << 16) | minor;
  m.Flags = dxil.GetGlobalFlags();
  const uint64_t features = dxil.m_ShaderFlags.GetFeatureInfo();
  m.FeaturesLow = uint32_t(features);
  m.FeaturesHigh = uint32_t(features >> 32);
  const bool library = dxil.GetShaderModel()->IsLib();
  auto functions = dxil.GetExportedFunctions();
  if (library) {
    // Match the function set in DxilContainerAssembler::UpdateFunctionInfo.
    functions.clear();
    for (auto &fn : dxil.GetModule()->getFunctionList())
      if (!fn.isDeclaration())
        functions.push_back(&fn);
    std::sort(functions.begin(), functions.end(),
              [](const llvm::Function *a, const llvm::Function *b) {
                return a->getName() < b->getName();
              });
  }
  hlsl::DxilFunctionProps ordinary;
  ordinary.shaderKind = Kind::Library;
  for (auto *fn : functions) {
    if (!fn || (!library && !dxil.HasDxilFunctionProps(fn)))
      continue;
    const auto &p = dxil.HasDxilFunctionProps(fn)
                        ? dxil.GetDxilFunctionProps(fn)
                        : ordinary;
    const uint32_t index = uint32_t(facts.Entries.size());
    Function(facts, dxil, fn, p, library);
    if (p.shaderKind == Kind::Library)
      LibrarySignature(facts, index, fn, dxil.GetTypeSystem(), typeIndex);
    EntryUses(facts, index, typeIndex, dxil.GetModule()->getDataLayout())
        .Collect(fn, p);
  }
  if (dxil.GetSubobjects())
    Subobjects(facts, *dxil.GetSubobjects());
}

bool FinishDxil(StageOutput &out, bool library,
                vector<Diagnostic> &diagnostics) {
  const auto *header =
      hlsl::IsDxilContainerLike(out.Bytecode.data(), out.Bytecode.size());
  if (!header || !hlsl::IsValidDxilContainer(header, out.Bytecode.size())) {
    diagnostics.push_back({2131, "invalid emitted DXIL container"});
    return false;
  }
  auto &facts = out.Facts;
  auto &m = facts.Module();
  if (const auto *part =
          hlsl::GetDxilPartByType(header, hlsl::DFCC_ShaderHash)) {
    if (part->PartSize == sizeof(hlsl::DxilShaderHash)) {
      hlsl::DxilShaderHash hash{};
      std::memcpy(&hash, hlsl::GetDxilPartData(part), sizeof(hash));
      m.HashFlags = hash.Flags;
      m.ShaderHash.assign(hash.Digest, hash.Digest + sizeof(hash.Digest));
    }
  }
  if (const auto *part =
          hlsl::GetDxilPartByType(header, hlsl::DFCC_CompilerVersion)) {
    if (part->PartSize >= sizeof(hlsl::DxilCompilerVersion)) {
      hlsl::DxilCompilerVersion v{};
      const auto *data =
          reinterpret_cast<const char *>(hlsl::GetDxilPartData(part));
      std::memcpy(&v, data, sizeof(v));
      facts.Properties.push_back(
          {Unknown,
           "CompilerVersion",
           {v.Major, v.Minor, v.VersionFlags, v.CommitCount}});
      if (v.VersionStringListSizeInBytes <= part->PartSize - sizeof(v)) {
        const char *begin = data + sizeof(v);
        const char *end = begin + v.VersionStringListSizeInBytes;
        for (const char *name : {"CommitSha", "CustomVersion"}) {
          const auto *zero = std::find(begin, end, char(0));
          if (zero == end)
            break;
          if (zero != begin)
            facts.Properties.push_back(
                {Unknown, name, {}, string(begin, zero)});
          begin = zero + 1;
        }
      }
    }
  }
  if (const auto *part =
          hlsl::GetDxilPartByType(header, hlsl::DFCC_FeatureInfo)) {
    if (part->PartSize >= sizeof(hlsl::DxilShaderFeatureInfo)) {
      hlsl::DxilShaderFeatureInfo info{};
      std::memcpy(&info, hlsl::GetDxilPartData(part), sizeof(info));
      m.FeaturesLow = uint32_t(info.FeatureFlags);
      m.FeaturesHigh = uint32_t(info.FeatureFlags >> 32);
      if (!library && !facts.Entries.empty())
        Features(facts.Entries.front(), info.FeatureFlags);
    }
  }
  if (library) {
    if (!Library(hlsl::GetDxilPartByType(header, hlsl::DFCC_RuntimeData),
                 facts)) {
      diagnostics.push_back(
          {2131, "DXIL library has no readable RDAT function table"});
      return false;
    }
    return true;
  }
  if (facts.Entries.size() != 1) {
    diagnostics.push_back(
        {2131, "expected one DXIL entry in the emitted module"});
    return false;
  }
  if (const auto *part =
          hlsl::GetDxilPartByType(header, hlsl::DFCC_PipelineStateValidation)) {
    DxilPipelineStateValidation psv;
    if (!psv.InitFromPSV0(hlsl::GetDxilPartData(part), part->PartSize)) {
      diagnostics.push_back(
          {2131, "invalid DXIL pipeline state validation data"});
      return false;
    }
    PipelineState(psv, facts);
  }
  for (uint32_t i = 0; i < facts.Bindings.size(); ++i)
    facts.Uses.push_back({0, i});
  return true;
}
} // namespace radray_dxc
