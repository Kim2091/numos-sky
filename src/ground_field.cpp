// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#include "ground_field.h"

#include <algorithm>
#include <cmath>

namespace numos {

uint64_t GroundField::key(int32_t ix, int32_t iz) {
  return (uint64_t(uint32_t(ix)) << 32) | uint64_t(uint32_t(iz));
}

void GroundField::configure(float binSize, float sigma) {
  if (binSize != m_binSize || sigma != m_sigma) {
    reset();
    m_binSize = binSize;
    m_sigma = sigma;
  }
}

void GroundField::reset() {
  m_index.clear();
  m_bins.clear();
  m_reservoirs.clear();
}

void GroundField::addSample(float x, float z, float height) {
  if (!(m_binSize > 0.0f) || !std::isfinite(x) || !std::isfinite(z) || !std::isfinite(height)) {
    return;
  }
  const double fx = std::floor(double(x) / m_binSize);
  const double fz = std::floor(double(z) / m_binSize);
  if (std::fabs(fx) > 2e9 || std::fabs(fz) > 2e9) {
    return;
  }
  const uint64_t k = key(int32_t(fx), int32_t(fz));
  auto it = m_index.find(k);
  if (it == m_index.end()) {
    if (m_bins.size() >= kMaxBins) {
      evictOldest();
    }
    Bin bin;
    bin.x = float((fx + 0.5) * m_binSize);
    bin.z = float((fz + 0.5) * m_binSize);
    Reservoir reservoir;
    reservoir.key = k;
    reservoir.firstBatch = m_batch;
    it = m_index.emplace(k, uint32_t(m_bins.size())).first;
    m_bins.push_back(bin);
    m_reservoirs.push_back(reservoir);
  }
  Bin& bin = m_bins[it->second];
  Reservoir& r = m_reservoirs[it->second];
  // Reservoir sampling (Vitter's algorithm R): every sample ever offered is kept with the same
  // probability, so the quantile is that of the bin's whole history.
  uint32_t slot = r.count;
  if (r.count >= uint32_t(kSamplesPerBin)) {
    m_random = m_random * 1664525u + 1013904223u;
    slot = uint32_t((uint64_t(m_random) * uint64_t(r.count + 1u)) >> 32);
  }
  ++r.count;
  bin.stamp = ++m_clock;
  const uint32_t n = std::min<uint32_t>(r.count, kSamplesPerBin);
  r.confirmed = r.confirmed || m_batch != r.firstBatch;
  bin.weight = r.confirmed ? std::min(float(r.count) / float(kConfidentSamples), 1.0f) : 0.0f;
  if (slot >= uint32_t(kSamplesPerBin)) {
    return;  // not kept
  }
  r.samples[slot] = height;
  float sorted[kSamplesPerBin];
  std::copy(r.samples, r.samples + n, sorted);
  const uint32_t q = binRank(n);
  std::nth_element(sorted, sorted + q, sorted + n);
  bin.estimate = sorted[q];
}

bool GroundField::evaluate(float x, float z, float& height) const {
  if (m_bins.empty() || !(m_binSize > 0.0f) || !(m_sigma > 0.0f)) {
    return false;
  }
  const float reach2 = (kKernelSigmas * m_sigma) * (kKernelSigmas * m_sigma);
  const float inv2Sigma2 = 1.0f / (2.0f * m_sigma * m_sigma);
  m_scratch.clear();
  double total = 0.0;
  for (size_t i = 0; i < m_bins.size(); ++i) {
    const Bin& bin = m_bins[i];
    const float dx = bin.x - x, dz = bin.z - z;
    const float d2 = dx * dx + dz * dz;
    if (d2 > reach2) {
      continue;
    }
    const float w = bin.weight * std::exp(-d2 * inv2Sigma2);
    if (!(w > 0.0f)) {
      continue;  // not confirmed yet
    }
    m_scratch.emplace_back(bin.estimate, w);
    total += w;
  }
  if (m_scratch.empty() || !(total > 0.0)) {
    return false;
  }
  // The weighted quantile: the bins in order of height, the level where their cumulative weight passes
  // the quantile's share, interpolated across the bin it passes in, so it moves continuously as the
  // weights shift. Found by halving (nth_element) rather than by sorting everything: the crossing ends
  // up in a short sorted run.
  const double target = double(kFieldQuantile) * total;
  size_t lo = 0, hi = m_scratch.size();
  double below = 0.0;  // weight of everything under the run
  while (hi - lo > 64) {
    const size_t mid = lo + (hi - lo) / 2;
    std::nth_element(m_scratch.begin() + lo, m_scratch.begin() + mid, m_scratch.begin() + hi);
    double left = 0.0;
    for (size_t i = lo; i < mid; ++i) {
      left += double(m_scratch[i].second);
    }
    if (below + left >= target) {
      hi = mid;
    } else {
      below += left;
      lo = mid;
    }
  }
  std::sort(m_scratch.begin() + lo, m_scratch.begin() + hi);
  // The run's neighbour below: the highest of what was set aside under it.
  bool hasPrevious = lo > 0;
  float previous = 0.0f;
  for (size_t i = 0; i < lo; ++i) {
    previous = i == 0 ? m_scratch[i].first : std::max(previous, m_scratch[i].first);
  }
  for (size_t i = lo; i < hi; ++i) {
    const double w = double(m_scratch[i].second);
    if (below + w >= target) {
      const double t = hasPrevious ? (target - below) / w : 1.0;
      height = float(double(previous) + (double(m_scratch[i].first) - double(previous)) * std::min(std::max(t, 0.0), 1.0));
      return true;
    }
    below += w;
    previous = m_scratch[i].first;
    hasPrevious = true;
  }
  height = m_scratch[hi - 1].first;  // rounding
  return true;
}

void GroundField::evictOldest() {
  // Forget the least recently measured quarter at once, so a full field does not scan per sample.
  std::vector<uint32_t> stamps;
  stamps.reserve(m_bins.size());
  for (const Bin& bin : m_bins) {
    stamps.push_back(m_clock - bin.stamp);  // age; wraps correctly
  }
  const size_t keep = stamps.size() - std::max<size_t>(stamps.size() / 4, 1);
  std::nth_element(stamps.begin(), stamps.begin() + keep, stamps.end());
  const uint32_t cutoff = stamps[keep];  // this age and older go
  size_t out = 0;
  m_index.clear();
  for (size_t i = 0; i < m_bins.size(); ++i) {
    if (m_clock - m_bins[i].stamp >= cutoff) {
      continue;
    }
    m_bins[out] = m_bins[i];
    m_reservoirs[out] = m_reservoirs[i];
    m_index.emplace(m_reservoirs[out].key, uint32_t(out));
    ++out;
  }
  m_bins.resize(out);
  m_reservoirs.resize(out);
}

} // namespace numos
