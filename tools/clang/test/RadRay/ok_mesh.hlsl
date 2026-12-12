// RUN: %radray_probe %s 65 3 | FileCheck %s
// CHECK: entry=MSMain stage=mesh module=0
// CHECK: Name="OutputVertices" Values=[3]
// CHECK: Name="OutputPrimitives" Values=[1]
// CHECK: entry=MSMain stage=mesh module=0
// CHECK: Name="OutputVertices" Values=[3]
// CHECK: Name="OutputPrimitives" Values=[1]

struct Vertex { float4 position : SV_Position; };
struct Primitive { uint id : SV_PrimitiveID; };

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(3, 1, 1)]
void MSMain(uint tid : SV_GroupIndex,
            out vertices Vertex verticesOut[3],
            out indices uint3 triangles[1],
            out primitives Primitive primitiveOut[1]) {
  SetMeshOutputCounts(3, 1);
  verticesOut[tid].position = float4(tid == 1, tid == 2, 0, 1);
  if (tid == 0) {
    triangles[0] = uint3(0, 1, 2);
    primitiveOut[0].id = 42;
  }
}
