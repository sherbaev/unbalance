// =============================================================================
//  k2u.h — symmetrical components for three-phase voltage unbalance.
//
//  Deliberately hardware-independent: no Arduino, no SPI, no globals. That is
//  what lets `pio test -e native` run these calculations on your laptop and
//  prove them correct before any board exists. Matches the structure called for
//  in FIRMWARE_PLAN.md section 2.
// =============================================================================
#pragma once

#include <cmath>

namespace k2u {

struct Unbalance {
  float k2u;    // negative-sequence unbalance factor, %
  float k0u;    // zero-sequence unbalance factor, %
  float phi2;   // argument of the negative-sequence phasor, deg — NAN if undefined
  float u1;     // positive-sequence magnitude, V
  float u2;     // negative-sequence magnitude, V
  float u0;     // zero-sequence magnitude, V
  float phi1;   // argument of the positive-sequence phasor, deg
};

// Inputs are the three phase-to-neutral RMS magnitudes and their phase angles in
// degrees, as reported by the metering IC's Uangle registers.
//
//   U1 = (Ua + a*Ub + a^2*Uc)/3      a   = 1 angle 120
//   U2 = (Ua + a^2*Ub + a*Uc)/3      a^2 = 1 angle 240
//   U0 = (Ua + Ub + Uc)/3
//
// Written out in real arithmetic rather than std::complex so the operation order
// is explicit and identical to the Python cross-check in tools/verify_k2u.py.
inline Unbalance compute(float ua, float aa, float ub, float ab, float uc, float ac) {
  const float D2R  = 3.14159265358979323846f / 180.0f;
  const float A_RE = -0.5f, A_IM = 0.8660254037844386f;
  const float B_RE = -0.5f, B_IM = -0.8660254037844386f;

  const float uaR = ua * std::cos(aa * D2R), uaI = ua * std::sin(aa * D2R);
  const float ubR = ub * std::cos(ab * D2R), ubI = ub * std::sin(ab * D2R);
  const float ucR = uc * std::cos(ac * D2R), ucI = uc * std::sin(ac * D2R);

  const float p1R = uaR + (A_RE * ubR - A_IM * ubI) + (B_RE * ucR - B_IM * ucI);
  const float p1I = uaI + (A_RE * ubI + A_IM * ubR) + (B_RE * ucI + B_IM * ucR);
  const float p2R = uaR + (B_RE * ubR - B_IM * ubI) + (A_RE * ucR - A_IM * ucI);
  const float p2I = uaI + (B_RE * ubI + B_IM * ubR) + (A_RE * ucI + A_IM * ucR);

  const float u1R = p1R / 3.0f, u1I = p1I / 3.0f;
  const float u2R = p2R / 3.0f, u2I = p2I / 3.0f;
  const float u0R = (uaR + ubR + ucR) / 3.0f, u0I = (uaI + ubI + ucI) / 3.0f;

  Unbalance r;
  r.u1 = std::sqrt(u1R * u1R + u1I * u1I);
  r.u2 = std::sqrt(u2R * u2R + u2I * u2I);
  r.u0 = std::sqrt(u0R * u0R + u0I * u0I);

  r.phi1 = std::atan2(u1I, u1R) * 180.0f / 3.14159265358979323846f;

  r.k2u = (r.u1 > 1.0f) ? (r.u2 / r.u1 * 100.0f) : 0.0f;
  r.k0u = (r.u1 > 1.0f) ? (r.u0 / r.u1 * 100.0f) : 0.0f;

  // On a balanced supply U2 is essentially zero and its angle is the angle of
  // rounding noise — it swings across the whole circle and looks like signal.
  // Report it only when there is a negative-sequence component to have an angle.
  r.phi2 = (r.u2 > 1e-3f * r.u1)
             ? std::atan2(u2I, u2R) * 180.0f / 3.14159265358979323846f
             : NAN;
  return r;
}

// Classification against GOST 32144-2013: 2 % normal limit, 4 % maximum.
inline const char *classify(float k2u_percent) {
  if (k2u_percent > 4.0f) return "CRITICAL";
  if (k2u_percent > 2.0f) return "WARNING";
  return "NORMAL";
}

}  // namespace k2u
