FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP> Feedback : register(u0);
Texture2D<float4> Tex : register(t0);
SamplerState S : register(s0);
[shader("compute")][numthreads(8, 4, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  Feedback.WriteSamplerFeedbackLevel(Tex, S, id.xy, 0.0);
}
