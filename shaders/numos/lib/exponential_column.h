// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// The column of an exponential layer along a straight segment and its inverse, shared by the shaders
// (lib/aerial_perspective.slangh: apExponentialColumn; lib/haze_v3.slangh: hazeFogInvertExponential) and the
// unit tests, which check this exact code against a double-precision reference.
//
// The layer's density is exp(-h / H) at height h above its base, flat earth. The start's height is clamped to
// 30 scale heights under the base (the density there to e^30): a start deeper than that shifts the whole
// profile. Both functions are exact for that profile up to float rounding; what float rounding leaves is the
// conditioning of the inputs (the end's height h0 + mu L carries about ulp(|h0| + |mu L|) / H in its exponent).
//
// No exponential here is of more than the density at the denser end of the segment, so nothing overflows or
// underflows into 0 x inf. The plain form L exp(-h0 / H) (1 - exp(-a)) / a did, for a segment going down
// through more than about 87 scale heights (a camera 2 km above a 23 m fog, or 1.3 km above a 15 m one): the
// start's density flushed to 0 and exp(-a) to inf, so the column came out 0, inf or NaN.

#ifdef __cplusplus
#include <algorithm>
#include <cmath>
#define NUMOS_COLUMN_FN inline
namespace numos {
namespace column_math {
using std::abs;
using std::clamp;
using std::exp;
using std::log;
using std::max;
using std::min;
#else
#define NUMOS_COLUMN_FN
#endif

// The log-density (in e-folds) of an end of a segment past which the column is opaque by any extinction a
// preset gives (H e^60 is more than 1e22 km at the smallest scale height): the downward column stops growing
// there so it stays finite after the extinction multiplies it.
static const float kNumosColumnMaxLogDensity = 60.0f;

// Integral of exp(-(h0 + mu x) / H) over x in [0, length]: the column of an exponential layer along a
// straight segment from height h0 above the base, climbing mu per unit length.
NUMOS_COLUMN_FN float numosExponentialColumn(float h0, float mu, float length, float scaleHeight) {
  const float H = max(scaleHeight, 1e-4f);
  const float a = mu * length / H;                   // e-folds the density falls by along the segment
  const float b = abs(a);
  const float e0 = -max(h0, -30.0f * H) / H;         // log-density at the start
  // Factor out the density at the denser end: the start going up, the end (e0 - a) going down. What is left,
  // (1 - e^-|a|) / |a|, lies in (0, 1]: L e^e0 (1 - e^-a) / a = L e^(e0 - a) (1 - e^a) / -a.
  const float eDense = min(a > 0.0f ? e0 : e0 + b, kNumosColumnMaxLogDensity);
  // Its second-order series near 0: the flat column, and no 0 / 0 for a level segment.
  const float shape = b < 1e-3f ? 1.0f - 0.5f * b + b * b / 6.0f : (1.0f - exp(-b)) / b;
  return length * exp(eDense) * shape;
}

// The distance along the same segment at which extinction x the column reaches tau: the inverse of
// extinction * numosExponentialColumn(h0, mu, s, scaleHeight) in s, clamped to [0, length] (length when the
// segment never reaches tau). x = tau / (the start's density) is the length at the start's density; when
// that density is under 1e-12 (or flushed to 0) x comes from logs instead, since it can then be far out of
// float range (the start 2 km up in a 15 m fog has density e^-133) while the distance is not.
NUMOS_COLUMN_FN float numosExponentialColumnInvert(float tau, float h0, float mu, float length, float scaleHeight,
                                                   float extinction) {
  if (!(tau > 0.0f)) {
    return 0.0f;
  }
  const float H = max(scaleHeight, 1e-4f);
  const float a = mu / H;
  const float e0 = -max(h0, -30.0f * H) / H;
  const float density0 = extinction * exp(e0);
  const float lnX = log(tau) - log(max(extinction, 1e-30f)) - e0;
  const float x = density0 >= 1e-12f ? tau / density0 : exp(min(lnX, 60.0f));
  if (abs(a * x) < 1e-3f) {
    return clamp(x * (1.0f + 0.5f * a * x), 0.0f, length);
  }
  // tau = density0 (1 - e^{-a s}) / a  ->  s = -ln(1 - a x) / a; never reached when a x >= 1. Going down
  // with x capped above: ln(1 + |a| x) is ln|a| + ln x to float precision.
  const float inner = 1.0f - a * x;
  const float logInner = (a < 0.0f && lnX > 60.0f) ? log(-a) + lnX : log(inner);
  return inner > 1e-6f ? clamp(-logInner / a, 0.0f, length) : length;
}

#ifdef __cplusplus
}  // namespace column_math
using column_math::numosExponentialColumn;
using column_math::numosExponentialColumnInvert;
}  // namespace numos
#endif
#undef NUMOS_COLUMN_FN
