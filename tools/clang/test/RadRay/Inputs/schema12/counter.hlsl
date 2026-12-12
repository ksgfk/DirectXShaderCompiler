[[vk::binding(3, 2), vk::counter_binding(7)]] AppendStructuredBuffer<float4>
    Results : register(u0);
[shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) { Results.Append(float4(id, 1)); }
