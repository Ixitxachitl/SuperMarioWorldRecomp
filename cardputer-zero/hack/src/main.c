/* A converted hack: identity and hooks. The engine runs it like the console
 * would, as nothing here may rely on where the original keeps its code. */
#include "desktop/host_main.h"
#include "snesrecomp_rom_identity.h"
#include "beam_frame_driver.h"
#include "common_cpu_infra.h"
#include "second_screen.h"

static const RtlGameInfo game_info = {
  .title = "smwhack",
  .run_frame = snes_beam_frame_driver_run_frame,
  .draw_ppu_frame = snes_beam_frame_driver_draw_ppu_frame,
  .save_name_prefix = "save",
  .session_reset = snes_beam_frame_driver_reset,
  .hardware_reset = snes_beam_frame_driver_reset,
  .state_save_extra = snes_beam_frame_driver_state_save,
  .state_load_extra = snes_beam_frame_driver_state_load,
  .on_state_loaded = snes_beam_frame_driver_state_loaded,
  .snapshot_guard_identity = snes_beam_frame_driver_state_identity,
  .snapshot_preflight = snes_beam_frame_driver_state_preflight,
};
static void after(const SnesDesktopHostFrameStats *stats) {
  (void)stats;
  SecondScreenPoll();
}
int main(int argc, char **argv) {
  static const SnesDesktopHostGame game = {
    .display_name = SNESRECOMP_GAME_NAME, .window_title = SNESRECOMP_GAME_NAME,
    .launcher_title = SNESRECOMP_GAME_NAME,
    .region = "USA",
    .rom_file = SNESRECOMP_ROM_FILE, .expected_sha256_hex = SNESRECOMP_ROM_EXPECTED_SHA256,
    .expected_crc32_hex = SNESRECOMP_ROM_EXPECTED_CRC32, .game_id = SNESRECOMP_ROM_GAME_ID,
    .build_version = SNESRECOMP_BUILD_VERSION, .game_info = &game_info, .num_players = 2,
    .env_prefix = "SMW",
    .sram_path = "saves/save.srm",
    .rewind_settings = 1,
    .picture_finished = SecondScreenPicture, .key_pressed = SecondScreenKey,
    .after_run_frame = after,
  };
  return snesrecomp_desktop_main(&game, argc, argv);
}
