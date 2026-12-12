struct B {
  bool value;
  float x;
};
[[vk::binding(0, 0)]] ConstantBuffer<B> Data : register(b0);
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> O : register(u0);
[shader("compute")][numthreads(1, 1, 1)] void main(uint i : SV_GroupIndex) {
  O[i] = Data.value ? asuint(Data.x) : i;
}
