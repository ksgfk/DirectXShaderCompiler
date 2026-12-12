// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// C++17 builders for the versioned RadRay COM request blobs.
#pragma once

#include "dxc/radray_metadata.h"
#include <string>
#include <utility>
#include <vector>

namespace radray::shader {

enum class RadRayReflectionMode : uint8_t { Strict, FullReflection };
enum class RadRayVulkanEnvironment : uint32_t { Vulkan12, Vulkan13 };

namespace detail {
struct RequestWriter {
  std::vector<uint8_t> bytes;
  bool ok = true;
  void u8(uint8_t n) { bytes.push_back(n); }
  void u16(uint16_t n) {
    u8(uint8_t(n));
    u8(uint8_t(n >> 8));
  }
  void u32(uint32_t n) {
    u16(uint16_t(n));
    u16(uint16_t(n >> 16));
  }
  void size(size_t n) {
    if (n > UINT32_MAX)
      ok = false;
    u32(uint32_t(n));
  }
  template <typename T> void write(const T &value) {
    size(value.size());
    bytes.insert(bytes.end(), value.begin(), value.end());
  }
  void pairs(const std::vector<std::pair<std::string, std::string>> &values) {
    size(values.size());
    for (const auto &pair : values) {
      write(pair.first);
      write(pair.second);
    }
  }
  std::vector<uint8_t> finish() {
    if (!ok || bytes.size() > UINT32_MAX)
      return {};
    return std::move(bytes);
  }
};
} // namespace detail

enum class RadRayContractKind : uint8_t { Graphics, Compute, Library };

// Decoded views borrow the contract blob, just like metadata::Reader.
struct RadRaySourceContract {
  struct EntryPoint {
    std::string_view Name;
    metadata::Stage Stage;
  };
  struct Keyword {
    std::string_view Name;
    std::vector<std::string_view> Values;
  };
  RadRayContractKind Kind{};
  std::vector<EntryPoint> Entries;
  std::vector<Keyword> Keywords;
  RadRayDxcHash128 Hash{};

  bool Open(RadRayDxcBlobView view) {
    *this = {};
    if (!view.Data || view.Size < 34 ||
        metadata::ReadU32(view.Data) != kRadRayDxcContractWireMagic ||
        (metadata::ReadU32(view.Data + 4) & 0xffffu) !=
            kRadRayDxcContractWireSchemaVersion ||
        view.Data[6] > uint8_t(RadRayContractKind::Library) || view.Data[7] ||
        view.Data[8] || view.Data[9])
      return false;
    RadRaySourceContract decoded;
    decoded.Kind = RadRayContractKind(view.Data[6]);
    uint32_t pos = 10;
    const uint32_t end = view.Size - 16;
    const auto number = [&](uint32_t &value) {
      if (end - pos < 4)
        return false;
      value = metadata::ReadU32(view.Data + pos);
      pos += 4;
      return true;
    };
    const auto text = [&](std::string_view &value) {
      uint32_t size;
      if (!number(size) || size > end - pos)
        return false;
      value = {reinterpret_cast<const char *>(view.Data + pos), size};
      pos += size;
      return true;
    };
    uint32_t count;
    if (!number(count) || count > (end - pos) / 8)
      return false;
    for (uint32_t i = 0; i < count; ++i) {
      Keyword keyword;
      uint32_t n;
      if (!text(keyword.Name) || !number(n) || n > (end - pos) / 4)
        return false;
      for (uint32_t j = 0; j < n; ++j) {
        std::string_view value;
        if (!text(value))
          return false;
        keyword.Values.push_back(value);
      }
      decoded.Keywords.push_back(std::move(keyword));
    }
    if (!number(count) || count > (end - pos) / 8)
      return false;
    for (uint32_t i = 0; i < count; ++i) {
      EntryPoint entry;
      uint32_t stage;
      if (!text(entry.Name) || !number(stage) ||
          stage >= uint32_t(metadata::Stage::Count))
        return false;
      entry.Stage = metadata::Stage(stage);
      decoded.Entries.push_back(entry);
    }
    if (pos != end)
      return false;
    std::memcpy(decoded.Hash.Bytes, view.Data + end, 16);
    *this = std::move(decoded);
    return true;
  }
};

struct RadRaySourceRequest {
  std::string SourceName, Source;
  uint8_t Targets = 3; // bit 0 DXIL, bit 1 SPIR-V
  uint32_t ShaderModel = 60;
  bool Optimize = true, DebugInfo = false, AllResourcesBound = false,
       WarningsAsErrors = false;
  RadRayVulkanEnvironment Environment = RadRayVulkanEnvironment::Vulkan12;
  uint32_t HlslVersion = 2021;
  RadRayReflectionMode Mode = RadRayReflectionMode::Strict;
  bool Enable16BitTypes = false;
  metadata::Stage Stage = metadata::Stage::All; // discover [shader] functions
  std::string Entry;
  RadRayDxcHash128 ExpectedContract{};
  std::vector<std::pair<std::string, std::string>> Defines, Assignments;

  std::vector<uint8_t> Discovery() const { return build(true); }
  std::vector<uint8_t> Compile() const { return build(false); }

private:
  std::vector<uint8_t> build(bool discover) const {
    detail::RequestWriter w;
    w.u32(discover ? kRadRayDxcDiscoveryWireMagic : kRadRayDxcShaderWireMagic);
    w.u16(discover ? kRadRayDxcDiscoveryWireSchemaVersion
                   : kRadRayDxcShaderWireSchemaVersion);
    w.write(SourceName);
    w.write(Source);
    w.u8(Targets);
    w.u32(ShaderModel);
    w.u8(Optimize);
    w.u8(DebugInfo);
    w.u8(AllResourcesBound);
    w.u8(WarningsAsErrors);
    w.u32(uint32_t(Environment));
    w.u32(HlslVersion);
    w.u8(uint8_t(Mode));
    w.u8(Enable16BitTypes);
    w.u8(uint8_t(Stage));
    w.u8(0);
    w.write(Entry);
    if (!discover)
      for (uint8_t b : ExpectedContract.Bytes)
        w.u8(b);
    w.pairs(Defines);
    if (!discover)
      w.pairs(Assignments);
    return w.finish();
  }
};

struct RadRaySpirvRequest {
  struct Semantic {
    uint32_t Location, Index;
    std::string Name;
  };
  struct Module {
    std::vector<uint8_t> Bytecode;
    metadata::Stage Stage = metadata::Stage::All;
    std::string Entry;
  };
  RadRayVulkanEnvironment Environment = RadRayVulkanEnvironment::Vulkan12;
  std::vector<Semantic> Mappings;
  std::vector<Module> Modules;

  std::vector<uint8_t> Import() const {
    detail::RequestWriter w;
    w.u32(kRadRayDxcSpirvImportWireMagic);
    w.u16(kRadRayDxcSpirvImportWireSchemaVersion);
    w.u16(0);
    w.u32(uint32_t(Environment));
    w.size(Modules.size());
    w.size(Mappings.size());
    for (const auto &mapping : Mappings) {
      w.u32(mapping.Location);
      w.u32(mapping.Index);
      w.write(mapping.Name);
    }
    for (const auto &module : Modules) {
      w.u8(uint8_t(module.Stage));
      w.write(module.Entry);
      w.write(module.Bytecode);
    }
    return w.finish();
  }
};
} // namespace radray::shader
