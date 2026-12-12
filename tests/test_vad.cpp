#include "openmic/vad.h"
#include "test_macros.h"

void run_vad_tests() {
  openmic::VadProcessor vad;
  TEST_ASSERT(!vad.is_calibrating());
  TEST_ASSERT_NEAR(vad.calibration_progress(), 0.0f, 1e-5f);
}
