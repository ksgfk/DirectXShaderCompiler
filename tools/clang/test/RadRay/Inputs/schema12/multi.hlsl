[[vk::binding(1, 0)]] RWStructuredBuffer<uint> A : register(u0);
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> B : register(u1);
groupshared uint G[8];
[shader("compute")][numthreads(8, 1, 1)] void First(uint i : SV_GroupIndex) {
  G[i] = i;
  GroupMemoryBarrierWithGroupSync();
  A[i] = G[7 - i];
}

[shader("compute")][numthreads(8, 1, 1)] void Second(uint i : SV_GroupIndex) {
  B[i] = i;
}
