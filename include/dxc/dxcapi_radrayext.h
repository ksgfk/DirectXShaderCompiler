#ifndef __DXC_API_RADRAY_EXT__
#define __DXC_API_RADRAY_EXT__

#ifdef _WIN32
#include <windows.h>
#endif
#include "dxc/dxcapi.h"

#include <cstdint>

namespace radray::shader {

inline constexpr CLSID CLSID_RadRayDxcCompiler{
    0x8e3d0d81,
    0x4d5d,
    0x4e31,
    {0x9a, 0x1b, 0x7c, 0x22, 0x91, 0x55, 0xb4, 0x10}};

inline constexpr IID IID_IRadRayDxcCompiler{
    0x3f5c7a84,
    0x1f6c,
    0x5a3e,
    {0x9d, 0x8c, 0x49, 0x5f, 0x8c, 0x22, 0x80, 0x31}};

inline constexpr IID IID_IRadRayDxcResult{
    0x51b1f89a,
    0xe0d8,
    0x47c2,
    {0xb7, 0x6f, 0x4e, 0xd1, 0x58, 0x3b, 0x8a, 0x72}};

inline constexpr uint32_t kRadRayDxcAbiVersion = 6;
// Wire schema 12 is incompatible with earlier SDKs. COM method signatures
// and interface IDs are unchanged. Check both ABI and schema before use.
inline constexpr uint32_t kRadRayDxcMetadataSchemaVersion = 12;
inline constexpr const char *kRadRayDxcSdkVersion = "1.10.2611.radray.4";
// Wire value for the experimental -HV 202x language mode.
inline constexpr uint32_t kRadRayDxcHlsl202x = 2029;
// The compile and discovery wire requests encode ShaderModel as the major digit
// followed by the decimal minor, e.g. 60 for SM 6.0 and 610 for SM 6.10.
inline constexpr uint32_t kRadRayDxcShaderWireMagic = 0x59524452u;
inline constexpr uint16_t kRadRayDxcShaderWireSchemaVersion = 3;
inline constexpr uint32_t kRadRayDxcDiscoveryWireMagic = 0x44524452u;
inline constexpr uint16_t kRadRayDxcDiscoveryWireSchemaVersion = 4;
inline constexpr uint32_t kRadRayDxcContractWireMagic = 0x54434452u;
inline constexpr uint16_t kRadRayDxcContractWireSchemaVersion = 2;

// Request builders and the metadata reader live in radray_requests.h and
// radray_metadata.h. All wire integers are little-endian.
inline constexpr uint32_t kRadRayDxcSpirvImportWireMagic = 0x56505352u;
inline constexpr uint16_t kRadRayDxcSpirvImportWireSchemaVersion = 2;

enum class RadRayDxcTarget : uint32_t {
  DXIL = 0,
  SPIRV = 1,
};

enum class RadRayDxcCompileStatus : uint32_t {
  Success = 0,
  InvalidRequest = 1,
  ContractMismatch = 2,
  TargetFailure = 3,
};

struct RadRayDxcHash128 {
  uint8_t Bytes[16]{};
};

struct RadRayDxcBlobView {
  // The view remains valid until the owning IRadRayDxcResult is released.
  const uint8_t *Data{nullptr};
  uint32_t Size{0};
};

struct RadRayDxcIncludePathListView {
  // Each element is an explicitly sized UTF-8 path borrowed for one synchronous
  // call.
  const RadRayDxcBlobView *Paths{nullptr};
  uint32_t Count{0};
};

struct RadRayDxcAbiInfo {
  uint32_t AbiVersion{kRadRayDxcAbiVersion};
  uint32_t MetadataSchemaVersion{kRadRayDxcMetadataSchemaVersion};
  uint32_t ToolchainMajor{0};
  uint32_t ToolchainMinor{0};
  RadRayDxcHash128 ToolchainIdentity{};
};

struct RadRayDxcLaneView {
  // Both views are borrowed from the owning IRadRayDxcResult.
  RadRayDxcTarget Target{RadRayDxcTarget::DXIL};
  RadRayDxcBlobView Bytecode{};
  RadRayDxcBlobView Metadata{};
};

struct RadRayDxcDiagnosticView {
  uint32_t Code{0};
  RadRayDxcBlobView MessageUtf8{};
};

static_assert(sizeof(RadRayDxcHash128) == 16);
static_assert(sizeof(RadRayDxcBlobView) == 2 * sizeof(void *));
static_assert(sizeof(RadRayDxcIncludePathListView) == 2 * sizeof(void *));
static_assert(sizeof(RadRayDxcAbiInfo) == 32);
static_assert(sizeof(RadRayDxcLaneView) == 5 * sizeof(void *));
static_assert(sizeof(RadRayDxcDiagnosticView) == 3 * sizeof(void *));

struct IRadRayDxcResult;

#ifndef __EMULATE_UUID
CROSS_PLATFORM_UUIDOF(IRadRayDxcCompiler,
                      "3F5C7A84-1F6C-5A3E-9D8C-495F8C228031")
#endif
struct IRadRayDxcCompiler : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE
  GetAbiInfo(_Out_ RadRayDxcAbiInfo *info) = 0;

  virtual HRESULT STDMETHODCALLTYPE
  DiscoverSourceContract(_In_ RadRayDxcBlobView request,
                         _In_ RadRayDxcIncludePathListView includePaths,
                         _COM_Outptr_ IRadRayDxcResult **result) = 0;

  virtual HRESULT STDMETHODCALLTYPE
  CompileVariant(_In_ RadRayDxcBlobView request,
                 _In_ RadRayDxcIncludePathListView includePaths,
                 _COM_Outptr_ IRadRayDxcResult **result) = 0;

  virtual HRESULT STDMETHODCALLTYPE
  ImportSpirv(_In_ RadRayDxcBlobView request,
              _COM_Outptr_ IRadRayDxcResult **result) = 0;
};

#ifndef __EMULATE_UUID
CROSS_PLATFORM_UUIDOF(IRadRayDxcResult, "51B1F89A-E0D8-47C2-B76F-4ED1583B8A72")
#endif
struct IRadRayDxcResult : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE
  GetStatus(_Out_ RadRayDxcCompileStatus *status) = 0;

  virtual HRESULT STDMETHODCALLTYPE
  GetAbiInfo(_Out_ RadRayDxcAbiInfo *info) = 0;

  virtual HRESULT STDMETHODCALLTYPE
  GetContractBlob(_Out_ RadRayDxcBlobView *blob) = 0;

  virtual HRESULT STDMETHODCALLTYPE
  GetTargetLane(_In_ RadRayDxcTarget target, _Out_ RadRayDxcLaneView *lane) = 0;

  virtual HRESULT STDMETHODCALLTYPE
  GetDiagnosticCount(_Out_ uint32_t *count) = 0;

  virtual HRESULT STDMETHODCALLTYPE GetDiagnostic(
      _In_ uint32_t index, _Out_ RadRayDxcDiagnosticView *diagnostic) = 0;
};

} // namespace radray::shader

#ifdef __EMULATE_UUID
// WinAdapter declares the UUID template in the global namespace.
template <> inline GUID __emulated_uuidof<radray::shader::IRadRayDxcCompiler>() {
  return radray::shader::IID_IRadRayDxcCompiler;
}
template <> inline GUID __emulated_uuidof<radray::shader::IRadRayDxcResult>() {
  return radray::shader::IID_IRadRayDxcResult;
}
#endif

#endif
