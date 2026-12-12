[[vk::binding(0, 0)]] Texture2DArray<float4> Color[3] : register(t0);
[[vk::binding(1, 0)]] RWTexture2D<float4> Output : register(u0);
[shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  Output[id.xy] = Color[id.x % 3].Load(int4(id, 0));
}
