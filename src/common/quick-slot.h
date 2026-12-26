#ifndef QUICK_SLOT_H
#define QUICK_SLOT_H
#include <stddef.h>
#include <stdint.h>
#define QS_PATH 512
#define QS_LOG "/tmp/canoe-qsave.log"
#define QS_BUTTONS 0x7e5fu
/* SDL controller IDs 0,1,2,3,4,6,9,10,11,12,13,14. */
#define QS_RESERVED ((1u<<4)|(1u<<12))
enum qs_action { QS_NONE, QS_LOAD, QS_SAVE };
int qs_valid_combo(unsigned mask);
int qs_conflict(unsigned a, unsigned b);
int qs_metadata(const char *json, const char *game, unsigned *slot, int *locked);
int qs_game_directory(char *out, size_t cap);
int qs_kachi_game_directory(char *out, size_t cap);
int qs_game_directory_from_cmdline(const char *cmd, size_t n, const char *option,
                                   char *out, size_t cap);
int qs_kachi_state_valid(const char *path, uint32_t capacity);
int qs_kachi_png_valid(const char *path);
int qs_current_slot(const char *game_dir, unsigned *slot, int *locked);
int qs_stage(const char *game_dir, char *stage, size_t cap);
int qs_sync_dir(const char *path);
int qs_sync_file(const char *path);
int qs_write(const char *path, const void *data, size_t size);
int qs_discard(const char *directory);
int qs_discard_rewind(const char *directory);
/* 1 published, 2 source absent (no backing data), 0 failure. */
int qs_publish_backing_file(const char *source,const char *game_dir);
/* 1 = committed/synced, 2 = committed/synced with backup retained,
 * 0 = not committed, -1 = committed but sync failed. */
int qs_commit(const char *game_dir, unsigned slot, const char *stage);
int qs_read_time(const char *game_dir, unsigned slot, uint32_t *seconds);
/* SDL polling belongs to the emulator. The configuration provider is optional. */
#define COUNT_PAD_BUTTONS 15
static inline int pad_assignable(int b) {
    return b>=0 && b<COUNT_PAD_BUTTONS && (b<=4 || b==6 || b==9 || b==10);
}
void clover_controller_settings_v1(int mapping[2][COUNT_PAD_BUTTONS],unsigned *load,unsigned *save);
unsigned qs_raw_mask(void);
enum qs_action qs_poll_shortcut(void);
void qs_suppress(unsigned mask);
#endif
