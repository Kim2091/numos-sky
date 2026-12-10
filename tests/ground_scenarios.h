// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Camera scripts through the synthetic world of ground_world.h, for the automatic ground datum.

#include "ground_world.h"

namespace groundworld {

inline Pose poseAt(double x, double y, double z, double yawDegrees, double pitchDegrees = 0.0) {
  Pose p;
  p.position = { x, y, z };
  p.yaw = yawDegrees * 3.14159265358979323846 / 180.0;
  p.pitch = pitchDegrees * 3.14159265358979323846 / 180.0;
  return p;
}
constexpr double kEye = 1.7;
inline double eyeOnLand(double x, double z) { return World::terrain(x, z) + kEye; }
// Three jumps of 1.2 m over the segment.
inline double jump(double u) {
  const double f = u * 3.0 - std::floor(u * 3.0);
  return 1.2 * 4.0 * f * (1.0 - f);
}

// A town: stand in a street, turn, walk two streets, climb onto a roof, look around and down, jump,
// come back down.
inline Script townScript() {
  const double street = World::kTownLevel + kEye;
  double top = 0.0;
  World::buildingOnLot(4, 3, top);
  const double roof = top + kEye;
  Script s;
  s.add("street still", 20, [=](double) { return poseAt(0, street, -100, 0); });
  s.add("street turn", 12, [=](double u) { return poseAt(0, street, -100, 360 * u); });
  s.add("walk north", 55, [=](double u) { return poseAt(0, street, -100 + 220 * u, 0); });
  s.add("walk east", 40, [=](double u) { return poseAt(160 * u, street, 120, 90); });
  s.add("climb", 6, [=](double u) { return poseAt(160, street + (roof - street) * u, 120, 45); });
  s.add("onto roof", 5, [=](double u) { return poseAt(160 + 20 * u, roof, 120 + 20 * u, 45); });
  s.add("roof still", 10, [=](double) { return poseAt(180, roof, 140, 45); });
  s.add("roof turn", 12, [=](double u) { return poseAt(180, roof, 140, 45 + 360 * u); });
  s.add("roof look down", 10, [=](double) { return poseAt(180, roof, 140, 225, -30); });
  s.add("roof jump", 3, [=](double u) { return poseAt(180, roof + jump(u), 140, 225, -30); });
  s.add("off roof", 5, [=](double u) { return poseAt(180 - 20 * u, roof, 140 - 20 * u, 225); });
  s.add("descend", 6, [=](double u) { return poseAt(160, roof + (street - roof) * u, 120, 225); });
  s.add("street again", 15, [=](double) { return poseAt(160, street, 120, 225); });
  return s;
}

// A hill 90 m high: from its foot to the top, look around and down into the valley, jump, walk back.
inline Script hillScript() {
  const double x0 = 300.0, x1 = World::kHillX, z = World::kHillZ;
  Script s;
  s.add("foot still", 15, [=](double) { return poseAt(x0, eyeOnLand(x0, z), z, 90); });
  s.add("climb", 80, [=](double u) { const double x = x0 + (x1 - x0) * u; return poseAt(x, eyeOnLand(x, z), z, 90); });
  s.add("top still", 8, [=](double) { return poseAt(x1, eyeOnLand(x1, z), z, 90); });
  s.add("top turn", 12, [=](double u) { return poseAt(x1, eyeOnLand(x1, z), z, 90 + 360 * u); });
  s.add("top look down", 10, [=](double) { return poseAt(x1, eyeOnLand(x1, z), z, 270, -20); });
  s.add("top jump", 3, [=](double u) { return poseAt(x1, eyeOnLand(x1, z) + jump(u), z, 270, -20); });
  s.add("descend", 80, [=](double u) { const double x = x1 + (x0 - x1) * u; return poseAt(x, eyeOnLand(x, z), z, 270); });
  s.add("foot again", 10, [=](double) { return poseAt(x0, eyeOnLand(x0, z), z, 270); });
  return s;
}

// The same hill, reached on foot across the valley floor (the usual way), without ever looking back.
inline Script hillWalkScript() {
  const double x0 = -60.0, x1 = World::kHillX, z = World::kHillZ - 20.0;
  Script s;
  s.add("valley still", 10, [=](double) { return poseAt(x0, World::roofOrLand(x0, z) + kEye, z, 90); });
  s.add("valley and climb", 150, [=](double u) { const double x = x0 + (x1 - x0) * u; return poseAt(x, eyeOnLand(x, z), z, 90); });
  s.add("top still", 15, [=](double) { return poseAt(x1, eyeOnLand(x1, z), z, 90); });
  s.add("top turn", 12, [=](double u) { return poseAt(x1, eyeOnLand(x1, z), z, 90 + 360 * u); });
  s.add("top after", 15, [=](double) { return poseAt(x1, eyeOnLand(x1, z), z, 90); });
  return s;
}

// Loads and fast travel: arrive on the hilltop, then in the town street, then at the river bank.
inline Script teleportScript() {
  const double hx = World::kHillX, hz = World::kHillZ;
  Script s;
  s.add("hilltop arrive", 20, [=](double) { return poseAt(hx, eyeOnLand(hx, hz), hz, 90); });
  s.add("hilltop turn", 12, [=](double u) { return poseAt(hx, eyeOnLand(hx, hz), hz, 90 + 360 * u); });
  s.add("street arrive", 30, [=](double u) { Pose p = poseAt(0, World::kTownLevel + kEye, -100, 0); p.cut = u == 0.0; return p; });
  s.add("river arrive", 30, [=](double u) { Pose p = poseAt(-1500, eyeOnLand(-1500, 900), 900, 90); p.cut = u == 0.0; return p; });
  s.add("river turn", 12, [=](double u) { return poseAt(-1500, eyeOnLand(-1500, 900), 900, 90 + 360 * u); });
  return s;
}

// A free camera: up 300 m over the town and back.
inline Script flyScript() {
  const double street = World::kTownLevel + kEye;
  Script s;
  s.add("street still", 12, [=](double) { return poseAt(0, street, -100, 0); });
  s.add("rise", 20, [=](double u) { return poseAt(0, street + 300 * u, -100, 0, -30); });
  s.add("high still", 10, [=](double) { return poseAt(0, street + 300, -100, 0, -30); });
  s.add("high turn", 12, [=](double u) { return poseAt(0, street + 300, -100, 360 * u, -30); });
  s.add("sink", 20, [=](double u) { return poseAt(0, street + 300 * (1 - u), -100, 0, -30); });
  s.add("street again", 10, [=](double) { return poseAt(0, street, -100, 0); });
  return s;
}

// The elevated road: walk under it, then along its deck.
inline Script deckScript() {
  const double x = -100.0, deck = World::kDeckTop + kEye;
  Script s;
  s.add("south still", 12, [=](double) { return poseAt(x, eyeOnLand(x, -420), -420, 0); });
  s.add("walk under", 40, [=](double u) { const double z = -420 + 160 * u; return poseAt(x, eyeOnLand(x, z), z, 0); });
  s.add("back under", 20, [=](double u) { const double z = -260 - 60 * u; return poseAt(x, eyeOnLand(x, z), z, 180); });
  s.add("up to deck", 6, [=](double u) { return poseAt(x, eyeOnLand(x, -320) + (deck - eyeOnLand(x, -320)) * u, -320, 90); });
  s.add("along deck", 60, [=](double u) { return poseAt(x + 400 * u, deck, -320, 90); });
  s.add("deck turn", 12, [=](double u) { return poseAt(x + 400, deck, -320, 90 + 360 * u); });
  return s;
}

// The river: stand on the bank, turn, walk along it, wade through the bed and out.
inline Script riverScript() {
  Script s;
  s.add("bank still", 15, [=](double) { return poseAt(-440, eyeOnLand(-440, -500), -500, 270); });
  s.add("bank turn", 12, [=](double u) { return poseAt(-440, eyeOnLand(-440, -500), -500, 270 + 360 * u); });
  s.add("along bank", 60, [=](double u) { const double z = -500 + 300 * u; return poseAt(-440, eyeOnLand(-440, z), z, 0); });
  s.add("wade", 40, [=](double u) { const double x = -440 - 160 * u; return poseAt(x, eyeOnLand(x, -200), -200, 270); });
  s.add("far bank", 10, [=](double) { return poseAt(-600, eyeOnLand(-600, -200), -200, 270); });
  return s;
}

// The lake: arrive on its shore, turn, walk along it, wade in, swim across, look around, dive and come
// up. The eye is 1.7 m over the land, or 0.3 m over the water where that is higher.
inline double eyeOnLandOrWater(double x, double z) {
  return std::max(World::terrain(x, z) + kEye, World::kLakeLevel + 0.3);
}
inline Script lakeScript() {
  const double cx = World::kLakeX, cz = World::kLakeZ, pi = 3.14159265358979323846;
  double shore = 0.0;
  while (World::terrain(cx + shore, cz) < World::kLakeLevel + 1.5 && shore < 700.0) {
    shore += 1.0;
  }
  const double r = shore + 10.0, surface = World::kLakeLevel + 0.3;
  Script s;
  s.add("shore arrive", 15, [=](double) { return poseAt(cx + r, eyeOnLandOrWater(cx + r, cz), cz, 270); });
  s.add("shore turn", 12, [=](double u) { return poseAt(cx + r, eyeOnLandOrWater(cx + r, cz), cz, 270 + 360 * u); });
  s.add("along shore", 60, [=](double u) {
    const double a = u * pi / 3.0, x = cx + r * std::cos(a), z = cz + r * std::sin(a);
    return poseAt(x, eyeOnLandOrWater(x, z), z, -a * 180.0 / pi);
  });
  s.add("back along shore", 60, [=](double u) {
    const double a = (1.0 - u) * pi / 3.0, x = cx + r * std::cos(a), z = cz + r * std::sin(a);
    return poseAt(x, eyeOnLandOrWater(x, z), z, 180.0 - a * 180.0 / pi);
  });
  s.add("wade in", 30, [=](double u) { const double x = cx + r - 150.0 * u; return poseAt(x, eyeOnLandOrWater(x, cz), cz, 270); });
  s.add("swim", 80, [=](double u) { const double x = cx + r - 150.0 - (r - 150.0) * u; return poseAt(x, eyeOnLandOrWater(x, cz), cz, 270); });
  s.add("swim turn", 12, [=](double u) { return poseAt(cx, surface, cz, 270 + 360 * u); });
  s.add("dive", 12, [=](double u) { return poseAt(cx, surface - 8.0 * std::sin(pi * u), cz, 270, -30); });
  s.add("swim still", 15, [=](double) { return poseAt(cx, surface, cz, 270); });
  return s;
}

} // namespace groundworld
