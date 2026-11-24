// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// NUMOS viewer: linear view Z of a flat ground plane and the test scene's boxes (what the cloud pass
// and the aerial perspective clamp against).
#include "viewer_common.h"
#include "numos/util/camera.slangh"

layout(binding = VIEWER_DEPTH_ARGS)
ConstantBuffer<ViewerArgs> viewer;

layout(binding = VIEWER_DEPTH_CAMERA)
ConstantBuffer<Camera> camera;

layout(binding = VIEWER_DEPTH_OUTPUT, r32f)
RWTexture2D<float> linearViewZ;

#include "viewer_scene.slangh"

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
  if (pixel.x >= viewer.outputWidth || pixel.y >= viewer.outputHeight)
  {
    return;
  }

  const vec2 uv = cameraPixelCoordinateToScreenUV(camera, ivec2(pixel));
  const CameraDirections ray = cameraScreenUVToDirection(camera, uv, false);
  const vec3 origin = cameraGetWorldPosition(camera);
  const float upOrigin = viewer.zUp != 0 ? origin.z : origin.y;
  const float upDir = viewer.zUp != 0 ? ray.worldDirection.z : ray.worldDirection.y;

  float t = kSceneNoHit;
  if (upDir < -1e-6f)
  {
    const float tGround = (viewer.groundHeight - upOrigin) / upDir;
    if (tGround > 0.0f)
    {
      t = tGround;
    }
  }
  t = min(t, intersectScene(origin, ray.worldDirection, 0.0f, t).t);
  // Linear view Z is distance along the camera's forward axis.
  const float depth = t < kSceneNoHit ? t * abs(ray.viewDirection.z) : viewer.missLinearViewZ;
  linearViewZ[pixel] = depth;
}
