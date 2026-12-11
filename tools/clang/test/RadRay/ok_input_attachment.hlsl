// RUN: %radray_probe %s 60 2 | FileCheck %s
// CHECK: Color {{.*}}group=0 binding=3 kind=InputAttachment
// CHECK-NEXT: input=1 scalar=float ms=0
// CHECK: Samples {{.*}}group=0 binding=4 kind=InputAttachment
// CHECK-NEXT: input=2 scalar=uint ms=1

#ifdef __spirv__
[[vk::input_attachment_index(1)]] [[vk::binding(3, 0)]] SubpassInput<float4> Color : register(t3);
[[vk::input_attachment_index(2)]] [[vk::binding(4, 0)]] SubpassInputMS<uint> Samples : register(t4);
#endif

[shader("vertex")]
float4 VSMain(uint vertex : SV_VertexID) : SV_Position { return float4(vertex, 0, 0, 1); }

[shader("pixel")]
float4 PSMain(uint sample : SV_SampleIndex) : SV_Target {
#ifdef __spirv__
    return Color.SubpassLoad() + Samples.SubpassLoad(sample);
#else
    return 0;
#endif
}
