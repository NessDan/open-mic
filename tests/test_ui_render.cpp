#include "openmic/ui_renderer.h"
#include "test_macros.h"

void run_ui_render_tests() {
  openmic::UiRenderer renderer;
  openmic::UiViewModel vm;
  TEST_ASSERT(openmic::UiRenderer::kLogicalWidth == 680);
  TEST_ASSERT(openmic::UiRenderer::kLogicalHeight == 760);
  TEST_ASSERT(vm.waveform_db.size() == openmic::SharedTelemetry::kWaveformSize);

  std::vector<openmic::UiHitRegion> regions = {
      {openmic::ControlId::MuteToggleBtn, {10.0f, 10.0f, 100.0f, 40.0f}},
  };
  TEST_ASSERT(openmic::UiRenderer::hit_test(regions, 50.0f, 25.0f) ==
              openmic::ControlId::MuteToggleBtn);
  TEST_ASSERT(openmic::UiRenderer::hit_test(regions, 5.0f, 5.0f) == openmic::ControlId::None);
}
