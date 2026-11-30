#define COBJMACROS
#include <d3d12.h>

// C converts to the enum's compatible integer type. This lets older SDK
// headers pass newer feature IDs to the runtime through the same COM ABI.
HRESULT hlslExecCheckFeatureSupport(ID3D12Device *Device, UINT Feature,
                                    void *Data, UINT DataSize) {
  return ID3D12Device_CheckFeatureSupport(Device, (D3D12_FEATURE)Feature, Data,
                                          DataSize);
}
