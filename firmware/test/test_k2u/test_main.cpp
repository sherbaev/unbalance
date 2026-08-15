// Host-side tests for the symmetrical-components math. No hardware needed:
//
//     pio test -e native
//
// These run in about a second and are the cheapest possible way to know the
// measurement is right. Run them before every flash.

#include <unity.h>
#include <cmath>
#include "k2u.h"

static void test_balanced_is_zero() {
  auto r = k2u::compute(220, 0, 220, -120, 220, 120);
  TEST_ASSERT_FLOAT_WITHIN(1e-3, 0.0f, r.k2u);
  TEST_ASSERT_FLOAT_WITHIN(1e-3, 0.0f, r.k0u);
  TEST_ASSERT_FLOAT_WITHIN(1e-2, 220.0f, r.u1);
}

// phi2 has no meaning when there is no negative sequence — it must not come
// back as a plausible-looking number.
static void test_balanced_phi2_is_undefined() {
  auto r = k2u::compute(220, 0, 220, -120, 220, 120);
  TEST_ASSERT_TRUE(std::isnan(r.phi2));
}

static void test_magnitude_unbalance() {
  auto r = k2u::compute(225, 0, 220, -120, 215, 120);
  TEST_ASSERT_FLOAT_WITHIN(1e-3, 1.3122f, r.k2u);
  TEST_ASSERT_FALSE(std::isnan(r.phi2));
}

// THE test. Equal magnitudes, skewed angles: a magnitude-only method reports
// 0 % here. The true answer is 5.17 %, well past the GOST 4 % limit.
static void test_angular_unbalance_is_detected() {
  auto r = k2u::compute(220, 0, 220, -110, 220, 125);
  TEST_ASSERT_FLOAT_WITHIN(1e-2, 5.1719f, r.k2u);
  TEST_ASSERT_EQUAL_STRING("CRITICAL", k2u::classify(r.k2u));
}

static void test_zero_sequence() {
  auto r = k2u::compute(230, 0, 230, -120, 200, 120);
  TEST_ASSERT_FLOAT_WITHIN(1e-3, 4.5455f, r.k2u);
  TEST_ASSERT_FLOAT_WITHIN(1e-3, 4.5455f, r.k0u);
}

// A 1-degree phase error on one channel must move K2U by about 0.58 %. This is
// the sensitivity that sets how precisely the AC-AC adapters have to be
// characterised, so it is worth pinning down in a test.
static void test_one_degree_sensitivity() {
  auto r = k2u::compute(220, 0, 220, -121, 220, 120);
  TEST_ASSERT_FLOAT_WITHIN(2e-3, 0.5818f, r.k2u);
}

static void test_gost_classification() {
  TEST_ASSERT_EQUAL_STRING("NORMAL",   k2u::classify(1.9f));
  TEST_ASSERT_EQUAL_STRING("WARNING",  k2u::classify(2.1f));
  TEST_ASSERT_EQUAL_STRING("CRITICAL", k2u::classify(4.1f));
}

// A dead supply must not divide by zero.
static void test_no_supply_is_safe() {
  auto r = k2u::compute(0, 0, 0, -120, 0, 120);
  TEST_ASSERT_FLOAT_WITHIN(1e-6, 0.0f, r.k2u);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_balanced_is_zero);
  RUN_TEST(test_balanced_phi2_is_undefined);
  RUN_TEST(test_magnitude_unbalance);
  RUN_TEST(test_angular_unbalance_is_detected);
  RUN_TEST(test_zero_sequence);
  RUN_TEST(test_one_degree_sensitivity);
  RUN_TEST(test_gost_classification);
  RUN_TEST(test_no_supply_is_safe);
  return UNITY_END();
}
