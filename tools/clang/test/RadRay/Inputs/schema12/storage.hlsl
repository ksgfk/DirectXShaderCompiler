[[vk::binding(0, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> Color
    : register(u0);
[[vk::constant_id(9)]] const uint Num = 4;
[shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) { Color[id.xy] = float4(id, Num); }
