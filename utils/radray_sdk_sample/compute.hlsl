[[vk::binding(2, 1)]] RWStructuredBuffer<uint> Output : register(u0, space1);

[shader("compute")]
[numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  Output[id.x] = id.y;
}
