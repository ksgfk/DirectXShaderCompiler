[shader("vertex")] float4 VSMain([[vk::location(3)]] float3x3 m : TEXCOORD,
                                 uint i : SV_VertexID)
    : SV_Position {
  return float4(m[i % 3], 1.0);
}
