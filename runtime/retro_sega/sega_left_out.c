/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What genesis.c, vdp.c and the ROM list of BlastEm mention but this build leaves out: the Sega CD,
 * the 32X, the Pico and Copera (all of which need, or came with, programs of the console's maker or
 * have chips of their own), the X-Band modem, BlastEm's logs and its network.
 *
 * Nothing here is reached by a cartridge game: what would make one of those consoles says no, and
 * the rest is only called if one was made. */
#include "genesis.h"

#include "event_log.h"
#include "gst.h"
#include "megawifi.h"
#include "segacd.h"
#include "sms.h"
#include "util.h"
#include "wave.h"
#include "xband.h"

#define ABSENT(what) fatal_error("%s isn't part of this build (%s)\n", what, __func__)

/* The Sega CD */
uint8_t segacd_bios_available(uint8_t force_region, rom_info* info) { return 0; }
segacd_context* alloc_configure_segacd(system_media* media, uint32_t opts, uint8_t force_region, rom_info* info)
{
    ABSENT("The Sega CD");
    return NULL;
}
void free_segacd(segacd_context* cd) {}
memmap_chunk* segacd_main_cpu_map(segacd_context* cd, uint8_t cart_boot, uint32_t* num_chunks)
{
    ABSENT("The Sega CD");
    return NULL;
}
uint32_t gen_cycle_to_scd(uint32_t cycle, genesis_context* gen) { return cycle; }
void scd_run(segacd_context* cd, uint32_t cycle) {}
void scd_adjust_cycle(segacd_context* cd, uint32_t deduction) {}
void segacd_set_speed_percent(segacd_context* cd, uint32_t percent) {}
void segacd_serialize(segacd_context* cd, serialize_buffer* buf, uint8_t all) {}
void segacd_register_section_handlers(segacd_context* cd, deserialize_buffer* buf) {}
void segacd_format_bram(uint8_t* buffer, size_t size) {}
void segacd_config_updated(segacd_context* cd) {}

/* The 32X */
s32x* alloc_32x(system_media* media, uint8_t pal, uint8_t cd_boot)
{
    ABSENT("The 32X");
    return NULL;
}
void free_32x(s32x* mars) {}
void s32x_run(s32x* mars, uint32_t target) {}
void s32x_adjust_cycles(s32x* mars, uint32_t deduction) {}
void s32x_set_speed(s32x* mars, uint32_t main_clock) {}
uint16_t s32x_68k_read(uint32_t address, void* context) { return 0xFFFF; }
void* s32x_68k_write(uint32_t address, void* context, uint16_t value) { return context; }
uint8_t s32x_68k_read_b(uint32_t address, void* context) { return 0xFF; }
void* s32x_68k_write_b(uint32_t address, void* context, uint8_t value) { return context; }
void* s32x_write_hint(uint32_t address, void* context, uint16_t value) { return context; }
void* s32x_write_hint_b(uint32_t address, void* context, uint8_t value) { return context; }
void* s32x_fb_write_w(uint32_t address, void* context, uint16_t value) { return context; }
void* s32x_fb_write_b(uint32_t address, void* context, uint8_t value) { return context; }
uint16_t s32x_fb_read_w(uint32_t address, void* context) { return 0xFFFF; }
uint8_t s32x_fb_read_b(uint32_t address, void* context) { return 0xFF; }
void* s32x_overwrite_write_w(uint32_t address, void* context, uint16_t value) { return context; }
void* s32x_overwrite_write_b(uint32_t address, void* context, uint8_t value) { return context; }
void s32x_video_run(s32x_video* vid, uint32_t target) {}
uint8_t s32x_video_composite(s32x_video* vid, pixel_t* output, uint8_t* compositebuf, uint32_t line, uint8_t is_h40)
{
    return 0;
}
void s32x_fb_debug(pixel_t* fb, uint32_t pitch, s32x_video* video) {}

/* The Pico and the Copera: their sound chips */
void pico_pcm_init(pico_pcm* pcm, uint32_t master_clock, uint32_t divider) { ABSENT("The Pico"); }
void pico_pcm_free(pico_pcm* pcm) {}
void pico_pcm_adjust_master_clock(pico_pcm* pcm, uint32_t master_clock) {}
void pico_pcm_run(pico_pcm* pcm, uint32_t cycle) {}
void pico_pcm_ctrl_write(pico_pcm* pcm, uint16_t value) {}
void pico_pcm_data_write(pico_pcm* pcm, uint16_t value) {}
uint16_t pico_pcm_ctrl_read(pico_pcm* pcm) { return 0xFFFF; }
uint16_t pico_pcm_data_read(pico_pcm* pcm) { return 0xFFFF; }
uint32_t pico_pcm_next_int(pico_pcm* pcm) { return 0xFFFFFFFFu; }
void ymf262_init(ymf262_context* context, uint32_t master_clock, uint32_t clock_div, uint32_t options)
{
    ABSENT("The Copera");
}
void ymf262_free(ymf262_context* context) {}
void ymf262_adjust_master_clock(ymf262_context* context, uint32_t master_clock) {}
void ymf262_adjust_cycles(ymf262_context* context, uint32_t deduction) {}
void ymf262_run(ymf262_context* context, uint32_t to_cycle) {}
void ymf262_address_write_part1(ymf262_context* context, uint8_t address) {}
void ymf262_address_write_part2(ymf262_context* context, uint8_t address) {}
void ymf262_data_write(ymf262_context* context, uint8_t value) {}
void ymf262_vgm_log(ymf262_context* context, uint32_t master_clock, vgm_writer* vgm) {}
uint8_t ymf262_read_status(ymf262_context* context, uint32_t cycle, uint32_t port) { return 0xFF; }
void ymz263b_init(ymz263b* ymz, uint32_t master_clock, uint32_t clock_divider) { ABSENT("The Copera"); }
void ymz263b_free(ymz263b* ymz) {}
void ymz263b_adjust_master_clock(ymz263b* ymz, uint32_t master_clock) {}
void ymz263b_run(ymz263b* ymz, uint32_t target_cycle) {}
uint32_t ymz263b_next_int(ymz263b* ymz) { return 0xFFFFFFFFu; }
void ymz263b_address_write(ymz263b* ymz, uint8_t value) {}
void ymz263b_data_write(ymz263b* ymz, uint32_t channel, uint8_t value) {}
uint8_t ymz263b_data_read(ymz263b* ymz, uint32_t channel) { return 0xFF; }
uint8_t ymz263b_status_read(ymz263b* ymz) { return 0xFF; }

/* Cartridges with a modem or a network chip */
uint8_t xband_detect(uint8_t* rom, uint32_t rom_size) { return 0; }
rom_info xband_configure_rom(tern_node* rom_db, void* rom, uint32_t rom_size, void* lock_on, uint32_t lock_on_size,
                             memmap_chunk const* base_map, uint32_t base_chunks)
{
    rom_info none = {0};
    ABSENT("The X-Band modem");
    return none;
}
void xband_serialize(genesis_context* gen, serialize_buffer* buf) {}
void xband_deserialize(deserialize_buffer* buf, genesis_context* gen) {}
void* megawifi_write_w(uint32_t address, void* context, uint16_t value) { return context; }
void* megawifi_write_b(uint32_t address, void* context, uint8_t value) { return context; }
uint16_t megawifi_read_w(uint32_t address, void* context) { return 0xFFFF; }
uint8_t megawifi_read_b(uint32_t address, void* context) { return 0xFF; }

/* The Master System's cartridges, named in the ROM list (a later stage) */
void* sms_sega_mapper_write(uint32_t location, void* context, uint8_t value) { return context; }
void* sms_cart_ram_write(uint32_t location, void* context, uint8_t value) { return context; }
void* sms_codemasters_bank0_write(uint32_t location, void* context, uint8_t value) { return context; }
void* sms_codemasters_bank1_write(uint32_t location, void* context, uint8_t value) { return context; }
void* sms_codemasters_bank2_write(uint32_t location, void* context, uint8_t value) { return context; }
void* super_game_30_write(uint32_t location, void* context, uint8_t value) { return context; }

/* BlastEm's logs of events and sound, its scope, another emulator's saved states */
void event_system_start(system_type stype, vid_std video_std, char* name) {}
void event_cycle_adjust(uint32_t cycle, uint32_t deduction) {}
void event_log(uint8_t type, uint32_t cycle, uint8_t size, uint8_t* payload) {}
void event_vram_word(uint32_t cycle, uint32_t address, uint16_t value) {}
void event_vram_byte(uint32_t cycle, uint16_t address, uint8_t byte, uint8_t auto_inc) {}
void event_state(uint32_t cycle, serialize_buffer* state) {}
void event_flush(uint32_t cycle) {}
void event_soft_flush(uint32_t cycle) {}
void reader_ensure_data(event_reader* reader, size_t bytes) {}
vgm_writer* vgm_write_open(char* filename, uint32_t rate, uint32_t clock, uint32_t cycle) { return NULL; }
void vgm_sn76489_init(vgm_writer* writer, uint32_t clock, uint16_t feedback, uint8_t shift_reg_size, uint8_t flags) {}
void vgm_sn76489_write(vgm_writer* writer, uint32_t cycle, uint8_t value) {}
void vgm_gg_pan_write(vgm_writer* writer, uint32_t cycle, uint8_t value) {}
void vgm_ym2612_init(vgm_writer* writer, uint32_t clock) {}
void vgm_ym2612_part1_write(vgm_writer* writer, uint32_t cycle, uint8_t reg, uint8_t value) {}
void vgm_ym2612_part2_write(vgm_writer* writer, uint32_t cycle, uint8_t reg, uint8_t value) {}
void vgm_adjust_cycles(vgm_writer* writer, uint32_t deduction) {}
void vgm_close(vgm_writer* writer) {}
int wave_init(FILE* f, uint32_t sample_rate, uint16_t bits_per_sample, uint16_t num_channels) { return 0; }
int wave_finalize(FILE* f) { return 0; }
uint8_t scope_add_channel(oscilloscope* scope, const char* name, uint32_t sample_rate) { return 0; }
void scope_add_sample(oscilloscope* scope, uint8_t channel, int16_t value, uint8_t trigger) {}
uint32_t load_gst(genesis_context* gen, char* name) { return 0; }
uint8_t save_gst(genesis_context* gen, char* name, uint32_t pc) { return 0; }
