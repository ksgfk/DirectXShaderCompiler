[[vk::binding(0, 0)]] Texture2DMSArray<uint4, 4> Color : register(t0);
[[vk::binding(2, 0)]] Texture2D<float> Shadow : register(t1);
[[vk::binding(3, 0)]] SamplerComparisonState Compare : register(s0);
[[vk::binding(1, 0)]] RWTexture2D<float4> Output : register(u0);
[shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  Output[id.xy] = float4(Color.Load(int3(id), 2)) +
                  Shadow.SampleCmpLevelZero(Compare, id.xy, 0.5);
}
