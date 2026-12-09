// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// The automatic ground datum's field (docs/DESIGN.md "Ground level"): where the ground is, at the
// scale the fog and the cloud deck should follow it.
//
// Ground points (probe hits the camera sees in the host's TLAS, and points a host pushes) land in
// world-anchored square bins. A bin never forgets: it keeps a uniform random subset
// (a reservoir) of every point it was ever given and takes a LOW quantile of them, so it measures the
// ground rather than the roofs, canopies and rocks standing on it, and a view that only shows the
// roofs cannot undo what an earlier view of the street measured. The field at a point is a LOW
// quantile again, of the bins around it under a Gaussian weight: the level of the low ground of the
// region. A hill, a roofscape or a ridge the camera climbs is above it and does not lift it; each
// bin has one vote whatever its number of samples, so the ground beside the camera, which is probed
// far more densely than the valley beyond, does not outvote it.
//
// Both quantiles are low but not the lowest: a quarter of a bin's samples, and a quarter of a region's
// bins, may lie far too low without moving the level (a probe that fell through a hole in the host's
// TLAS). A bin has no vote until samples from two different batches (frames) agree it exists, so one
// bad frame, the first after a load say, cannot speak at all.
//
// Stability: the field depends on where the camera is, not on where it looks or how high it stands,
// except while the measurement of the region is still filling in. The renderer bounds how fast that
// can move the level in force (updateGroundLevel). A different world (a teleport, a load) is reset().
//
// Units: the host's world units, in the atmosphere's Y-up frame (toYUp of a world position): x and z
// span the ground plane, heights run along the physical up axis. World-anchored: positions are
// world positions (render + world origin), so bins stay put when the render origin moves.

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace numos {

class GroundField {
public:
  static constexpr int    kSamplesPerBin = 16;        // a bin's reservoir
  static constexpr float  kBinQuantile = 0.25f;       // of a bin's samples: past roofs and canopies (binRank)
  static constexpr float  kFieldQuantile = 0.25f;     // of the bins around a point: the region's low ground
  static constexpr int    kConfidentSamples = 4;      // a bin's vote reaches full weight at this many samples
  static constexpr float  kKernelSigmas = 3.0f;       // the Gaussian is cut at this many sigmas
  static constexpr size_t kMaxBins = 16384;           // the least recently measured are forgotten past this

  // `binSize` and `sigma` in world units. A change discards the field (bins live on the grid).
  void configure(float binSize, float sigma);
  void reset();

  // Samples come in batches: one frame's host points, one readback of probe hits.
  void beginBatch() { ++m_batch; }
  void addSample(float x, float z, float height);
  // Which of n sorted samples (0 the lowest) a bin takes: the first above the lowest quarter.
  static uint32_t binRank(uint32_t n) { return n <= 1u ? 0u : (n + 3u) / 4u; }
  // The level of the region's low ground at (x, z); false while no bin is within reach.
  bool evaluate(float x, float z, float& height) const;

  size_t binCount() const { return m_bins.size(); }
  float binSize() const { return m_binSize; }
  float sigma() const { return m_sigma; }

private:
  // Hot data, scanned by evaluate().
  struct Bin {
    float    x = 0.0f, z = 0.0f;   // centre
    float    estimate = 0.0f;      // kBinQuantile of the reservoir
    float    weight = 0.0f;        // its vote (0..1); none until a second batch reaches it
    uint32_t stamp = 0;            // m_clock at its last sample
  };
  struct Reservoir {
    float    samples[kSamplesPerBin] = {};
    uint32_t count = 0;            // samples ever offered
    uint32_t firstBatch = 0;       // the batch of its first sample
    bool     confirmed = false;    // a later batch reached it too
    uint64_t key = 0;
  };
  static uint64_t key(int32_t ix, int32_t iz);
  void evictOldest();

  std::unordered_map<uint64_t, uint32_t> m_index;
  std::vector<Bin>       m_bins;
  std::vector<Reservoir> m_reservoirs;
  mutable std::vector<std::pair<float, float>> m_scratch;  // (estimate, weight) of the bins in reach
  float    m_binSize = 0.0f;
  float    m_sigma = 0.0f;
  uint32_t m_clock = 0;
  uint32_t m_batch = 0;
  uint32_t m_random = 0x9E3779B9u;
};

} // namespace numos
