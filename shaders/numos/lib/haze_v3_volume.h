// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "numos/util/shader_types.h"

NUMOS_SHARED_BEGIN

// Haze v3 local fog volume: a box, sphere or ellipsoid with soft edges and its own
// medium, built on the CPU from the host's FogVolume list (Renderer::Impl::buildHazeVolumes). Shared
// with C++, 16-byte aligned.
struct HazeFogVolume {
  vec3 center;             // world units
  uint shape;              // HAZE_VOLUME_SHAPE_*
  vec3 toUnitX;            // rows of the matrix that takes (p - center) into the unit shape
  float softness;          // width of the edge's fade, as a share of the half size (0-1)
  vec3 toUnitY;
  uint blend;              // HAZE_VOLUME_BLEND_*
  vec3 toUnitZ;
  float extinction;        // grey extinction per haze km at full weight; for SUBTRACT the share removed (0-1)
  vec3 albedo;
  float anisotropy;
  vec3 emission;           // emitted radiance per haze km at full weight
  float boundRadius;       // world units: a sphere around center that holds the volume
  vec3 ambient;            // isotropic radiance the volume's own scattering scatters
  float padVolume;
};

// The rolling fog's noise repeats every this many lattice cells (a power of two; hazeHash3), and the wind's
// offset wraps by it on the CPU (src/haze_roll.h).
#define HAZE_ROLL_PERIOD_CELLS      256u

#define HAZE_VOLUME_SHAPE_BOX       0u
#define HAZE_VOLUME_SHAPE_ELLIPSOID 1u  // a sphere is an ellipsoid with equal axes

#define HAZE_VOLUME_BLEND_ADD       0u  // adds its medium to the fog
#define HAZE_VOLUME_BLEND_SUBTRACT  1u  // removes a share of the fog (keeps fog out of a room)
#define HAZE_VOLUME_BLEND_REPLACE   2u  // replaces the fog inside it (an interior cell, a smoke room)

#define HAZE_MAX_VOLUMES 64u

NUMOS_SHARED_END
