struct Bits {
  uint a : 4;
  int b : 6;
  uint c : 22;
};
[[vk::binding(0, 0)]] StructuredBuffer<Bits> Data : register(t0);
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> O : register(u0);
[shader("compute")][numthreads(1, 1, 1)] void main(uint i : SV_GroupIndex) {
  O[i] = Data[i].a + Data[i].b + Data[i].c;
}
