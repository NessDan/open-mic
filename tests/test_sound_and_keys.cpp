#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "openmic/key_controller.h"
#include "openmic/sound_fx.h"
#include "test_macros.h"

namespace {

uint64_t compute_pcm_abs_energy(const std::vector<uint8_t>& wav) {
  if (wav.size() <= 44) {
    return 0;
  }
  uint64_t energy = 0;
  for (size_t i = 44; i + 2 <= wav.size(); i += 2) {
    const auto raw = static_cast<uint16_t>(static_cast<uint16_t>(wav[i]) |
                                           (static_cast<uint16_t>(wav[i + 1]) << 8));
    const auto sample = static_cast<int16_t>(raw);
    energy += static_cast<uint64_t>(std::abs(static_cast<int>(sample)));
  }
  return energy;
}

void test_sound_player_synthesis_and_validation() {
  openmic::SoundPlayer player(/*dry_run=*/true);
  TEST_ASSERT(player.is_dry_run());

  player.configure(/*volume_pct=*/75, /*ptt_click_enabled=*/true);

  const openmic::CueType all_cues[] = {
      openmic::CueType::Unmute,
      openmic::CueType::Mute,
      openmic::CueType::PttOpen,
      openmic::CueType::PttClose,
  };

  for (openmic::CueType cue : all_cues) {
    const auto& bytes = player.wav_bytes(cue);
    TEST_ASSERT(openmic::SoundPlayer::validate_wav_header(bytes));
    TEST_ASSERT(compute_pcm_abs_energy(bytes) > 0);
    // Dry-run play must remain completely silent / no OS playback.
    player.play(cue);
  }

  // Distinct waveforms for Mute vs Unmute and PttOpen vs PttClose.
  TEST_ASSERT(player.wav_bytes(openmic::CueType::Unmute) !=
              player.wav_bytes(openmic::CueType::Mute));
  TEST_ASSERT(player.wav_bytes(openmic::CueType::PttOpen) !=
              player.wav_bytes(openmic::CueType::PttClose));

  // Silent at 0% volume, still valid WAV headers.
  player.configure(/*volume_pct=*/0, /*ptt_click_enabled=*/true);
  for (openmic::CueType cue : all_cues) {
    const auto& bytes = player.wav_bytes(cue);
    TEST_ASSERT(openmic::SoundPlayer::validate_wav_header(bytes));
    TEST_ASSERT(compute_pcm_abs_energy(bytes) == 0);
    player.play(cue);
  }

  // Validation rejects corrupted/malformed WAV headers.
  TEST_ASSERT(!openmic::SoundPlayer::validate_wav_header({}));
  std::vector<uint8_t> bad = openmic::SoundPlayer::synthesize_cue_wav(openmic::CueType::Unmute, 50);
  TEST_ASSERT(openmic::SoundPlayer::validate_wav_header(bad));

  auto bad_riff = bad;
  bad_riff[0] = 'X';
  TEST_ASSERT(!openmic::SoundPlayer::validate_wav_header(bad_riff));

  auto bad_channels = bad;
  bad_channels[22] = 1;  // mono instead of stereo
  TEST_ASSERT(!openmic::SoundPlayer::validate_wav_header(bad_channels));

  auto bad_truncated = bad;
  bad_truncated.pop_back();
  TEST_ASSERT(!openmic::SoundPlayer::validate_wav_header(bad_truncated));
}

void test_cue_stream_mixer_cold_primer_warm_crossfade_and_idle_stop() {
  const auto unmute_wav = openmic::SoundPlayer::synthesize_cue_wav(openmic::CueType::Unmute, 80);
  const auto mute_wav = openmic::SoundPlayer::synthesize_cue_wav(openmic::CueType::Mute, 80);
  const auto ptt_wav = openmic::SoundPlayer::synthesize_cue_wav(openmic::CueType::PttOpen, 80);

  const auto unmute_pcm = openmic::SoundPlayer::wav_bytes_to_float_stereo_48k(unmute_wav);
  const auto mute_pcm = openmic::SoundPlayer::wav_bytes_to_float_stereo_48k(mute_wav);
  const auto ptt_pcm = openmic::SoundPlayer::wav_bytes_to_float_stereo_48k(ptt_wav);

  const size_t unmute_frames = unmute_pcm.size() / 2u;
  const size_t mute_frames = mute_pcm.size() / 2u;
  const size_t ptt_frames = ptt_pcm.size() / 2u;
  TEST_ASSERT(unmute_frames > 7000);  // ~164 ms @ 48 kHz
  TEST_ASSERT(mute_frames > 7500);    // ~172 ms @ 48 kHz
  TEST_ASSERT(ptt_frames > 500);

  // 1. Cold trigger prepends exact 200 ms hardware-wake primer, then outputs 100% of cue samples.
  openmic::CueStreamMixer mixer;
  TEST_ASSERT(openmic::CueStreamMixer::kColdPrimerFrames == 9600u);
  TEST_ASSERT(openmic::CueStreamMixer::kActiveEndpointPrimerFrames == 720u);
  TEST_ASSERT(mixer.trigger(openmic::CueType::Unmute, unmute_pcm.data(), unmute_frames,
                            /*stream_was_cold=*/true, /*endpoint_already_active=*/false));
  TEST_ASSERT(mixer.is_active());
  TEST_ASSERT(mixer.is_playing_primary_cue());

  std::vector<float> primer_out(openmic::CueStreamMixer::kColdPrimerFrames * 2u, 0.0f);
  TEST_ASSERT(mixer.render(primer_out.data(), openmic::CueStreamMixer::kColdPrimerFrames));
  float primer_peak = 0.0f;
  for (float s : primer_out) {
    primer_peak = std::max(primer_peak, std::fabs(s));
  }
  // Primer must be non-zero (wakes DAC/APO) yet strictly sub-audible (<= -70 dBFS).
  TEST_ASSERT(primer_peak > 1e-5f && primer_peak < 5e-4f);

  // Cue frames immediately following the primer must match unmute_pcm sample-for-sample.
  std::vector<float> cue_out(unmute_frames * 2u, 0.0f);
  TEST_ASSERT(mixer.render(cue_out.data(), unmute_frames));
  double max_diff = 0.0;
  for (size_t i = 0; i < cue_out.size(); ++i) {
    max_diff = std::max(max_diff, std::fabs(static_cast<double>(cue_out[i] - unmute_pcm[i])));
  }
  TEST_ASSERT_MSG(max_diff < 1e-6, "Cold cue must play 100% of chime samples after primer");

  // 1b. Cold trigger when endpoint is already active (e.g. game audio running) uses 15 ms primer.
  {
    openmic::CueStreamMixer active_ep_mixer;
    TEST_ASSERT(active_ep_mixer.trigger(openmic::CueType::Mute, mute_pcm.data(), mute_frames,
                                        /*stream_was_cold=*/true,
                                        /*endpoint_already_active=*/true));
    std::vector<float> fast_primer(openmic::CueStreamMixer::kActiveEndpointPrimerFrames * 2u, 0.0f);
    TEST_ASSERT(active_ep_mixer.render(fast_primer.data(),
                                       openmic::CueStreamMixer::kActiveEndpointPrimerFrames));
    std::vector<float> fast_cue_out(mute_frames * 2u, 0.0f);
    TEST_ASSERT(active_ep_mixer.render(fast_cue_out.data(), mute_frames));
    double fast_diff = 0.0;
    for (size_t i = 0; i < fast_cue_out.size(); ++i) {
      fast_diff =
          std::max(fast_diff, std::fabs(static_cast<double>(fast_cue_out[i] - mute_pcm[i])));
    }
    TEST_ASSERT_MSG(fast_diff < 1e-6,
                    "Active-endpoint trigger must play 100% of chime after 15 ms primer");
  }

  // 2. Warm trigger (quick succession) starts cue immediately at frame 0 with click-free crossfade.
  TEST_ASSERT(mixer.trigger(openmic::CueType::Mute, mute_pcm.data(), mute_frames,
                            /*stream_was_cold=*/false));
  TEST_ASSERT(mixer.is_playing_primary_cue());

  // PTT micro-pip must NOT interrupt an active Mute chime!
  TEST_ASSERT(!mixer.trigger(openmic::CueType::PttOpen, ptt_pcm.data(), ptt_frames,
                             /*stream_was_cold=*/false));

  // Render first 512 frames of Mute, then immediately re-trigger Unmute warm to test crossfade.
  std::vector<float> chunk(512u * 2u, 0.0f);
  TEST_ASSERT(mixer.render(chunk.data(), 512));
  const float prev_l = chunk[(512u - 1u) * 2u];
  TEST_ASSERT(mixer.trigger(openmic::CueType::Unmute, unmute_pcm.data(), unmute_frames,
                            /*stream_was_cold=*/false));
  std::vector<float> xfade_out(256u * 2u, 0.0f);
  TEST_ASSERT(mixer.render(xfade_out.data(), 256));
  float max_step = std::fabs(xfade_out[0] - prev_l);
  for (size_t i = 1; i < 256; ++i) {
    max_step = std::max(max_step, std::fabs(xfade_out[i * 2u] - xfade_out[(i - 1) * 2u]));
  }
  TEST_ASSERT_MSG(max_step < 0.15f, "Warm re-trigger crossfade must avoid click discontinuities");

  // 3. Drain remaining cue + 5.0 s warm-hold window -> must cleanly signal auto-stop at pure 0.0f.
  std::vector<float> block(4800u * 2u, 0.0f);  // 100 ms blocks
  bool running = true;
  int blocks = 0;
  while (running && blocks < 80) {
    running = mixer.render(block.data(), 4800);
    ++blocks;
  }
  TEST_ASSERT_MSG(!running, "Mixer must auto-stop after 5.0 s warm-hold drain");
  TEST_ASSERT(blocks >= 48 && blocks <= 60);
  // Final drained samples must be exact 0.0f so hardware stops silently.
  for (size_t i = block.size() - 256; i < block.size(); ++i) {
    TEST_ASSERT(block[i] == 0.0f);
  }

  // 4. Studio keep-warm mode: activates idle keep-alive indefinitely (> 7.0 s), plays Test Cue
  // at frame 0 with zero cold primer, and drains to 0.0f promptly (<= 500 ms) once turned off.
  {
    openmic::CueStreamMixer warm_mixer;
    warm_mixer.set_keep_warm(true);
    TEST_ASSERT(warm_mixer.is_keep_warm());
    TEST_ASSERT(warm_mixer.is_active());

    for (int i = 0; i < 75; ++i) {
      TEST_ASSERT(warm_mixer.render(block.data(), 4800));
    }
    TEST_ASSERT(warm_mixer.is_active());

    TEST_ASSERT(warm_mixer.trigger(openmic::CueType::Mute, mute_pcm.data(), mute_frames,
                                   /*stream_was_cold=*/false));
    std::vector<float> warm_cue(mute_frames * 2u, 0.0f);
    TEST_ASSERT(warm_mixer.render(warm_cue.data(), mute_frames));
    // After the 2.5 ms crossfade, remaining cue samples must match mute_pcm identically.
    double tail_diff = 0.0;
    const size_t xfade_end = openmic::CueStreamMixer::kCrossfadeFrames * 2u;
    for (size_t i = xfade_end; i < warm_cue.size(); ++i) {
      tail_diff = std::max(tail_diff, std::fabs(static_cast<double>(warm_cue[i] - mute_pcm[i])));
    }
    TEST_ASSERT_MSG(tail_diff < 1e-6,
                    "Warm-kept Studio Test Cue must start immediately at frame 0");

    // Closing / minimizing Studio disables keep_warm -> drains to 0.0f within <= 500 ms.
    warm_mixer.set_keep_warm(false);
    TEST_ASSERT(!warm_mixer.is_keep_warm());
    bool still_running = true;
    int drain_blocks = 0;
    while (still_running && drain_blocks < 10) {
      still_running = warm_mixer.render(block.data(), 4800);
      ++drain_blocks;
    }
    TEST_ASSERT_MSG(!still_running && drain_blocks <= 5,
                    "Disabling keep-warm must drain and stop within <= 500 ms");
    for (size_t i = block.size() - 256; i < block.size(); ++i) {
      TEST_ASSERT(block[i] == 0.0f);
    }

    // Dry-run SoundPlayer set_keep_warm and set_standby must remain completely silent / safe.
    openmic::SoundPlayer dry_player(/*dry_run=*/true);
    TEST_ASSERT(!dry_player.is_standby());
    dry_player.set_keep_warm(true);
    dry_player.play(openmic::CueType::Mute);
    dry_player.set_keep_warm(false);

    openmic::SoundPlayer standby_player(/*dry_run=*/true, /*initial_standby=*/true);
    TEST_ASSERT(standby_player.is_dry_run());
    TEST_ASSERT(standby_player.is_standby());
    standby_player.play(openmic::CueType::Mute);
    standby_player.set_standby(false);
    TEST_ASSERT(!standby_player.is_standby());
    standby_player.set_standby(true);
    TEST_ASSERT(standby_player.is_standby());
  }
}

struct SentKeyEvent {
  uint32_t vk = 0;
  bool down = false;
};

void test_key_controller_target_game_ptt_edges() {
  std::vector<SentKeyEvent> sent;
  openmic::KeyController keys(
      [&](uint32_t vk, bool down) {
        sent.push_back(SentKeyEvent{vk, down});
      },
      /*dry_run=*/true);

  TEST_ASSERT(!keys.start_hooks());

  int ptt_cb_count = 0;
  bool last_ptt = false;
  int focus_cb_count = 0;
  bool last_focus_target = false;
  std::wstring last_focus_exe;
  keys.set_callbacks(
      nullptr,
      [&](bool tx) {
        ++ptt_cb_count;
        last_ptt = tx;
      },
      [&](bool is_target, const std::wstring& exe) {
        ++focus_cb_count;
        last_focus_target = is_target;
        last_focus_exe = exe;
      });

  openmic::AppConfig cfg;
  cfg.ptt_vk = VK_F13;
  cfg.mute_vk = 'V';
  cfg.focus_scope = openmic::FocusScope::TargetGamesOnly;
  keys.apply_config(cfg);

  // Not focused on target game yet -> voice must not press PTT.
  keys.set_voice_active(true);
  TEST_ASSERT(!keys.is_transmitting());
  TEST_ASSERT(sent.empty());

  // Focus target game (case-insensitive + full path check).
  TEST_ASSERT(openmic::KeyController::exe_matches_target_list(L"Deadlock.EXE", cfg.target_games));
  TEST_ASSERT(
      openmic::KeyController::exe_matches_target_list(L"C:\\Steam\\cs2.exe", cfg.target_games));
  TEST_ASSERT(!openmic::KeyController::exe_matches_target_list(L"chrome.exe", cfg.target_games));

  keys.set_focused_exe_for_test(L"deadlock.exe");
  TEST_ASSERT(keys.is_target_focused());
  TEST_ASSERT(focus_cb_count == 1 && last_focus_target && last_focus_exe == L"deadlock.exe");
  TEST_ASSERT(keys.is_transmitting());
  TEST_ASSERT(sent.size() == 1 && sent[0].vk == VK_F13 && sent[0].down);
  TEST_ASSERT(ptt_cb_count == 1 && last_ptt);

  // Repeated true must not emit duplicate DOWN.
  keys.set_voice_active(true);
  TEST_ASSERT(sent.size() == 1);

  // Voice off emits single UP.
  keys.set_voice_active(false);
  TEST_ASSERT(!keys.is_transmitting());
  TEST_ASSERT(sent.size() == 2 && sent[1].vk == VK_F13 && !sent[1].down);
  TEST_ASSERT(ptt_cb_count == 2 && !last_ptt);

  // Focus loss while transmitting releases PTT immediately.
  keys.set_voice_active(true);
  TEST_ASSERT(keys.is_transmitting());
  TEST_ASSERT(sent.size() == 3 && sent[2].vk == VK_F13 && sent[2].down);

  keys.set_focused_exe_for_test(L"chrome.exe");
  TEST_ASSERT(!keys.is_target_focused());
  TEST_ASSERT(!keys.is_transmitting());
  TEST_ASSERT(sent.size() == 4 && sent[3].vk == VK_F13 && !sent[3].down);
  TEST_ASSERT(focus_cb_count == 2 && !last_focus_target && last_focus_exe == L"chrome.exe");
}

void test_key_controller_same_key_intercept() {
  std::vector<SentKeyEvent> sent;
  openmic::KeyController keys(
      [&](uint32_t vk, bool down) {
        sent.push_back(SentKeyEvent{vk, down});
      },
      /*dry_run=*/true);

  int mute_cb_count = 0;
  bool last_muted = false;
  keys.set_callbacks(
      [&](bool m) {
        ++mute_cb_count;
        last_muted = m;
      },
      nullptr, nullptr);

  openmic::AppConfig cfg;
  cfg.ptt_vk = 'V';
  cfg.mute_vk = 'V';
  cfg.swallow_mute_key = true;
  cfg.focus_scope = openmic::FocusScope::TargetGamesOnly;
  keys.apply_config(cfg);

  keys.set_focused_exe_for_test(L"deadlock.exe");
  keys.set_voice_active(true);
  TEST_ASSERT(keys.is_transmitting());
  TEST_ASSERT(sent.size() == 1 && sent[0].vk == 'V' && sent[0].down);

  // Synthetic / injected events must be ignored completely.
  openmic::KeyEventInput injected_flag_ev;
  injected_flag_ev.vk = 'V';
  injected_flag_ev.is_down = true;
  injected_flag_ev.is_injected = true;
  TEST_ASSERT(!keys.handle_key_event(injected_flag_ev));
  TEST_ASSERT(!keys.is_muted());
  TEST_ASSERT(keys.is_transmitting());

  openmic::KeyEventInput tagged_ev;
  tagged_ev.vk = 'V';
  tagged_ev.is_down = true;
  tagged_ev.is_injected = false;
  tagged_ev.extra_info = openmic::kOpenMicInjectedTag;
  TEST_ASSERT(!keys.handle_key_event(tagged_ev));
  TEST_ASSERT(!keys.is_muted());
  TEST_ASSERT(keys.is_transmitting());

  // Physical 'V' down -> toggles mute ON, releases synthetic 'V', swallows tap.
  openmic::KeyEventInput phys_down;
  phys_down.vk = 'V';
  phys_down.is_down = true;
  TEST_ASSERT(keys.handle_key_event(phys_down));
  TEST_ASSERT(keys.is_muted());
  TEST_ASSERT(!keys.is_transmitting());
  TEST_ASSERT(mute_cb_count == 1 && last_muted);
  TEST_ASSERT(sent.size() == 2 && sent[1].vk == 'V' && !sent[1].down);

  // Key-repeat down while physically held -> suppressed, still swallowed, no second toggle.
  TEST_ASSERT(keys.handle_key_event(phys_down));
  TEST_ASSERT(keys.is_muted());
  TEST_ASSERT(mute_cb_count == 1);

  // Physical 'V' up -> swallowed, clears held state.
  openmic::KeyEventInput phys_up;
  phys_up.vk = 'V';
  phys_up.is_down = false;
  TEST_ASSERT(keys.handle_key_event(phys_up));
  TEST_ASSERT(keys.is_muted());

  // Next physical tap unmutes and resumes PTT (since voice is still active).
  TEST_ASSERT(keys.handle_key_event(phys_down));
  TEST_ASSERT(!keys.is_muted());
  TEST_ASSERT(keys.is_transmitting());
  TEST_ASSERT(mute_cb_count == 2 && !last_muted);
  TEST_ASSERT(sent.size() == 3 && sent[2].vk == 'V' && sent[2].down);
  TEST_ASSERT(keys.handle_key_event(phys_up));
}

void test_key_controller_focus_scope_gates_all_mute_keys() {
  std::vector<SentKeyEvent> sent;
  openmic::KeyController keys(
      [&](uint32_t vk, bool down) {
        sent.push_back(SentKeyEvent{vk, down});
      },
      /*dry_run=*/true);

  openmic::AppConfig cfg;
  cfg.ptt_vk = VK_F13;
  cfg.mute_vk = 'V';
  cfg.swallow_mute_key = true;
  cfg.focus_scope = openmic::FocusScope::TargetGamesOnly;
  keys.apply_config(cfg);

  // In chrome.exe under TargetGamesOnly, printable 'V', modifier LShift, and Mouse4 must all
  // pass through without toggling mute.
  keys.set_focused_exe_for_test(L"chrome.exe");
  TEST_ASSERT(!keys.is_target_focused());

  openmic::KeyEventInput v_down{'V', true, false, 0, 100};
  openmic::KeyEventInput v_up{'V', false, false, 0, 120};
  TEST_ASSERT(!keys.handle_key_event(v_down));
  TEST_ASSERT(!keys.handle_key_event(v_up));
  TEST_ASSERT(!keys.is_muted());

  cfg.mute_vk = VK_LSHIFT;
  keys.apply_config(cfg);
  openmic::KeyEventInput shift_down{VK_LSHIFT, true, false, 0, 150};
  openmic::KeyEventInput shift_up{VK_LSHIFT, false, false, 0, 170};
  TEST_ASSERT(!keys.handle_key_event(shift_down));
  TEST_ASSERT(!keys.handle_key_event(shift_up));
  TEST_ASSERT(!keys.is_muted());

  cfg.mute_vk = VK_XBUTTON1;
  keys.apply_config(cfg);
  openmic::KeyEventInput m4_down{VK_XBUTTON1, true, false, 0, 200};
  openmic::KeyEventInput m4_up{VK_XBUTTON1, false, false, 0, 220};
  TEST_ASSERT(!keys.handle_key_event(m4_down));
  TEST_ASSERT(!keys.handle_key_event(m4_up));
  TEST_ASSERT(!keys.is_muted());

  // Focusing project8.exe (Deadlock) enables LShift mute toggle, and releasing after alt-tab
  // cleanly clears the physical down latch.
  cfg.mute_vk = VK_LSHIFT;
  keys.apply_config(cfg);
  keys.set_focused_exe_for_test(L"project8.exe");
  TEST_ASSERT(keys.is_target_focused());
  TEST_ASSERT(keys.handle_key_event(shift_down));
  TEST_ASSERT(keys.is_muted());
  keys.set_focused_exe_for_test(L"chrome.exe");
  TEST_ASSERT(keys.handle_key_event(shift_up));
  TEST_ASSERT(keys.is_muted());

  // Returning to project8.exe allows next LShift tap to unmute.
  keys.set_focused_exe_for_test(L"project8.exe");
  TEST_ASSERT(keys.handle_key_event(shift_down));
  TEST_ASSERT(!keys.is_muted());
  TEST_ASSERT(keys.handle_key_event(shift_up));

  // Switching to Global scope allows LShift to toggle mute in chrome.exe.
  cfg.focus_scope = openmic::FocusScope::Global;
  keys.apply_config(cfg);
  keys.set_focused_exe_for_test(L"chrome.exe");
  TEST_ASSERT(keys.handle_key_event(shift_down));
  TEST_ASSERT(keys.is_muted());
  TEST_ASSERT(keys.handle_key_event(shift_up));
}

void test_key_controller_chat_guard_and_cough_mute() {
  std::vector<SentKeyEvent> sent;
  openmic::KeyController keys(
      [&](uint32_t vk, bool down) {
        sent.push_back(SentKeyEvent{vk, down});
      },
      /*dry_run=*/true);

  // 1) Chat-Guard active on printable PTT 'V'.
  openmic::AppConfig cfg;
  cfg.ptt_vk = 'V';
  cfg.mute_vk = VK_XBUTTON1;
  cfg.cough_mute_vk = VK_XBUTTON2;
  cfg.chat_guard_enter = true;
  cfg.focus_scope = openmic::FocusScope::TargetGamesOnly;
  keys.apply_config(cfg);

  keys.set_focused_exe_for_test(L"deadlock.exe");
  keys.set_voice_active(true, 1000);
  TEST_ASSERT(keys.is_transmitting());
  TEST_ASSERT(sent.size() == 1 && sent[0].vk == 'V' && sent[0].down);

  // Enter pauses chat without swallowing Enter and releases PTT.
  openmic::KeyEventInput enter_down{VK_RETURN, true, false, 0, 1000};
  TEST_ASSERT(!keys.handle_key_event(enter_down));
  TEST_ASSERT(keys.is_chat_paused());
  TEST_ASSERT(!keys.is_transmitting());
  TEST_ASSERT(sent.size() == 2 && sent[1].vk == 'V' && !sent[1].down);

  // Before 15,000 ms expiry, voice stays paused.
  keys.set_voice_active(true, 15999);
  TEST_ASSERT(keys.is_chat_paused());
  TEST_ASSERT(!keys.is_transmitting());

  // At >= 15,000 ms, auto-expires and resumes PTT.
  keys.set_voice_active(true, 16000);
  TEST_ASSERT(!keys.is_chat_paused());
  TEST_ASSERT(keys.is_transmitting());
  TEST_ASSERT(sent.size() == 3 && sent[2].vk == 'V' && sent[2].down);

  // Enter pauses again; Escape clears without swallowing Escape.
  openmic::KeyEventInput enter2{VK_RETURN, true, false, 0, 20000};
  TEST_ASSERT(!keys.handle_key_event(enter2));
  TEST_ASSERT(keys.is_chat_paused());
  TEST_ASSERT(!keys.is_transmitting());

  openmic::KeyEventInput esc_down{VK_ESCAPE, true, false, 0, 20500};
  TEST_ASSERT(!keys.handle_key_event(esc_down));
  TEST_ASSERT(!keys.is_chat_paused());
  TEST_ASSERT(keys.is_transmitting());

  // 2) Cough hold-to-mute releases PTT while held and resumes on release.
  openmic::KeyEventInput cough_down{VK_XBUTTON2, true, false, 0, 21000};
  openmic::KeyEventInput cough_up{VK_XBUTTON2, false, false, 0, 21500};
  TEST_ASSERT(!keys.handle_key_event(cough_down));
  TEST_ASSERT(keys.is_cough_muted());
  TEST_ASSERT(!keys.is_transmitting());

  TEST_ASSERT(!keys.handle_key_event(cough_up));
  TEST_ASSERT(!keys.is_cough_muted());
  TEST_ASSERT(keys.is_transmitting());

  // 3) Chat-Guard is IGNORED when PTT is non-printable (VK_F13).
  cfg.ptt_vk = VK_F13;
  keys.apply_config(cfg);
  TEST_ASSERT(keys.is_transmitting());
  openmic::KeyEventInput enter3{VK_RETURN, true, false, 0, 22000};
  TEST_ASSERT(!keys.handle_key_event(enter3));
  TEST_ASSERT(!keys.is_chat_paused());
  TEST_ASSERT(keys.is_transmitting());
}

void test_key_controller_capture_and_helpers() {
  std::vector<SentKeyEvent> sent;
  openmic::KeyController keys(
      [&](uint32_t vk, bool down) {
        sent.push_back(SentKeyEvent{vk, down});
      },
      /*dry_run=*/true);

  uint32_t captured_vk = 0;
  keys.begin_key_capture([&](uint32_t vk) { captured_vk = vk; });
  TEST_ASSERT(keys.is_capturing_key());

  // Escape cancels capture and swallows Escape without invoking callback.
  openmic::KeyEventInput esc{VK_ESCAPE, true, false, 0, 100};
  TEST_ASSERT(keys.handle_key_event(esc));
  TEST_ASSERT(!keys.is_capturing_key());
  TEST_ASSERT(captured_vk == 0);

  // Real key capture swallows key and invokes callback.
  keys.begin_key_capture([&](uint32_t vk) { captured_vk = vk; });
  openmic::KeyEventInput f15{VK_F15, true, false, 0, 200};
  TEST_ASSERT(keys.handle_key_event(f15));
  TEST_ASSERT(!keys.is_capturing_key());
  TEST_ASSERT(captured_vk == VK_F15);

  // Dry-run bind helper countdown taps configured PTT via mock sender.
  openmic::AppConfig cfg;
  cfg.ptt_vk = VK_F16;
  keys.apply_config(cfg);
  std::vector<int> ticks;
  bool bind_done = false;
  keys.trigger_bind_helper_countdown(
      3, [&](int rem) { ticks.push_back(rem); }, [&]() { bind_done = true; });
  TEST_ASSERT(bind_done);
  TEST_ASSERT(ticks.size() == 3 && ticks[0] == 3 && ticks[1] == 2 && ticks[2] == 1);
  TEST_ASSERT(sent.size() == 2 && sent[0].vk == VK_F16 && sent[0].down && sent[1].vk == VK_F16 &&
              !sent[1].down);

  // Dry-run add focused game helper returns focused exe.
  keys.set_focused_exe_for_test(L"r5apex.exe");
  std::wstring captured_exe;
  keys.trigger_add_focused_game_countdown(2, nullptr,
                                          [&](const std::wstring& exe) { captured_exe = exe; });
  TEST_ASSERT(captured_exe == L"r5apex.exe");
}

void test_fullscreen_game_detection_and_scope() {
  using openmic::FullscreenCandidateInfo;

  // 1. Pure Win32 candidate geometry & exclusion tests.
  {
    // Borderless fullscreen 2560x1440 game -> true.
    FullscreenCandidateInfo borderless;
    borderless.is_visible = true;
    borderless.client_screen_rect = {0, 0, 2560, 1440};
    borderless.monitor_rect = {0, 0, 2560, 1440};
    borderless.class_name = L"SDL_app";
    borderless.exe_name = L"newindiegame.exe";
    TEST_ASSERT(openmic::KeyController::is_fullscreen_game_candidate(borderless));

    // 4:3 stretched exclusive D3D fullscreen (e.g. CS2) -> true.
    FullscreenCandidateInfo exclusive_d3d = borderless;
    exclusive_d3d.client_screen_rect = {0, 0, 1280, 960};
    exclusive_d3d.d3d_exclusive_fullscreen = true;
    exclusive_d3d.exe_name = L"cs2.exe";
    TEST_ASSERT(openmic::KeyController::is_fullscreen_game_candidate(exclusive_d3d));

    // Windows Desktop Progman / WorkerW / explorer.exe -> false even when covering 2560x1440!
    FullscreenCandidateInfo desktop_progman = borderless;
    desktop_progman.class_name = L"Progman";
    desktop_progman.exe_name = L"explorer.exe";
    TEST_ASSERT(!openmic::KeyController::is_fullscreen_game_candidate(desktop_progman));

    FullscreenCandidateInfo desktop_worker = borderless;
    desktop_worker.class_name = L"WorkerW";
    desktop_worker.exe_name = L"";
    TEST_ASSERT(!openmic::KeyController::is_fullscreen_game_candidate(desktop_worker));

    // Standard maximized app with normal taskbar (1920x1032 on 1920x1080) -> false.
    FullscreenCandidateInfo max_normal;
    max_normal.is_visible = true;
    max_normal.has_caption = true;
    max_normal.is_maximized = true;
    max_normal.client_screen_rect = {0, 32, 1920, 1032};
    max_normal.monitor_rect = {0, 0, 1920, 1080};
    max_normal.exe_name = L"someapp.exe";
    TEST_ASSERT(!openmic::KeyController::is_fullscreen_game_candidate(max_normal));

    // Maximized titled app on auto-hide taskbar -> false.
    FullscreenCandidateInfo max_autohide = max_normal;
    max_autohide.client_screen_rect = {0, 0, 1920, 1080};
    TEST_ASSERT(!openmic::KeyController::is_fullscreen_game_candidate(max_autohide));

    // F11 fullscreen browsers, Discord, media players, launchers/IDEs, and OpenMic -> false.
    for (const wchar_t* non_game :
         {L"chrome.exe", L"msedge.exe", L"firefox.exe", L"discord.exe", L"vlc.exe", L"code.exe",
          L"open-mic.exe", L"antigravity.exe", L"steamwebhelper.exe", L"systemsettings.exe"}) {
      FullscreenCandidateInfo app = borderless;
      app.exe_name = non_game;
      TEST_ASSERT(!openmic::KeyController::is_fullscreen_game_candidate(app));
    }

    // Captioned windowed app on Monitor 2 while D3D fullscreen runs on Monitor 1 -> false.
    FullscreenCandidateInfo second_mon_windowed;
    second_mon_windowed.is_visible = true;
    second_mon_windowed.has_caption = true;
    second_mon_windowed.d3d_exclusive_fullscreen = true;
    second_mon_windowed.client_screen_rect = {100, 100, 1380, 820};
    second_mon_windowed.monitor_rect = {0, 0, 1920, 1080};
    second_mon_windowed.exe_name = L"utilityapp.exe";
    TEST_ASSERT(!openmic::KeyController::is_fullscreen_game_candidate(second_mon_windowed));

    // Windowed game (1280x720 on 1920x1080) -> false.
    FullscreenCandidateInfo windowed;
    windowed.is_visible = true;
    windowed.client_screen_rect = {100, 100, 1380, 820};
    windowed.monitor_rect = {0, 0, 1920, 1080};
    windowed.exe_name = L"project8.exe";
    TEST_ASSERT(!openmic::KeyController::is_fullscreen_game_candidate(windowed));
  }

  // 2. FocusScope::Fullscreen runtime PTT, LShift mute gating, and scope_active transitions.
  {
    std::vector<SentKeyEvent> sent;
    openmic::KeyController keys(
        [&](uint32_t vk, bool down) {
          sent.push_back(SentKeyEvent{vk, down});
        },
        /*dry_run=*/true);

    bool last_scope = false;
    std::wstring last_exe;
    keys.set_callbacks(nullptr, nullptr, [&](bool scope_ok, const std::wstring& exe) {
      last_scope = scope_ok;
      last_exe = exe;
    });

    openmic::AppConfig cfg;
    cfg.ptt_vk = VK_F13;
    cfg.mute_vk = VK_LSHIFT;
    cfg.swallow_mute_key = false;
    cfg.focus_scope = openmic::FocusScope::Fullscreen;
    keys.apply_config(cfg);

    // On desktop / windowed app: scope inactive, voice won't transmit, LShift won't toggle mute.
    keys.set_focused_window_for_test(L"explorer.exe", false);
    TEST_ASSERT(!keys.is_scope_active());
    TEST_ASSERT(!keys.is_fullscreen_focused());
    TEST_ASSERT(!last_scope && last_exe == L"explorer.exe");

    keys.set_voice_active(true);
    TEST_ASSERT(!keys.is_transmitting());
    TEST_ASSERT(sent.empty());

    openmic::KeyEventInput shift_down{VK_LSHIFT, true, false, 0, 100};
    openmic::KeyEventInput shift_up{VK_LSHIFT, false, false, 0, 120};
    TEST_ASSERT(!keys.handle_key_event(shift_down));
    TEST_ASSERT(!keys.handle_key_event(shift_up));
    TEST_ASSERT(!keys.is_muted());

    // Focus any fullscreen/borderless game (even one NOT in target_games!) -> scope active!
    keys.set_focused_window_for_test(L"helldivers2.exe", true);
    TEST_ASSERT(keys.is_scope_active());
    TEST_ASSERT(keys.is_fullscreen_focused());
    TEST_ASSERT(last_scope && last_exe == L"helldivers2.exe");
    TEST_ASSERT(keys.is_transmitting());
    TEST_ASSERT(sent.size() == 1 && sent[0].vk == VK_F13 && sent[0].down);

    // Physical LShift inside the fullscreen game toggles mute ON and releases PTT.
    TEST_ASSERT(!keys.handle_key_event(shift_down));  // swallow_mute_key == false
    TEST_ASSERT(keys.is_muted());
    TEST_ASSERT(!keys.is_transmitting());
    TEST_ASSERT(sent.size() == 2 && sent[1].vk == VK_F13 && !sent[1].down);
    TEST_ASSERT(!keys.handle_key_event(shift_up));

    // Alt-tab back to desktop -> scope_active immediately drops to false (HUD hides!).
    keys.set_focused_window_for_test(L"explorer.exe", false);
    TEST_ASSERT(!keys.is_scope_active());
    TEST_ASSERT(!keys.is_fullscreen_focused());
    TEST_ASSERT(!last_scope && last_exe == L"explorer.exe");
    // LShift on desktop still does NOT toggle mute.
    TEST_ASSERT(!keys.handle_key_event(shift_down));
    TEST_ASSERT(!keys.handle_key_event(shift_up));
    TEST_ASSERT(keys.is_muted());
  }
}

void test_game_session_latch_and_dynamic_input_hooks() {
  std::vector<SentKeyEvent> sent;
  openmic::KeyController keys(
      [&](uint32_t vk, bool down) {
        sent.push_back(SentKeyEvent{vk, down});
      },
      /*dry_run=*/true);

  int focus_cb_count = 0;
  bool last_scope = false;
  std::wstring last_exe;
  keys.set_callbacks(nullptr, nullptr, [&](bool scope_ok, const std::wstring& exe) {
    ++focus_cb_count;
    last_scope = scope_ok;
    last_exe = exe;
  });

  openmic::AppConfig cfg;
  cfg.ptt_vk = VK_F13;
  cfg.mute_vk = 'V';
  cfg.cough_mute_vk = 0;
  cfg.focus_scope = openmic::FocusScope::Fullscreen;
  keys.apply_config(cfg);

  // Desktop standby: no scope, no active game session, and zero input hooks demanded.
  keys.set_focused_window_for_test(L"explorer.exe", false);
  TEST_ASSERT(!keys.is_scope_active());
  TEST_ASSERT(!keys.is_game_session_active());
  TEST_ASSERT(keys.is_focused_excluded_desktop_app());
  TEST_ASSERT(!keys.is_keyboard_hook_desired());
  TEST_ASSERT(!keys.is_mouse_hook_desired());

  // Windowed target game under FocusScope::Fullscreen activates scope, latches game session,
  // and demands WH_KEYBOARD_LL (without WH_MOUSE_LL).
  keys.set_focused_window_for_test(L"project8.exe", false);
  TEST_ASSERT(keys.is_target_focused());
  TEST_ASSERT(!keys.is_fullscreen_focused());
  TEST_ASSERT(keys.is_scope_active());
  TEST_ASSERT(keys.is_game_session_active());
  TEST_ASSERT(!keys.is_focused_excluded_desktop_app());
  TEST_ASSERT(keys.is_keyboard_hook_desired());
  TEST_ASSERT(!keys.is_mouse_hook_desired());

  keys.set_voice_active(true);
  TEST_ASSERT(keys.is_transmitting());
  TEST_ASSERT(sent.size() == 1 && sent[0].vk == VK_F13 && sent[0].down);

  // Alt-tab to chrome.exe while project8.exe is still running:
  // foreground scope & PTT drop immediately, 'V' passes through, while game session stays warm.
  keys.set_focused_window_for_test(L"chrome.exe", false);
  TEST_ASSERT(!keys.is_scope_active());
  TEST_ASSERT(!keys.is_transmitting());
  TEST_ASSERT(sent.size() == 2 && sent[1].vk == VK_F13 && !sent[1].down);
  TEST_ASSERT(keys.is_focused_excluded_desktop_app());
  TEST_ASSERT(keys.is_game_session_active());
  TEST_ASSERT(keys.is_keyboard_hook_desired());

  openmic::KeyEventInput v_down{'V', true, false, 0, 100};
  openmic::KeyEventInput v_up{'V', false, false, 0, 120};
  TEST_ASSERT(!keys.handle_key_event(v_down));
  TEST_ASSERT(!keys.handle_key_event(v_up));
  TEST_ASSERT(!keys.is_muted());

  // Simulating game process exit clears game session, drops keyboard hook demand, and notifies.
  const int before_exit_cb = focus_cb_count;
  keys.clear_latched_game_for_test();
  TEST_ASSERT(!keys.is_game_session_active());
  TEST_ASSERT(!keys.is_keyboard_hook_desired());
  TEST_ASSERT(!keys.is_mouse_hook_desired());
  TEST_ASSERT(focus_cb_count == before_exit_cb + 1);
  TEST_ASSERT(!last_scope && last_exe == L"chrome.exe");

  // Mouse-bound mute key + key capture demand transitions.
  cfg.mute_vk = VK_XBUTTON1;
  keys.apply_config(cfg);
  TEST_ASSERT(!keys.is_keyboard_hook_desired());
  TEST_ASSERT(!keys.is_mouse_hook_desired());

  keys.begin_key_capture([](uint32_t) {});
  TEST_ASSERT(keys.is_keyboard_hook_desired());
  TEST_ASSERT(keys.is_mouse_hook_desired());
  keys.cancel_key_capture();
  TEST_ASSERT(!keys.is_keyboard_hook_desired());
  TEST_ASSERT(!keys.is_mouse_hook_desired());

  // Unknown fullscreen game latches under Fullscreen and demands mouse hook (not keyboard hook).
  keys.set_focused_window_for_test(L"helldivers2.exe", true);
  TEST_ASSERT(keys.is_scope_active());
  TEST_ASSERT(keys.is_game_session_active());
  TEST_ASSERT(!keys.is_keyboard_hook_desired());
  TEST_ASSERT(keys.is_mouse_hook_desired());

  // Switching scope to TargetGamesOnly clears incompatible non-target latch immediately.
  keys.set_focused_window_for_test(L"explorer.exe", false);
  TEST_ASSERT(keys.is_game_session_active());
  cfg.focus_scope = openmic::FocusScope::TargetGamesOnly;
  keys.apply_config(cfg);
  TEST_ASSERT(!keys.is_game_session_active());
  TEST_ASSERT(!keys.is_mouse_hook_desired());

  // Switching to Global scope keeps session and bound mouse hook active everywhere.
  cfg.focus_scope = openmic::FocusScope::Global;
  keys.apply_config(cfg);
  TEST_ASSERT(keys.is_scope_active());
  TEST_ASSERT(keys.is_game_session_active());
  TEST_ASSERT(!keys.is_keyboard_hook_desired());
  TEST_ASSERT(keys.is_mouse_hook_desired());
}

}  // namespace

void run_sound_and_key_tests() {
  test_sound_player_synthesis_and_validation();
  test_cue_stream_mixer_cold_primer_warm_crossfade_and_idle_stop();
  test_key_controller_target_game_ptt_edges();
  test_key_controller_same_key_intercept();
  test_key_controller_focus_scope_gates_all_mute_keys();
  test_key_controller_chat_guard_and_cough_mute();
  test_key_controller_capture_and_helpers();
  test_fullscreen_game_detection_and_scope();
  test_game_session_latch_and_dynamic_input_hooks();
}
