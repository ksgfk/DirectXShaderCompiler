struct PSOut {
  [[vk::location(0), vk::index(0)]] float4 a : SV_Target0;
  [[vk::location(0), vk::index(1)]] float4 b : SV_Target1;
};
[shader("vertex")] float4 VSMain(uint v : SV_VertexID) : SV_Position {
  return float4(v, 0, 0, 1);
}
[shader("pixel")] PSOut PSMain(float4 p : SV_Position) {
  PSOut o;
  o.a = p;
  o.b = 1 - p;
  return o;
}
