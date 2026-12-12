struct Foo {
  float4 color;
  uint index;
};
[[vk::binding(0, 0)]] StructuredBuffer<Foo> Src : register(t0);
[[vk::binding(3, 0)]] StructuredBuffer<uint> Indices : register(t1);
[[vk::binding(4, 0)]] ByteAddressBuffer Raw : register(t2);
[[vk::binding(1, 0)]] globallycoherent RWStructuredBuffer<float4> Results
    : register(u0);
[shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  Foo v = Src[Indices[id.x]];
  Results[id.x] = v.color + Raw.Load(v.index);
}
