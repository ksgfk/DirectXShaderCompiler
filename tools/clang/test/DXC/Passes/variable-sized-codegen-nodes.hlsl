// RUN: %dxc -E CSMain -T cs_6_6 -Fo %t.dxil %s
// RUN: %dxc -dumpbin %t.dxil | FileCheck %s

// With ASan and sized deallocation, compiler teardown used to report
// new-delete-type-mismatch for CGFunctionInfo, AttributeSetImpl and
// AttributeSetNode. Each allocation includes entries after the object.
// CHECK: define void @CSMain()
// CHECK: call void @dx.op.rawBufferStore.i32

RWStructuredBuffer<uint> Output : register(u2);

[shader("compute")]
[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  Output[id.x] = 0x12345678;
}
