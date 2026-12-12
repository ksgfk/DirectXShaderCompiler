[[vk::binding(0, 0)]] Texture2D<uint> InputTex[] : register(t0);
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> Out : register(u1);
[shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  Out[id.x] = InputTex[NonUniformResourceIndex(id.x)].Load(int3(0, 0, 0));
}
