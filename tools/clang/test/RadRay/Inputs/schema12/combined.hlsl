[[vk::combinedImageSampler]] [[vk::binding(0, 1)]] SamplerState Sam
    : register(s0);
[[vk::combinedImageSampler]] [[vk::binding(0, 1)]] Texture2D<float4> Tex
    : register(t0);
[shader("vertex")] float4 VSMain(uint v : SV_VertexID) : SV_Position {
  return float4(v, 0, 0, 1);
}
[shader("pixel")] float4 PSMain(float4 p : SV_Position) : SV_Target {
  return Tex.Sample(Sam, p.xy);
}
