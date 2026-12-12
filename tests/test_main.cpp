#include <cstdio>

#include "test_macros.h"

void run_vad_tests();
void run_config_tests();
void run_sound_and_key_tests();
void run_ui_render_tests();

int main() {
  run_vad_tests();
  run_config_tests();
  run_sound_and_key_tests();
  run_ui_render_tests();

  const int checks = openmic::test::test_checks();
  const int failures = openmic::test::test_failures();
  if (failures > 0) {
    std::fprintf(stderr, "openmic_tests: %d/%d checks FAILED.\n", failures, checks);
    return 1;
  }

  std::printf("openmic_tests: all %d checks PASSED.\n", checks);
  return 0;
}
