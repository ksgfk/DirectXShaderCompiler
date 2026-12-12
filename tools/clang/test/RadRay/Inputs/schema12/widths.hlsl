struct S {
  float16_t h;
  int16_t i;
  uint16_t u;
  double v;
  uint64_t w;
  float z[2][3];
};
[[vk::binding(0, 0)]] ConstantBuffer<S> Data : register(b0);
[[vk::binding(1, 0)]] RWStructuredBuffer<float> O : register(u0);
[shader("compute")][numthreads(1, 1, 1)] void main(uint i : SV_GroupIndex) {
  O[i] = float(Data.h) + float(Data.i) + float(Data.u) + float(Data.v) +
         float(Data.w) + Data.z[0][1];
}
