// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Which sky bakes may take turns over several frames (Renderer::computeLuts). A bake that redoes one part in n per
// frame holds parts up to n - 1 frames old. That does not show while the inputs drift: a sun on its way, a weather
// that takes its time. It does show when they jump, so the inputs are compared from frame to frame here.
#pragma once

#include "numos/lib/atmosphere_args.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace numos {

// How a drifting input is measured. One step is about the smallest change the sky shows.
enum class BakeInputKind : uint8_t {
  Direction,  // a unit vector: 0.1 degrees, the turn after which the sky is recalculated by default
  Relative,   // sizes, densities, colors and light: 1 % of the larger value
  Share,      // 0 to 1: 0.01
  Switch,     // on or off: any change is a jump
};

struct BakeInput {
  BakeInputKind kind;
  uint8_t  count;   // floats
  uint16_t offset;  // in AtmosphereArgs, or in MoonParams
};

// What a game and its weather move while it plays. Every other input counts as a setting: a change to it is baked
// whole at once (sameSettings in renderer.cpp).
#define NUMOS_BAKE_INPUT(kind, field, count) { BakeInputKind::kind, count, uint16_t(offsetof(AtmosphereArgs, field)) }
inline constexpr BakeInput kBakeInputs[] = {
  NUMOS_BAKE_INPUT(Direction, sunDirection, 3),
  NUMOS_BAKE_INPUT(Relative, sunIlluminance, 3),
  NUMOS_BAKE_INPUT(Relative, rayleighScattering, 3),
  NUMOS_BAKE_INPUT(Relative, mieScattering, 3),
  NUMOS_BAKE_INPUT(Relative, mieAbsorption, 3),
  NUMOS_BAKE_INPUT(Relative, ozoneAbsorption, 3),
  NUMOS_BAKE_INPUT(Relative, nightSkyIlluminance, 3),
  NUMOS_BAKE_INPUT(Relative, airglowEmission, 3),
  NUMOS_BAKE_INPUT(Relative, nightGlowInScatter, 3),
  NUMOS_BAKE_INPUT(Switch, cloudEnabled, 1),
  NUMOS_BAKE_INPUT(Share, cloudCoverageMean, 1),
  NUMOS_BAKE_INPUT(Share, cloudCoverageSpread, 1),
  NUMOS_BAKE_INPUT(Relative, cloudCoverageNoiseScale, 1),
  NUMOS_BAKE_INPUT(Share, cloudTypeMean, 1),
  NUMOS_BAKE_INPUT(Share, cloudTypeSpread, 1),
  NUMOS_BAKE_INPUT(Relative, cloudDensity, 1),
  NUMOS_BAKE_INPUT(Relative, cloudColor, 3),
  NUMOS_BAKE_INPUT(Relative, cloudAltitude, 1),
  NUMOS_BAKE_INPUT(Relative, cloudThickness, 1),
  NUMOS_BAKE_INPUT(Share, nubis3ErosionStrength, 1),
  NUMOS_BAKE_INPUT(Relative, cloudBodyBillowSizeKm, 1),
  NUMOS_BAKE_INPUT(Share, cloudBodyBillowGain, 1),
  NUMOS_BAKE_INPUT(Relative, cloudCurlStrengthKm, 1),
  NUMOS_BAKE_INPUT(Share, cloudDiffuseSunStrength, 1),
  NUMOS_BAKE_INPUT(Switch, cloudLayer2Enable, 1),
  NUMOS_BAKE_INPUT(Share, cloudLayer2CoverageMean, 1),
  NUMOS_BAKE_INPUT(Share, cloudLayer2TypeMean, 1),
  NUMOS_BAKE_INPUT(Relative, cloudLayer2Altitude, 1),
  NUMOS_BAKE_INPUT(Relative, cloudLayer2Thickness, 1),
  NUMOS_BAKE_INPUT(Relative, cloudLayer2DensityScale, 1),
  NUMOS_BAKE_INPUT(Switch, cloudCirrusEnable, 1),
  NUMOS_BAKE_INPUT(Share, cloudCirrusCoverageMean, 1),
  NUMOS_BAKE_INPUT(Relative, cloudCirrusAltitude, 1),
  NUMOS_BAKE_INPUT(Relative, cloudCirrusOpticalDepth, 1),
  NUMOS_BAKE_INPUT(Switch, cloudAltocumulusEnable, 1),
  NUMOS_BAKE_INPUT(Share, cloudAltocumulusCoverageMean, 1),
  NUMOS_BAKE_INPUT(Relative, cloudAltocumulusAltitude, 1),
  NUMOS_BAKE_INPUT(Relative, cloudAltocumulusOpticalDepth, 1),
};
#undef NUMOS_BAKE_INPUT

// A moon's own, compared only while the moon is on.
inline constexpr BakeInput kBakeMoonInputs[] = {
  { BakeInputKind::Direction, 3, uint16_t(offsetof(MoonParams, direction)) },
  { BakeInputKind::Relative, 3, uint16_t(offsetof(MoonParams, illuminance)) },
};

// From this many steps in one frame on, an input has jumped: a weather command, fast travel, a loaded save. The
// fastest change a player watches, a weather easing in over about half a second, stays below it.
inline constexpr float kBakeJumpSteps = 5.0f;

namespace detail {
  inline float bakeInputSteps(const BakeInput& input, const void* before, const void* now) {
    float a[3] = {}, b[3] = {};
    std::memcpy(a, static_cast<const char*>(before) + input.offset, input.count * sizeof(float));
    std::memcpy(b, static_cast<const char*>(now) + input.offset, input.count * sizeof(float));
    if (std::memcmp(a, b, sizeof(a)) == 0) {
      return 0.0f;
    }
    if (input.kind == BakeInputKind::Switch) {
      return kBakeJumpSteps;
    }
    float change = 0.0f, size = 0.0f, chord = 0.0f;
    for (int i = 0; i < 3; ++i) {
      if (!std::isfinite(a[i]) || !std::isfinite(b[i])) {
        return kBakeJumpSteps;
      }
      change = std::max(change, std::fabs(b[i] - a[i]));
      size = std::max(size, std::max(std::fabs(a[i]), std::fabs(b[i])));
      chord += (b[i] - a[i]) * (b[i] - a[i]);
    }
    return input.kind == BakeInputKind::Direction ? std::sqrt(chord) / 1.745329e-3f
         : input.kind == BakeInputKind::Relative ? change / std::max(0.01f * size, 1e-30f)
         : change / 0.01f;
  }
}

// The largest change of any drifting input between two frames, in steps.
inline float bakeDriftSteps(const AtmosphereArgs& before, const AtmosphereArgs& now) {
  float steps = 0.0f;
  for (const BakeInput& input : kBakeInputs) {
    steps = std::max(steps, detail::bakeInputSteps(input, &before, &now));
  }
  for (uint32_t i = 0; i < MAX_MOONS; ++i) {
    if (before.moons[i].enabled > 0.0f && now.moons[i].enabled > 0.0f) {
      for (const BakeInput& input : kBakeMoonInputs) {
        steps = std::max(steps, detail::bakeInputSteps(input, &before.moons[i], &now.moons[i]));
      }
    }
  }
  return steps;
}

// Gives `now` the drifting inputs of `before`: what still differs is a setting.
inline void holdBakeDrift(const AtmosphereArgs& before, AtmosphereArgs& now) {
  const auto hold = [](const BakeInput& input, const void* from, void* to) {
    std::memcpy(static_cast<char*>(to) + input.offset, static_cast<const char*>(from) + input.offset,
                input.count * sizeof(float));
  };
  for (const BakeInput& input : kBakeInputs) {
    hold(input, &before, &now);
  }
  for (uint32_t i = 0; i < MAX_MOONS; ++i) {
    for (const BakeInput& input : kBakeMoonInputs) {
      hold(input, &before.moons[i], &now.moons[i]);
    }
  }
}

// How a bake that can take turns runs this frame.
enum class BakeTurn : uint8_t {
  Part,   // its next part only
  Whole,  // every part, blended with what it holds if the bake blends
  Fresh,  // every part, and nothing of what it held
};

// `lagFrames`: how far a part can trail its inputs, turns x the frames a blend takes. `lagSteps`: how much of a change
// may be missing in it.
inline BakeTurn bakeTurn(float driftSteps, bool settingsChanged, float lagFrames, float lagSteps) {
  if (!(driftSteps < kBakeJumpSteps)) {
    return BakeTurn::Fresh;
  }
  return settingsChanged || driftSteps * lagFrames > lagSteps ? BakeTurn::Whole : BakeTurn::Part;
}

}  // namespace numos
