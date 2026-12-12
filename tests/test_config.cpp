#include "openmic/config.h"
#include "test_macros.h"

void run_config_tests() {
  openmic::AppConfig cfg;
  TEST_ASSERT(cfg.vad_mode == openmic::VadMode::SmartVoice);
  TEST_ASSERT(cfg.ptt_vk == VK_F13);
  TEST_ASSERT(cfg.mute_vk == 'V');
  TEST_ASSERT(cfg.target_games.size() == 7);
}
