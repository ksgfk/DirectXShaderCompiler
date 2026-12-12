struct VOut {
  float4 pos : SV_Position;
  [[vk::location(3)]] nointerpolation uint x : TEXCOORD2;
};
[shader("vertex")] VOut VSMain([[vk::location(4)]] float3 pos : POSITION,
                               [[vk::location(2)]] uint x : BLENDINDICES0) {
  VOut o;
  o.pos = float4(pos, 1);
  o.x = x;
  return o;
}

[shader("pixel")][earlydepthstencil] float4 PSMain(VOut i)
    : SV_Target2 {
  return float4(i.x, 0, 0, 1);
}
