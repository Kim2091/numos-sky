// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Local fog volumes on the CPU (Renderer::Impl::buildHazeVolumes): the host's FogVolume in the form the
// shaders test points with (lib/haze_v3_volume.h), and the choice of which volumes reach the GPU.
//
// The choice, in order:
//   1. only volumes in view: the bounding sphere against the froxel grid's frustum (behind the camera, past
//      the range's forward depth, or outside a side plane). A volume out of view adds no fog to any froxel,
//      and every volume uploaded costs time in the mask pass;
//   2. of those, the HAZE_MAX_VOLUMES nearest (the distance to the bounding sphere; ties by the host's order);
//   3. uploaded in the host's order, which is the priority order, lowest first. The mask pass keeps the
//      highest-priority volumes of a block when more than HAZE_VOLUME_BLOCK_CAP touch it, and the lit pass
//      adds the kept ones up from the lowest.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "numos/renderer.h"
#include "numos/lib/haze_v3_volume.h"

namespace numos {

  // The froxel grid's view: the camera, its forward axis, the four side planes (inward normals, through the
  // camera) and the range's forward depth, all in render space.
  struct HazeVolumeView {
    Vector3 position;
    Vector3 forward { 0.0f, 0.0f, 1.0f };
    Vector3 planes[4] {};
    float   range = 1.0f;
  };

  struct HazeVolumeSelection {
    uint32_t offered = 0u;  // volumes given (the host's and the test volume), degenerate ones included
    uint32_t inView = 0u;   // of those, in view
    uint32_t used = 0u;     // uploaded: the nearest HAZE_MAX_VOLUMES in view
  };

  // A sphere around the centre that holds the volume. Box: its farthest corner, exactly, for any axes.
  // Ellipsoid: the longest half axis when the axes are at right angles (the usual case), otherwise the
  // matrix's Frobenius norm, which bounds its stretch for any axes.
  inline float hazeVolumeBoundRadius(const FogVolume& v) {
    const auto len = [](const Vector3& a) { return std::sqrt(dot(a, a)); };
    const Vector3& a = v.halfAxisX;
    const Vector3& b = v.halfAxisY;
    const Vector3& c = v.halfAxisZ;
    if (v.shape == FogVolume::Box) {
      return std::max(std::max(len(a + b + c), len(a + b - c)), std::max(len(a - b + c), len(a - b - c)));
    }
    const float la = len(a), lb = len(b), lc = len(c);
    const auto rightAngle = [](const Vector3& p, const Vector3& q, float lp, float lq) {
      return std::abs(dot(p, q)) <= 1e-4f * lp * lq;
    };
    if (rightAngle(a, b, la, lb) && rightAngle(a, c, la, lc) && rightAngle(b, c, lb, lc)) {
      return std::max(la, std::max(lb, lc));
    }
    return std::sqrt(la * la + lb * lb + lc * lc);
  }

  // The shaders' form of a volume. False for a volume with no extent (its axes do not span a volume).
  inline bool packHazeVolume(const FogVolume& v, HazeFogVolume& g) {
    // Columns: the half axes. The shader takes (p - centre) into the unit shape with the inverse.
    const float m[3][3] = { { v.halfAxisX.x, v.halfAxisY.x, v.halfAxisZ.x },
                            { v.halfAxisX.y, v.halfAxisY.y, v.halfAxisZ.y },
                            { v.halfAxisX.z, v.halfAxisY.z, v.halfAxisZ.z } };
    const float det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
                    - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
                    + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    if (!(std::abs(det) > 1e-12f)) {
      return false;
    }
    const float inv = 1.0f / det;
    g = HazeFogVolume {};
    g.center = vec3(v.center.x, v.center.y, v.center.z);
    g.toUnitX = vec3((m[1][1] * m[2][2] - m[1][2] * m[2][1]) * inv, (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * inv,
                     (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * inv);
    g.toUnitY = vec3((m[1][2] * m[2][0] - m[1][0] * m[2][2]) * inv, (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * inv,
                     (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * inv);
    g.toUnitZ = vec3((m[1][0] * m[2][1] - m[1][1] * m[2][0]) * inv, (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * inv,
                     (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * inv);
    g.shape = v.shape == FogVolume::Box ? HAZE_VOLUME_SHAPE_BOX : HAZE_VOLUME_SHAPE_ELLIPSOID;
    g.blend = std::min(v.blend, 2u);
    g.softness = std::clamp(v.softness, 0.0f, 1.0f);
    g.extinction = v.blend == FogVolume::Subtract ? std::clamp(v.subtractShare, 0.0f, 1.0f)
                                                  : 3.912f / (std::max(v.visibilityMeters, 0.01f) * 0.001f);
    g.albedo = vec3(v.albedo.x, v.albedo.y, v.albedo.z);
    g.anisotropy = std::clamp(v.anisotropy, -0.95f, 0.95f);
    // Emission per meter of the volume's fog, as radiance per haze km.
    g.emission = vec3(v.emission.x * 1000.0f, v.emission.y * 1000.0f, v.emission.z * 1000.0f);
    g.ambient = vec3(v.ambient.x, v.ambient.y, v.ambient.z);
    g.boundRadius = hazeVolumeBoundRadius(v);
    return true;
  }

  // Whether a sphere can touch the froxel grid's frustum. Planes rather than a sphere around the frustum,
  // which is long and narrow (the same test the haze's lamps take).
  inline bool hazeVolumeInView(const Vector3& center, float radius, const HazeVolumeView& view) {
    const Vector3 rel = center - view.position;
    const float forward = dot(rel, view.forward);
    if (forward + radius < 0.0f || forward - radius > view.range) {
      return false;
    }
    for (const Vector3& plane : view.planes) {
      if (dot(rel, plane) < -radius) {
        return false;
      }
    }
    return true;
  }

  // The volumes to upload (see the top of this file), in the host's order.
  inline HazeVolumeSelection selectHazeVolumes(const FogVolume* volumes, size_t count, const HazeVolumeView& view,
                                               std::vector<HazeFogVolume>& out) {
    HazeVolumeSelection s;
    s.offered = static_cast<uint32_t>(count);
    out.clear();
    struct Ranked { float distance; uint32_t order; HazeFogVolume gpu; };
    std::vector<Ranked> ranked;
    for (size_t i = 0; i < count; ++i) {
      const FogVolume& v = volumes[i];
      HazeFogVolume g;
      if (!packHazeVolume(v, g) || !hazeVolumeInView(v.center, g.boundRadius, view)) {
        continue;
      }
      const Vector3 d = v.center - view.position;
      ranked.push_back({ std::max(std::sqrt(dot(d, d)) - g.boundRadius, 0.0f), static_cast<uint32_t>(i), g });
    }
    s.inView = static_cast<uint32_t>(ranked.size());
    const size_t keep = std::min(ranked.size(), static_cast<size_t>(HAZE_MAX_VOLUMES));
    std::partial_sort(ranked.begin(), ranked.begin() + keep, ranked.end(), [](const Ranked& a, const Ranked& b) {
      return a.distance != b.distance ? a.distance < b.distance : a.order < b.order;
    });
    std::sort(ranked.begin(), ranked.begin() + keep, [](const Ranked& a, const Ranked& b) { return a.order < b.order; });
    for (size_t i = 0; i < keep; ++i) {
      out.push_back(ranked[i].gpu);
    }
    s.used = static_cast<uint32_t>(keep);
    return s;
  }

}  // namespace numos
