#include "openmic/key_controller.h"
#include "openmic/sound_fx.h"
#include "test_macros.h"

void run_sound_and_key_tests() {
  openmic::SoundPlayer player(/*dry_run=*/true);
  TEST_ASSERT(player.is_dry_run());

  openmic::KeyController keys(nullptr, /*dry_run=*/true);
  TEST_ASSERT(!keys.is_muted());
  keys.toggle_muted(/*fire_callback=*/false);
  TEST_ASSERT(keys.is_muted());
}
