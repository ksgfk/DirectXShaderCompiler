[[vk::binding(2, 0)]] RWTexture2D<float4> Result : register(u0);
[shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  Texture2D<float4> tex = ResourceDescriptorHeap[NonUniformResourceIndex(id.x)];
  SamplerState sampl = SamplerDescriptorHeap[0];
  Result[id.xy] = tex.SampleLevel(sampl, float2(0.1f, 0.2f), 0);
}
