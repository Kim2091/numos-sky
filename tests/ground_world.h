// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// A synthetic host for the automatic ground datum (docs/DESIGN.md "Ground level"): a small world
// with rolling land, a hill, a river trench, a lake, a town of box buildings, an elevated road and far
// mountains, and the "TLAS" a game would hand NUMOS for a frame of it: only what the camera's frustum
// holds, less what other geometry hides (frustum and occlusion culling), with the land beyond the
// loaded area replaced by a slightly sunk LOD and a sea bed far below everything. ground_host.h runs
// the ground probe pass against it on the CPU; the viewer's --world builds it for the GPU.
//
// The occlusion culling is conservative, as a game's must be (or its picture would have holes): an
// object goes only when one building hides all of it or the land hides every point above it. Two
// imperfect hosts stand beside it: one that decides occlusion with the previous frame's camera, so what
// a turn uncovers is missing for a frame, and one that culls by a handful of sample points and so
// leaves holes the camera can see through.
//
// The world is in true metres, Y up; the host's world units are metres x `unitsPerMeter`.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <unordered_map>
#include <vector>

namespace groundworld {

struct V3 {
  double x = 0.0, y = 0.0, z = 0.0;
};
inline V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline V3 operator*(V3 a, double s) { return { a.x * s, a.y * s, a.z * s }; }
inline double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline double length(V3 a) { return std::sqrt(dot(a, a)); }

// What the host's TLAS holds.
struct HostModel {
  bool   frustumCull = true;    // nothing outside the view frustum
  bool   occlusionCull = true;  // nothing hidden behind other geometry
  bool   lagged = false;        // ... decided with the previous frame's camera (what a turn uncovers is a frame late)
  bool   holes = false;         // ... decided by nine sample points an object: partly visible objects go missing
  bool   seaBed = true;         // an always-present surface far below the land (what culled land falls to)
  double lodSinkMeters = 2.0;   // land beyond the loaded area sits this much lower (LOD)
  double loadedMeters = 350.0;  // the loaded area's radius around the camera
  double drawMeters = 4500.0;   // nothing exists beyond this distance from the world's centre
  double occlusionMeters = 1000.0; // objects further from the camera are not occlusion culled (a game's far LOD)
  bool   water = true;          // the lake's surface is in the TLAS, under kWaterMask and not the opaque bit
};

// Instance mask bits of the host's TLAS (Remix's: opaque 0x08, translucent 0x01).
constexpr uint32_t kOpaqueMask = 0x08u;
constexpr uint32_t kWaterMask = 0x01u;

class World {
public:
  static constexpr double kTownLevel = 6.0;
  static constexpr double kTownHalf = 240.0;
  static constexpr double kLot = 40.0;
  static constexpr double kLotHalf = 13.0;     // building footprint half-size; streets are 14 m wide
  static constexpr double kDeckZ = -320.0, kDeckHalfWidth = 8.0, kDeckHalfLength = 800.0;
  static constexpr double kDeckTop = 20.0, kDeckThickness = 1.5;
  static constexpr double kSeaBed = -160.0;
  static constexpr double kHillX = 700.0, kHillZ = 100.0, kHillHeight = 90.0, kHillSigma = 140.0;
  static constexpr double kTile = 100.0;
  // A lake: a basin in the land, and a flat water surface as a game has it, a plane of tiles at the
  // water's level over a square that also runs on under the land around the lake.
  static constexpr double kLakeX = -2500.0, kLakeZ = -2500.0, kLakeRadius = 350.0, kLakeDepth = 30.0;
  static constexpr double kLakeLevel = 6.0, kLakeWaterHalf = 800.0;

  static double hash(int a, int b) {
    uint32_t h = uint32_t(a) * 0x9E3779B1u ^ (uint32_t(b) * 0x85EBCA77u + 0x165667B1u);
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
    return double(h & 0xFFFFFFu) / double(0x1000000);
  }
  static double smooth(double a, double b, double x) {
    const double t = std::min(std::max((x - a) / (b - a), 0.0), 1.0);
    return t * t * (3.0 - 2.0 * t);
  }
  // The land, full detail.
  static double terrain(double x, double z) {
    const double rolling = 22.0 * std::sin(x / 900.0 + 0.3) * std::cos(z / 700.0 - 0.2)
                         + 7.0 * std::sin(x / 230.0 + 1.0) * std::sin(z / 310.0 + 2.0);
    const double dx = x - kHillX, dz = z - kHillZ;
    const double hill = kHillHeight * std::exp(-(dx * dx + dz * dz) / (2.0 * kHillSigma * kHillSigma));
    const double river = -12.0 * std::exp(-std::pow((x + 520.0) / 45.0, 4.0));
    const double mountains = 350.0 * smooth(2600.0, 4200.0, x) * (0.6 + 0.4 * std::sin(z / 800.0));
    const double lx = x - kLakeX, lz = z - kLakeZ, l2 = (lx * lx + lz * lz) / (kLakeRadius * kLakeRadius);
    const double lake = l2 < 9.0 ? -kLakeDepth * std::exp(-l2 * l2) : 0.0;
    const double town = 1.0 - smooth(kTownHalf + 10.0, kTownHalf + 90.0, std::max(std::fabs(x), std::fabs(z)));
    return (rolling + river + mountains + lake) * (1.0 - town) + kTownLevel * town + hill;
  }
  // Whether the water plane covers (x, z) (over the lake and under the land around it).
  static bool waterPlaneAt(double x, double z) {
    return std::fabs(x - kLakeX) <= kLakeWaterHalf && std::fabs(z - kLakeZ) <= kLakeWaterHalf;
  }
  // What a swimmer or walker's eye is above: the land, or the water where it covers the land.
  static double landOrWater(double x, double z) {
    const double land = terrain(x, z);
    return waterPlaneAt(x, z) ? std::max(land, kLakeLevel) : land;
  }
  // The building on the lot at (x, z): its id (>= 0) and roof height, or -1.
  static int buildingAt(double x, double z, double& top) {
    if (std::fabs(x) >= kTownHalf || std::fabs(z) >= kTownHalf) {
      return -1;
    }
    const int ix = int(std::floor(x / kLot)), iz = int(std::floor(z / kLot));
    const double cx = (ix + 0.5) * kLot, cz = (iz + 0.5) * kLot;
    if (std::fabs(x - cx) > kLotHalf || std::fabs(z - cz) > kLotHalf) {
      return -1;
    }
    return buildingOnLot(ix, iz, top);
  }
  static int buildingOnLot(int ix, int iz, double& top) {
    if (ix < -6 || ix > 5 || iz < -6 || iz > 5) {
      return -1;
    }
    if (!(ix == 0 && iz == 0) && hash(ix + 100, iz) < 0.15) {
      return -1;  // a plaza
    }
    const double h = hash(ix, iz);
    top = kTownLevel + (ix == 0 && iz == 0 ? 80.0 : 8.0 + 37.0 * h * h);
    return (ix + 6) * 12 + (iz + 6);
  }
  static bool onDeck(double x, double z) {
    return std::fabs(z - kDeckZ) <= kDeckHalfWidth && std::fabs(x) <= kDeckHalfLength;
  }
  // What a walker stands on: the land, or the top of what is built there.
  static double roofOrLand(double x, double z) {
    double top = 0.0;
    return buildingAt(x, z, top) >= 0 ? top : terrain(x, z);
  }
};

// The camera of the frame, for the culling.
struct View {
  V3 position, right, up, forward;
  double tanHalfX = 1.0, tanHalfY = 0.5625;
};

// The frame's scene: which objects the host kept, memoized per camera pose.
class Scene {
public:
  HostModel model;
  V3 centre;   // of the loaded area (the game's camera)

  // Once a frame.
  void setView(const View& v) {
    const bool moved = std::memcmp(&v, &m_view, sizeof(View)) != 0;
    if (moved || std::memcmp(&m_previousView, &m_view, sizeof(View)) != 0) {
      m_present.clear();
    }
    m_previousView = m_hasView ? m_view : v;
    m_view = v;
    m_hasView = true;
  }
  const View& view() const { return m_view; }

  // Object ids: buildings 0..143, deck segments 1000..1015, land tiles 1 << 20 and up, water tiles
  // (the land tile's id + (1 << 21)) 3 << 20 and up.
  static int tileId(double x, double z) {
    const int ix = int(std::floor(x / World::kTile)) + 512, iz = int(std::floor(z / World::kTile)) + 512;
    return (1 << 20) + ix * 1024 + iz;
  }
  static int waterId(double x, double z) { return tileId(x, z) + (1 << 21); }
  static int deckId(double x) { return 1000 + int(std::floor((x + World::kDeckHalfLength) / 100.0)); }

  bool isLod(double x, double z) const {
    const double cx = (std::floor(x / World::kTile) + 0.5) * World::kTile - centre.x;
    const double cz = (std::floor(z / World::kTile) + 0.5) * World::kTile - centre.z;
    return cx * cx + cz * cz > model.loadedMeters * model.loadedMeters;
  }
  double land(double x, double z) const {
    return World::terrain(x, z) - (isLod(x, z) ? model.lodSinkMeters : 0.0);
  }
  bool exists(double x, double z) const {
    return x * x + z * z < model.drawMeters * model.drawMeters;
  }

  // The water surface of the frame's TLAS over (x, z), if `mask` holds its bit.
  bool waterAt(double x, double z, uint32_t mask) {
    return (mask & kWaterMask) != 0u && model.water && World::waterPlaneAt(x, z) && present(waterId(x, z));
  }

  // The first surface a ray straight down meets in the frame's TLAS at (x, z) among the instances
  // under `mask`; false for a miss.
  bool probeDown(double x, double z, double& height, uint32_t mask = kOpaqueMask) {
    bool hit = false;
    height = -1e30;
    if (waterAt(x, z, mask)) {
      height = World::kLakeLevel;
      hit = true;
    }
    double top = 0.0;
    const int building = World::buildingAt(x, z, top);
    if (building >= 0 && present(building)) {
      height = top;
      hit = true;
    }
    if (World::onDeck(x, z) && present(deckId(x))) {
      height = std::max(height, World::kDeckTop);
      hit = true;
    }
    if (exists(x, z) && present(tileId(x, z))) {
      height = std::max(height, land(x, z));
      hit = true;
    }
    if (!hit && model.seaBed && x * x + z * z < 6000.0 * 6000.0) {
      height = World::kSeaBed;
      hit = true;
    }
    return hit;
  }

  // Whether the frame's TLAS blocks the segment from a to a + (b - a) * fraction.
  bool blocked(V3 a, V3 b, double fraction) { return march(a, b, fraction, true, -1); }

  bool present(int id) {
    const auto it = m_present.find(id);
    if (it != m_present.end()) {
      return it->second;
    }
    const bool p = cullTest(id);
    m_present.emplace(id, p);
    return p;
  }

private:
  struct Box { V3 lo, hi; };

  bool objectBox(int id, Box& box) const {
    if (id >= (3 << 20)) {
      const int tile = id - (3 << 20);
      const double x0 = (tile / 1024 - 512) * World::kTile, z0 = (tile % 1024 - 512) * World::kTile;
      box = { { x0, World::kLakeLevel - 0.5, z0 }, { x0 + World::kTile, World::kLakeLevel, z0 + World::kTile } };
      return World::waterPlaneAt(x0 + 0.5 * World::kTile, z0 + 0.5 * World::kTile);
    }
    if (id >= (1 << 20)) {
      const int ix = ((id - (1 << 20)) / 1024) - 512, iz = ((id - (1 << 20)) % 1024) - 512;
      const double x0 = ix * World::kTile, z0 = iz * World::kTile;
      double lo = 1e30, hi = -1e30;
      for (int j = 0; j <= 4; ++j) {
        for (int i = 0; i <= 4; ++i) {
          const double h = land(x0 + World::kTile * i / 4.0 - (i == 4 ? 1e-6 : 0.0), z0 + World::kTile * j / 4.0 - (j == 4 ? 1e-6 : 0.0));
          lo = std::min(lo, h);
          hi = std::max(hi, h);
        }
      }
      box = { { x0, lo - 1.0, z0 }, { x0 + World::kTile, hi + 1.0, z0 + World::kTile } };
      return true;
    }
    if (id >= 1000) {
      const double x0 = (id - 1000) * 100.0 - World::kDeckHalfLength;
      box = { { x0, World::kDeckTop - World::kDeckThickness, World::kDeckZ - World::kDeckHalfWidth },
              { x0 + 100.0, World::kDeckTop, World::kDeckZ + World::kDeckHalfWidth } };
      return true;
    }
    const int ix = id / 12 - 6, iz = id % 12 - 6;
    double top = 0.0;
    if (World::buildingOnLot(ix, iz, top) < 0) {
      return false;
    }
    const double cx = (ix + 0.5) * World::kLot, cz = (iz + 0.5) * World::kLot;
    box = { { cx - World::kLotHalf, World::kTownLevel - 1.0, cz - World::kLotHalf }, { cx + World::kLotHalf, top, cz + World::kLotHalf } };
    return true;
  }

  bool inFrustum(const Box& box) const {
    int behind = 0, left = 0, right = 0, below = 0, above = 0;
    for (int i = 0; i < 8; ++i) {
      const V3 p { (i & 1) ? box.hi.x : box.lo.x, (i & 2) ? box.hi.y : box.lo.y, (i & 4) ? box.hi.z : box.lo.z };
      const V3 d = p - m_view.position;
      const double vx = dot(d, m_view.right), vy = dot(d, m_view.up), vz = dot(d, m_view.forward);
      behind += vz < 0.1;
      left += vx < -vz * m_view.tanHalfX;
      right += vx > vz * m_view.tanHalfX;
      below += vy < -vz * m_view.tanHalfY;
      above += vy > vz * m_view.tanHalfY;
    }
    return behind < 8 && left < 8 && right < 8 && below < 8 && above < 8;
  }

  // Whether the box `occluder` hides all of `box` from `eye`: the sight line to each of its corners
  // passes through the occluder (the hidden region behind a convex body is convex).
  static bool hides(const V3& eye, const Box& occluder, const Box& box) {
    for (int i = 0; i < 8; ++i) {
      const V3 p { (i & 1) ? box.hi.x : box.lo.x, (i & 2) ? box.hi.y : box.lo.y, (i & 4) ? box.hi.z : box.lo.z };
      const V3 d = p - eye;
      double t0 = 0.0, t1 = 1.0;
      const double e[3] = { eye.x, eye.y, eye.z }, dd[3] = { d.x, d.y, d.z };
      const double lo[3] = { occluder.lo.x, occluder.lo.y, occluder.lo.z }, hi[3] = { occluder.hi.x, occluder.hi.y, occluder.hi.z };
      for (int a = 0; a < 3 && t0 <= t1; ++a) {
        if (std::fabs(dd[a]) < 1e-12) {
          if (e[a] < lo[a] || e[a] > hi[a]) {
            t0 = 2.0;
          }
          continue;
        }
        const double ta = (lo[a] - e[a]) / dd[a], tb = (hi[a] - e[a]) / dd[a];
        t0 = std::max(t0, std::min(ta, tb));
        t1 = std::min(t1, std::max(ta, tb));
      }
      if (t0 > t1) {
        return false;
      }
    }
    return true;
  }
  // Whether the land alone (full detail) blocks the sight line from a to b.
  static bool landBlocks(V3 a, V3 b) {
    const V3 d = b - a;
    const double len = length(d);
    for (double t = 0.3; t < len; t += std::min(std::max(0.01 * t, 0.5), 8.0)) {
      const V3 p = a + d * (t / len);
      if (p.y < World::terrain(p.x, p.z)) {
        return true;
      }
    }
    return false;
  }

  // The host's decision for an object this frame.
  bool cullTest(int id) {
    Box box;
    if (!objectBox(id, box)) {
      return false;
    }
    if (model.frustumCull && !inFrustum(box)) {
      return false;
    }
    if (!model.occlusionCull) {
      return true;
    }
    {
      // (the sea bed and anything else without a box never gets here)
      const double dx = 0.5 * (box.lo.x + box.hi.x) - m_view.position.x, dz = 0.5 * (box.lo.z + box.hi.z) - m_view.position.z;
      if (dx * dx + dz * dz > model.occlusionMeters * model.occlusionMeters) {
        return true;
      }
    }
    const View& eye = model.lagged ? m_previousView : m_view;
    const bool tile = id >= (1 << 20);
    if (!model.holes) {
      // One building hides all of it ...
      for (int other = 0; other < 144; ++other) {
        Box occluder;
        if (other != id && objectBox(other, occluder) && hides(eye.position, occluder, box)) {
          return false;
        }
      }
      // ... or the land hides every point above it: a sight line to a point below one the land hides is
      // hidden too (the land is a height field), so a grid over the box's top, lifted, speaks for all of it.
      for (int j = 0; j <= 4; ++j) {
        for (int i = 0; i <= 4; ++i) {
          const V3 p { box.lo.x + (box.hi.x - box.lo.x) * 0.25 * i, box.hi.y + 2.0, box.lo.z + (box.hi.z - box.lo.z) * 0.25 * j };
          if (!landBlocks(eye.position, p)) {
            return true;
          }
        }
      }
      return false;
    }
    // Holes: hidden if none of nine points on it can be seen past the rest of the (complete) world.
    for (int j = 0; j <= 2; ++j) {
      for (int i = 0; i <= 2; ++i) {
        for (int k = 0; k <= (tile ? 0 : 2); ++k) {
          V3 p { box.lo.x + (box.hi.x - box.lo.x) * (0.02 + 0.48 * i), 0.0, box.lo.z + (box.hi.z - box.lo.z) * (0.02 + 0.48 * j) };
          if (id >= (3 << 20)) {
            p.y = World::kLakeLevel + 0.5;
          } else if (tile) {
            p.y = land(p.x, p.z) + 0.5;
          } else {
            p.y = box.lo.y + 1.0 + (box.hi.y + 0.2 - box.lo.y - 1.0) * 0.5 * k;
            // Nudge wall points just outside the box.
            p.x += i == 0 ? -0.4 : (i == 2 ? 0.4 : 0.0);
            p.z += j == 0 ? -0.4 : (j == 2 ? 0.4 : 0.0);
          }
          if (!march(eye.position, p, 0.995, false, id)) {
            return true;
          }
        }
      }
    }
    return false;
  }

  // Steps along the segment. `culled`: only objects present in the frame's TLAS block (the probe
  // pass's visibility ray); otherwise the complete world blocks, except `skip` (the culling query).
  bool march(V3 a, V3 b, double fraction, bool culled, int skip) {
    const V3 d = b - a;
    const double len = length(d) * fraction;
    if (!(len > 0.0)) {
      return false;
    }
    const V3 dir = d * (1.0 / length(d));
    for (double t = 0.3; t < len; t += std::min(std::max(0.01 * t, 0.5), 8.0)) {
      const V3 p = a + dir * t;
      int id = -1;
      double top = 0.0;
      const int building = World::buildingAt(p.x, p.z, top);
      if (building >= 0 && p.y < top && p.y > World::kTownLevel - 1.0) {
        id = building;
      } else if (World::onDeck(p.x, p.z) && p.y < World::kDeckTop && p.y > World::kDeckTop - World::kDeckThickness) {
        id = deckId(p.x);
      } else if (exists(p.x, p.z) && p.y < land(p.x, p.z)) {
        id = tileId(p.x, p.z);
      }
      if (id < 0 || id == skip) {
        continue;
      }
      if (!culled || present(id)) {
        return true;
      }
    }
    return false;
  }

  View m_view {}, m_previousView {};
  bool m_hasView = false;
  std::unordered_map<int, bool> m_present;
};

// A moment of a scripted camera.
struct Pose {
  V3     position;            // true metres
  double yaw = 0.0;           // radians, 0 looks along +z, positive turns toward +x
  double pitch = 0.0;         // radians, positive looks up
  bool   cut = false;         // FrameInputs::cameraCut
  bool   worldChanged = false;
  bool   interior = false;
  bool   tlas = true;         // the host has a TLAS this frame
};

// A scripted camera: segments played one after another.
class Script {
public:
  // `at(u)`: the pose at fraction u (0..1) of the segment.
  template <typename F>
  Script& add(const char* name, double seconds, F&& at) {
    m_segments.push_back({ name, m_end, m_end + seconds, std::function<Pose(double)>(at) });
    m_end += seconds;
    return *this;
  }
  double seconds() const { return m_end; }
  Pose operator()(double t) const {
    for (const Segment& s : m_segments) {
      if (t < s.end) {
        return s.at((t - s.start) / (s.end - s.start));
      }
    }
    return m_segments.back().at(1.0);
  }
  struct Segment {
    const char* name;
    double start, end;
    std::function<Pose(double)> at;
  };
  const std::vector<Segment>& segments() const { return m_segments; }

private:
  std::vector<Segment> m_segments;
  double m_end = 0.0;
};

} // namespace groundworld
