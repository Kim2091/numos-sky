// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// The rolling fog's wind offset (Renderer::Impl::advanceHazeRolling, lib/haze_v3.slangh).
//
// The shaders move the fog's noise by the offset as a float. Kept as a distance it grew without bound: after
// a day of a 4 m/s wind it is 346 km, where a float steps by 3 cm, so a frame's drift of a few centimeters
// rounded to whole steps and the fog moved in jerks. The offset is kept in cells of the noise's coarsest
// octave instead (the banks', kHazeRollBankFeatures feature sizes) and wrapped to the lattice's period,
// HAZE_ROLL_PERIOD_CELLS: under 256 a float resolves 1/65536 of a cell, whatever the hour.
//
// Every octave moves by a whole multiple of the offset (kHazeRollOctaveDrift: the banks' two octaves by 1 and
// 2, the wisps' three by their 8, 16 and 32 cells per bank cell times their speeds 1, 1.5 and 1.25), so a wrap
// moves every octave by a whole number of its own periods and never shows.

#include <cmath>

#include "numos/lib/haze_v3_volume.h"

namespace numos {

  // A bank cell in feature sizes (lib/haze_v3.slangh: hazeRollBank).
  inline constexpr double kHazeRollBankFeatures = 8.0;
  // The cells each octave of the rolling fog moves per cell of the offset: the banks' two octaves, then the
  // wisps' three (lib/haze_v3.slangh: hazeRollBank, kHazeRollWispDrift).
  inline constexpr double kHazeRollOctaveDrift[5] = { 1.0, 2.0, 8.0, 24.0, 40.0 };
  // The cells of each of those octaves in one feature size.
  inline constexpr double kHazeRollOctaveCells[5] = { 0.125, 0.25, 1.0, 2.0, 4.0 };

  inline double hazeRollWrap(double cells) {
    const double period = double(HAZE_ROLL_PERIOD_CELLS);
    const double wrapped = std::fmod(cells, period);
    // fmod keeps the sign; a negative remainder so small that adding the period rounds to it wraps to 0.
    const double positive = wrapped < 0.0 ? wrapped + period : wrapped;
    return positive < period ? positive : 0.0;
  }

  // Wraps a position in feature cells. A feature is 1/8 and 1/4 of a cell in the banks' two octaves and 1, 2 and 4
  // cells in the wisps' three (kHazeRollOctaveCells), so a wrap at 8 periods moves every octave by a whole number of
  // its own periods.
  inline double hazeRollWrapFeatures(double features) {
    return kHazeRollBankFeatures * hazeRollWrap(features / kHazeRollBankFeatures);
  }

  // The host's world origin along one axis (Y up, haze km) in feature cells, wrapped, for the shader's hazeRollCells.
  inline double hazeRollOriginCells(double originKm, double featureKm) {
    if (!(featureKm > 0.0)) {
      return 0.0;
    }
    return hazeRollWrapFeatures(originKm / featureKm);
  }

  // Moves `hold` (feature cells, Y up, wrapped) so that the pattern stands still at the camera when the feature size
  // changes. The pattern is a function of the absolute position over the feature size, so the change alone scales it
  // around the world's zero point, and far from there it races past the camera. `camera` is absolute, in the unit of
  // the feature sizes.
  inline void hazeRollHold(double hold[3], const double camera[3], double oldFeature, double newFeature) {
    if (!(oldFeature > 0.0) || !(newFeature > 0.0) || oldFeature == newFeature) {
      return;
    }
    for (int axis = 0; axis < 3; ++axis) {
      hold[axis] = hazeRollWrapFeatures(hold[axis] + camera[axis] / oldFeature - camera[axis] / newFeature);
    }
  }

  // Moves the offset (bank cells, Y up, wrapped) by a wind of `speedMetersPerSecond` toward `directionRadians`
  // over `dt` seconds, for a feature size of `featureMeters`. With the drift goes a slow rise, so the fog
  // changes shape as it drifts.
  inline void hazeRollAdvance(double offsetCells[3], double speedMetersPerSecond, double directionRadians,
                              double featureMeters, double dt) {
    if (!(featureMeters > 0.0) || !(speedMetersPerSecond > 0.0) || !(dt > 0.0)) {
      return;
    }
    const double cells = speedMetersPerSecond * dt / (kHazeRollBankFeatures * featureMeters);
    offsetCells[0] = hazeRollWrap(offsetCells[0] + std::cos(directionRadians) * cells);
    offsetCells[1] = hazeRollWrap(offsetCells[1] + 0.15 * cells);
    offsetCells[2] = hazeRollWrap(offsetCells[2] + std::sin(directionRadians) * cells);
  }

}  // namespace numos
