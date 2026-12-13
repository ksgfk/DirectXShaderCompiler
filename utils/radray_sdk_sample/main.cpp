// A self-contained SDK client. Build with the installed RadRayDXC CMake
// package.
// Exercise records included before the COM headers pull in windows.h.
#include <dxc/radray_records.h>
#include <dxc/radray_requests.h>
#include <cstdio>
#include <memory>

using namespace radray::shader;
namespace md = radray::shader::metadata;

struct Release {
  void operator()(IUnknown *p) const { p->Release(); }
};
using Result = std::unique_ptr<IRadRayDxcResult, Release>;

RadRayDxcBlobView view(const std::vector<uint8_t> &bytes) {
  return {bytes.data(), static_cast<uint32_t>(bytes.size())};
}

bool success(const Result &r) {
  RadRayDxcCompileStatus status{};
  if (r && SUCCEEDED(r->GetStatus(&status)) &&
      status == RadRayDxcCompileStatus::Success)
    return true;
  uint32_t count = 0;
  if (r)
    r->GetDiagnosticCount(&count);
  for (uint32_t i = 0; i < count; ++i) {
    RadRayDxcDiagnosticView d{};
    if (SUCCEEDED(r->GetDiagnostic(i, &d)))
      std::fwrite(d.MessageUtf8.Data, 1, d.MessageUtf8.Size, stderr);
  }
  return false;
}

int main() {
  IRadRayDxcCompiler *ptr = nullptr;
  if (FAILED(DxcCreateInstance(CLSID_RadRayDxcCompiler, IID_IRadRayDxcCompiler,
                               reinterpret_cast<void **>(&ptr))))
    return 1;
  std::unique_ptr<IRadRayDxcCompiler, Release> compiler(ptr);
  RadRayDxcAbiInfo abi;
  if (FAILED(compiler->GetAbiInfo(&abi)) ||
      abi.AbiVersion != kRadRayDxcAbiVersion ||
      abi.MetadataSchemaVersion != kRadRayDxcMetadataSchemaVersion)
    return 2;

  RadRaySourceRequest source;
  source.SourceName = "sample.hlsl";
  source.Source = R"(
    [[vk::binding(2, 1)]] RWStructuredBuffer<uint> Output : register(u0, space1);
    [shader("compute")][numthreads(8,4,1)]
    void CSMain(uint3 id : SV_DispatchThreadID) { Output[id.x] = id.y; }
  )";
  IRadRayDxcResult *result = nullptr;
  if (FAILED(compiler->DiscoverSourceContract(view(source.Discovery()), {},
                                              &result)))
    return 3;
  Result discovered(result);
  RadRayDxcBlobView blob;
  RadRaySourceContract contract;
  if (!success(discovered) || FAILED(discovered->GetContractBlob(&blob)) ||
      !contract.Open(blob) || contract.Entries.size() != 1)
    return 4;
  source.ExpectedContract = contract.Hash;
  if (FAILED(compiler->CompileVariant(view(source.Compile()), {}, &result)))
    return 5;
  Result compiled(result);
  if (!success(compiled))
    return 6;
  RadRaySpirvRequest importRequest;
  for (auto target : {RadRayDxcTarget::DXIL, RadRayDxcTarget::SPIRV}) {
    RadRayDxcLaneView lane;
    md::Reader reader;
    md::Entry entry;
    md::Binding binding;
    md::Module module;
    if (FAILED(compiled->GetTargetLane(target, &lane)) ||
        !reader.Open(lane.Metadata) || !reader.VerifyDigests() ||
        !reader.Get(0, entry) || !reader.Get(entry.ModuleIndex, module) ||
        !reader.Get(0, binding) || reader.String(entry.Name) != "CSMain" ||
        entry.ThreadsX != 8 || entry.ThreadsY != 4 ||
        (target == RadRayDxcTarget::DXIL &&
         binding.RegisterKind != uint32_t(md::RegisterKind::UAV)) ||
        binding.Binding != (target == RadRayDxcTarget::DXIL ? 0u : 2u))
      return 7;
    const auto code = reader.Bytecode(module);
    std::printf("target %u, %u bytes, %u bindings\n", uint32_t(target),
                code.Size, reader.Count<md::Binding>());
    if (target == RadRayDxcTarget::SPIRV) {
      RadRaySpirvRequest::Module input;
      input.Bytecode.assign(code.Data, code.Data + code.Size);
      importRequest.Modules.push_back(std::move(input));
    }
  }
  if (FAILED(compiler->ImportSpirv(view(importRequest.Import()), &result)))
    return 8;
  Result imported(result);
  RadRayDxcLaneView lane;
  md::Reader reader;
  const auto &input = importRequest.Modules.front().Bytecode;
  if (!success(imported) ||
      FAILED(imported->GetTargetLane(RadRayDxcTarget::SPIRV, &lane)) ||
      !reader.Open(lane.Metadata) || !reader.VerifyDigests() ||
      lane.Bytecode.Size != input.size() ||
      std::memcmp(input.data(), lane.Bytecode.Data, input.size()))
    return 9;
  return 0;
}
