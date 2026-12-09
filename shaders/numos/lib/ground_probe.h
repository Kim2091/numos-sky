// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#ifndef NUMOS_GROUND_PROBE_H
#define NUMOS_GROUND_PROBE_H

#include "numos/util/shader_types.h"

NUMOS_SHARED_BEGIN

// Automatic ground datum (docs/DESIGN.md "Ground level"). The ground probe pass casts a handful of
// rays straight down against the host's TLAS from points scattered over the ground the camera looks
// at and writes where they hit; the CPU reads them back a few frames later (IGpu::readBuffer, never
// blocking) and folds them into a world-anchored field of the region's low ground (src/ground_field.h).

#define GROUND_PROBE_BINDING_ACCELERATION_STRUCTURE 0
#define GROUND_PROBE_BINDING_HITS                   1

// Probes per dispatch (one dispatch per frame), and the pass's group size.
#define GROUND_PROBE_COUNT      64
#define GROUND_PROBE_GROUP_SIZE 64

// Push constants. All lengths in the host's world units, positions in render space.
struct GroundProbeArgs {
  vec3  originWorld;      // the rendered camera
  uint  probeCount;
  float radiusWorld;      // probes are spread over a disc of this radius around the camera ...
  float startAboveWorld;  // ... and start this far above it, along the up axis
  float lengthWorld;      // ray length, straight down
  uint  sequenceBase;     // index of this dispatch's first point in the R2 sequence
  uint  isZUp;            // the engine's up axis is Z
  uint  flipUpAxis;       // the engine's up axis points along -Y (-Z)
  uint  validate;         // keep only hits the camera sees inside its frustum (below)
  float visibilitySlack;  // fraction of the camera-to-hit distance a blocker must lie in front of the hit
  vec3  forwardWorld;     // the camera's forward (render space, normalized)
  float azimuthCentre;    // probes are cast in the sector of the disc around this azimuth (Y-up frame, atan2(z, x)) ...
  vec3  rightWorld;       // the camera's right (render space, normalized; either sign)
  float tanHalfX;         // a hit counts inside |right . d| <= tanHalfX * (forward . d) ...
  vec3  upWorld;          // the camera's up (render space, normalized; either sign)
  float tanHalfY;         // ... and |up . d| <= tanHalfY * (forward . d): the frustum, less a margin
  float azimuthHalfSpan;  // ... of this half-width in radians (pi: the whole disc)
  uint  groundMask;       // instance mask of what a probe may land on (FrameInputs::groundSurfaceMask, resolved)
  float pad0;
  float pad1;
};

NUMOS_SHARED_END

#endif
