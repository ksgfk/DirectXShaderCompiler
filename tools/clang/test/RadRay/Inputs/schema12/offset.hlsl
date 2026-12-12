struct Params {
  float a;
  [[vk::offset(32)]] float b;
};
[[vk::binding(0, 0)]] ConstantBuffer<Params> Input : register(b0);
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> Out : register(u1);
[shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  Out[id.x] = asuint(Input.a + Input.b);
}
