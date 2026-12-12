[[vk::binding(0, 0)]] RaytracingAccelerationStructure Scene : register(t0);
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> Out : register(u1);
[shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  RayDesc r;
  r.Origin = float3(id);
  r.Direction = float3(1, 0, 0);
  r.TMin = 0.1;
  r.TMax = 100;
  RayQuery<RAY_FLAG_NONE> q;
  q.TraceRayInline(Scene, RAY_FLAG_NONE, 255, r);
  while (q.Proceed()) {
  }
  Out[id.x] = q.CommittedStatus();
}
