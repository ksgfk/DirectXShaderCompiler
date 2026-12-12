// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Standalone schema 12 SDK consumer and lit test driver.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "dxc/radray_requests.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

using namespace radray::shader;
namespace md = radray::shader::metadata;
namespace {
using std::string;
using std::vector;

const char *KindName(uint32_t kind) {
  static const char *const kNames[] = {
      "Unknown",          "CBuffer",
      "TypedBuffer",      "RWTypedBuffer",
      "StructuredBuffer", "RWStructuredBuffer",
      "RawBuffer",        "RWRawBuffer",
      "Texture",          "RWTexture",
      "Sampler",          "InputAttachment",
      "TextureBuffer",    "AccelerationStructure",
      "FeedbackTexture",  "CombinedImageSampler",
      "CounterBuffer",    "StorageBuffer",
      "RWStorageBuffer"};
  return kind < sizeof(kNames) / sizeof(kNames[0]) ? kNames[kind] : "?";
}

const char *PlacementName(uint32_t placement) {
  switch (placement) {
  case 0:
    return "Table";
  case 1:
    return "RootDescriptor";
  case 2:
    return "StaticSampler";
  default:
    return "?";
  }
}
string PayloadName(const md::Reader &reader, uint32_t index) {
  md::Type t;
  return reader.Get(index, t) && t.Name.Size ? string(reader.String(t.Name))
                                             : "none";
}

const char *TypeKindName(uint32_t kind) {
  switch (kind) {
  case 1:
    return "Scalar";
  case 2:
    return "Vector";
  case 3:
    return "Matrix";
  case 4:
    return "Struct";
  case 5:
    return "Array";
  case 6:
    return "Pointer";
  case 7:
    return "Opaque";
  default:
    return "?";
  }
}

const char *ScalarKindName(uint32_t kind) {
  switch (kind) {
  case 0:
    return "none";
  case 1:
    return "float";
  case 2:
    return "sint";
  case 3:
    return "uint";
  case 4:
    return "bool";
  default:
    return "?";
  }
}

bool SameLaneMetadata(IRadRayDxcResult *left, IRadRayDxcResult *right,
                      RadRayDxcTarget target) {
  RadRayDxcLaneView leftLane{};
  RadRayDxcLaneView rightLane{};
  const HRESULT leftStatus = left->GetTargetLane(target, &leftLane);
  const HRESULT rightStatus = right->GetTargetLane(target, &rightLane);
  if (SUCCEEDED(leftStatus) != SUCCEEDED(rightStatus))
    return false;
  if (FAILED(leftStatus))
    return true;
  return leftLane.Metadata.Size == rightLane.Metadata.Size &&
         std::memcmp(leftLane.Metadata.Data, rightLane.Metadata.Data,
                     leftLane.Metadata.Size) == 0;
}

void Quoted(std::string_view s) {
  std::putchar('"');
  for (unsigned char ch : s) {
    if (ch == '"' || ch == '\\')
      std::printf("\\%c", ch);
    else if (ch < 32)
      std::printf("\\u%04x", unsigned(ch));
    else
      std::putchar(ch);
  }
  std::putchar('"');
}

void Hex(const uint8_t *bytes, uint32_t size) {
  std::putchar('"');
  for (uint32_t i = 0; i < size; ++i)
    std::printf("%02x", unsigned(bytes[i]));
  std::putchar('"');
}

void Records(const md::Reader &reader, bool json) {
  md::VisitTables([&](auto row) {
    const uint32_t n = reader.Count(row.Table);
    if (json)
      std::printf(",\"%s\":[", row.TableName);
    for (uint32_t i = 0; i < n; ++i) {
      reader.Get(i, row);
      if (json)
        std::printf("%s{", i ? "," : "");
      else
        std::printf("  %s[%u]", row.TableName, i);
      bool comma = false;
      md::VisitFields(row,
                      [&](md::FieldKind kind, const char *key, auto value) {
                        if (json)
                          std::printf("%s\"%s\":", comma ? "," : "", key);
                        else
                          std::printf(" %s=", key);
                        comma = true;
                        using T = decltype(value);
                        if constexpr (std::is_same_v<T, md::Range>) {
                          if (kind == md::FieldKind::String) {
                            Quoted(reader.String(value));
                          } else if (kind == md::FieldKind::Bytes) {
                            const auto data = reader.Bytes(value);
                            Hex(data.Data, data.Size);
                          } else {
                            std::putchar('[');
                            for (uint32_t j = 0; j < value.Size; ++j) {
                              uint32_t word = 0;
                              reader.Word(value, j, word);
                              std::printf("%s%u", j ? "," : "", word);
                            }
                            std::putchar(']');
                          }
                        } else if constexpr (std::is_same_v<T, float>) {
                          if (std::isfinite(value))
                            std::printf("%.9g", double(value));
                          else
                            Quoted(std::to_string(value));
                        } else {
                          std::printf("%u", value);
                        }
                      });
      std::printf(json ? "}" : "\n");
    }
    if (json)
      std::putchar(']');
  });
}

void Summary(const md::Reader &r) {
  uint32_t rootBytes = 0;
  for (uint32_t i = 0; i < r.Count<md::Root>(); ++i) {
    md::Root root;
    r.Get(i, root);
    rootBytes += root.Serialized.Size;
  }
  std::printf("  rootSignature=%u bytes\n", rootBytes);
  for (uint32_t i = 0; i < r.Count<md::Entry>(); ++i) {
    md::Entry e;
    r.Get(i, e);
    std::printf("  entry=%s stage=%s module=%u\n",
                string(r.String(e.Name)).c_str(), md::StageNames[e.Stage],
                e.ModuleIndex);
  }
  std::printf("  bindings (%u):\n", r.Count<md::Binding>());
  for (uint32_t i = 0; i < r.Count<md::Binding>(); ++i) {
    md::Binding b;
    r.Get(i, b);
    std::printf("    %-16s group=%u binding=%u kind=%-18s count=%u "
                "stages=0x%x placement=%-14s sampler=%d flags=0x%x "
                "payload=%s\n",
                string(r.String(b.Name)).c_str(), b.Group, b.Binding,
                KindName(b.Type), b.Count, b.StageMask,
                PlacementName(b.Placement), int32_t(b.SamplerIndex), b.Flags,
                PayloadName(r, b.TypeIndex).c_str());
    if (b.Type == uint32_t(md::BindingKind::InputAttachment))
      std::printf("      input=%u scalar=%s ms=%u\n", b.InputAttachmentIndex,
                  ScalarKindName(b.InputScalarKind), b.MultisampledInput);
  }
  std::printf("  types (%u):\n", r.Count<md::Type>());
  for (uint32_t i = 0; i < r.Count<md::Type>(); ++i) {
    md::Type t;
    r.Get(i, t);
    std::printf("    %-16s parent=%d kind=%-6s count=%u offset=%u size=%u "
                "stride=%u flags=0x%x scalar=%s rows=%u cols=%u nested=%s "
                "element=%s elementSize=%u matrixStride=%u\n",
                string(r.String(t.Name)).c_str(), int32_t(t.ParentIndex),
                TypeKindName(t.Kind), t.ElementCount, t.Offset, t.Size,
                t.Stride, t.Flags, ScalarKindName(t.ScalarKind), t.RowCount,
                t.ColumnCount, PayloadName(r, t.TypeIndex).c_str(),
                TypeKindName(t.ElementKind), t.ElementSize, t.MatrixStride);
  }
  std::printf("  root constants (%u):\n", r.Count<md::Push>());
  for (uint32_t i = 0; i < r.Count<md::Push>(); ++i) {
    md::Push p;
    r.Get(i, p);
    std::printf("    %-16s space=%u register=%u offset=%u size=%u stages=0x%x "
                "flags=0x%x payload=%s\n",
                string(r.String(p.Name)).c_str(), p.RegisterSpace, p.Register,
                p.Offset, p.Size, p.StageMask, p.Flags,
                PayloadName(r, p.TypeIndex).c_str());
  }
  std::printf("  samplers (%u):\n", r.Count<md::Sampler>());
  for (uint32_t i = 0; i < r.Count<md::Sampler>(); ++i) {
    md::Sampler s;
    r.Get(i, s);
    std::printf(
        "    mag=%u min=%u mip=%u addr=%u/%u/%u bias=%.1f aniso=%u/%.1f "
        "cmp=%u/%u lod=%.1f..%.1f border=%u reduction=%u flags=0x%x\n",
        s.MagFilter, s.MinFilter, s.MipmapMode, s.AddressModeU, s.AddressModeV,
        s.AddressModeW, s.MipLodBias, s.AnisotropyEnable, s.MaxAnisotropy,
        s.CompareEnable, s.CompareOp, s.MinLod, s.MaxLod, s.BorderColor,
        s.ReductionMode, s.Flags);
  }
}

bool Dump(const string &path, RadRayDxcBlobView blob) {
  std::ofstream file(path, std::ios::binary);
  file.write(reinterpret_cast<const char *>(blob.Data), blob.Size);
  return file.good();
}

bool PrintLane(RadRayDxcLaneView lane, bool json, const string &prefix) {
  md::Reader r;
  if (!r.Open(lane.Metadata) || !r.VerifyDigests() ||
      r.Info().Target != uint32_t(lane.Target) ||
      lane.Bytecode.Size != r.Count(md::Section::Bytecode)) {
    std::fprintf(stderr, "invalid metadata or bytecode sizes\n");
    return false;
  }
  const auto &h = r.Info();
  const char *label = h.Target ? "SPIRV" : "DXIL";
  for (uint32_t i = 0; i < r.Count<md::Module>(); ++i) {
    md::Module m;
    r.Get(i, m);
    const auto code = r.Bytecode(m);
    if (std::memcmp(lane.Bytecode.Data + m.BytecodeOffset, code.Data,
                    code.Size))
      return false;
    if (!prefix.empty() &&
        !Dump(prefix + "." + label + "." + std::to_string(i) +
                  (h.Target ? ".spv" : ".dxil"),
              code))
      return false;
  }
  if (!prefix.empty() && !Dump(prefix + "." + label + ".rrmd", lane.Metadata))
    return false;
  if (json) {
    std::printf("{\"Target\":%u,\"StageMask\":%u,\"Flags\":%u,\"TotalSize\":%u,"
                "\"ToolchainIdentity\":%llu",
                h.Target, h.StageMask, h.Flags, h.TotalSize,
                static_cast<unsigned long long>(h.ToolchainIdentity));
  } else {
    std::printf("\n=== %s lane: metadata %u bytes, bytecode %u bytes ===\n",
                label, lane.Metadata.Size, lane.Bytecode.Size);
    std::printf("  schema=%u headerSize=%u total=%u target=%u stageMask=0x%x\n",
                kRadRayDxcMetadataSchemaVersion, md::HeaderSize, h.TotalSize,
                h.Target, h.StageMask);
    std::printf("  toolchain=0x%016llx\n",
                static_cast<unsigned long long>(h.ToolchainIdentity));
    Summary(r);
  }
  const auto hash = [&](const char *name, const RadRayDxcHash128 &value) {
    std::printf(json ? ",\"%s\":" : "  %s=", name);
    Hex(value.Bytes, 16);
    if (!json)
      std::putchar('\n');
  };
  hash("Contract", h.Contract);
  hash("BytecodeDigest", h.BytecodeDigest);
  hash("BasePipelineLayoutDigest", h.BasePipelineLayoutDigest);
  hash("GpuArtifact", h.GpuArtifact);
  hash("ReflectionDigest", h.ReflectionDigest);
  Records(r, json);
  if (json)
    std::putchar('}');
  return true;
}

bool Read(const string &path, string &bytes) {
  std::ifstream input(path, std::ios::binary);
  if (!input)
    return false;
  bytes.assign(std::istreambuf_iterator<char>(input), {});
  return !input.bad();
}

RadRayDxcBlobView View(const vector<uint8_t> &v) {
  return {v.data(), uint32_t(v.size())};
}

struct Release {
  void operator()(IUnknown *p) const {
    if (p)
      p->Release();
  }
};
using Result = std::unique_ptr<IRadRayDxcResult, Release>;

md::Stage ParseStage(const string &name) {
  for (uint32_t i = 0; i < uint32_t(md::Stage::Count); ++i)
    if (name == md::StageNames[i] || name == md::Profiles[i])
      return name == "lib" ? md::Stage::Library : md::Stage(i);
  return md::Stage::Count;
}

bool ParseNumber(const string &text, uint32_t &result) {
  if (text.empty() || text.find_first_not_of("0123456789") != string::npos)
    return false;
  const auto n = std::strtoull(text.c_str(), nullptr, 10);
  if (n > UINT32_MAX)
    return false;
  result = uint32_t(n);
  return true;
}

struct Options {
  RadRaySourceRequest source;
  RadRaySpirvRequest spirv;
  string prefix;
  bool json = false;
  bool import = false;
  bool discoverOnly = false;
  vector<string> paths, includePaths;

  bool parse(int argc, char **argv) {
    if (argc < 2)
      return false;
    source.SourceName = "probe.hlsl";
    source.WarningsAsErrors = true;
    paths.push_back(argv[1]);
    unsigned positional = 0;
    for (int i = 2; i < argc; ++i) {
      const string a(argv[i]);
      if (a == "--json")
        json = true;
      else if (a == "--discover")
        discoverOnly = true;
      else if (a == "--debug-info")
        source.DebugInfo = true;
      else if (a == "--all-resources-bound")
        source.AllResourcesBound = true;
      else if (a == "--include" && i + 1 < argc)
        includePaths.emplace_back(argv[++i]);
      else if (a == "--hlsl" && i + 1 < argc) {
        const string language = argv[++i];
        if (language == "202x")
          source.HlslVersion = kRadRayDxcHlsl202x;
        else if (!ParseNumber(language, source.HlslVersion))
          return false;
      } else if (a == "--full")
        source.Mode = RadRayReflectionMode::FullReflection;
      else if (a == "--16bit")
        source.Enable16BitTypes = true;
      else if (a == "--vulkan13")
        source.Environment = RadRayVulkanEnvironment::Vulkan13;
      else if (a == "--allow-warnings")
        source.WarningsAsErrors = false;
      else if (a == "--no-opt")
        source.Optimize = false;
      else if (a == "--library")
        source.Stage = md::Stage::Library;
      else if (a == "--stage" && i + 1 < argc)
        source.Stage = ParseStage(argv[++i]);
      else if (a == "--entry" && i + 1 < argc)
        source.Entry = argv[++i];
      else if (a == "--dump-prefix" && i + 1 < argc)
        prefix = argv[++i];
      else if (a == "--module" && i + 1 < argc)
        paths.push_back(argv[++i]);
      else if (a == "--map" && i + 3 < argc) {
        uint32_t loc, index;
        if (!ParseNumber(argv[++i], loc))
          return false;
        string name = argv[++i];
        if (!ParseNumber(argv[++i], index))
          return false;
        spirv.Mappings.push_back({loc, index, name});
      } else if (a == "--import" || a == "--import-all") {
        import = true;
      } else if (a.find("--import-") == 0) {
        import = true;
        source.Stage = ParseStage(a.substr(9));
      } else if ((a == "--define" || a == "--keyword") && i + 1 < argc) {
        string pair = argv[++i];
        size_t k = pair.find('=');
        auto &dest = a == "--define" ? source.Defines : source.Assignments;
        dest.emplace_back(pair.substr(0, k),
                          k == string::npos ? "1" : pair.substr(k + 1));
      } else if (positional < 2) {
        uint32_t value;
        if (!ParseNumber(a, value))
          return false;
        if (positional++ == 0)
          source.ShaderModel = uint32_t(value);
        else if (value >= 1 && value <= 3)
          source.Targets = uint8_t(value);
        else
          return false;
      } else
        return false;
    }
    if (source.Stage == md::Stage::Count)
      return false;
    if (!import)
      return spirv.Mappings.empty() && paths.size() == 1 &&
             Read(paths[0], source.Source);
    if (discoverOnly || positional || !source.Assignments.empty() ||
        !source.Defines.empty() || !includePaths.empty())
      return false;
    source.Targets = 2;
    spirv.Environment = source.Environment;
    for (const auto &path : paths) {
      string bytes;
      if (!Read(path, bytes))
        return false;
      spirv.Modules.push_back({vector<uint8_t>(bytes.begin(), bytes.end()),
                               source.Stage, source.Entry});
    }
    return true;
  }
};

void PrintContract(const RadRaySourceContract &contract, bool json) {
  std::printf(json ? ",\"SourceContract\":{\"Kind\":%u,\"Hash\":"
                   : "contract kind=%u hash=",
              uint32_t(contract.Kind));
  Hex(contract.Hash.Bytes, 16);
  std::printf(json ? ",\"Keywords\":[" : "\n");
  bool comma = false;
  for (const auto &k : contract.Keywords) {
    if (json)
      std::printf("%s{\"Name\":", comma ? "," : "");
    else
      std::printf("  keyword ");
    Quoted(k.Name);
    std::printf(json ? ",\"Values\":[" : " [");
    for (size_t v = 0; v < k.Values.size(); ++v) {
      if (v)
        std::putchar(',');
      Quoted(k.Values[v]);
    }
    std::printf(json ? "]}" : "]\n");
    comma = true;
  }
  if (json)
    std::printf("],\"Entries\":[");
  comma = false;
  for (const auto &entry : contract.Entries) {
    if (json)
      std::printf("%s{\"Stage\":%u,\"Name\":", comma ? "," : "",
                  uint32_t(entry.Stage));
    else
      std::printf("  %s ", md::StageNames[uint8_t(entry.Stage)]);
    Quoted(entry.Name);
    std::putchar(json ? '}' : '\n');
    comma = true;
  }
  if (json)
    std::printf("]}");
}

int Report(IRadRayDxcResult *result, const Options &o, bool deterministic) {
  RadRayDxcCompileStatus status{};
  if (FAILED(result->GetStatus(&status)))
    return 2;
  if (o.json)
    std::printf("{\"Abi\":%u,\"Schema\":%u,\"Status\":%u,\"Deterministic\":%s,"
                "\"Diagnostics\":[",
                kRadRayDxcAbiVersion, kRadRayDxcMetadataSchemaVersion,
                uint32_t(status), deterministic ? "true" : "false");
  uint32_t count = 0;
  result->GetDiagnosticCount(&count);
  for (uint32_t i = 0; i < count; ++i) {
    RadRayDxcDiagnosticView d;
    if (FAILED(result->GetDiagnostic(i, &d)))
      return 2;
    std::string_view text(reinterpret_cast<const char *>(d.MessageUtf8.Data),
                          d.MessageUtf8.Size);
    if (o.json) {
      std::printf("%s{\"Code\":%u,\"Message\":", i ? "," : "", d.Code);
      Quoted(text);
      std::putchar('}');
    } else
      std::printf("[%u] %s\n", d.Code, string(text).c_str());
  }
  if (o.json)
    std::putchar(']');
  bool ok = deterministic && status == RadRayDxcCompileStatus::Success;
  if (ok) {
    RadRayDxcBlobView blob{};
    RadRaySourceContract contract;
    if (FAILED(result->GetContractBlob(&blob)) || !contract.Open(blob) ||
        (!o.prefix.empty() && !Dump(o.prefix + ".contract", blob)))
      return 2;
    PrintContract(contract, o.json);
  }
  if (o.json)
    std::printf(",\"Lanes\":[");
  bool comma = false;
  if (ok && !o.discoverOnly) {
    if (!o.json)
      std::printf("metadata deterministic=yes\n");
    for (uint32_t t = 0; t < 2; ++t) {
      RadRayDxcLaneView lane{};
      const bool present =
          SUCCEEDED(result->GetTargetLane(RadRayDxcTarget(t), &lane));
      if (present != bool(o.source.Targets & (1u << t)))
        ok = false;
      if (!present)
        continue;
      if (o.import) {
        size_t offset = 0;
        for (const auto &m : o.spirv.Modules) {
          if (m.Bytecode.size() > lane.Bytecode.Size - offset ||
              std::memcmp(lane.Bytecode.Data + offset, m.Bytecode.data(),
                          m.Bytecode.size()))
            return 1;
          offset += m.Bytecode.size();
        }
        if (offset != lane.Bytecode.Size)
          return 1;
      }
      if (comma && o.json)
        std::putchar(',');
      if (!PrintLane(lane, o.json, o.prefix))
        ok = false;
      comma = true;
    }
  }
  if (o.json)
    std::printf("]}\n");
  return ok ? 0 : 1;
}
} // namespace

int main(int argc, char **argv) {
  Options o;
  if (!o.parse(argc, argv)) {
    std::fprintf(
        stderr,
        "usage: radray_wire_probe <source.hlsl> [shaderModel] [targetMask] "
        "[--full] [--stage <stage> --entry <name> | --library] [--16bit] "
        "[--allow-warnings] [--no-opt] [--define NAME=VALUE] [--keyword "
        "NAME=VALUE] "
        "[--discover] [--debug-info] [--all-resources-bound] [--hlsl YEAR] "
        "[--include PATH]\n"
        "       radray_wire_probe <module.spv> --import[-<stage>] [--entry "
        "<name>] "
        "[--module <extra.spv>] [--map <location> <semantic> <index>]\n"
        "       common options: [--vulkan13] [--json] [--dump-prefix "
        "<path>]\n");
    return 2;
  }
  IRadRayDxcCompiler *raw = nullptr;
  if (FAILED(DxcCreateInstance(CLSID_RadRayDxcCompiler, IID_IRadRayDxcCompiler,
                               reinterpret_cast<void **>(&raw))) ||
      !raw)
    return 2;
  std::unique_ptr<IRadRayDxcCompiler, Release> compiler(raw);
  RadRayDxcAbiInfo abi{};
  if (FAILED(compiler->GetAbiInfo(&abi)) ||
      abi.AbiVersion != kRadRayDxcAbiVersion ||
      abi.MetadataSchemaVersion != kRadRayDxcMetadataSchemaVersion) {
    std::fprintf(stderr, "RadRay DXC ABI or metadata schema mismatch\n");
    return 2;
  }
  if (!o.json)
    std::printf("abi=%u metadataSchema=%u\n", abi.AbiVersion,
                abi.MetadataSchemaVersion);
  // Include source siblings without embedding absolute machine paths in the
  // logical source identity or the contract.
  const auto slash = o.paths.front().find_last_of("/\\");
  const auto directory = slash == string::npos
                             ? string(".")
                             : o.paths.front().substr(0, slash + 1);
  o.includePaths.insert(o.includePaths.begin(), directory);
  vector<RadRayDxcBlobView> paths;
  for (const auto &p : o.includePaths)
    paths.push_back(
        {reinterpret_cast<const uint8_t *>(p.data()), uint32_t(p.size())});
  const RadRayDxcIncludePathListView includes{paths.data(),
                                              uint32_t(paths.size())};
  if (!o.import) {
    IRadRayDxcResult *r = nullptr;
    const auto bytes = o.source.Discovery();
    if (FAILED(compiler->DiscoverSourceContract(View(bytes), includes, &r)) ||
        !r)
      return 2;
    Result discovery(r);
    RadRayDxcCompileStatus status{};
    if (FAILED(r->GetStatus(&status)))
      return 2;
    if (!o.json)
      std::printf("discovery status=%u\n", uint32_t(status));
    if (status != RadRayDxcCompileStatus::Success)
      return Report(r, o, false);
    RadRayDxcBlobView contract{};
    RadRaySourceContract decoded;
    if (FAILED(r->GetContractBlob(&contract)) || !decoded.Open(contract))
      return 2;
    if (o.discoverOnly) {
      IRadRayDxcResult *again = nullptr;
      if (FAILED(compiler->DiscoverSourceContract(View(bytes), includes,
                                                  &again)) ||
          !again)
        return 2;
      Result repeat(again);
      RadRayDxcBlobView other{};
      const bool same = SUCCEEDED(again->GetContractBlob(&other)) &&
                        contract.Size == other.Size &&
                        !std::memcmp(contract.Data, other.Data, contract.Size);
      return Report(r, o, same);
    }
    o.source.ExpectedContract = decoded.Hash;
  }
  const auto bytes = o.import ? o.spirv.Import() : o.source.Compile();
  const auto run = [&]() {
    IRadRayDxcResult *r = nullptr;
    HRESULT hr = o.import ? compiler->ImportSpirv(View(bytes), &r)
                          : compiler->CompileVariant(View(bytes), includes, &r);
    return Result(SUCCEEDED(hr) ? r : nullptr);
  };
  Result result = run();
  RadRayDxcCompileStatus status{};
  if (!result || FAILED(result->GetStatus(&status)))
    return 2;
  if (!o.json)
    std::printf("%s status=%u\n", o.import ? "import" : "compile",
                uint32_t(status));
  if (status != RadRayDxcCompileStatus::Success)
    return Report(result.get(), o, false);
  Result repeat = run();
  bool deterministic =
      repeat && SUCCEEDED(repeat->GetStatus(&status)) &&
      status == RadRayDxcCompileStatus::Success &&
      SameLaneMetadata(result.get(), repeat.get(), RadRayDxcTarget::DXIL) &&
      SameLaneMetadata(result.get(), repeat.get(), RadRayDxcTarget::SPIRV);
  return Report(result.get(), o, deterministic);
}
