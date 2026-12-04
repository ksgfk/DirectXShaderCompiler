// RUN: %radray_probe %s 610 3 | FileCheck %s
// RUN: not %radray_probe %s 51 3 | FileCheck %s --check-prefix=INVALID
// RUN: not %radray_probe %s 600 3 | FileCheck %s --check-prefix=INVALID

// CHECK: discovery status=0
// CHECK: compile status=0
// CHECK: DXIL lane
// CHECK: Output {{.*}}stages=0x4
// CHECK: SPIRV lane
// CHECK: Output {{.*}}stages=0x4
// INVALID: discovery status=1
// INVALID: [2000] compile policy requests an unsupported shader model

// Discovery and both stage backends must see the version on the request.
#if __SHADER_TARGET_MAJOR != 6 || __SHADER_TARGET_MINOR != 10
#error Expected shader model 6.10
#endif

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> Output : register(u0);

[shader("compute")]
[numthreads(1, 1, 1)]
void CsMain(uint3 id : SV_DispatchThreadID) { Output[id.x] = id.x; }
