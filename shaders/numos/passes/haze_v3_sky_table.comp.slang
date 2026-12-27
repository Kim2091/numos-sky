// SPDX-License-Identifier: Apache-2.0

// Haze v3, sky table: the colour of the fog between the camera and the sky, per direction (lib/haze_v3.slangh,
// "Haze sky table"). Baked once per frame, so that the many secondary rays that reach the sky read it instead of
// lighting the fog themselves.

#include "numos/lib/haze_v3_lights.slangh"

layout(binding = 0)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = 1, rgba16f)
RWTexture2D<float4> hazeSkyTableOutput;

layout(binding = 2)
Texture2D<float4> transmittanceLutInput;

layout(binding = 3)
Texture2D<float4> skyViewLutInput;

layout(binding = 4)
Texture2D<float4> cloudSkyLutInput;

layout(binding = 5)
SamplerState lutSampler;

layout(binding = 6)
Texture3D<float2> cloudShadowMap;

layout(binding = 7)
SamplerState cloudSampler;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 threadId : SV_DispatchThreadID) {
  uint width, height;
  hazeSkyTableOutput.GetDimensions(width, height);
  if (threadId.x >= width || threadId.y >= height) {
    return;
  }
  const AtmosphereArgs args = atmosphereArgs;
  const vec3 dirYUp = hazeSkyTableUvToDir((vec2(threadId) + 0.5f) / vec2(float(width), float(height)));
  const vec3 dirWorld = normalize(atmosphereYUpToWorld(dirYUp, args.isZUp != 0u, args.flipUpAxis != 0u));
  vec3 transmittance;
  const vec3 inScatter = hazeSegment(vec3(0.0f), args.cameraPosition, dirYUp, dirWorld, kHazeInfiniteKm, 1u, false, args,
                                     transmittanceLutInput, skyViewLutInput, cloudSkyLutInput, lutSampler,
                                     cloudShadowMap, cloudSampler, transmittance);
  const float opacity = 1.0f - transmittance.x;
  hazeSkyTableOutput[threadId] = vec4(opacity > 1e-6f ? max(inScatter, vec3(0.0f)) / opacity : vec3(0.0f), 1.0f);
}
