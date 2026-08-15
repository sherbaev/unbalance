#!/usr/bin/env python3
"""
Independent check of the symmetrical-components math in src/main.cpp.

Re-implements computeUnbalance() line for line using only real arithmetic —
exactly as the C++ does — and compares it against a straightforward complex
number reference. If these two disagree, the firmware is wrong.

    python3 tools/verify_k2u.py
"""
import cmath
import math

A_RE, A_IM = -0.5, 0.8660254037844386   # a   = 1 angle 120
B_RE, B_IM = -0.5, -0.8660254037844386  # a^2 = 1 angle 240


def compute_unbalance_as_cpp(ua, aa, ub, ab, uc, ac):
    """Mirror of computeUnbalance() in src/main.cpp, real arithmetic only."""
    d2r = math.pi / 180.0
    uaR, uaI = ua * math.cos(aa * d2r), ua * math.sin(aa * d2r)
    ubR, ubI = ub * math.cos(ab * d2r), ub * math.sin(ab * d2r)
    ucR, ucI = uc * math.cos(ac * d2r), uc * math.sin(ac * d2r)

    p1R = uaR + (A_RE * ubR - A_IM * ubI) + (B_RE * ucR - B_IM * ucI)
    p1I = uaI + (A_RE * ubI + A_IM * ubR) + (B_RE * ucI + B_IM * ucR)
    p2R = uaR + (B_RE * ubR - B_IM * ubI) + (A_RE * ucR - A_IM * ucI)
    p2I = uaI + (B_RE * ubI + B_IM * ubR) + (A_RE * ucI + A_IM * ucR)

    u1R, u1I = p1R / 3.0, p1I / 3.0
    u2R, u2I = p2R / 3.0, p2I / 3.0
    u0R, u0I = (uaR + ubR + ucR) / 3.0, (uaI + ubI + ucI) / 3.0

    m1 = math.hypot(u1R, u1I)
    m2 = math.hypot(u2R, u2I)
    m0 = math.hypot(u0R, u0I)
    k2u = (m2 / m1 * 100.0) if m1 > 1.0 else 0.0
    k0u = (m0 / m1 * 100.0) if m1 > 1.0 else 0.0
    # Undefined when there is no negative-sequence component to have an angle.
    phi2 = math.degrees(math.atan2(u2I, u2R)) if m2 > 1e-3 * m1 else float("nan")
    return k2u, k0u, phi2, m1


def reference(ua, aa, ub, ab, uc, ac):
    """Textbook version using complex numbers."""
    a = cmath.exp(1j * math.radians(120))
    Ua = ua * cmath.exp(1j * math.radians(aa))
    Ub = ub * cmath.exp(1j * math.radians(ab))
    Uc = uc * cmath.exp(1j * math.radians(ac))
    U1 = (Ua + a * Ub + a**2 * Uc) / 3
    U2 = (Ua + a**2 * Ub + a * Uc) / 3
    U0 = (Ua + Ub + Uc) / 3
    return (abs(U2) / abs(U1) * 100, abs(U0) / abs(U1) * 100,
            math.degrees(cmath.phase(U2)), abs(U1))


CASES = [
    ("perfectly balanced",            220, 0, 220, -120, 220, 120),
    ("magnitude unbalance 5 V",       225, 0, 220, -120, 215, 120),
    ("ANGULAR only — equal magnitudes", 220, 0, 220, -110, 220, 125),
    ("one phase 10 % low",            220, 0, 198, -120, 220, 120),
    ("combined mag + angle",          230, 0, 210, -117, 218, 123),
    ("severe — phase loss",           220, 0,   5, -120, 220, 120),
    ("zero-sequence present",         230, 0, 230, -120, 200, 120),
]

if __name__ == "__main__":
    print(f"{'case':<34}{'K2U %':>10}{'K0U %':>10}{'phi2':>9}{'  match'}")
    print("-" * 72)
    worst = 0.0
    for name, ua, aa, ub, ab, uc, ac in CASES:
        got = compute_unbalance_as_cpp(ua, aa, ub, ab, uc, ac)
        exp = reference(ua, aa, ub, ab, uc, ac)
        # Compare magnitudes always; compare phi2 only where it is defined.
        err = max(abs(got[0] - exp[0]), abs(got[1] - exp[1]))
        if not math.isnan(got[2]):
            err = max(err, abs(got[2] - exp[2]))
        worst = max(worst, err)
        phi_s = "  n/a  " if math.isnan(got[2]) else f"{got[2]:>7.2f}"
        print(f"{name:<34}{got[0]:>10.4f}{got[1]:>10.4f}{phi_s:>9}"
              f"   {'OK' if err < 1e-9 else 'MISMATCH ' + str(err)}")

    print("-" * 72)
    print(f"worst deviation from the complex-number reference: {worst:.2e}")

    # The case that motivates the whole hardware change.
    k2u, _, _, _ = compute_unbalance_as_cpp(220, 0, 220, -110, 220, 125)
    print()
    print("Equal magnitudes, skewed angles (0 / -110 / +125 deg):")
    print(f"  true K2U                        = {k2u:.3f} %")
    print(f"  what a magnitude-only method reports = 0.000 %   <-- the defect")

    # Sensitivity: how much K2U error does 1 degree of phase error cause?
    print()
    print("Sensitivity of K2U to a phase-angle error on one phase:")
    for d in (0.1, 0.5, 1.0, 2.0):
        k, _, _, _ = compute_unbalance_as_cpp(220, 0, 220, -120 - d, 220, 120)
        print(f"  {d:>4.1f} deg error -> {k:6.4f} % K2U    (rule of thumb: {d/3*math.pi/180*100:6.4f} %)")
    assert worst < 1e-9, "C++ mirror disagrees with the reference implementation"
    print("\nAll checks passed.")
