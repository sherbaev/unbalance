// =============================================================================
//  K2U node FACTORY-DEFAULT calibration.
//
//  Normally you never edit this file. Calibration is automatic: plug the node into the
//  calibration cable (one phase on L1, L2, L3); it detects the cable, k2u.uz computes the
//  offsets and sends them back, and the node keeps them in its flash (NVS). Values in
//  flash always win over the ones below.
//
//  Offline fallback (no Wi-Fi at the bench): take /k2u/CAL_<date>.csv off the SD card,
//  run tools/angle_zero.py on it (flash menu option 3), which rewrites this file, then
//  send "K2U-CALCLEAR" on the serial port so the flash values are dropped, and reflash.
// =============================================================================
#pragma once

#define CALIB_ID   "uncalibrated"   // e.g. "AZ-20261120"; travels in every packet
#define CALIB_DATE ""               // UTC date of the angle-zero test
#define CALIB_NOTE ""

// ATM90E32 voltage-gain register (one value for all three channels).
// Absolute scale: set from a true-RMS multimeter (angle_zero.py --dmm).
static const unsigned short UGAIN = 36650;   // NOT CALIBRATED for the v1.2 divider yet

// Channel-to-channel magnitude trim relative to channel A (same-phase test). 1.0 = none.
static const float U_TRIM[3] = {1.00000f, 1.00000f, 1.00000f};

// Per-channel voltage-angle offsets (deg) from the same-phase test.
// Reported angle = raw Uangle - ANGLE_OFFSET[phase]. A is the reference (always 0).
static const float ANGLE_OFFSET[3] = {0.000f, 0.000f, 0.000f};
