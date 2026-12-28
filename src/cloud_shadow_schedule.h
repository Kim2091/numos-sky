// Which level of the cloud shadow maps is baked next (Renderer::updateCloudShadowMap).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace numos {

// What has happened to one level since its last bake.
struct CloudShadowLevelAge {
  float    turnDegrees = 0.0f;  // the light's turn
  float    driftShare = 0.0f;   // the camera's way over the clouds, 1 = as far as the level's window allows
  float    halfWidthKm = 1.0f;  // of the level's window
  bool     stale = false;       // the clouds changed
  uint32_t bakesSince = 0;      // bakes of any level
};

// How far the light may turn before a level is due. A turn moves the shadows by the same distance in
// every level, so a level with wider texels can wait for a longer turn. The levels never wait for more
// than the longest lag allowed.
inline float cloudShadowTurnLimit(float rebakeDegrees, float maxLagDegrees, float widerThanFinest) {
  return std::max(rebakeDegrees, std::min(rebakeDegrees * widerThanFinest, maxLagDegrees));
}

// The index of the level that is due the longest, or -1. The levels come finest first, and the finer
// one wins a tie. `rebakeDegrees` 0 keeps baking all levels in turn.
inline int nextCloudShadowLevel(const CloudShadowLevelAge* ages, int count, float finestHalfWidthKm,
                                float rebakeDegrees, float maxLagDegrees) {
  int next = -1;
  float longest = 1.0f;
  for (int i = 0; i < count; ++i) {
    const CloudShadowLevelAge& age = ages[i];
    float overdue;
    if (age.stale || rebakeDegrees <= 0.0f) {
      overdue = 1.0f + float(age.bakesSince);
    } else {
      const float limit = cloudShadowTurnLimit(rebakeDegrees, maxLagDegrees, age.halfWidthKm / finestHalfWidthKm);
      overdue = std::max(age.turnDegrees / limit, age.driftShare);
    }
    if (overdue > longest) {
      longest = overdue;
      next = i;
    }
  }
  return next;
}

// How far the cloud layer's base or top may move, in km, before the levels baked for the old layer have
// all been baked again. A blend between two weathers moves both a little on every frame.
constexpr float kCloudShadowSlabLagKm = 0.075f;
// What a level's window is widened by above and below the layer while the layer moves, in km.
constexpr float kCloudShadowSlabMarginKm = 0.1f;
// A level is never read further from the layer it was baked for than this, in km.
constexpr float kCloudShadowSlabReachKm = 0.15f;
// Below this move per frame, in km, the layer counts as still.
constexpr float kCloudShadowSlabStillKm = 1e-5f;

// The rows to bake per frame so that one round of all levels (`roundRows`) takes no longer than
// something that moves by `perFrame` needs to get `maxLag` far. At least `rows`, at most one level.
inline int cloudShadowRowsForLag(int rows, int levelRows, int roundRows, float perFrame, float maxLag) {
  if (maxLag <= 0.0f || perFrame <= 0.0f) {
    return rows;
  }
  // A frame bakes rows of one level only, so what counts is the whole number of frames a level takes.
  const float framesPerLevel = std::floor(float(levelRows) * maxLag / (float(roundRows) * perFrame));
  return std::max(rows, framesPerLevel < 1.0f ? levelRows : int(std::ceil(float(levelRows) / framesPerLevel)));
}

} // namespace numos
