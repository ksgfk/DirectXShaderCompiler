struct Params {
  float2x3 m;
};
[[vk::binding(0, 0)]] ConstantBuffer<Params> Input : register(b0);
[[vk::binding(1, 0)]] RWStructuredBuffer<float> Out : register(u1);
[shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  Out[id.x] = Input.m[id.x % 2][id.y % 3];
}
