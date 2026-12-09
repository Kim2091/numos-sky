// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// The synthetic host of ground_world.h as an IGpu: it runs the ground probe pass
// (ground_probe.comp.slang, ported) on the CPU against the frame's culled scene and hands the hits back
// two frames later, as a real readback does. simulate() plays a camera script through a Renderer on it.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "numos/gpu.h"
#include "numos/lib/ground_probe.h"
#include "numos/renderer.h"
#include "numos/shaders.h"

#include "ground_world.h"

namespace groundworld {

// Runs the ground probe pass on the CPU against the scene; readbacks arrive `latency` frames later.
class WorldGpu final : public numos::IGpu {
public:
  Scene    scene;
  double   unitsPerMeter = 1.0;
  bool     zUp = false;   // the host's up axis is Z: its (x, y, z) is the world's (x, z, y)
  uint32_t frame = 0;
  uint32_t latency = 2;
  // Counters over the run.
  uint64_t probes = 0, hits = 0, accepted = 0, acceptedSeaBed = 0;
  // Accepted on the lake's bed although the probes may land on water, and on the water plane where
  // it runs under the land.
  uint64_t acceptedLakeBed = 0, acceptedWaterUnderLand = 0;

  numos::GpuHandle createTexture(const numos::TextureDesc&) override { return m_next++; }
  numos::GpuHandle createBuffer(const numos::BufferDesc&) override { return m_next++; }
  numos::GpuHandle createSampler(const numos::SamplerDesc&) override { return m_next++; }
  void destroy(numos::GpuHandle) override {}
  numos::IGpu::ConstantsRegion uploadConstants(const void*, size_t size) override { return { 1, 0, size }; }
  void updateBuffer(numos::GpuHandle, size_t, size_t, const void*) override {}
  void copyTexture(numos::GpuHandle, numos::GpuHandle) override {}
  void clearTexture(numos::GpuHandle, const float*) override {}
  void uploadTexture(numos::GpuHandle, uint32_t, const void*, size_t) override {}
  void barrier() override {}

  void dispatch(const numos::DispatchDesc& d) override {
    if (d.pass != uint32_t(numos::PassId::ground_probe)) {
      return;
    }
    numos::GroundProbeArgs a {};
    std::memcpy(&a, d.pushConstants, std::min<size_t>(d.pushConstantSize, sizeof(a)));
    m_batch.assign(size_t(GROUND_PROBE_COUNT) * 4u, 0.0f);
    m_batchValid = true;
    const double u = unitsPerMeter;
    auto fromHost = [&](const numos::vec3& v) { return zUp ? V3 { v.x, v.z, v.y } : V3 { v.x, v.y, v.z }; };
    const V3 camera = fromHost(a.originWorld) * (1.0 / u);
    const V3 forward = fromHost(a.forwardWorld), right = fromHost(a.rightWorld), up = fromHost(a.upWorld);
    if ((a.isZUp != 0u) != zUp || a.flipUpAxis != 0u) {
      return;  // not what this host is: every probe a miss
    }
    for (uint32_t i = 0; i < a.probeCount && i < GROUND_PROBE_COUNT; ++i) {
      // ground_probe.comp.slang, in metres (Y up, no flip).
      const uint32_t n = a.sequenceBase + i;
      const float ux = float((n * 3242174889u) >> 8u) * (1.0f / 16777216.0f);
      const float uy = float((n * 2447445413u) >> 8u) * (1.0f / 16777216.0f);
      const double r = double(a.radiusWorld) / u * ux;
      const double phi = double(a.azimuthCentre) + (2.0 * double(uy) - 1.0) * double(a.azimuthHalfSpan);
      const double x = camera.x + r * std::cos(phi), z = camera.z + r * std::sin(phi);
      const double startY = camera.y + double(a.startAboveWorld) / u;
      ++probes;
      float* out = &m_batch[size_t(i) * 4u];
      double height = 0.0;
      const int upIndex = zUp ? 2 : 1, acrossIndex = zUp ? 1 : 2;
      out[0] = float(x * u);
      out[acrossIndex] = float(z * u);
      if (!scene.probeDown(x, z, height, a.groundMask) || height > startY || height < startY - double(a.lengthWorld) / u) {
        out[upIndex] = float(startY * u);
        out[3] = 0.0f;
        continue;
      }
      ++hits;
      out[upIndex] = float(height * u);
      const V3 point { x, height, z };
      float w = 1.0f;
      if (a.validate != 0u) {
        const V3 to = point - camera;
        const double distance = length(to);
        const V3 direction = to * (1.0 / std::max(distance, 1e-9));
        const double ahead = dot(direction, forward);
        bool seen = ahead > 0.0 && std::fabs(dot(direction, right)) <= double(a.tanHalfX) * ahead
                 && std::fabs(dot(direction, up)) <= double(a.tanHalfY) * ahead;
        if (seen) {
          seen = !scene.blocked(camera, point, 1.0 - double(a.visibilitySlack));
        }
        w = seen ? 1.0f : 0.25f;
      }
      if (w > 0.5f) {
        ++accepted;
        acceptedSeaBed += height == World::kSeaBed;
        if ((a.groundMask & kWaterMask) != 0u && World::waterPlaneAt(x, z)) {
          acceptedLakeBed += height < World::kLakeLevel - 0.01 && height > World::kSeaBed;
          acceptedWaterUnderLand += height == World::kLakeLevel && scene.land(x, z) > World::kLakeLevel + 0.01;
        }
      }
      out[3] = w;
    }
  }
  void copyBuffer(numos::GpuHandle dst, size_t, numos::GpuHandle, size_t, size_t size) override {
    if (m_batchValid && size == m_batch.size() * sizeof(float)) {
      m_copies[dst] = Copy { frame, m_batch };
      m_batchValid = false;
    }
  }
  bool readBuffer(numos::GpuHandle handle, void* dst, size_t size) override {
    const auto it = m_copies.find(handle);
    if (it == m_copies.end() || frame < it->second.frame + latency) {
      return false;
    }
    std::memcpy(dst, it->second.hits.data(), std::min(size, it->second.hits.size() * sizeof(float)));
    return true;
  }

private:
  struct Copy { uint32_t frame; std::vector<float> hits; };
  std::unordered_map<numos::GpuHandle, Copy> m_copies;
  std::vector<float> m_batch;
  bool m_batchValid = false;
  numos::GpuHandle m_next = 2;
};

struct Trace {
  std::vector<double> time, datum, cameraY;  // true metres
  std::vector<uint8_t> measured;
  uint64_t probes = 0, hits = 0, accepted = 0, acceptedSeaBed = 0, acceptedLakeBed = 0, acceptedWaterUnderLand = 0;
  double cpuSecondsPerFrame = 0.0;           // beginFrame's share is in there with everything else
};

// Runs `path` (time in seconds -> pose) through a Renderer for `seconds` at 60 frames a second.
// `zUp`: the host's up axis is Z (the same world, its y and z swapped at the boundary).
template <typename Path>
Trace simulate(const HostModel& model, double unitsPerMeter, numos::Settings settings, double seconds, Path&& path,
               bool zUp = false, uint32_t groundSurfaceMask = 0u) {
  using namespace numos;
  settings.unitsPerMeter = float(unitsPerMeter);
  Renderer renderer;
  renderer.setSettings(settings);
  WorldGpu gpu;
  gpu.scene.model = model;
  gpu.unitsPerMeter = unitsPerMeter;
  gpu.zUp = zUp;
  Trace trace;
  const double dt = 1.0 / 60.0;
  // 70 degrees high at 16:9, as the viewer and most hosts.
  const double aspect = 16.0 / 9.0, tanHalfX = 0.7002075382 * aspect;
  const uint32_t frames = uint32_t(seconds / dt);
  uint32_t lastCut = 1;
  for (uint32_t frame = 1; frame <= frames; ++frame) {
    const double t = (frame - 1) * dt;
    const Pose pose = path(t);
    const V3 worldF { std::sin(pose.yaw) * std::cos(pose.pitch), std::sin(pose.pitch), std::cos(pose.yaw) * std::cos(pose.pitch) };
    const V3 worldR { std::cos(pose.yaw), 0.0, -std::sin(pose.yaw) };
    const V3 worldU { worldF.y * worldR.z - worldF.z * worldR.y, worldF.z * worldR.x - worldF.x * worldR.z, worldF.x * worldR.y - worldF.y * worldR.x };
    auto toHost = [&](const V3& v) { return zUp ? V3 { v.x, v.z, v.y } : v; };
    const V3 f = toHost(worldF), r = toHost(worldR), u = toHost(worldU);
    const V3 c = toHost(pose.position) * unitsPerMeter;
    const float view[16] = { float(r.x), float(u.x), float(f.x), 0,  float(r.y), float(u.y), float(f.y), 0,
                             float(r.z), float(u.z), float(f.z), 0,  float(-dot(r, c)), float(-dot(u, c)), float(-dot(f, c)), 1 };
    const float proj[16] = { float(1.0 / tanHalfX), 0, 0, 0,  0, float(aspect / tanHalfX), 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    View v;
    v.position = pose.position;
    v.right = worldR;
    v.up = worldU;
    v.forward = worldF;
    v.tanHalfX = tanHalfX;
    v.tanHalfY = tanHalfX / aspect;
    gpu.scene.centre = pose.position;
    gpu.scene.setView(v);
    gpu.frame = frame;
    const bool cut = pose.cut || frame == 1;
    lastCut = cut ? frame : lastCut;
    FrameInputs in;
    in.frameIndex = frame;
    in.deltaSeconds = float(dt);
    in.cameraCut = cut;
    in.worldChanged = pose.worldChanged;
    in.interior = pose.interior;
    in.lastCameraCutFrame = lastCut;
    in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 36, 0.1f, false);
    in.cameraPosition = Vector3(float(c.x), float(c.y), float(c.z));
    in.cameraPositionGame = in.cameraPosition;
    in.cameraForward = Vector3(float(f.x), float(f.y), float(f.z));
    std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
    std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
    in.renderWidth = 64;
    in.renderHeight = 36;
    in.zUp = zUp;
    in.opaqueTlas = pose.tlas ? 999 : 0;
    in.groundSurfaceMask = groundSurfaceMask;
    renderer.beginFrame(gpu, in);
    renderer.dispatchPostDepth(gpu, 0, 1e9f);
    const FrameOutputs& o = renderer.outputs();
    trace.time.push_back(t);
    trace.datum.push_back(double(o.groundLevelWorldUnits) / unitsPerMeter);
    trace.cameraY.push_back(pose.position.y);
    trace.measured.push_back(o.groundLevelMeasured ? 1 : 0);
  }
  trace.probes = gpu.probes;
  trace.hits = gpu.hits;
  trace.accepted = gpu.accepted;
  trace.acceptedSeaBed = gpu.acceptedSeaBed;
  trace.acceptedLakeBed = gpu.acceptedLakeBed;
  trace.acceptedWaterUnderLand = gpu.acceptedWaterUnderLand;
  return trace;
}

// The datum at time t (the frame at or after it).
inline double datumAt(const Trace& trace, double t) {
  for (size_t i = 0; i < trace.time.size(); ++i) {
    if (trace.time[i] >= t) {
      return trace.datum[i];
    }
  }
  return trace.datum.back();
}

// Lowest and highest measured datum in [t0, t1), and its fastest change over any second in it.
struct Span {
  double lo = 1e30, hi = -1e30, first = 0.0, last = 0.0, fastest = 0.0;
  bool   allMeasured = true;
  double range() const { return hi - lo; }
};
inline Span span(const Trace& trace, double t0, double t1) {
  Span s;
  bool any = false;
  for (size_t i = 0; i < trace.time.size(); ++i) {
    if (trace.time[i] < t0 || trace.time[i] >= t1) {
      continue;
    }
    if (!trace.measured[i]) {
      s.allMeasured = false;
      continue;
    }
    if (!any) {
      s.first = trace.datum[i];
      any = true;
    }
    s.last = trace.datum[i];
    s.lo = std::min(s.lo, trace.datum[i]);
    s.hi = std::max(s.hi, trace.datum[i]);
    if (i >= 60 && trace.time[i - 60] >= t0 && trace.measured[i - 60]) {
      s.fastest = std::max(s.fastest, std::fabs(trace.datum[i] - trace.datum[i - 60]));
    }
  }
  return s;
}

} // namespace groundworld
