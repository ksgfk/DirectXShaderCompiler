[[vk::binding(1, 0)]] RWStructuredBuffer<uint> Out : register(u1);
[WaveSize(32)][shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) { Out[id.x] = WaveGetLaneCount(); }
