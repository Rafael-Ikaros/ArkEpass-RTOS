#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define sd_format_init              next_sd_format_init
#define sd_format_capable           next_sd_format_capable
#define sd_format_capability_reason next_sd_format_capability_reason
#define sd_format_mode              next_sd_format_mode
#define sd_format_preflight         next_sd_format_preflight
#define sd_format_start             next_sd_format_start
#define sd_format_release_hotplug   next_sd_format_release_hotplug
#define sd_format_poll              next_sd_format_poll
#define sd_format_cancel            next_sd_format_cancel
#define sd_format_phase             next_sd_format_phase
#define sd_format_progress          next_sd_format_progress
#define sd_format_error             next_sd_format_error
#define sd_format_finished          next_sd_format_finished

typedef enum {
    SD_FORMAT_MODE_UNKNOWN = 0,
    SD_FORMAT_MODE_FULL_CARD,
    SD_FORMAT_MODE_DATA_PARTITION
} sd_format_mode_t;

typedef enum {
    SD_FORMAT_IDLE = 0,
    SD_FORMAT_PREFLIGHT,
    SD_FORMAT_UNMOUNTING,
    SD_FORMAT_PARTITIONING,
    SD_FORMAT_WAITING_PARTITION,
    SD_FORMAT_CREATING_FILESYSTEM,
    SD_FORMAT_MOUNTING,
    SD_FORMAT_POPULATING,
    SD_FORMAT_REFRESHING_MTP,
    SD_FORMAT_COMPLETE,
    SD_FORMAT_FAILED,
    SD_FORMAT_CANCELLED
} sd_format_phase_t;

typedef struct {
    sd_format_phase_t phase;
    sd_format_mode_t  mode;
    unsigned int      progress;
    bool              destructive;
    bool              capable;
    char              error[256];
} sd_format_t;

void sd_format_init(sd_format_t *format);
bool sd_format_capable(const sd_format_t *format);
const char *sd_format_capability_reason(const sd_format_t *format);
sd_format_mode_t sd_format_mode(const sd_format_t *format);
int sd_format_preflight(sd_format_t *format);
int sd_format_start(sd_format_t *format);
void sd_format_release_hotplug(void);
void sd_format_poll(sd_format_t *format);
bool sd_format_cancel(sd_format_t *format);
sd_format_phase_t sd_format_phase(const sd_format_t *format);
unsigned int sd_format_progress(const sd_format_t *format);
const char *sd_format_error(const sd_format_t *format);
bool sd_format_finished(const sd_format_t *format);
