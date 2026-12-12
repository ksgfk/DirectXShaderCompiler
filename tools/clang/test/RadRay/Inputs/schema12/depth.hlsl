[shader("vertex")] float4 VSMain(uint v : SV_VertexID) : SV_Position {
  return float4(v, 0, 0, 1);
}
struct Output {
  float4 col : SV_Target1;
  float d : SV_DepthGreaterEqual;
  uint m : SV_Coverage;
};
[shader("pixel")] Output PSMain(float4 p : SV_Position) {
  Output o;
  o.col = p;
  o.d = p.z + 0.1;
  o.m = 1;
  return o;
}
