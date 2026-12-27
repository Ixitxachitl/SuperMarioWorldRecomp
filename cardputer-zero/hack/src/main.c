/* A converted hack: identity and hooks. The engine runs it like the console
 * would, as nothing here may rely on where the original keeps its code. */
#include "desktop/host_main.h"
#include "snesrecomp_rom_identity.h"
#include "beam_frame_driver.h"
#include "common_cpu_infra.h"
#include "common_rtl.h"
#include "panel_screen.h"
#include "second_screen.h"
#include "profile.h"
#include "snes/interp_bridge.h"
#include "snes/ppu.h"
#include <stdlib.h>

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
  profile_frame();
}
/* The game thread only hands over what happened to the picture during a frame.
 * The display thread draws it: slots 0 to 4 are its pictures, 5 is for menus. */
static PpuDetachedField *fields[6];
static bool detach(unsigned slot, const uint8_t *native) {
  (void)native;
  return slot < 5 && ppu_rasterDetach(&fields[slot]);
}
static void draw_detached(unsigned slot, uint8_t *pixels, size_t pitch) {
  ppu_rasterDrawDetached(fields[slot], pixels, pitch);
}
static int draw(uint8_t *pixels, size_t pitch, const uint8_t *native, int width, int height, double alpha) {
  (void)native, (void)alpha;
  if (width != 256 || height != 224 || !ppu_rasterDetach(&fields[5])) return 0;
  ppu_rasterDrawDetached(fields[5], pixels, pitch);
  return 1;
}
int main(int argc, char **argv) {
  profile_start();
  /* Skip through the game's wait for the next frame instead of spinning. */
  if (!getenv("SMW_HACK_SPIN")) interp_bridge_set_idle_poll_any();
  /* The device has no time to spare. Interrupts are taken a few instructions
   * less exactly. The sound processor follows on another core in larger steps;
   * the game's accesses to it still see it exactly up to date. */
  RtlLetApuRunElsewhere();
  setenv("SNESRECOMP_BEAM_EXACT", "0", 0);
  setenv("SNESRECOMP_LLE_APU_FLUSH_THRESH", "16384", 0);
  if (!getenv("SMW_HACK_SPRITE_STATUS")) PpuSkipSpriteStatus();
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
    .screen_open = PanelScreenOpen, .screen_show = PanelScreenShow, .screen_close = PanelScreenClose,
    .picture_finished = SecondScreenPicture, .key_pressed = SecondScreenKey,
    .after_run_frame = after,
    .raster_deferred = 1, .detach_frame = detach, .draw_detached = draw_detached, .draw_frame = draw,
  };
  return snesrecomp_desktop_main(&game, argc, argv);
}
