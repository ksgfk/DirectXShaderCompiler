[[vk::binding(1, 0)]] RWStructuredBuffer<uint> Out : register(u1);
[[vk::binding(0, 0)]] StructuredBuffer<float3> Src : register(t0);
groupshared uint G[32];
[shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID, uint i : SV_GroupIndex) {
  G[i] = asuint(Src[id.x].x);
  GroupMemoryBarrierWithGroupSync();
  Out[id.x] = G[31 - i];
}
