/* A6700 Unified Video Modes Pilot Module
 *   (Stock / 2K OpenGate / 6K HS / 1080p 6K OS / 4K OpenGate / 5.76K OpenGate)
 *
 * Combines:
 *   - 2K OpenGate (1920x1280 3:2 on HD 24-60p)
 *   - 6K HS (5760x3240 on XAVC HS 24p/25p/30p/50p)
 *   - 1080p 6K OS (5952x3348 full readout on HD 24-60p)
 *   - 4K OpenGate (3840x2560 3:2 on 24p/25p) — Credits: GitHub @resaviewsgit, Instagram @resaviews
 *   - 5.76K OpenGate (5760x3840 3:2 on 24p/25p) — Credits: GitHub @resaviewsgit, Instagram @resaviews
 * into a single mutually-exclusive module:
 *   - Single Pilot Menu enum ("Video Mode")
 *   - Natural 100% mutual exclusion (never collides on CP idx3/idx10 or 3:2 VDF)
 *   - Single config.txt ("mode=0|1|2|3|4|5"), single worker thread (zero CP DMA race)
 *   - Native 0x260 Processing Dialog during hot-switch
 *   - Dynamic native Movie File Format menu text overrides via pilot_menu_ui
 *   - Automatic appFw pipeline reload: seq 0xCA (sequence_set_movie_format)
 *     + seq 0x32F (sequence_dummy_request_display_output_update), with 1.8s
 *     boot-settle wait so booting directly into Video mode refreshes cleanly.
 */

#define _GNU_SOURCE
#include "pilot_mod_util.h"
#include "pilot_ui.h"
#include "cp_2k_og_tables.h"
#include "cp_1080p_os_tables.h"
#include "al6k_tables.h"
#include "og4k_playback_tables.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define MODULE_SO_NAME    "pilot_video_modes.so"
#define CONFIG_FILE_NAME  "config.txt"

enum {
    VMODE_STOCK  = 0,
    VMODE_OG2K   = 1,
    VMODE_6K     = 2,
    VMODE_1080OS = 3,
    VMODE_OG4K   = 4,
    VMODE_OG57K  = 5,
    VMODE_COUNT  = 6
};

static const char *const kModeNames[VMODE_COUNT] = {
    "Stock",
    "2K OpenGate",
    "6K 420 (24p / 50p)",
    "1080p (6K OS)",
    "4K OpenGate (24p)",
    "5.76K OpenGate (24p)"
};

/* --- Shared hardware bases --- */
#define AVCAM_BASE_PHYS   0x401000000ULL

/* --- 6K constants --- */
#define TARGET_6K_W       5760u
#define TARGET_6K_H       3240u
#define TARGET_6K_STRIDE  8640u
#define TARGET_6K_VCORE0  1632u
#define MPR_ROW5_OFF      0x27E60CULL /* XAVC HS 4K 4:2:0 10-bit */
#define MPR_ROW7_OFF      0x27E63CULL /* XAVC HS 4K 4:2:2 10-bit */
#define AVCAM_TIER3_OFF   0x393678ULL
#define CC_ROW_LEN        0x90u
#define ES_ROW_LEN        0x100u
#define AVCAM_6K_COUNT    17u

#define CP_IDX3_VA        0x0199ECBCULL /* 16B: 4K UHD output slot */
#define CP_IDX5_VA0       0x0199ECDCULL /* 4B:  HD output slot 0 */
#define CP_IDX5_VA1       0x0199ECE4ULL /* 4B:  HD output slot 1 */
#define CP_SCALER_UNITS   0x0199EEB0ULL /* 1B:  0 -> 3 (4 scaler units) */
#define CP_BLK_IDX_TBL    0x02579D00ULL
#define CP_BLK_HDR_ARR    0x023A3D00ULL
#define CP_UNIT_ROW_446   0x025B71D8ULL
#define CP_UNIT_ROW_498   0x025B72B0ULL
#define CP_5F2_NEW_SIZE   0x02180000u   /* 33.50 MiB x 3 = 100.5 MiB <= 102 MiB (parent 0x39) */
#define CP_57F_NEW_SIZE   0x02200000u   /* 34.00 MiB x 2 = 68.0 MiB <= 71 MiB (parent 0x6fa) */

/* --- appFw sequence reload offsets (ILCE-6700 2.00) --- */
#define APPFW_GET_SEQ_MGR_OFF       0x328B434ULL
#define APPFW_SEQ_SET_MOVIE_FMT_OFF 0x33164ACULL
#define APPFW_SEQ_DISP_UPDATE_OFF   0x33CDE20ULL
#define APPFW_SEQ_LOOKUP_OFF        0x328BA30ULL
#define APPFW_REQUEST_MODE_OFF      0x2D89DD4ULL
#define APPFW_ENQUEUE_MODE_OFF      0x32E19A0ULL
#define APPFW_SEQ_ID_MODE_TRANSITION 0x25u
#define APPFW_SEQ_ID_MOVIE_FMT      0xCAu
#define APPFW_SEQ_ID_DISP_UPDATE    0x32Fu
#define APPFW_DIAL_POSITION_OFF     0x08D8D1B8ULL
#define APPFW_SHOOT_SELECTOR_OFF    0x08D8D1D0ULL
#define APPFW_MOVIE_REC_STATE_OFF   0x08D271D8ULL
#define APPFW_REQUESTED_MODE_OFF    0x08D2E298ULL /* PRM 0x14d */
#define APPFW_SYSTEM_MODE_OFF       0x08D2E2ACULL /* PRM 0x14e */
#define APPFW_SYSTEM_OPTION_OFF     0x08D2E2E0ULL /* PRM 0x150 */
#define APPFW_MODE_TRANSITION_OFF   0x08D3434CULL /* PRM 0x2c4 */
#define APPFW_SHOOT_STILL            0u
#define APPFW_SHOOT_MOVIE            1u
#define APPFW_DIAL_MR1               5u
#define APPFW_DISPLAY_OUTPUT_OFF    0x08D62CF8ULL /* PRM_display_output, current and published */
#define APPFW_DISPLAY_MONITOR        1u
#define APPFW_INPUT_READ_OFF        0x0190C5B0ULL
#define APPFW_INPUT_READ_CALL_OFF   0x0190C954ULL
#define APPFW_INPUT_GROUP_CALL_OFF  0x0190C9E4ULL
#define APPFW_INPUT_RAW              0u
#define APPFW_INPUT_DIAL_KEY         0x2Au
#define APPFW_INPUT_MR_DIAL_KEY      0x1C3u
#define APPFW_INPUT_DIAL_MR2         0x13u
#define APPFW_INPUT_DIAL_MR3         0x14u
#define APPFW_INPUT_GROUP_EMPTY     7u
#define APPFW_INPUT_ENVELOPE_BYTES   0x168u
#define APPFW_PILOT_BOOT_BRANCH_OFF  0x01769DDCULL
#define APPFW_PILOT_BOOT_ISLAND_OFF  0x04489500ULL
#define APPFW_PILOT_BOOT_RELAY_OFF   0x044899E0ULL

enum {
    APPFW_MODE_UNKNOWN = 0,
    APPFW_MODE_REC_STILL = 2u,
    APPFW_MODE_REC_MOVIE = 3u,
    APPFW_MODE_PLAY_STILL = 4u,
};

enum {
    APPFW_MOVIE_REC_IDLE = 0u,
    APPFW_MOVIE_REC_STOPPED = 4u,
};

/* --- Sony UI Movie File Format RIDs (string_*_func_j.uxc, ILCE-6700 2.00) --- */
#define RID_XAVC_HS_4K              0x0200856Fu
#define RID_XAVC_S_HD               0x02008455u
#define RID_XAVC_SI_HD              0x0200898Au

static pthread_mutex_t g_init_lock  = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_state_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_state_cond = PTHREAD_COND_INITIALIZER;

static const PilotApi *g_api = 0;
static int g_started      = 0;
static int g_desired_mode = VMODE_STOCK;
static int g_applied_mode = VMODE_STOCK;
static int g_apply_slots  = 0;
static u64 g_appfw_base   = 0;

enum InputTraceSource { INPUT_TRACE_MAIN, INPUT_TRACE_GROUP, INPUT_TRACE_SOURCES };

enum RecallState {
    RECALL_IDLE,
    RECALL_HELD,
    RECALL_RESTORED,
    RECALL_READY,
    RECALL_SENT,
    RECALL_WAIT_RETRY,
    RECALL_BLOCKED,
};

static struct {
    enum RecallState state;
    u32 dial;
    u32 key;
    u32 value;
    enum InputTraceSource source;
    u8 envelope[APPFW_INPUT_ENVELOPE_BYTES];
} g_evf_recall; /* guarded by g_state_lock */

#define INPUT_TRACE_COUNT 32u
#define INPUT_TRACE_WORDS 8u

typedef struct {
    enum InputTraceSource source;
    u32 words[INPUT_TRACE_WORDS];
} InputTraceEvent;

static int g_input_trace_active;
static struct {
    unsigned received;
    unsigned polls[INPUT_TRACE_SOURCES];
    InputTraceEvent events[INPUT_TRACE_COUNT];
} g_input_trace; /* guarded by g_state_lock */

/* Backups for byte-exact hot restore */
static u8  g_avc_orig_lvl[374];
static int g_avc_lvl_saved = 0;

static int g_avcam6k_saved = 0;
static u8  g_avcam6k_orig_cc[AVCAM_6K_COUNT][CC_ROW_LEN];
static u8  g_avcam6k_orig_es[AVCAM_6K_COUNT][ES_ROW_LEN];

static int g_cp6k_saved = 0;
static u8  g_cp6k_orig_su = 0;
static u32 g_cp6k_orig_kp446 = 0;
static u32 g_cp6k_kp498 = 0;
static int g_timing_pal = -1;
static u32 g_cp6k_rec46_va = 0;
static u32 g_cp6k_rec8a_va = 0;
static u8  g_cp6k_orig_rec46[60];
static u8  g_cp6k_orig_rec8a[60];

struct avcam_pair {
    u32 src_cc_off, dst_cc_off;
    u32 src_es_off, dst_es_off;
    u32 dst_id;
};

static const struct avcam_pair AVCAM_6K_PAIRS[AVCAM_6K_COUNT] = {
    /* 100M 4:2:0 10-bit (qt=0x1A): 29.97p / 25p / 23.98p */
    {0x3A1878u, 0x3A6C48u, 0x3C4C78u, 0x3CE178u, 100100u},
    {0x3A1BD8u, 0x3A6CD8u, 0x3C5278u, 0x3CE278u, 100101u},
    {0x3A1C68u, 0x3A6D68u, 0x3C5378u, 0x3CE378u, 100200u},
    /* 50M 4:2:0 10-bit (qt=0x22): 29.97p / 25p / 23.98p */
    {0x3A5AD8u, 0x3A5028u, 0x3CC278u, 0x3CAF78u, 100304u},
    {0x3A5B68u, 0x3A50B8u, 0x3CC378u, 0x3CB078u, 100305u},
    {0x3A5BF8u, 0x3A51D8u, 0x3CC478u, 0x3CB278u, 100404u},
    /* 100M 4:2:2 10-bit (qt=0x24): 29.97p / 25p / 23.98p */
    {0x3A4458u, 0x3A3768u, 0x3C9A78u, 0x3C8378u, 100202u},
    {0x3A44E8u, 0x3A37F8u, 0x3C9B78u, 0x3C8478u, 100203u},
    {0x3A4578u, 0x3A3918u, 0x3C9C78u, 0x3C8678u, 100205u},
    /* 30M 4:2:0 10-bit (qt=0x29): 29.97p / 25p / 23.98p */
    {0x3A55C8u, 0x3A2E68u, 0x3CB978u, 0x3C7378u, 100306u},
    {0x3A5658u, 0x3A2EF8u, 0x3CBA78u, 0x3C7478u, 100307u},
    {0x3A56E8u, 0x3A3378u, 0x3CBB78u, 0x3C7C78u, 100405u},
    /* 50p PAL (5 pairs, hardware-verified) */
    {0x3A30A8u, 0x3A2CB8u, 0x3C7778u, 0x3C7078u, 100501u},
    {0x3A1AB8u, 0x3A2D48u, 0x3C5078u, 0x3C7178u, 100503u},
    {0x3A2A78u, 0x3A2DD8u, 0x3C6C78u, 0x3C7278u, 100601u},
    {0x3A7938u, 0x3A2F88u, 0x3CF878u, 0x3C7578u, 100403u},
    {0x3A43C8u, 0x3A3888u, 0x3C9978u, 0x3C8578u, 100204u},
};

/* --- Config persistence --- */
static void load_config(const PilotApi *api, int *mode, int *slots) {
    *mode = VMODE_STOCK;
    *slots = 0;
    if (!api->file || !api->file->read)
        return;
    char buf[128] = {0};
    if (api->file->read(api->file, CONFIG_FILE_NAME, buf, sizeof(buf)) != PILOT_STATUS_OK)
        return;
    buf[sizeof(buf) - 1u] = '\0';
    const char *entry = strstr(buf, "mode=");
    if (entry && entry[5] >= '0' && entry[5] < '0' + VMODE_COUNT)
        *mode = entry[5] - '0';
    entry = strstr(buf, "slots=");
    if (entry && entry[6] >= '0' && entry[6] <= '7')
        *slots = entry[6] - '0';
}

static void save_config(const PilotApi *api, int mode, int slots) {
    if (!api->file || !api->file->write)
        return;
    char buf[32];
    snprintf(buf, sizeof(buf), "mode=%d\nslots=%d\n", mode, slots);
    (void)api->file->write(api->file, CONFIG_FILE_NAME, buf);
}

static int is_slot_mode(int mode) {
    return mode == VMODE_OG4K || mode == VMODE_OG57K;
}

static void log_probe_change(const PilotApi *api, char *previous, size_t size,
                             const char *message) {
    if (strcmp(previous, message) == 0)
        return;
    snprintf(previous, size, "%s", message);
    pm_emit_log(api, message);
}

static int shoot_selector_is(const PilotApi *api, u32 expected) {
    u32 selector;
    return g_appfw_base && api->memory_read &&
           api->memory_read(g_appfw_base + APPFW_SHOOT_SELECTOR_OFF, &selector,
                            sizeof(selector)) == PILOT_STATUS_OK &&
           selector == expected;
}

static int rear_monitor_active(const PilotApi *api) {
    u32 output[2];
    return g_appfw_base && api->memory_read &&
           api->memory_read(g_appfw_base + APPFW_DISPLAY_OUTPUT_OFF, output,
                            sizeof(output)) == PILOT_STATUS_OK &&
           output[0] == APPFW_DISPLAY_MONITOR && output[1] == APPFW_DISPLAY_MONITOR;
}

typedef struct {
    u32 output;
    int valid;
    long long since_ms;
} PreviewOutput;

enum { PREVIEW_SETTLE_MS = 240, RECALL_RETRY_SETTLE_MS = 1200 };

static int display_output_settled(const PilotApi *api, u32 *output) {
    u32 model[2];
    if (!g_appfw_base || !api->memory_read ||
        api->memory_read(g_appfw_base + APPFW_DISPLAY_OUTPUT_OFF, model,
                         sizeof(model)) != PILOT_STATUS_OK || model[0] != model[1])
        return 0;
    *output = model[0];
    return 1;
}

static int preview_output_stable(PreviewOutput *preview, int settled, u32 output,
                                 long long now_ms, unsigned settle_ms) {
    if (!settled) {
        preview->valid = 0;
        return 0;
    }
    if (!preview->valid || preview->output != output) {
        *preview = (PreviewOutput){.output = output, .valid = 1, .since_ms = now_ms};
        return 0;
    }
    return now_ms - preview->since_ms >= settle_ms;
}

static int wait_preview_output(const PilotApi *api, PreviewOutput *preview,
                               int pipeline_idle, unsigned settle_ms) {
    struct timespec tick = {0};
    u32 output = 0;
    int settled = pipeline_idle && display_output_settled(api, &output) &&
                  clock_gettime(CLOCK_MONOTONIC, &tick) == 0;
    return preview_output_stable(preview, settled, output,
                                 tick.tv_sec * 1000LL + tick.tv_nsec / 1000000L,
                                 settle_ms);
}

static int is_mr2_movie(const PilotApi *api) {
    u32 dial;
    return shoot_selector_is(api, APPFW_SHOOT_MOVIE) &&
           api->memory_read(g_appfw_base + APPFW_DIAL_POSITION_OFF, &dial,
                            sizeof(dial)) == PILOT_STATUS_OK &&
           dial == APPFW_DIAL_MR1 + 1u;
}

static int should_hold_mr2_recall(u32 dial, int applied_mode, int slots) {
    /* Input precedes the firmware's slot, display and recording-state updates.
     * Hold MR2 whenever it would leave slot-scoped Open Gate. The worker checks
     * mode and recording state before asking the firmware to enter Photo. */
    return dial == APPFW_DIAL_MR1 + 1u && is_slot_mode(applied_mode) &&
           slots != 0 && !(slots & 2);
}

static int input_dial_position(u32 key, u32 value, u32 *dial) {
    /* Sony translates 0x2a into this 1-based event representation.
     * 0x1c3 already carries the value expected by get_exposure_status. */
    static const u8 positions[] = {0, 1, 3, 2, 4, 5, 6, 7};
    if (key == APPFW_INPUT_DIAL_KEY) {
        if (value == APPFW_INPUT_DIAL_MR2)
            value = 7u;
        else if (value == APPFW_INPUT_DIAL_MR3)
            value = 8u;
        else
            value = value >= 3u && value <= 7u ? value - 1u : 1u;
    } else if (key != APPFW_INPUT_MR_DIAL_KEY || value < 1u || value > sizeof(positions)) {
        return 0;
    }
    *dial = positions[value - 1u];
    return 1;
}

static void trace_native_input(const void *envelope, unsigned got, enum InputTraceSource source) {
    if (!__atomic_load_n(&g_input_trace_active, __ATOMIC_RELAXED))
        return;
    u32 header[3] = {0};
    if (got)
        memcpy(header, envelope, sizeof(header));

    pthread_mutex_lock(&g_state_lock);
    ++g_input_trace.polls[source];
    /* Internal 0x020f0000 packets are grouped frequently by the input loop. */
    if (got && !(header[0] == 5u && header[2] == 0x020F0000u)) {
        unsigned index = g_input_trace.received++ % INPUT_TRACE_COUNT;
        InputTraceEvent *event = &g_input_trace.events[index];
        event->source = source;
        memcpy(event->words, envelope, sizeof(event->words));
    }
    pthread_mutex_unlock(&g_state_lock);
}

static void log_input_trace_on_dial_change(const PilotApi *api, int desired, int applied) {
    static u32 previous_dial = UINT32_MAX;
    static unsigned previous_input;
    int capture = desired == VMODE_STOCK && applied == VMODE_STOCK;
    __atomic_store_n(&g_input_trace_active, capture, __ATOMIC_RELAXED);
    if (!capture) {
        previous_dial = UINT32_MAX;
        return;
    }
    u32 dial;
    if (api->memory_read(g_appfw_base + APPFW_DIAL_POSITION_OFF, &dial, sizeof(dial)) != PILOT_STATUS_OK ||
        dial == previous_dial)
        return;

    InputTraceEvent events[INPUT_TRACE_COUNT];
    unsigned count = 0, received, main_polls, group_polls;
    pthread_mutex_lock(&g_state_lock);
    received = g_input_trace.received;
    main_polls = g_input_trace.polls[INPUT_TRACE_MAIN];
    group_polls = g_input_trace.polls[INPUT_TRACE_GROUP];
    if (previous_dial != UINT32_MAX) {
        count = received - previous_input;
        if (count > INPUT_TRACE_COUNT)
            count = INPUT_TRACE_COUNT;
        for (unsigned i = 0; i < count; ++i) {
            unsigned index = (received - count + i) % INPUT_TRACE_COUNT;
            events[i] = g_input_trace.events[index];
        }
    }
    pthread_mutex_unlock(&g_state_lock);

    u32 output[2] = {UINT32_MAX, UINT32_MAX};
    u32 rec = UINT32_MAX;
    PilotStatus display = api->memory_read(g_appfw_base + APPFW_DISPLAY_OUTPUT_OFF, output, sizeof(output));
    (void)api->memory_read(g_appfw_base + APPFW_MOVIE_REC_STATE_OFF, &rec, sizeof(rec));
    char line[176];
    snprintf(line, sizeof(line), "VMOD_INPUT_TRACE dial=%u->%u output=%u/%u display_rc=%d rec=%u polls=%u/%u received=%u logged=%u",
             previous_dial, dial, output[0], output[1], (int)display, rec, main_polls, group_polls, received, count);
    pm_emit_log(api, line);
    for (unsigned i = 0; i < count; ++i) {
        const u32 *e = events[i].words;
        snprintf(line, sizeof(line), "VMOD_INPUT_TRACE event=%u source=%s w=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x",
                 received - count + i, events[i].source == INPUT_TRACE_MAIN ? "main" : "group",
                 e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7]);
        pm_emit_log(api, line);
    }
    previous_input = received;
    previous_dial = dial;
}

typedef unsigned (*read_input_fn)(void *, void *, unsigned, u64);

/* The grouped reader writes into a native look-ahead cache. Restore its
 * empty type when consuming an input so the next call cannot dispatch it. */
static unsigned read_input_with_recall(void *main, void *envelope, unsigned block,
                                       u64 timeout, enum InputTraceSource source) {
    read_input_fn read_input = (read_input_fn)(uintptr_t)(g_appfw_base + APPFW_INPUT_READ_OFF);
    int replay = 0;
    if (source == INPUT_TRACE_MAIN) {
        pthread_mutex_lock(&g_state_lock);
        replay = g_evf_recall.state == RECALL_READY;
        pthread_mutex_unlock(&g_state_lock);
    }
    unsigned got = read_input(main, envelope, replay ? 0u : block, replay ? 0u : timeout);
    trace_native_input(envelope, got, source);
    if (!got) {
        if (source == INPUT_TRACE_GROUP)
            return 0;
        pthread_mutex_lock(&g_state_lock);
        if (g_evf_recall.state == RECALL_READY) {
            memcpy(envelope, g_evf_recall.envelope, sizeof(g_evf_recall.envelope));
            g_evf_recall.state = RECALL_SENT;
            pthread_cond_signal(&g_state_cond);
            got = 1u;
        }
        pthread_mutex_unlock(&g_state_lock);
        return got;
    }

    u32 type, key, value, dial;
    const u8 *input = envelope;
    memcpy(&type, input, sizeof(type));
    if (type != APPFW_INPUT_RAW)
        return got;
    memcpy(&key, input + 8u, sizeof(key));
    memcpy(&value, input + 16u, sizeof(value));
    if (!input_dial_position(key, value, &dial))
        return got;

    int slot2 = dial == APPFW_DIAL_MR1 + 1u;
    pthread_mutex_lock(&g_state_lock);
    if (g_evf_recall.state == RECALL_SENT ||
        ((g_evf_recall.state == RECALL_BLOCKED ||
          g_evf_recall.state == RECALL_WAIT_RETRY) && !slot2))
        g_evf_recall.state = RECALL_IDLE;
    if ((g_evf_recall.state == RECALL_IDLE || g_evf_recall.state == RECALL_READY) &&
        should_hold_mr2_recall(dial, g_applied_mode, g_apply_slots)) {
        g_evf_recall.key = key;
        g_evf_recall.value = value;
        g_evf_recall.source = source;
        g_evf_recall.state = RECALL_HELD;
        pthread_cond_signal(&g_state_cond);
    }
    if (g_evf_recall.state == RECALL_HELD || g_evf_recall.state == RECALL_RESTORED ||
        g_evf_recall.state == RECALL_READY || g_evf_recall.state == RECALL_WAIT_RETRY) {
        memcpy(g_evf_recall.envelope, envelope, sizeof(g_evf_recall.envelope));
        g_evf_recall.dial = dial;
        got = 0u;
    } else if (g_evf_recall.state == RECALL_BLOCKED) {
        got = 0u;
    }
    pthread_mutex_unlock(&g_state_lock);
    if (!got && source == INPUT_TRACE_GROUP) {
        const u32 empty = APPFW_INPUT_GROUP_EMPTY;
        memcpy(envelope, &empty, sizeof(empty));
    }
    return got;
}

static unsigned read_main_input_with_recall(void *main, void *envelope, unsigned block, u64 timeout) {
    return read_input_with_recall(main, envelope, block, timeout, INPUT_TRACE_MAIN);
}

static unsigned read_grouped_input_with_recall(void *main, void *envelope, unsigned block, u64 timeout) {
    return read_input_with_recall(main, envelope, block, timeout, INPUT_TRACE_GROUP);
}

static int input_relay_fits(uintptr_t call, uintptr_t relay) {
    intptr_t distance = (intptr_t)relay - (intptr_t)call;
    return (distance % 4) == 0 && distance >= -0x8000000 && distance < 0x8000000;
}

static void write_input_relay(void *relay, uintptr_t destination) {
    const u32 code[] = {0x58000050u, 0xD61F0200u}; /* ldr x16, [pc+8]; br x16 */
    memcpy(relay, code, sizeof(code));
    memcpy((u8 *)relay + sizeof(code), &destination, sizeof(destination));
    __builtin___clear_cache((char *)relay, (char *)relay + sizeof(code) + sizeof(destination));
}

#define INPUT_RELAY_SIZE 16u

static void write_input_relays(void *relay) {
    write_input_relay(relay, (uintptr_t)read_main_input_with_recall);
    write_input_relay((u8 *)relay + INPUT_RELAY_SIZE, (uintptr_t)read_grouped_input_with_recall);
}

/* The installed Pilot boot island reserves 0x4489500..0x44899ff.
 * Its code and strings end at 0x4489996. Check the running bootstrap
 * and the entire unused tail before using its last 32 bytes. */
static uintptr_t pilot_boot_input_relay(const PilotApi *api, uintptr_t call, size_t page_size) {
    uintptr_t relay = g_appfw_base + APPFW_PILOT_BOOT_RELAY_OFF;
    u32 boot_branch = 0;
    u32 boot_start[2] = {0};
    const u64 empty[4] = {0};
    u64 tail[4];
    if (!input_relay_fits(call, relay) ||
        api->memory_read(g_appfw_base + APPFW_PILOT_BOOT_BRANCH_OFF, &boot_branch, sizeof(boot_branch)) != PILOT_STATUS_OK ||
        boot_branch != 0x14B47DC9u ||
        api->memory_read(g_appfw_base + APPFW_PILOT_BOOT_ISLAND_OFF, boot_start, sizeof(boot_start)) != PILOT_STATUS_OK ||
        boot_start[0] != 0xD10C03FFu || boot_start[1] != 0xF90163F3u ||
        api->memory_read(relay, tail, sizeof(tail)) != PILOT_STATUS_OK ||
        memcmp(tail, empty, sizeof(tail)) != 0)
        return 0;

    uintptr_t page = relay & ~((uintptr_t)page_size - 1u);
    /* Pilot's memory_patch requires the rounded page end to be within
     * p_memsz. The last mapped RX page extends beyond that file boundary. */
    if (mprotect((void *)page, page_size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        char line[88];
        snprintf(line, sizeof(line), "VMOD_EVF_RECALL relay=pilot_boot writable_errno=%d", errno);
        pm_emit_log(api, line);
        return 0;
    }
    write_input_relays((void *)relay);
    if (mprotect((void *)page, page_size, PROT_READ | PROT_EXEC) != 0) {
        char line[88];
        snprintf(line, sizeof(line), "VMOD_EVF_RECALL relay=pilot_boot restore_errno=%d", errno);
        pm_emit_log(api, line);
        return 0;
    }
    return relay;
}

static uintptr_t mapped_input_relay(const PilotApi *api, uintptr_t call, size_t page_size) {
    unsigned out_of_range = 0;
    int map_error = 0;
    int exec_error = 0;
    for (uintptr_t gap = 0x100000u; gap < 0x8000000u; gap += 0x100000u) {
        if (call <= gap)
            break;
        void *relay = mmap((void *)((call - gap) & ~((uintptr_t)page_size - 1u)),
                           page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (relay == MAP_FAILED) {
            map_error = errno;
            continue;
        }
        if (!input_relay_fits(call, (uintptr_t)relay)) {
            ++out_of_range;
            (void)munmap(relay, page_size);
            continue;
        }
        write_input_relays(relay);
        if (mprotect(relay, page_size, PROT_READ | PROT_EXEC) == 0)
            return (uintptr_t)relay;
        exec_error = errno;
        (void)munmap(relay, page_size);
        break;
    }

    char line[120];
    snprintf(line, sizeof(line), "VMOD_EVF_RECALL relay=map failed out_of_range=%u mmap_errno=%d exec_errno=%d",
             out_of_range, map_error, exec_error);
    pm_emit_log(api, line);
    return 0;
}

static int patch_input_read_call(const PilotApi *api, uintptr_t call, uintptr_t relay,
                                 u32 original, const char *path, const char *relay_kind) {
    if (!input_relay_fits(call, relay))
        return 0;
    intptr_t distance = (intptr_t)relay - (intptr_t)call;
    u32 branch = 0x94000000u | ((u32)(distance / 4) & 0x03FFFFFFu);
    PilotStatus status = api->memory_patch(call, &original, &branch, sizeof(branch));
    u32 actual = 0;
    /* Keep the relay mapped after the write attempt. A protection
     * restore error can occur after Pilot has already installed BL. */
    PilotStatus read = api->memory_read(call, &actual, sizeof(actual));
    char line[140];
    snprintf(line, sizeof(line), "VMOD_EVF_RECALL path=%s relay=%s patch=%d read=%d expected=%08x actual=%08x",
             path, relay_kind, (int)status, (int)read, branch, actual);
    pm_emit_log(api, line);
    return read == PILOT_STATUS_OK && actual == branch;
}

static int install_evf_recall_hook(const PilotApi *api) {
    static const struct {
        uintptr_t offset;
        u32 instruction;
    } signatures[] = {
        {APPFW_INPUT_READ_CALL_OFF, 0x97FFFF17u}, /* BL to native reader */
        {APPFW_INPUT_READ_OFF,       0xA9BA7BFDu},
        {0x0190C394u,               0xA9BC7BFDu}, /* mailbox payload decoder */
        {0x0190C938u,               0x71001C1Fu}, /* grouped cache empty check */
        {0x0190C960u,               0x7100029Fu}, /* receive-success path */
        {0x0190C9BCu,               0xB9031AA0u}, /* grouped cache empty store */
        {0x0190CC40u,               0x35000DE0u}, /* raw input dispatch */
        {0x01906B34u,               0x7100A81Fu}, /* physical dial key */
    };
    if (!api->memory_read || !api->memory_patch)
        return 0;
    for (size_t i = 0; i < sizeof(signatures) / sizeof(signatures[0]); ++i) {
        u32 actual = 0;
        PilotStatus read = api->memory_read(g_appfw_base + signatures[i].offset, &actual, sizeof(actual));
        if (read != PILOT_STATUS_OK || actual != signatures[i].instruction) {
            char line[128];
            snprintf(line, sizeof(line), "VMOD_EVF_RECALL signature va=0x%lx read=%d expected=%08x actual=%08x",
                     (unsigned long)signatures[i].offset, (int)read, signatures[i].instruction, actual);
            pm_emit_log(api, line);
            return 0;
        }
    }

    uintptr_t call = g_appfw_base + APPFW_INPUT_READ_CALL_OFF;
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0)
        return 0;
    uintptr_t relay = pilot_boot_input_relay(api, call, (size_t)page);
    const char *relay_kind = relay ? "pilot_boot" : "map";
    if (!relay)
        relay = mapped_input_relay(api, call, (size_t)page);
    if (!relay)
        return 0;

    int primary = patch_input_read_call(api, call, relay, signatures[0].instruction, "main", relay_kind);
    int grouped = patch_input_read_call(api, g_appfw_base + APPFW_INPUT_GROUP_CALL_OFF,
                                        relay + INPUT_RELAY_SIZE, 0x97FFFEF3u, "group", relay_kind);
    pm_emit_log(api, grouped ? "VMOD_INPUT_TRACE grouped_hook=ready"
                             : "VMOD_INPUT_TRACE grouped_hook=unavailable");
    return primary;
}

static u32 settled_system_mode(const PilotApi *api) {
    u32 model[(APPFW_SYSTEM_OPTION_OFF - APPFW_SYSTEM_MODE_OFF) / sizeof(u32) + 1u];
    u32 transition;
    if (!g_appfw_base || !api->memory_read ||
        api->memory_read(g_appfw_base + APPFW_SYSTEM_MODE_OFF, model,
                         sizeof(model)) != PILOT_STATUS_OK ||
        api->memory_read(g_appfw_base + APPFW_MODE_TRANSITION_OFF, &transition,
                         sizeof(transition)) != PILOT_STATUS_OK ||
        transition != 0u || model[sizeof(model) / sizeof(u32) - 1u] != 0u)
        return APPFW_MODE_UNKNOWN;
    return model[0];
}

static int shooting_system_settled(const PilotApi *api) {
    u32 mode = settled_system_mode(api);
    return mode == APPFW_MODE_REC_STILL || mode == APPFW_MODE_REC_MOVIE;
}

static int configured_mode(const PilotApi *api, int mode, int slots, int trace) {
    if (!is_slot_mode(mode))
        return mode;
    if (!slots)
        return shoot_selector_is(api, APPFW_SHOOT_MOVIE) ? mode : VMODE_STOCK;

    /* Both values are sampled together, as in the release module. */
    u32 values[7];
    PilotStatus status = PILOT_STATUS_INVALID_ARGUMENT;
    if (g_appfw_base && api->memory_read)
        status = api->memory_read(g_appfw_base + APPFW_DIAL_POSITION_OFF,
                                  values, sizeof(values));

    static char previous[112];
    char message[112];
    if (status != PILOT_STATUS_OK) {
        snprintf(message, sizeof(message),
                 "VMOD_DIAG_SLOT mask=%d read=%d appfw=%d",
                 slots, (int)status, g_appfw_base != 0);
        if (trace)
            log_probe_change(api, previous, sizeof(previous), message);
        return VMODE_STOCK;
    }

    u32 dial = values[0];
    u32 selector = values[(APPFW_SHOOT_SELECTOR_OFF - APPFW_DIAL_POSITION_OFF) / sizeof(u32)];
    int matches = selector == APPFW_SHOOT_MOVIE &&
                  dial >= APPFW_DIAL_MR1 && dial <= APPFW_DIAL_MR1 + 2u &&
                  (slots & (1u << (dial - APPFW_DIAL_MR1)));
    snprintf(message, sizeof(message),
             "VMOD_DIAG_SLOT mask=%d dial=%u selector=%u matches=%d",
             slots, dial, selector, matches);
    if (trace)
        log_probe_change(api, previous, sizeof(previous), message);
    return matches ? mode : VMODE_STOCK;
}

#include "pilot_video_frame_rates.inc"

static int eligible_video_mode(const PilotApi *api, int target) {
    return hd_source_permits_mode(api, target) && frame_rate_permits_mode(api, target, 1)
               ? target : VMODE_STOCK;
}

static int effective_mode(const PilotApi *api, int mode, int slots) {
    return eligible_video_mode(api, configured_mode(api, mode, slots, 1));
}

static int selected_open_gate_slot(const PilotApi *api, int desired, int slots) {
    pthread_mutex_lock(&g_state_lock);
    int unchanged = g_desired_mode == desired && g_apply_slots == slots &&
                    g_applied_mode == VMODE_STOCK;
    pthread_mutex_unlock(&g_state_lock);
    return unchanged && slots && effective_mode(api, desired, slots) == desired;
}

static int movie_pipeline_idle(const PilotApi *api) {
    static char previous[136];
    char message[136];
    u32 rec_state = 0;
    PilotStatus status = PILOT_STATUS_INVALID_ARGUMENT;
    if (g_appfw_base && api->memory_read) {
        status = api->memory_read(g_appfw_base + APPFW_MOVIE_REC_STATE_OFF,
                                  &rec_state, sizeof(rec_state));
    }

    /* Sony's recorder uses 1, 2 and 3 for starting, recording and stopping.
     * Its own idle check accepts only the initial and stopped states. */
    if (status != PILOT_STATUS_OK ||
        (rec_state != APPFW_MOVIE_REC_IDLE && rec_state != APPFW_MOVIE_REC_STOPPED)) {
        snprintf(message, sizeof(message),
                 "VMOD_REC_GUARD blocked state_rc=%d state=%u", (int)status, rec_state);
        log_probe_change(api, previous, sizeof(previous), message);
        return 0;
    }

    typedef void *(*get_seq_mgr_fn)(void);
    typedef void *(*find_sequence_fn)(void *, u32);
    get_seq_mgr_fn get_mgr = (get_seq_mgr_fn)(uintptr_t)(g_appfw_base + APPFW_GET_SEQ_MGR_OFF);
    find_sequence_fn find_sequence = (find_sequence_fn)(uintptr_t)(g_appfw_base + APPFW_SEQ_LOOKUP_OFF);
    void *mgr = get_mgr();
    static const u32 busy_sequences[] = {
        APPFW_SEQ_ID_MODE_TRANSITION,
        0x26u, /* playback */
        0x2du, /* movie playback */
        0x31u, /* start recording */
        0x32u, /* stop recording */
        APPFW_SEQ_ID_MOVIE_FMT,
    };
    if (!mgr) {
        log_probe_change(api, previous, sizeof(previous),
                         "VMOD_DIAG_IDLE blocked=no_sequence_manager");
        return 0;
    }
    for (size_t i = 0; i < sizeof(busy_sequences) / sizeof(busy_sequences[0]); ++i) {
        if (find_sequence(mgr, busy_sequences[i])) {
            snprintf(message, sizeof(message),
                     "VMOD_DIAG_IDLE blocked=active_sequence id=0x%x", busy_sequences[i]);
            log_probe_change(api, previous, sizeof(previous), message);
            return 0;
        }
    }
    snprintf(message, sizeof(message), "VMOD_REC_GUARD ready state=%u", rec_state);
    log_probe_change(api, previous, sizeof(previous), message);
    return 1;
}

static void show_toast(const char *msg, u32 ms) {
    if (pilot_ui_show_text(msg, ms) != PILOT_STATUS_OK)
        pm_toast_show("vmod", 0, 36, 480, 32, msg, ms);
}

/* Wait for appFw boot / wake init to settle BEFORE touching live CP DMA so the
 * screen never sits in a mismatched DMA-vs-ISP debayer state while waiting. */
static void wait_appfw_settle(const PilotApi *api, u32 settle_ms) {
    u64 appfw = pm_find_so_base("appFw.so");
    if (appfw) {
        typedef void *(*get_seq_mgr_fn)(void);
        typedef void *(*find_sequence_fn)(void *mgr, u32 seq_id);
        get_seq_mgr_fn get_mgr = (get_seq_mgr_fn)(uintptr_t)(appfw + APPFW_GET_SEQ_MGR_OFF);
        find_sequence_fn  find_sequence = (find_sequence_fn)(uintptr_t)(appfw + APPFW_SEQ_LOOKUP_OFF);
        void *mgr = get_mgr();
        if (mgr) {
            for (u32 w = 0; w < 60u && find_sequence(mgr, APPFW_SEQ_ID_MOVIE_FMT); ++w)
                usleep(50000);
        }
    }
    if (settle_ms > 0u)
        usleep((useconds_t)(settle_ms * 1000u));
    (void)api;
}

static int requested_system_mode_is(const PilotApi *api, u32 expected);

static int open_gate_movie_idle(const PilotApi *api) {
    return settled_system_mode(api) == APPFW_MODE_REC_MOVIE &&
           requested_system_mode_is(api, APPFW_MODE_REC_MOVIE) &&
           movie_pipeline_idle(api);
}

/* --- Native appFw pipeline reload (0xCA + 0x32F) --- */
static int reload_movie_pipeline(const PilotApi *api, int is_boot, int require_movie) {
    u64 appfw = pm_find_so_base("appFw.so");
    if (!appfw) {
        pm_emit_log(api, "VMOD_RELOAD skip=NO_APPFW");
        return 0;
    }

    typedef void *(*get_seq_mgr_fn)(void);
    typedef void  (*start_seq_fn)(void *mgr, u32 seq_id, void *arg);
    typedef void  (*start_disp_fn)(void *mgr, u32 seq_id, void *arg, u32 flag);
    typedef void *(*find_sequence_fn)(void *mgr, u32 seq_id);

    get_seq_mgr_fn get_mgr = (get_seq_mgr_fn)(uintptr_t)(appfw + APPFW_GET_SEQ_MGR_OFF);
    start_seq_fn   start_s = (start_seq_fn)(uintptr_t)(appfw + APPFW_SEQ_SET_MOVIE_FMT_OFF);
    start_disp_fn  start_d = (start_disp_fn)(uintptr_t)(appfw + APPFW_SEQ_DISP_UPDATE_OFF);
    find_sequence_fn  find_sequence = (find_sequence_fn)(uintptr_t)(appfw + APPFW_SEQ_LOOKUP_OFF);

    void *mgr = get_mgr();
    if (!mgr) {
        pm_emit_log(api, "VMOD_RELOAD skip=NO_SEQ_MGR");
        return 0;
    }

    /* Fire 0xCA immediately after live CP DMA patch (0ms gap -> no debayer glitch).
     * On boot/wake, if appFw was still busy and dropped 0xCA (ca_ms < 100ms),
     * retry once after 400ms so VDF surface always rebuilds cleanly (no bottom 1/4 block). */
    long ca_ms = 0;
    int tries = 0;
    int max_tries = is_boot ? 2 : 1;
    for (tries = 1; tries <= max_tries; ++tries) {
        struct timespec c0, c1;
        clock_gettime(CLOCK_MONOTONIC, &c0);
        if (require_movie && !open_gate_movie_idle(api)) {
            pm_emit_log(api, "VMOD_RELOAD deferred=movie_busy");
            return 0;
        }
        start_s(mgr, APPFW_SEQ_ID_MOVIE_FMT, 0);
        usleep(50000);
        for (u32 w = 0; w < 50u && find_sequence(mgr, APPFW_SEQ_ID_MOVIE_FMT); ++w)
            usleep(50000);
        clock_gettime(CLOCK_MONOTONIC, &c1);
        ca_ms = (c1.tv_sec - c0.tv_sec) * 1000L + (c1.tv_nsec - c0.tv_nsec) / 1000000L;
        if (ca_ms >= 100L || tries >= max_tries)
            break;
        usleep(400000);
    }

    struct timespec d0, d1;
    clock_gettime(CLOCK_MONOTONIC, &d0);
    if (require_movie && !open_gate_movie_idle(api)) {
        pm_emit_log(api, "VMOD_RELOAD display_deferred=movie_busy");
        return 0;
    }
    start_d(mgr, APPFW_SEQ_ID_DISP_UPDATE, 0, 1u);
    usleep(50000);
    for (u32 w = 0; w < 30u && find_sequence(mgr, APPFW_SEQ_ID_DISP_UPDATE); ++w)
        usleep(50000);
    clock_gettime(CLOCK_MONOTONIC, &d1);
    long disp_ms = (d1.tv_sec - d0.tv_sec) * 1000L + (d1.tv_nsec - d0.tv_nsec) / 1000000L;

    char line[160];
    int format_running = find_sequence(mgr, APPFW_SEQ_ID_MOVIE_FMT) != NULL;
    int display_running = find_sequence(mgr, APPFW_SEQ_ID_DISP_UPDATE) != NULL;
    snprintf(line, sizeof(line), "VMOD_RELOAD seq=0xca+0x32f boot=%d tries=%d ca_ms=%ld disp_ms=%ld run=%d/%d",
             is_boot, tries, ca_ms, disp_ms, format_running, display_running);
    pm_emit_log(api, line);
    return !format_running && !display_running;
}

/* =========================================================================
 *  PART 1: 2K OpenGate (1920x1280 3:2 on HD 24-60p)
 * ========================================================================= */
static const char *apply_og2k_ap(int enable) {
    u64 base = pm_find_so_base("libmpr.so");
    if (!base) return "LIBMPR_NOT_FOUND";
    static const u64 offs[4] = {0x27e5acULL, 0x27e5dcULL, 0x27e624ULL, 0x27e684ULL};
    static const u8 stock[4] = {0x80, 0x07, 0x38, 0x04};
    static const u8 patch[4] = {0x80, 0x07, 0x00, 0x05};
    const char *rc = pm_ap_patch_ro_multi(base, offs, 4u,
                                          enable ? stock : patch,
                                          enable ? patch : stock, 4u);
    if (strcmp(rc, "APPLY_OK") != 0 && strcmp(rc, "ALREADY_PATCHED") != 0)
        return rc;

    /* Playback CompareResolution (0x15e4f4): 1920-wide height eq -> hs (>=1080) */
    static const u8 cmp_stock[4] = {0xe0, 0x17, 0x9f, 0x1a};
    static const u8 cmp_patch[4] = {0xe0, 0x37, 0x9f, 0x1a};
    const u8 *exp = enable ? cmp_stock : cmp_patch;
    const u8 *rep = enable ? cmp_patch : cmp_stock;
    u8 *dst = (u8 *)(uintptr_t)(base + 0x15e4f4ULL);
    if (memcmp(dst, rep, 4u) != 0) {
        if (memcmp(dst, exp, 4u) != 0) return "MPR_PB_MISMATCH";
        u64 page = (base + 0x15e4f4ULL) & ~(PM_PAGE_SIZE - 1ULL);
        if (mprotect((void *)(uintptr_t)page, (size_t)PM_PAGE_SIZE,
                     PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
            return "MPR_PB_MPROTECT_FAIL";
        memcpy(dst, rep, 4u);
        __builtin___clear_cache((char *)dst, (char *)(dst + 4u));
        (void)mprotect((void *)(uintptr_t)page, (size_t)PM_PAGE_SIZE,
                       PROT_READ | PROT_EXEC);
        if (memcmp(dst, rep, 4u) != 0) return "MPR_PB_VERIFY_FAIL";
    }
    return rc;
}

static int patch_avcam_phys_idempotent(const PilotApi *api, int fd, u64 off,
                                       const u8 *exp, const u8 *rep, size_t len) {
    u64 phys = AVCAM_BASE_PHYS + off;
    u8 cur[32], rb[32];
    memset(cur, 0, sizeof(cur));
    if (len == 0u || len > sizeof(cur)) return 0;
    if (pread(fd, cur, len, (off_t)phys) != (ssize_t)len) {
        if (api) {
            char line[96];
            snprintf(line, sizeof(line), "VMOD_PB_ERR off=0x%llx stage=pread_fail", (unsigned long long)off);
            pm_emit_log(api, line);
        }
        return 0;
    }
    if (memcmp(cur, rep, len) == 0) return 1;
    if (memcmp(cur, exp, len) != 0) {
        if (api) {
            char line[128];
            snprintf(line, sizeof(line),
                     "VMOD_PB_ERR off=0x%llx stage=mismatch cur=%02x%02x%02x%02x exp=%02x%02x%02x%02x",
                     (unsigned long long)off,
                     cur[0], cur[1], cur[2], cur[3],
                     exp[0], exp[1], exp[2], exp[3]);
            pm_emit_log(api, line);
        }
        return 0;
    }
    u64 page = phys & ~0xFFFULL;
    u64 p_off = phys - page;
    size_t map_len = (p_off + len > 0x1000ULL) ? 0x2000u : 0x1000u;
    void *m = mmap(0, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)page);
    if (m == MAP_FAILED) return 0;
    u8 *dst = (u8 *)m + p_off;
    memcpy(dst, rep, len);
    pm_dcache_clean_inval(dst, len);
    munmap(m, map_len);
    if (pread(fd, rb, len, (off_t)phys) != (ssize_t)len) return 0;
    return memcmp(rb, rep, len) == 0;
}

static const char *apply_og2k_avcam(const PilotApi *api, int enable) {
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) return "DEVMEM_OPEN_FAIL";

    const u64 map_off = 0x393000ULL;
    const size_t map_len = 0x52000u;
    void *m = mmap(0, map_len, PROT_READ | PROT_WRITE, MAP_SHARED,
                   fd, (off_t)(AVCAM_BASE_PHYS + map_off));
    if (m == MAP_FAILED) { close(fd); return "MMAP_FAIL"; }
    u8 *base = (u8 *)m;

    const u16 from_h = enable ? 1080u : 1280u;
    const u16 to_h   = enable ? 1280u : 1080u;

    u32 cc_count = 0;
    for (u32 i = 0; i < 689u; ++i) {
        u8 *r = base + (0x3936E8u - (u32)map_off) + i * 0x90u;
        u16 w = pm_rd_u16(r, 0x7Eu), h = pm_rd_u16(r, 0x80u);
        if (w == 1920u && (h == 1080u || h == 1280u)) {
            if (h == from_h) pm_wr_u16(r, 0x80u, to_h);
            cc_count++;
        }
    }

    u32 avc_count = 0;
    for (u32 idx = 0; idx < 374u; ++idx) {
        u32 off = 0x3ABA78u + idx * 0x100u;
        u8 *r = base + (off - (u32)map_off);
        if (!g_avc_lvl_saved)
            g_avc_orig_lvl[idx] = r[0xA7u];
        u16 w = pm_rd_u16(r, 0x04u), h = pm_rd_u16(r, 0x06u);
        if (w == 1920u && (h == 1080u || h == 1280u)) {
            if (h == from_h) {
                pm_wr_u16(r, 0x06u, to_h);
                pm_wr_u32(r, 0x38u, (u32)to_h);
                pm_wr_u16(r, 0x90u, to_h);
                {
                    u16 from_mb_half = enable ? 0x0210u : 0x0280u;
                    u16 to_mb_half   = enable ? 0x0280u : 0x0210u;
                    if (pm_rd_u16(r, 0x56u) == from_mb_half)
                        pm_wr_u16(r, 0x56u, to_mb_half);
                }
                if (enable) {
                    if (r[0xA7u] < 52u) r[0xA7u] = 52u;
                } else if (g_avc_lvl_saved) {
                    r[0xA7u] = g_avc_orig_lvl[idx];
                }
            }
            avc_count++;
        }
    }
    g_avc_lvl_saved = 1;

    for (u32 off = 0x3C3078u; off < 0x3E4778u; off += 0x100u) {
        u8 *r = base + (off - (u32)map_off);
        u16 w = pm_rd_u16(r, 0x04u), h = pm_rd_u16(r, 0x06u);
        if (w == 1920u && (h == 1080u || h == 1280u)) {
            if (h == from_h) {
                pm_wr_u16(r, 0x06u, to_h);
                pm_wr_u32(r, 0x38u, (u32)to_h);
                pm_wr_u16(r, 0x8Cu, to_h);
            }
        }
    }

    pm_dcache_clean_inval(base, map_len);
    munmap(m, map_len);

    /* Playback fixes for 1920x1280: pbformat (0x115de8), pbaspect (0x23e510), avdec HD (0xc00378) */
    static const u8 pbf_stock[4] = {0xe1, 0x00, 0x00, 0x54};
    static const u8 pbf_patch[4] = {0xe3, 0x00, 0x00, 0x54};
    static const u8 pba_stock[28] = {
        0xbf, 0xe2, 0x10, 0x71, 0xe0, 0x02, 0x00, 0x54,
        0xbf, 0xc2, 0x21, 0x71, 0xe0, 0x03, 0x00, 0x54,
        0x08, 0x1c, 0x82, 0x52, 0xbf, 0x02, 0x08, 0x6b,
        0x01, 0x06, 0x00, 0x54
    };
    static const u8 pba_patch[28] = {
        0xbf, 0xc2, 0x21, 0x71, 0x20, 0x04, 0x00, 0x54,
        0x08, 0x1c, 0x82, 0x52, 0xbf, 0x02, 0x08, 0x6b,
        0x60, 0x00, 0x00, 0x54, 0xbf, 0xe2, 0x10, 0x71,
        0x42, 0x02, 0x00, 0x54
    };
    static const u8 dec_stock[4] = {0x80, 0x07, 0x40, 0x04};
    static const u8 dec_patch[4] = {0x80, 0x07, 0x00, 0x05};

    int pb_ok = 1;
    pb_ok &= patch_avcam_phys_idempotent(api, fd, 0x115de8ULL,
                                         enable ? pbf_stock : pbf_patch,
                                         enable ? pbf_patch : pbf_stock, 4u);
    pb_ok &= patch_avcam_phys_idempotent(api, fd, 0x23e510ULL,
                                         enable ? pba_stock : pba_patch,
                                         enable ? pba_patch : pba_stock, 28u);
    pb_ok &= patch_avcam_phys_idempotent(api, fd, 0xc00378ULL,
                                         enable ? dec_stock : dec_patch,
                                         enable ? dec_patch : dec_stock, 4u);

    close(fd);
    if (cc_count < 100u || avc_count < 100u) return "ROW_COUNT_LOW";
    if (!pb_ok) return "PB_PATCH_FAIL";
    return "APPLY_OK";
}

static const char *apply_cp_dma_table(const PilotApi *api,
                                      const struct cp_2k_patch *tbl, size_t n_dma,
                                      int enable, u32 *applied, u32 *skipped) {
    for (size_t i = 0; i < n_dma; ++i) {
        u8 cur[40], rb[40];
        u8 ln = tbl[i].len;
        const u8 *exp = enable ? tbl[i].stock : tbl[i].patch;
        const u8 *rep = enable ? tbl[i].patch : tbl[i].stock;

        if (api->cp_mem->read(tbl[i].va, cur, ln) != PILOT_STATUS_OK) {
            char err[96];
            snprintf(err, sizeof(err), "VMOD_DMA_ERR idx=%u va=0x%08x step=rd", (unsigned)i, tbl[i].va);
            pm_emit_log(api, err);
            return "CP_DMA_RD_FAIL";
        }
        if (memcmp(cur, rep, ln) == 0) { (*skipped)++; continue; }
        if (memcmp(cur, exp, ln) != 0) {
            char err[128];
            snprintf(err, sizeof(err), "VMOD_DMA_ERR idx=%u va=0x%08x step=cmp cur=%02x%02x%02x%02x",
                     (unsigned)i, tbl[i].va, cur[0], ln > 1u ? cur[1] : 0u,
                     ln > 2u ? cur[2] : 0u, ln > 3u ? cur[3] : 0u);
            pm_emit_log(api, err);
            return "CP_DMA_MISMATCH";
        }
        if (api->cp_mem->write(tbl[i].va, rep, ln) != PILOT_STATUS_OK) return "CP_DMA_WR_FAIL";
        if (api->cp_mem->read(tbl[i].va, rb, ln) != PILOT_STATUS_OK || memcmp(rb, rep, ln) != 0)
            return "CP_DMA_RB_FAIL";
        (*applied)++;
    }
    return "APPLY_OK";
}

static const char *apply_cp_uipc_table(const PilotApi *api,
                                       const struct cp_2k_patch *tbl, size_t n_uipc,
                                       int enable, u32 *applied, u32 *skipped) {
    for (size_t k = 0; k < n_uipc; ++k) {
        size_t i = enable ? k : (n_uipc - 1u - k);
        const u8 *exp = enable ? tbl[i].stock : tbl[i].patch;
        const u8 *rep = enable ? tbl[i].patch : tbl[i].stock;
        PilotStatus rc = pm_cp_patch_idempotent(api, tbl[i].va, exp, rep, tbl[i].len,
                                                applied, skipped);
        if (rc != PILOT_STATUS_OK) {
            u8 cur[4] = {0};
            (void)api->cp_mem->read(tbl[i].va, cur, tbl[i].len < 4u ? tbl[i].len : 4u);
            char err[128];
            snprintf(err, sizeof(err),
                     "VMOD_UIPC_ERR idx=%u va=0x%08x len=%u en=%d rc=%d cur=%02x%02x%02x%02x",
                     (unsigned)i, tbl[i].va, (unsigned)tbl[i].len, enable, (int)rc,
                     cur[0], cur[1], cur[2], cur[3]);
            pm_emit_log(api, err);
            return "CP_UIPC_FAIL";
        }
    }
    return "APPLY_OK";
}

static const char *apply_og2k_cp_dma(const PilotApi *api, int enable, u32 *applied, u32 *skipped) {
    return apply_cp_dma_table(api, CP_2K_DMA, sizeof(CP_2K_DMA) / sizeof(CP_2K_DMA[0]),
                              enable, applied, skipped);
}

static const char *apply_og2k_cp_uipc(const PilotApi *api, int enable, u32 *applied, u32 *skipped) {
    return apply_cp_uipc_table(api, CP_2K_UIPC, sizeof(CP_2K_UIPC) / sizeof(CP_2K_UIPC[0]),
                               enable, applied, skipped);
}

/* =========================================================================
 *  PART 3: 6K -> 1080p Oversampling (5952x3348 full readout on HD 24-60p)
 * ========================================================================= */
static int run_1080os(const PilotApi *api, int enable) {
    u32 w = 0, sk = 0;
    /* Patch cold UIPC tables FIRST, live DRVREC_idx10 DMA LAST (right before 0xCA)
     * to eliminate mid-stream debayer glitches. */
    const char *u = apply_cp_uipc_table(api, CP_1080OS_UIPC,
                                        sizeof(CP_1080OS_UIPC) / sizeof(CP_1080OS_UIPC[0]),
                                        enable, &w, &sk);
    const char *d = apply_cp_dma_table(api, CP_1080OS_DMA,
                                       sizeof(CP_1080OS_DMA) / sizeof(CP_1080OS_DMA[0]),
                                       enable, &w, &sk);
    char line[192];
    snprintf(line, sizeof(line), "VMOD_1080OS en=%d dma=%s uipc=%s w=%u sk=%u",
             enable, d, u, w, sk);
    pm_emit_log(api, line);
    return (strcmp(d, "APPLY_OK") == 0) && (strcmp(u, "APPLY_OK") == 0);
}

static const char *apply_og2k_cp_idx5(const PilotApi *api, int enable, u32 *applied, u32 *skipped) {
    static const u8 hd_stock[4] = {0x80, 0x07, 0x38, 0x04};
    static const u8 hd_patch[4] = {0x80, 0x07, 0x00, 0x05};
    static const u32 hd_vas[2]  = {(u32)CP_IDX5_VA0, (u32)CP_IDX5_VA1};
    const u8 *exp = enable ? hd_stock : hd_patch;
    const u8 *rep = enable ? hd_patch : hd_stock;
    for (size_t i = 0; i < 2u; ++i) {
        u8 cur[4];
        if (api->cp_mem->read(hd_vas[i], cur, 4u) == PILOT_STATUS_OK &&
            (memcmp(cur, hd_stock, 4u) == 0 || memcmp(cur, hd_patch, 4u) == 0)) {
            if (pm_cp_patch_idempotent(api, hd_vas[i], exp, rep, 4u, applied, skipped) != PILOT_STATUS_OK)
                return "CP_IDX5_FAIL";
        }
    }
    return "APPLY_OK";
}

static int run_og2k(const PilotApi *api, int enable) {
    u32 w = 0, sk = 0;
    const char *ap = apply_og2k_ap(enable);
    const char *av = apply_og2k_avcam(api, enable);
    const char *cp = "APPLY_OK";
    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write || !api->cp_mem->patch) {
        cp = "CP_API_MISSING";
    } else if (enable) {
        /* Patch cold UIPC tables & idx5 FIRST, live DRVREC_idx10 DMA LAST right before 0xCA
         * so LiveView never runs with mismatched DMA readout vs ISP demosaic geometry. */
        cp = apply_og2k_cp_uipc(api, 1, &w, &sk);
        if (strcmp(cp, "APPLY_OK") == 0) cp = apply_og2k_cp_idx5(api, 1, &w, &sk);
        if (strcmp(cp, "APPLY_OK") == 0) cp = apply_og2k_cp_dma(api, 1, &w, &sk);
    } else {
        cp = apply_og2k_cp_idx5(api, 0, &w, &sk);
        if (strcmp(cp, "APPLY_OK") == 0) cp = apply_og2k_cp_uipc(api, 0, &w, &sk);
        if (strcmp(cp, "APPLY_OK") == 0) cp = apply_og2k_cp_dma(api, 0, &w, &sk);
    }
    char line[192];
    snprintf(line, sizeof(line), "VMOD_OG2K en=%d ap=%s av=%s cp=%s w=%u skip=%u",
             enable, ap, av, cp, w, sk);
    pm_emit_log(api, line);
    int ok_ap = (strcmp(ap, "APPLY_OK") == 0 || strcmp(ap, "ALREADY_PATCHED") == 0);
    return ok_ap && (strcmp(av, "APPLY_OK") == 0) && (strcmp(cp, "APPLY_OK") == 0);
}

/* =========================================================================
 *  PART 2: 6K XAVC HS 4:2:0 10-bit (5760x3240, 24p/25p/30p/50p)
 *  Note: Only patches MPR_ROW5_OFF (4:2:0 10-bit); MPR_ROW7_OFF (4:2:2 10-bit)
 *  stays stock 4K because 6K 4:2:2 (~44.5 MiB/frame) exceeds CP 0x57F parent
 *  pool (71 MiB for 2 slots).
 * ========================================================================= */
static const char *apply_6k_ap(int enable) {
    u64 base = pm_find_so_base("libmpr.so");
    if (!base) return "LIBMPR_NOT_FOUND";
    static const u64 offs[1]  = {MPR_ROW5_OFF};
    static const u8 dim_4k[4] = {0x00, 0x0F, 0x70, 0x08};
    static const u8 dim_6k[4] = {0x80, 0x16, 0xA8, 0x0C};
    return pm_ap_patch_ro_multi(base, offs, 1u,
                                enable ? dim_4k : dim_6k,
                                enable ? dim_6k : dim_4k, 4u);
}

static int avcam_write_phys(int fd, u64 phys, const u8 *buf, u32 len) {
    u64 page = phys & ~0xFFFULL;
    u64 off  = phys - page;
    size_t map_len = (off + len > 0x1000ULL) ? 0x2000u : 0x1000u;
    void *m = mmap(0, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)page);
    if (m == MAP_FAILED) return 0;
    u8 *dst = (u8 *)m + off;
    memcpy(dst, buf, len);
    pm_dcache_clean_inval(dst, len);
    munmap(m, map_len);
    u8 rb[ES_ROW_LEN];
    if (pread(fd, rb, len, (off_t)phys) != (ssize_t)len) return 0;
    return memcmp(rb, buf, len) == 0;
}

static const char *apply_6k_avcam(int enable) {
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) return "DEVMEM_OPEN_FAIL";
    u8 cc_buf[CC_ROW_LEN], es_buf[ES_ROW_LEN];

    if (!g_avcam6k_saved) {
        for (u32 i = 0; i < AVCAM_6K_COUNT; ++i) {
            const struct avcam_pair *p = &AVCAM_6K_PAIRS[i];
            if (pread(fd, g_avcam6k_orig_cc[i], CC_ROW_LEN, (off_t)(AVCAM_BASE_PHYS + p->dst_cc_off)) != CC_ROW_LEN ||
                pread(fd, g_avcam6k_orig_es[i], ES_ROW_LEN, (off_t)(AVCAM_BASE_PHYS + p->dst_es_off)) != ES_ROW_LEN) {
                close(fd); return "AVCAM_SAVE_FAIL";
            }
            if (pm_rd_u32(g_avcam6k_orig_cc[i], 0x28u) != p->dst_id ||
                pm_rd_u32(g_avcam6k_orig_es[i], 0x20u) != p->dst_id) {
                close(fd); return "AVCAM_ID_MISMATCH";
            }
        }
        g_avcam6k_saved = 1;
    }

    for (u32 i = 0; i < AVCAM_6K_COUNT; ++i) {
        const struct avcam_pair *p = &AVCAM_6K_PAIRS[i];
        if (enable) {
            if (pread(fd, cc_buf, CC_ROW_LEN, (off_t)(AVCAM_BASE_PHYS + p->src_cc_off)) != CC_ROW_LEN ||
                pread(fd, es_buf, ES_ROW_LEN, (off_t)(AVCAM_BASE_PHYS + p->src_es_off)) != ES_ROW_LEN) {
                close(fd); return "AVCAM_SRC_RD_FAIL";
            }
            pm_wr_u32(cc_buf, 0x28u, p->dst_id);
            pm_wr_u32(cc_buf, 0x38u, 2u);
            pm_wr_u32(cc_buf, 0x3Cu, 8u);
            cc_buf[0x78u] = 2u; cc_buf[0x7Au] = 0u; cc_buf[0x85u] = 1u; cc_buf[0x86u] = 4u;
            pm_wr_u16(cc_buf, 0x7Eu, (u16)TARGET_6K_W);
            pm_wr_u16(cc_buf, 0x80u, (u16)TARGET_6K_H);

            pm_wr_u16(es_buf, 0x04u, (u16)TARGET_6K_W);
            pm_wr_u16(es_buf, 0x06u, (u16)TARGET_6K_H);
            pm_wr_u32(es_buf, 0x20u, p->dst_id);
            pm_wr_u32(es_buf, 0x34u, TARGET_6K_W);
            pm_wr_u32(es_buf, 0x38u, TARGET_6K_H);
            pm_wr_u32(es_buf, 0x4Cu, TARGET_6K_STRIDE);
            pm_wr_u16(es_buf, 0x56u, (u16)TARGET_6K_VCORE0);
            pm_wr_u16(es_buf, 0x8Au, (u16)TARGET_6K_W);
            pm_wr_u16(es_buf, 0x8Cu, (u16)TARGET_6K_H);
            es_buf[0x97u] = 1u; es_buf[0x9Eu] = 0xB7u;

            if (!avcam_write_phys(fd, AVCAM_BASE_PHYS + p->dst_cc_off, cc_buf, CC_ROW_LEN) ||
                !avcam_write_phys(fd, AVCAM_BASE_PHYS + p->dst_es_off, es_buf, ES_ROW_LEN)) {
                close(fd); return "AVCAM_WR_FAIL";
            }
        } else {
            if (!avcam_write_phys(fd, AVCAM_BASE_PHYS + p->dst_cc_off, g_avcam6k_orig_cc[i], CC_ROW_LEN) ||
                !avcam_write_phys(fd, AVCAM_BASE_PHYS + p->dst_es_off, g_avcam6k_orig_es[i], ES_ROW_LEN)) {
                close(fd); return "AVCAM_RESTORE_FAIL";
            }
        }
    }

    static const u8 tier3_stock[16] = {
        0x00,0x00,0x00,0x00, 0x73,0x04,0x00,0x00, 0x76,0x04,0x00,0x00, 0x79,0x04,0x00,0x00
    };
    static const u8 tier2_map[16] = {
        0x86,0x04,0x00,0x00, 0x74,0x04,0x00,0x00, 0x77,0x04,0x00,0x00, 0x7A,0x04,0x00,0x00
    };
    if (!avcam_write_phys(fd, AVCAM_BASE_PHYS + AVCAM_TIER3_OFF,
                          enable ? tier2_map : tier3_stock, 16u)) {
        close(fd); return "AVCAM_TIER3_FAIL";
    }
    close(fd);
    return "APPLY_OK";
}

static void make_cp_rec(u8 rec[20], u32 align_shift, u32 ext_id, u32 sz, u32 fl) {
    pm_wr_u32(rec, 0u,  0u);
    pm_wr_u32(rec, 4u,  align_shift);
    pm_wr_u32(rec, 8u,  ext_id);
    pm_wr_u32(rec, 12u, sz);
    pm_wr_u32(rec, 16u, fl);
}

static u32 cp_lookup_blk(const PilotApi *api, u32 blk_id) {
    u8 b2[2], b4[4];
    if (api->cp_mem->read(CP_BLK_IDX_TBL + (u64)blk_id * 2ULL, b2, 2u) != PILOT_STATUS_OK) return 0;
    u16 bidx = pm_rd_u16(b2, 0u);
    if (bidx >= 0x400u) return 0;
    if (api->cp_mem->read(CP_BLK_HDR_ARR + (u64)bidx * 0x50ULL, b4, 4u) != PILOT_STATUS_OK) return 0;
    return pm_rd_u32(b4, 0u);
}

static int cp_wr_verify(const PilotApi *api, u64 va, const u8 *buf, size_t len) {
    u8 rb[64];
    if (len > sizeof(rb)) return 0;
    if (api->cp_mem->write(va, buf, len) != PILOT_STATUS_OK) return 0;
    if (api->cp_mem->read(va, rb, len) != PILOT_STATUS_OK) return 0;
    return memcmp(rb, buf, len) == 0;
}

static const char *apply_6k_cp(const PilotApi *api, int enable) {
    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write)
        return "CP_API_MISSING";

    if (!g_cp6k_saved) {
        u8 su = 0xff, r446[8], r498[8];
        if (api->cp_mem->read(CP_SCALER_UNITS, &su, 1u) != PILOT_STATUS_OK || (su != 0u && su != 3u))
            return "CP_SU_RD_FAIL";
        if (api->cp_mem->read(CP_UNIT_ROW_446, r446, 8u) != PILOT_STATUS_OK ||
            api->cp_mem->read(CP_UNIT_ROW_498, r498, 8u) != PILOT_STATUS_OK)
            return "CP_ROW_RD_FAIL";
        u32 id446 = pm_rd_u32(r446, 0u), kp446 = pm_rd_u32(r446, 4u);
        u32 id498 = pm_rd_u32(r498, 0u), kp498 = pm_rd_u32(r498, 4u);
        if ((id446 != 0x446u && id446 != 0x43Fu) || id498 != 0x498u || kp498 < 0x025B8000u)
            return "CP_ROW_FOREIGN";
        u32 r46 = cp_lookup_blk(api, 0x46u), r8a = cp_lookup_blk(api, 0x8Au);
        if (r46 < 0x02570000u || r46 >= 0x02600000u || r8a < 0x02570000u || r8a >= 0x02600000u)
            return "CP_BLK_RANGE_FAIL";
        if (api->cp_mem->read(r46, g_cp6k_orig_rec46, 60u) != PILOT_STATUS_OK ||
            api->cp_mem->read(r8a, g_cp6k_orig_rec8a, 60u) != PILOT_STATUS_OK)
            return "CP_REC_RD_FAIL";
        if (pm_rd_u32(g_cp6k_orig_rec46, 8u) != 0x05F2u || pm_rd_u32(g_cp6k_orig_rec8a, 8u) != 0x057Fu)
            return "CP_REC_FOREIGN";
        g_cp6k_orig_su = 0u;
        g_cp6k_orig_kp446 = kp446;
        g_cp6k_kp498 = kp498;
        g_cp6k_rec46_va = r46;
        g_cp6k_rec8a_va = r8a;
        g_cp6k_saved = 1;
    }

    static const u8 idx3_stock[16] = {
        0x00,0x0F,0x70,0x08, 0x3E,0x04,0x00,0x00, 0x00,0x0F,0x70,0x08, 0xD9,0x02,0x00,0x00
    };
    static const u8 idx3_patch[16] = {
        0x80,0x16,0xA8,0x0C, 0x3E,0x04,0x00,0x00, 0x80,0x16,0xA8,0x0C, 0x3F,0x04,0x00,0x00
    };

    u8 su_val = enable ? 3u : g_cp6k_orig_su;
    u8 row446[8];
    pm_wr_u32(row446, 0u, enable ? 0x0000043Fu : 0x00000446u);
    pm_wr_u32(row446, 4u, enable ? g_cp6k_kp498 : g_cp6k_orig_kp446);

    u8 rec46[60], rec8a[60];
    if (enable) {
        for (int i = 0; i < 3; ++i)
            make_cp_rec(rec46 + i * 20, 7u, 0x05F2u, CP_5F2_NEW_SIZE, 0x0000010Fu);
        make_cp_rec(rec8a + 0,  7u, 0x057Fu, CP_57F_NEW_SIZE, 0x0000010Fu);
        make_cp_rec(rec8a + 20, 7u, 0x057Fu, CP_57F_NEW_SIZE, 0x0000010Fu);
        make_cp_rec(rec8a + 40, 4u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x0000010Fu);

        if (!cp_wr_verify(api, CP_SCALER_UNITS, &su_val, 1u)) return "CP_SU_WR_FAIL";
        if (!cp_wr_verify(api, CP_UNIT_ROW_446, row446, 8u))  return "CP_ROW_WR_FAIL";
        if (!cp_wr_verify(api, g_cp6k_rec46_va, rec46, 60u))  return "CP_R46_WR_FAIL";
        if (!cp_wr_verify(api, g_cp6k_rec8a_va, rec8a, 60u))  return "CP_R8A_WR_FAIL";
        if (!cp_wr_verify(api, CP_IDX3_VA, idx3_patch, 16u))  return "CP_IDX3_WR_FAIL";
    } else {
        if (!cp_wr_verify(api, CP_IDX3_VA, idx3_stock, 16u))           return "CP_IDX3_UN_FAIL";
        if (!cp_wr_verify(api, g_cp6k_rec8a_va, g_cp6k_orig_rec8a, 60u)) return "CP_R8A_UN_FAIL";
        if (!cp_wr_verify(api, g_cp6k_rec46_va, g_cp6k_orig_rec46, 60u)) return "CP_R46_UN_FAIL";
        if (!cp_wr_verify(api, CP_UNIT_ROW_446, row446, 8u))           return "CP_ROW_UN_FAIL";
        if (!cp_wr_verify(api, CP_SCALER_UNITS, &su_val, 1u))          return "CP_SU_UN_FAIL";
    }
    return "APPLY_OK";
}

static int run_6k(const PilotApi *api, int enable) {
    const char *ap = apply_6k_ap(enable);
    const char *av = apply_6k_avcam(enable);
    const char *cp = apply_6k_cp(api, enable);
    char line[192];
    snprintf(line, sizeof(line), "VMOD_6K en=%d ap=%s av=%s cp=%s", enable, ap, av, cp);
    pm_emit_log(api, line);
    int ok_ap = (strcmp(ap, "APPLY_OK") == 0 || strcmp(ap, "ALREADY_PATCHED") == 0);
    return ok_ap && (strcmp(av, "APPLY_OK") == 0) && (strcmp(cp, "APPLY_OK") == 0);
}

/* =========================================================================
 *  PART 4: 4K OpenGate (3840x2560) & 5.76K OpenGate (5760x3840)
 *          Credits: GitHub @resaviewsgit, Instagram @resaviews
 * ========================================================================= */
static int detect_timing_pal(const PilotApi *api) {
    if (g_timing_pal >= 0)
        return g_timing_pal;
    u8 b = 0;
    if (!api || !api->cp_mem || !api->cp_mem->read ||
        api->cp_mem->read(0x025DAEACULL + 0xBCULL, &b, 1u) != PILOT_STATUS_OK)
        return 0;
    if (b == 0x66u || b == 0x22u) {
        g_timing_pal = 1;
        return 1;
    }
    if (b == 0x7Fu || b == 0x3Eu) {
        g_timing_pal = 0;
        return 0;
    }
    return 0;
}

static const char *apply_al_libmpr_items(const al6k_ap_patch_t *items, size_t count,
                                         int enable, u32 *applied, u32 *skipped) {
    u64 base = pm_find_so_base("libmpr.so");
    if (!base) return "LIBMPR_NOT_FOUND";
    for (size_t i = 0; i < count; ++i) {
        const al6k_ap_patch_t *it = &items[i];
        const u8 *exp = enable ? it->old_b : it->new_b;
        const u8 *rep = enable ? it->new_b : it->old_b;
        u8 *dst = (u8 *)(uintptr_t)(base + it->addr);
        if (memcmp(dst, rep, it->len) == 0) { (*skipped)++; continue; }
        if (memcmp(dst, exp, it->len) != 0) return "LIBMPR_MISMATCH";
        u64 page = (base + it->addr) & ~(PM_PAGE_SIZE - 1ULL);
        size_t span = (size_t)((((base + it->addr) - page) + it->len + PM_PAGE_SIZE - 1ULL) & ~(PM_PAGE_SIZE - 1ULL));
        int is_code = (it->addr < 0x270000ULL);
        int orig_prot = is_code ? (PROT_READ | PROT_EXEC) : PROT_READ;
        if (mprotect((void *)(uintptr_t)page, span, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
            return "MPROTECT_RW_FAIL";
        memcpy(dst, rep, it->len);
        __builtin___clear_cache((char *)dst, (char *)(dst + it->len));
        (void)mprotect((void *)(uintptr_t)page, span, orig_prot);
        if (memcmp(dst, rep, it->len) != 0) return "LIBMPR_VERIFY_FAIL";
        (*applied)++;
    }
    return "APPLY_OK";
}

static const char *apply_al_avcam_items(const al6k_ap_patch_t *items, size_t count,
                                        int enable, u32 *applied, u32 *skipped) {
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) return "DEVMEM_OPEN_FAIL";
    u8 cur[32], rb[32];
    for (size_t i = 0; i < count; ++i) {
        const al6k_ap_patch_t *it = &items[i];
        const u8 *exp = enable ? it->old_b : it->new_b;
        const u8 *rep = enable ? it->new_b : it->old_b;
        u64 phys = AVCAM_BASE_PHYS + it->addr;
        if (it->len == 0u || it->len > sizeof(cur)) { close(fd); return "AVCAM_LEN_ERR"; }
        if (pread(fd, cur, it->len, (off_t)phys) != (ssize_t)it->len) { close(fd); return "AVCAM_RD_FAIL"; }
        if (memcmp(cur, rep, it->len) == 0) { (*skipped)++; continue; }
        if (memcmp(cur, exp, it->len) != 0) { close(fd); return "AVCAM_MISMATCH"; }
        u64 page = phys & ~0xFFFULL;
        u64 p_off = phys - page;
        size_t map_len = (p_off + it->len > 0x1000ULL) ? 0x2000u : 0x1000u;
        void *m = mmap(0, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)page);
        if (m == MAP_FAILED) { close(fd); return "AVCAM_MMAP_FAIL"; }
        u8 *dst = (u8 *)m + p_off;
        memcpy(dst, rep, it->len);
        pm_dcache_clean_inval(dst, it->len);
        munmap(m, map_len);
        if (pread(fd, rb, it->len, (off_t)phys) != (ssize_t)it->len || memcmp(rb, rep, it->len) != 0) {
            close(fd);
            return "AVCAM_RB_FAIL";
        }
        (*applied)++;
    }
    close(fd);
    return "APPLY_OK";
}

static const char *apply_al_cp_ro_items(const PilotApi *api, const al6k_cp_patch_t *items,
                                        size_t count, int enable, u32 *applied, u32 *skipped) {
    for (size_t k = 0; k < count; ++k) {
        size_t i = enable ? k : (count - 1u - k);
        const al6k_cp_patch_t *it = &items[i];
        const u8 *exp = enable ? it->old_b : it->new_b;
        const u8 *rep = enable ? it->new_b : it->old_b;
        PilotStatus rc = pm_cp_patch_idempotent(api, (u64)it->addr, exp, rep, (size_t)it->len,
                                                applied, skipped);
        if (rc != PILOT_STATUS_OK) {
            u8 cur[4] = {0};
            (void)api->cp_mem->read((u64)it->addr, cur, it->len < 4u ? it->len : 4u);
            char err[128];
            snprintf(err, sizeof(err),
                     "VMOD_UIPC_ERR idx=%u va=0x%08x len=%u en=%d rc=%d cur=%02x%02x%02x%02x",
                     (unsigned)i, it->addr, (unsigned)it->len, enable, (int)rc,
                     cur[0], cur[1], cur[2], cur[3]);
            pm_emit_log(api, err);
            return "CP_UIPC_FAIL";
        }
    }
    return "APPLY_OK";
}

/* A6700 2.00 lcdfill v3 additions. Keep the EVF's letterbox and use a
 * 3:2 picture ratio, with corresponding AF and tracking rectangles. */
static const al6k_cp_patch_t kOpenGateEvfDisplay[] = {
    {0x001F61A4u, 8u, {0x4f,0xf0,0x09,0x0e,0x08,0xbf,0x10,0x20},
                      {0x4f,0xf0,0x02,0x0e,0x08,0xbf,0x03,0x20}},
    {0x00E99E88u, 8u, {0x00,0x00,0x3c,0x00,0x80,0x02,0x68,0x01},
                      {0x00,0x00,0x1a,0x00,0x80,0x02,0xac,0x01}},
    {0x00E99EE8u, 8u, {0x00,0x00,0x3c,0x00,0x80,0x02,0x68,0x01},
                      {0x00,0x00,0x1a,0x00,0x80,0x02,0xac,0x01}},
};

/* During Photo, restore nearby read-only sensor entries with one checked
 * transaction per range. Keep the original reverse order between ranges
 * and preserve the bytes between the known entries. */
static const char *restore_sensor_cp_ro_in_photo(const PilotApi *api, u32 *applied, u32 *skipped) {
    static const size_t max_gap = 16u;
    u8 current[256], replacement[256];
    u32 batches = 0;
    for (size_t end = AL6K_SENSOR_CP_RO_COUNT; end > 0u;) {
        size_t first = end - 1u;
        u32 base = AL6K_SENSOR_CP_RO[first].addr;
        const u32 limit = base + AL6K_SENSOR_CP_RO[first].len;
        while (first > 0u) {
            const al6k_cp_patch_t *prev = &AL6K_SENSOR_CP_RO[first - 1u];
            u32 prev_end = prev->addr + prev->len;
            if (prev_end > base || base - prev_end > max_gap ||
                limit - prev->addr > sizeof(current) ||
                (prev->addr >> 12) != ((limit - 1u) >> 12))
                break;
            --first;
            base = prev->addr;
        }
        size_t span = limit - base;
        if (api->cp_mem->read(base, current, span) != PILOT_STATUS_OK)
            return "CP_SENSOR_BATCH_READ";
        memcpy(replacement, current, span);
        u32 written_count = 0;
        for (size_t i = first; i < end; ++i) {
            const al6k_cp_patch_t *entry = &AL6K_SENSOR_CP_RO[i];
            size_t off = entry->addr - base;
            if (memcmp(current + off, entry->old_b, entry->len) == 0)
                continue;
            if (memcmp(current + off, entry->new_b, entry->len) != 0)
                return "CP_SENSOR_BATCH_MISMATCH";
            memcpy(replacement + off, entry->old_b, entry->len);
            ++written_count;
        }
        if (written_count) {
            if (api->cp_mem->patch(base, current, replacement, span) != PILOT_STATUS_OK)
                return "CP_SENSOR_BATCH_WRITE";
            ++batches;
        }
        *applied += written_count;
        *skipped += (u32)(end - first) - written_count;
        end = first;
    }
    char line[88];
    snprintf(line, sizeof(line), "VMOD_SENSOR_RESTORE entries=%u writes=%u",
             AL6K_SENSOR_CP_RO_COUNT, batches);
    pm_emit_log(api, line);
    return "APPLY_OK";
}

static const char *apply_al_cp_ram_items(const PilotApi *api, const al6k_cp_patch_t *items,
                                         size_t count, int enable, u32 *applied, u32 *skipped) {
    u8 cur[64], rb[64];
    for (size_t k = 0; k < count; ++k) {
        size_t i = enable ? k : (count - 1u - k);
        const al6k_cp_patch_t *it = &items[i];
        const u8 *exp = enable ? it->old_b : it->new_b;
        const u8 *rep = enable ? it->new_b : it->old_b;
        if (it->len == 0u || it->len > sizeof(cur)) return "CP_LEN_ERR";
        if (api->cp_mem->read((u64)it->addr, cur, it->len) != PILOT_STATUS_OK) return "CP_DMA_RD_FAIL";
        if (memcmp(cur, rep, it->len) == 0) { (*skipped)++; continue; }
        if (memcmp(cur, exp, it->len) != 0) {
            char err[128];
            snprintf(err, sizeof(err), "VMOD_DMA_ERR idx=%u va=0x%08x step=cmp cur=%02x%02x%02x%02x",
                     (unsigned)i, it->addr, cur[0], it->len > 1u ? cur[1] : 0u,
                     it->len > 2u ? cur[2] : 0u, it->len > 3u ? cur[3] : 0u);
            pm_emit_log(api, err);
            return "CP_DMA_MISMATCH";
        }
        if (api->cp_mem->write((u64)it->addr, rep, it->len) != PILOT_STATUS_OK) {
            if (api->cp_mem->patch((u64)it->addr, exp, rep, it->len) != PILOT_STATUS_OK)
                return "CP_DMA_WR_FAIL";
        }
        if (api->cp_mem->read((u64)it->addr, rb, it->len) != PILOT_STATUS_OK || memcmp(rb, rep, it->len) != 0)
            return "CP_DMA_RB_FAIL";
        (*applied)++;
    }
    return "APPLY_OK";
}

/* The Open Gate design sizes the raw buffer before the movie pool is opened. */
#define OG_DMM_WORKSPACE_PTR 0x019D8058u
#define OG_DMM_UNITS_PTR     0x019D7BACu
#define OG_DMM_UNITS_OFFSET  0x107E0u
#define OG_DMM_UNIT_SIZE     0x50u
#define OG_DMM_UNIT_COUNT    1408u
#define OG_DMM_POOL_SIZE     (OG_DMM_UNIT_SIZE * OG_DMM_UNIT_COUNT)
#define OG_DMM_RAW_MIN_SIZE  23943680u
#define OG_DMM_RAW_STOCK_SIZE 20189696u
#define OG_BUFFER_AUTO_STILL 0x100u
#define OG_DMM_READ_CHUNK    3840u

/* Write the four size fields together in a single compare-and-write transfer. */
#define OG_DMM_RECORDS_VA    0x02580CCCu
#define OG_DMM_RECORDS_LEN   (0x02580DF8u - OG_DMM_RECORDS_VA)

static u8 g_og_dmm_units[OG_DMM_POOL_SIZE];

static const char *validate_open_gate_allocations(const PilotApi *api, int resizing,
                                                   int require_live_raw) {
    u32 workspace, units;
    if (api->cp_mem->read(OG_DMM_WORKSPACE_PTR, &workspace, sizeof(workspace)) != PILOT_STATUS_OK ||
        api->cp_mem->read(OG_DMM_UNITS_PTR, &units, sizeof(units)) != PILOT_STATUS_OK)
        return "POOL_READ_FAILED";
    if (workspace < 0x108000u || (workspace & 3u) ||
        (u64)workspace + OG_DMM_UNITS_OFFSET != units ||
        (u64)units + OG_DMM_POOL_SIZE > 0x10000000u)
        return "POOL_LAYOUT_UNKNOWN";

    for (size_t offset = 0; offset < sizeof(g_og_dmm_units); offset += OG_DMM_READ_CHUNK) {
        size_t length = sizeof(g_og_dmm_units) - offset;
        if (length > OG_DMM_READ_CHUNK)
            length = OG_DMM_READ_CHUNK;
        if (api->cp_mem->read((u64)units + offset, g_og_dmm_units + offset, length) != PILOT_STATUS_OK)
            return "POOL_READ_FAILED";
    }

    unsigned raw = 0, stock_raw = 0;
    for (size_t i = 0; i < OG_DMM_UNIT_COUNT; ++i) {
        const u8 *unit = g_og_dmm_units + i * OG_DMM_UNIT_SIZE;
        u32 key = pm_rd_u32(unit, 0x24u);
        if (key != 0x57fu && key != 0x634u && key != 0x635u)
            continue;
        u32 parent = pm_rd_u32(unit, 0x20u);
        if (parent < units || parent - units >= OG_DMM_POOL_SIZE ||
            (parent - units) % OG_DMM_UNIT_SIZE != 0u)
            return "ALLOCATED_PARENT_UNKNOWN";
        if ((g_og_dmm_units[parent - units + 2u] & 1u) == 0u)
            continue;
        if (resizing)
            return "MOVIE_POOL_ALLOCATED";
        if (key == 0x57fu) {
            u32 size = pm_rd_u32(unit, 0x14u);
            if (size == OG_DMM_RAW_STOCK_SIZE)
                ++stock_raw;
            else if (size < OG_DMM_RAW_MIN_SIZE)
                return "MOVIE_POOL_SIZE_UNKNOWN";
            ++raw;
        }
    }
    if (stock_raw)
        return stock_raw == raw ? "MOVIE_POOL_STOCK_SIZE" : "MOVIE_POOL_SIZE_MIXED";
    return require_live_raw && !raw ? "WAIT_MOVIE_POOL" : NULL;
}

static int requested_system_mode_is(const PilotApi *api, u32 expected) {
    u32 current;
    return g_appfw_base && api->memory_read &&
           api->memory_read(g_appfw_base + APPFW_REQUESTED_MODE_OFF, &current,
                            sizeof(current)) == PILOT_STATUS_OK && current == expected;
}

static int buffer_prepare_phase(const PilotApi *api, u32 phase) {
    if (phase == OG_BUFFER_AUTO_STILL)
        return shoot_selector_is(api, APPFW_SHOOT_MOVIE) &&
               settled_system_mode(api) == APPFW_MODE_REC_STILL &&
               requested_system_mode_is(api, APPFW_MODE_REC_STILL);
    if (phase == APPFW_MODE_REC_STILL)
        return shoot_selector_is(api, APPFW_SHOOT_STILL) &&
               settled_system_mode(api) == APPFW_MODE_REC_STILL;
    return phase == APPFW_MODE_PLAY_STILL &&
           shoot_selector_is(api, APPFW_SHOOT_MOVIE) &&
           settled_system_mode(api) == APPFW_MODE_PLAY_STILL;
}

static const char *prepare_open_gate_buffer(const PilotApi *api, u32 phase,
                                            int desired, int slots) {
    if (!api->cp_mem || !api->cp_mem->read || !api->cp_mem->patch)
        return "CP_API_MISSING";

    u8 records[OG_DMM_RECORDS_LEN], replacement[OG_DMM_RECORDS_LEN];
    if (api->cp_mem->read(OG_DMM_RECORDS_VA, records, sizeof(records)) != PILOT_STATUS_OK)
        return "RECORD_READ_FAILED";
    memcpy(replacement, records, sizeof(replacement));

    unsigned expanded = 0;
    for (size_t i = 0; i < AL6K_DMM_CP_RAM_COUNT; ++i) {
        const al6k_cp_patch_t *site = &AL6K_DMM_CP_RAM[i];
        if (site->len != sizeof(u32) || site->addr < OG_DMM_RECORDS_VA + 12u ||
            site->addr - OG_DMM_RECORDS_VA > sizeof(records) - 8u)
            return "RECORD_LAYOUT_UNKNOWN";
        size_t offset = site->addr - OG_DMM_RECORDS_VA;
        const u8 *record = records + offset - 12u;
        if (pm_rd_u32(record, 0u) != 0u || pm_rd_u32(record, 4u) != 7u ||
            pm_rd_u32(record, 8u) != 0x57fu || pm_rd_u32(record, 16u) != 0x10fu)
            return "RECORD_LAYOUT_UNKNOWN";
        if (memcmp(record + 12u, site->new_b, site->len) == 0)
            ++expanded;
        else if (memcmp(record + 12u, site->old_b, site->len) != 0)
            return "BUFFER_SIZE_UNKNOWN";
        memcpy(replacement + offset, site->new_b, site->len);
    }
    if (expanded == AL6K_DMM_CP_RAM_COUNT) {
        const char *blocked = validate_open_gate_allocations(api, 0,
                                                            phase == APPFW_MODE_REC_MOVIE);
        if (blocked)
            return blocked;
        return phase == APPFW_MODE_REC_MOVIE ? "MOVIE_POOL_READY" : "READY";
    }
    if (expanded)
        return "BUFFER_RECORDS_MIXED";
    if (phase != APPFW_MODE_REC_MOVIE && !buffer_prepare_phase(api, phase))
        return "WAIT_MODE_SETTLE";

    static const struct { u32 addr, key, size; } parents[] = {
        {0x0257E954u, 0x6fau, 0x04700000u},
        {0x0257E968u, 0x6fau, 0x04700000u},
        {0x0257E990u, 0x74du, 0x04e00000u},
    };
    for (size_t i = 0; i < sizeof(parents) / sizeof(parents[0]); ++i) {
        u8 record[20];
        if (api->cp_mem->read(parents[i].addr, record, sizeof(record)) != PILOT_STATUS_OK)
            return "PARENT_READ_FAILED";
        if (pm_rd_u32(record, 0u) != 0u || pm_rd_u32(record, 4u) != 0x14u ||
            pm_rd_u32(record, 8u) != parents[i].key ||
            pm_rd_u32(record, 12u) != parents[i].size || pm_rd_u32(record, 16u) != 0x10fu)
            return "PARENT_LAYOUT_UNKNOWN";
    }

    if (phase == APPFW_MODE_REC_MOVIE) {
        const char *blocked = validate_open_gate_allocations(api, 0, 1);
        return blocked ? blocked : "WAIT_STILL_OR_PLAYBACK";
    }

    const char *blocked = validate_open_gate_allocations(api, 1, 0);
    if (blocked)
        return blocked;
    if (!movie_pipeline_idle(api) || !buffer_prepare_phase(api, phase))
        return "WAIT_MODE_SETTLE";
    if (phase == OG_BUFFER_AUTO_STILL && !selected_open_gate_slot(api, desired, slots))
        return "SLOT_CHANGED";

    if (api->cp_mem->patch(OG_DMM_RECORDS_VA, records, replacement,
                           sizeof(records)) != PILOT_STATUS_OK)
        return "BUFFER_WRITE_FAILED";

    blocked = validate_open_gate_allocations(api, 0, 0);
    return blocked ? blocked : "READY";
}

static const char *probe_open_gate_buffer(const PilotApi *api, u32 phase,
                                          int desired, int slots) {
    static char previous[112];
    char message[112];
    const char *status = prepare_open_gate_buffer(api, phase, desired, slots);
    const char *source = phase == APPFW_MODE_PLAY_STILL ? "playback" :
                         phase == OG_BUFFER_AUTO_STILL ? "auto_still" :
                         phase == APPFW_MODE_REC_STILL ? "still" : "movie";
    snprintf(message, sizeof(message), "VMOD_OG_BUFFER %s phase=%s", status, source);
    log_probe_change(api, previous, sizeof(previous), message);
    return status;
}

typedef void *(*og_get_manager_fn)(void);
typedef void *(*og_find_sequence_fn)(void *, u32);
typedef void (*og_request_mode_fn)(u32, u32);
typedef void (*og_enqueue_mode_fn)(void *, u32, const u64 *);

typedef struct {
    void *manager;
    og_find_sequence_fn find;
    og_request_mode_fn request;
    og_enqueue_mode_fn enqueue;
} ModeTransition;

static int auto_photo_firmware_matches(const PilotApi *api) {
    static const struct { u64 offset; u32 words[8]; } functions[] = {
        { APPFW_REQUEST_MODE_OFF, {0xa9b67bfdu, 0x910003fdu, 0xa90153f3u, 0x910203b3u,
                                   0x2a0003f4u, 0xaa1303e0u, 0xa9025bf5u, 0x2a0103f6u} },
        { APPFW_GET_SEQ_MGR_OFF, {0xb00876a0u, 0x91060000u, 0xd65f03c0u, 0xa9bc7bfdu,
                                  0x910003fdu, 0xa9025bf5u, 0xb000e395u, 0xa90153f3u} },
        { APPFW_SEQ_LOOKUP_OFF, {0xa9bc7bfdu, 0x910003fdu, 0xa9025bf5u, 0xaa0003f5u,
                                0xb000e0e0u, 0x2a0103f6u, 0xa90153f3u, 0x52801214u} },
        { APPFW_ENQUEUE_MODE_OFF, {0xa9bd7bfdu, 0x910003fdu, 0xa90153f3u, 0xaa0003f3u,
                                   0xf90013f5u, 0x2a0103f4u, 0xaa0203f5u, 0x97fea86fu} },
    };
    if (!g_appfw_base || !api->memory_read)
        return 0;
    for (size_t i = 0; i < sizeof(functions) / sizeof(functions[0]); ++i) {
        u32 actual[8];
        if (api->memory_read(g_appfw_base + functions[i].offset, actual,
                             sizeof(actual)) != PILOT_STATUS_OK ||
            memcmp(actual, functions[i].words, sizeof(actual)) != 0)
            return 0;
    }
    return 1;
}

static int mode_change_idle(const PilotApi *api, const ModeTransition *native) {
    /* Include the sequences Sony's mode request itself can cancel. */
    static const u32 other_sequences[] = {0x27u, 0x30u, 0x36u, 0x37u, 0x38u, 0x39u};
    if (!movie_pipeline_idle(api))
        return 0;
    for (size_t i = 0; i < sizeof(other_sequences) / sizeof(other_sequences[0]); ++i)
        if (native->find(native->manager, other_sequences[i]))
            return 0;
    return 1;
}

static void request_shooting_mode(const PilotApi *api, const ModeTransition *native,
                                  u32 mode) {
    pm_emit_log(api, mode == APPFW_MODE_REC_STILL ? "VMOD_AUTO_PHOTO request=still seq=0x25"
                                                  : "VMOD_AUTO_PHOTO request=movie seq=0x25");
    native->request(mode, 0u);
    if (shoot_selector_is(api, APPFW_SHOOT_MOVIE) && shooting_system_settled(api) &&
        settled_system_mode(api) != mode && requested_system_mode_is(api, mode) &&
        mode_change_idle(api, native)) {
        const u64 no_completion = 0;
        native->enqueue(native->manager, APPFW_SEQ_ID_MODE_TRANSITION, &no_completion);
    }
}

static ModeTransition open_gate_mode_transition(void) {
    og_get_manager_fn get_manager = (og_get_manager_fn)(uintptr_t)(g_appfw_base + APPFW_GET_SEQ_MGR_OFF);
    return (ModeTransition) {
        .manager = get_manager(),
        .find = (og_find_sequence_fn)(uintptr_t)(g_appfw_base + APPFW_SEQ_LOOKUP_OFF),
        .request = (og_request_mode_fn)(uintptr_t)(g_appfw_base + APPFW_REQUEST_MODE_OFF),
        .enqueue = (og_enqueue_mode_fn)(uintptr_t)(g_appfw_base + APPFW_ENQUEUE_MODE_OFF),
    };
}

static void return_to_movie_after_photo(const PilotApi *api, const ModeTransition *native) {
    /* Finish the trip even if the selected MR slot or configuration changed. */
    for (unsigned i = 0; i < 80u; ++i) {
        if (!shoot_selector_is(api, APPFW_SHOOT_MOVIE))
            break;
        u32 mode = settled_system_mode(api);
        if ((mode == APPFW_MODE_REC_STILL || mode == APPFW_MODE_REC_MOVIE) &&
            mode_change_idle(api, native)) {
            if (mode != APPFW_MODE_REC_MOVIE ||
                !requested_system_mode_is(api, APPFW_MODE_REC_MOVIE))
                request_shooting_mode(api, native, APPFW_MODE_REC_MOVIE);
            else
                pm_emit_log(api, "VMOD_AUTO_PHOTO already_movie");
            return;
        }
        usleep(80000);
    }
    pm_emit_log(api, "VMOD_AUTO_PHOTO movie_request_deferred");
    return;
}

static int prepare_through_photo(const PilotApi *api, int desired, int slots,
                                 int *buffer_prepared) {
    ModeTransition native = open_gate_mode_transition();
    if (!native.manager || !selected_open_gate_slot(api, desired, slots) ||
        settled_system_mode(api) != APPFW_MODE_REC_MOVIE ||
        !requested_system_mode_is(api, APPFW_MODE_REC_MOVIE) || !mode_change_idle(api, &native))
        return 0;

    request_shooting_mode(api, &native, APPFW_MODE_REC_STILL);
    for (unsigned i = 0; i < 80u; ++i) {
        if (!selected_open_gate_slot(api, desired, slots))
            break;
        if (buffer_prepare_phase(api, OG_BUFFER_AUTO_STILL) && mode_change_idle(api, &native)) {
            const char *blocked = validate_open_gate_allocations(api, 1, 0);
            if (!blocked) {
                if (selected_open_gate_slot(api, desired, slots)) {
                    pm_emit_log(api, "VMOD_AUTO_PHOTO raw_released");
                    *buffer_prepared = strcmp(probe_open_gate_buffer(api, OG_BUFFER_AUTO_STILL, desired, slots),
                                               "READY") == 0;
                }
                break;
            }
        }
        usleep(80000);
    }

    if (!*buffer_prepared)
        pm_emit_log(api, "VMOD_AUTO_PHOTO still_buffer_not_prepared");

    return_to_movie_after_photo(api, &native);
    return 1;
}

enum { AUTO_PHOTO_MAX_ATTEMPTS = 2, AUTO_PHOTO_RETRY_SECONDS = 3 };

static int auto_photo_retry_due(unsigned attempts, time_t retry_at, time_t now) {
    return attempts < AUTO_PHOTO_MAX_ATTEMPTS && now >= retry_at;
}

static int open_gate_pool_needs_photo(const char *status) {
    return strcmp(status, "MOVIE_POOL_STOCK_SIZE") == 0 ||
           strcmp(status, "WAIT_STILL_OR_PLAYBACK") == 0;
}

#define PLAYBACK_ALIAS_ALIGN 0x200000UL
#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

static u8 *playback_alias(u8 *aligned, u64 offset) {
    return aligned + (offset & (PLAYBACK_ALIAS_ALIGN - 1u));
}

static int playback_pread_matches(int fd, u64 offset, const void *bytes, size_t len) {
    u8 readback[16];
    return len <= sizeof(readback) &&
           pread(fd, readback, len, (off_t)(AVCAM_BASE_PHYS + offset)) == (ssize_t)len &&
           memcmp(readback, bytes, len) == 0;
}

static u64 playback_page_hash(const u8 *page) {
    u64 hash = 14695981039346656037ULL;
    for (size_t i = 0; i < PM_PAGE_SIZE; ++i)
        hash = (hash ^ page[i]) * 1099511628211ULL;
    return hash;
}

static int playback_write_avcam(int fd, u8 *aligned, const al6k_ap_patch_t *site,
                                const u8 *bytes, int sync_code) {
    u8 *dst = playback_alias(aligned, site->addr);
    u32 word;
    memcpy(&word, bytes, sizeof(word));
    /* Each site is an aligned instruction or table word. */
    *(volatile u32 *)dst = word;
    if (sync_code) {
        __asm__ volatile("dc cvau, %0\n\tdsb ish\n\tic ivau, %0\n\tdsb ish\n\tisb"
                         : : "r"(dst) : "memory");
    }
    return memcmp(dst, bytes, sizeof(word)) == 0 &&
           playback_pread_matches(fd, site->addr, bytes, sizeof(word));
}

static const char *change_og4k_playback(int enable) {
    const size_t avcam_count = COUNT_OF(kPlaybackAvcam);
    const size_t data_index = avcam_count - 1u;
    const al6k_ap_patch_t *mpr = &kPlaybackLibmpr[0];
    u8 snapshot[COUNT_OF(kPlaybackAvcam)][4];
    u8 touched[COUNT_OF(kPlaybackAvcam)] = {0};
    u8 page[PM_PAGE_SIZE];
    int mpr_touched = 0;
    const char *status = "PB_PREFLIGHT_FAIL";
    u64 ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    if (((ctr >> 14) & 3u) < 2u)
        return "PB_ICACHE_UNSUPPORTED";

    u64 mpr_base = pm_find_so_base("libmpr.so");
    if (!mpr_base) return "PB_LIBMPR_NOT_FOUND";
    for (size_t i = 0; i < COUNT_OF(kPlaybackLibmprGuards); ++i) {
        const struct og4k_bytes_guard *guard = &kPlaybackLibmprGuards[i];
        if (memcmp((const void *)(uintptr_t)(mpr_base + guard->offset),
                   guard->stock, guard->length) != 0)
            return "PB_LIBMPR_GUARD_FAIL";
    }
    const u8 *mpr_target = enable ? mpr->new_b : mpr->old_b;
    const u8 *mpr_source = enable ? mpr->old_b : mpr->new_b;
    const u8 *mpr_live = (const u8 *)(uintptr_t)(mpr_base + mpr->addr);
    int change_mpr = memcmp(mpr_live, mpr_target, mpr->len) != 0;
    if (change_mpr && memcmp(mpr_live, mpr_source, mpr->len) != 0)
        return "PB_LIBMPR_MISMATCH";

    /* Use cached mappings with the same low 21 virtual address bits as av-cam
     * so invalidation reaches the kernel instruction cache alias. */
    int fd = open("/dev/mem", O_RDWR);
    if (fd < 0) return "PB_DEVMEM_OPEN_FAIL";
    size_t span = 2u * PLAYBACK_ALIAS_ALIGN;
    void *reservation = mmap(NULL, span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (reservation == MAP_FAILED) {
        close(fd);
        return "PB_RESERVE_FAIL";
    }
    u8 *aligned = (u8 *)(((uintptr_t)reservation + PLAYBACK_ALIAS_ALIGN - 1u) &
                        ~(uintptr_t)(PLAYBACK_ALIAS_ALIGN - 1u));

    for (size_t i = 0; i <= COUNT_OF(kPlaybackCodePages); ++i) {
        u64 offset = i < COUNT_OF(kPlaybackCodePages) ? kPlaybackCodePages[i].offset
                         : kPlaybackAvcam[data_index].addr & ~(PM_PAGE_SIZE - 1ULL);
        void *alias = playback_alias(aligned, offset);
        if (mmap(alias, PM_PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED,
                 fd, (off_t)(AVCAM_BASE_PHYS + offset)) != alias)
            goto cleanup;
    }
    for (size_t i = 0; i < COUNT_OF(kPlaybackAvcamGuards); ++i) {
        const struct og4k_bytes_guard *guard = &kPlaybackAvcamGuards[i];
        if (!playback_pread_matches(fd, guard->offset, guard->stock, guard->length))
            goto cleanup;
    }
    for (size_t i = 0; i < avcam_count; ++i) {
        const al6k_ap_patch_t *site = &kPlaybackAvcam[i];
        memcpy(snapshot[i], playback_alias(aligned, site->addr), 4u);
        if ((memcmp(snapshot[i], site->old_b, 4u) != 0 &&
             memcmp(snapshot[i], site->new_b, 4u) != 0) ||
            !playback_pread_matches(fd, site->addr, snapshot[i], 4u))
            goto cleanup;
    }
    for (size_t i = 0; i < COUNT_OF(kPlaybackCodePages); ++i) {
        u64 offset = kPlaybackCodePages[i].offset;
        u8 *alias = playback_alias(aligned, offset);
        if (pread(fd, page, sizeof(page), (off_t)(AVCAM_BASE_PHYS + offset)) != (ssize_t)sizeof(page) ||
            memcmp(page, alias, sizeof(page)) != 0)
            goto cleanup;
        for (size_t j = 0; j < data_index; ++j) {
            const al6k_ap_patch_t *site = &kPlaybackAvcam[j];
            if (site->addr >= offset && site->addr < offset + sizeof(page))
                memcpy(page + (site->addr - offset), site->old_b, 4u);
        }
        if (playback_page_hash(page) != kPlaybackCodePages[i].stock_hash)
            goto cleanup;
        __asm__ volatile("dc cvau, %0\n\tdsb ish\n\tic ivau, %0\n\tdsb ish\n\tisb"
                         : : "r"(alias) : "memory");
    }

    /* Playback apply order is av-cam instructions, its data, then libmpr.
     * Restore and rollback traverse in the opposite direction. */
    for (size_t step = 0; step <= avcam_count; ++step) {
        size_t index = enable ? step : avcam_count - step;
        if (index == avcam_count) {
            if (!change_mpr) continue;
            u32 written = 0, skipped = 0;
            mpr_touched = 1;
            if (strcmp(apply_al_libmpr_items(mpr, 1u, enable, &written, &skipped),
                       "APPLY_OK") != 0)
                goto rollback;
        } else {
            const al6k_ap_patch_t *site = &kPlaybackAvcam[index];
            const u8 *target = enable ? site->new_b : site->old_b;
            if (memcmp(snapshot[index], target, 4u) == 0) continue;
            touched[index] = 1;
            if (!playback_write_avcam(fd, aligned, site, target, index != data_index))
                goto rollback;
        }
    }
    status = "APPLY_OK";
    goto cleanup;

rollback:
    status = "PB_WRITE_ROLLED_BACK";
    for (size_t step = 0; step <= avcam_count; ++step) {
        size_t index = enable ? avcam_count - step : step;
        if (index == avcam_count) {
            if (!mpr_touched) continue;
            u32 written = 0, skipped = 0;
            if (strcmp(apply_al_libmpr_items(mpr, 1u, !enable, &written, &skipped),
                       "APPLY_OK") != 0)
                status = "PB_ROLLBACK_FAIL";
        } else if (touched[index] &&
                   !playback_write_avcam(fd, aligned, &kPlaybackAvcam[index],
                                         snapshot[index], index != data_index)) {
            status = "PB_ROLLBACK_FAIL";
        }
    }
cleanup:
    munmap(reservation, span);
    close(fd);
    return status;
}


static int run_al_og_recording(const PilotApi *api, int is_4k, int enable) {
    u32 w_cp = 0, sk_cp = 0, w_mp = 0, sk_mp = 0, w_av = 0, sk_av = 0;
    const char *rc_mp = "SKIP", *rc_av = "SKIP", *rc_lcd = "SKIP";
    const char *rc_evf = "SKIP";
    const char *rc_sen_ro = "SKIP", *rc_sen_ram = "SKIP";
    const char *rc_srec = "SKIP", *rc_cp = "SKIP";

    int pal = detect_timing_pal(api);
    const al6k_cp_patch_t *srec_ptr = pal ? AL6K_SREC_PAL_CP_RAM : AL6K_SREC_NTSC_CP_RAM;
    size_t srec_n = pal ? AL6K_SREC_PAL_CP_RAM_COUNT : AL6K_SREC_NTSC_CP_RAM_COUNT;
    const al6k_cp_patch_t *mode_cp = is_4k ? AL6K_4K_CP_RAM : AL6K_57K_CP_RAM;
    size_t mode_cp_n = is_4k ? AL6K_4K_CP_RAM_COUNT : AL6K_57K_CP_RAM_COUNT;
    const al6k_ap_patch_t *mode_mp = is_4k ? AL6K_4K_LIBMPR : AL6K_57K_LIBMPR;
    size_t mode_mp_n = is_4k ? AL6K_4K_LIBMPR_COUNT : AL6K_57K_LIBMPR_COUNT;
    const al6k_ap_patch_t *mode_av = is_4k ? AL6K_4K_AVCAM : AL6K_57K_AVCAM;
    size_t mode_av_n = is_4k ? AL6K_4K_AVCAM_COUNT : AL6K_57K_AVCAM_COUNT;

    if (enable) {
        /* The worker has already checked the raw buffer. Apply geometry, then sensor RAM. */
        rc_mp = apply_al_libmpr_items(mode_mp, mode_mp_n, 1, &w_mp, &sk_mp);
        rc_av = apply_al_avcam_items(mode_av, mode_av_n, 1, &w_av, &sk_av);
        rc_lcd = apply_al_cp_ro_items(api, AL6K_LCD_CP_RO, AL6K_LCD_CP_RO_COUNT, 1, &w_cp, &sk_cp);
        if (strcmp(rc_lcd, "APPLY_OK") == 0)
            rc_evf = apply_al_cp_ro_items(api, kOpenGateEvfDisplay, COUNT_OF(kOpenGateEvfDisplay), 1, &w_cp, &sk_cp);
        if (strcmp(rc_evf, "APPLY_OK") == 0)
            rc_sen_ro = apply_al_cp_ro_items(api, AL6K_SENSOR_CP_RO, AL6K_SENSOR_CP_RO_COUNT, 1, &w_cp, &sk_cp);
        if (strcmp(rc_sen_ro, "APPLY_OK") == 0) {
            rc_sen_ram = apply_al_cp_ram_items(api, AL6K_SENSOR_CP_RAM, AL6K_SENSOR_CP_RAM_COUNT, 1, &w_cp, &sk_cp);
            if (strcmp(rc_sen_ram, "APPLY_OK") == 0)
                rc_srec = apply_al_cp_ram_items(api, srec_ptr, srec_n, 1, &w_cp, &sk_cp);
            if (strcmp(rc_srec, "APPLY_OK") == 0)
                rc_cp = apply_al_cp_ram_items(api, mode_cp, mode_cp_n, 1, &w_cp, &sk_cp);
        }
    } else {
        rc_cp = apply_al_cp_ram_items(api, mode_cp, mode_cp_n, 0, &w_cp, &sk_cp);
        if (strcmp(rc_cp, "APPLY_OK") == 0)
            rc_srec = apply_al_cp_ram_items(api, srec_ptr, srec_n, 0, &w_cp, &sk_cp);
        if (strcmp(rc_srec, "APPLY_OK") == 0)
            rc_sen_ram = apply_al_cp_ram_items(api, AL6K_SENSOR_CP_RAM, AL6K_SENSOR_CP_RAM_COUNT, 0, &w_cp, &sk_cp);
        /* The allocated raw buffer keeps its capacity until CP cold boot. */
        if (strcmp(rc_sen_ram, "APPLY_OK") == 0) {
            if (settled_system_mode(api) == APPFW_MODE_REC_STILL)
                rc_sen_ro = restore_sensor_cp_ro_in_photo(api, &w_cp, &sk_cp);
            else
                rc_sen_ro = apply_al_cp_ro_items(api, AL6K_SENSOR_CP_RO, AL6K_SENSOR_CP_RO_COUNT, 0, &w_cp, &sk_cp);
        }
        if (strcmp(rc_sen_ro, "APPLY_OK") == 0)
            rc_evf = apply_al_cp_ro_items(api, kOpenGateEvfDisplay, COUNT_OF(kOpenGateEvfDisplay), 0, &w_cp, &sk_cp);
        if (strcmp(rc_evf, "APPLY_OK") == 0)
            rc_lcd = apply_al_cp_ro_items(api, AL6K_LCD_CP_RO, AL6K_LCD_CP_RO_COUNT, 0, &w_cp, &sk_cp);
        rc_mp = apply_al_libmpr_items(mode_mp, mode_mp_n, 0, &w_mp, &sk_mp);
        rc_av = apply_al_avcam_items(mode_av, mode_av_n, 0, &w_av, &sk_av);
    }

    char line[256];
    snprintf(line, sizeof(line),
             "%s en=%d pal=%d dmm=PREPARED sro=%s sram=%s srec=%s cp=%s lcd=%s evf=%s mpr=%s av=%s w=%u/%u/%u sk=%u/%u/%u",
             is_4k ? "VMOD_OG4K" : "VMOD_OG57K", enable, pal,
             rc_sen_ro, rc_sen_ram, rc_srec, rc_cp, rc_lcd, rc_evf, rc_mp, rc_av,
             w_cp, w_mp, w_av, sk_cp, sk_mp, sk_av);
    pm_emit_log(api, line);

    return (strcmp(rc_sen_ro, "APPLY_OK") == 0) &&
           (strcmp(rc_sen_ram, "APPLY_OK") == 0) &&
           (strcmp(rc_srec, "APPLY_OK") == 0) &&
           (strcmp(rc_cp, "APPLY_OK") == 0) &&
           (strcmp(rc_lcd, "APPLY_OK") == 0) &&
           (strcmp(rc_evf, "APPLY_OK") == 0) &&
           (strcmp(rc_mp, "APPLY_OK") == 0) &&
           (strcmp(rc_av, "APPLY_OK") == 0);
}

/* =========================================================================
 *  Dynamic Native UI File Format Label Overrides
 * ========================================================================= */
static int run_al_og(const PilotApi *api, int is_4k, int enable) {
    if (!is_4k)
        return run_al_og_recording(api, 0, enable);
    if (enable && !run_al_og_recording(api, 1, 1))
        return 0;

    const char *status = change_og4k_playback(enable);
    char line[128];
    snprintf(line, sizeof(line), "VMOD_OG4K_PLAYBACK enable=%d status=%s", enable, status);
    pm_emit_log(api, line);
    if (strcmp(status, "APPLY_OK") != 0) {
        if (enable && !run_al_og_recording(api, 1, 0))
            pm_emit_log(api, "VMOD_OG4K_PLAYBACK recording_rollback=failed");
        return 0;
    }
    if (enable || run_al_og_recording(api, 1, 0))
        return 1;

    status = change_og4k_playback(1);
    snprintf(line, sizeof(line), "VMOD_OG4K_PLAYBACK revert_rollback=%s", status);
    pm_emit_log(api, line);
    return 0;
}

static void update_format_labels(int mode) {
    if (mode == VMODE_6K) {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, "HS 6K 420 (24-50p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, 0);
    } else if (mode == VMODE_OG2K) {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, 0);
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  "S 2K OG (25-60p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, 0);
    } else if (mode == VMODE_1080OS) {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, 0);
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  "S HD 6KOS");
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, 0);
    } else if (mode == VMODE_OG4K) {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, "HS 4K OG (24-25p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, 0);
    } else if (mode == VMODE_OG57K) {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, "HS 5.76K OG (24-25p)");
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, 0);
    } else {
        (void)pilot_ui_set_rid_override(RID_XAVC_HS_4K, 0);
        (void)pilot_ui_set_rid_override(RID_XAVC_S_HD,  0);
        (void)pilot_ui_set_rid_override(RID_XAVC_SI_HD, 0);
    }
}

/* =========================================================================
 *  Mutually-Exclusive State Machine
 *  (Stock <-> 2K OG <-> 6K <-> 1080p 6K OS <-> 4K OG <-> 5.76K OG)
 * ========================================================================= */
static void log_movie_preview_panel(const PilotApi *api) {
    /* The five LCD writes target only panel code 1. Record which panel the
     * camera advertises, alongside the output table actually in CP RAM. */
    u8 rear_type = 0, second_type = 0;
    u8 fit[8] = {0}, dimensions[4] = {0};
    PilotStatus rear_rc = api->cp_mem->read(0x01A7C0E0u, &rear_type, sizeof(rear_type));
    PilotStatus second_rc = api->cp_mem->read(0x01A7C210u, &second_type, sizeof(second_type));
    PilotStatus fit_rc = api->cp_mem->read(0x001F5F98u, fit, sizeof(fit));
    PilotStatus dimensions_rc = api->cp_mem->read(AL6K_4K_CP_RAM[0].addr,
                                                   dimensions, sizeof(dimensions));
    u32 size = pm_rd_u32(dimensions, 0u);
    char panel_log[176];
    snprintf(panel_log, sizeof(panel_log),
             "VMOD_LCD_PATH rear=%u/%d second=%u/%d fit0=%u fit1=%u fit_rc=%d out=%ux%u out_rc=%d",
             (unsigned)rear_type, (int)rear_rc, (unsigned)second_type, (int)second_rc,
             pm_rd_u32(fit, 0u), pm_rd_u32(fit, 4u), (int)fit_rc,
             size & 0xffffu, size >> 16, (int)dimensions_rc);
    pm_emit_log(api, panel_log);
}

static int switch_mode(const PilotApi *api, int from_mode, int to_mode, int is_boot,
                       int quiet, int *preview_deferred) {
    *preview_deferred = 0;
    if (from_mode == to_mode) return 1;

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    int ok = 1;
    /* 1. Revert previous active mode cleanly first */
    if (from_mode == VMODE_OG2K)
        ok = run_og2k(api, 0);
    else if (from_mode == VMODE_6K)
        ok = run_6k(api, 0);
    else if (from_mode == VMODE_1080OS)
        ok = run_1080os(api, 0);
    else if (from_mode == VMODE_OG4K)
        ok = run_al_og(api, 1, 0);
    else if (from_mode == VMODE_OG57K)
        ok = run_al_og(api, 0, 0);

    /* 2. Apply new target mode */
    if (ok) {
        if (to_mode == VMODE_OG2K)
            ok = run_og2k(api, 1);
        else if (to_mode == VMODE_6K)
            ok = run_6k(api, 1);
        else if (to_mode == VMODE_1080OS)
            ok = run_1080os(api, 1);
        else if (to_mode == VMODE_OG4K)
            ok = run_al_og(api, 1, 1);
        else if (to_mode == VMODE_OG57K)
            ok = run_al_og(api, 0, 1);
    }

    /* 3. Update native File Format menu labels & reload AP + CP pipeline */
    if (ok) {
        update_format_labels(to_mode);
        int slot_preview = is_slot_mode(to_mode) ||
                           (is_slot_mode(from_mode) && to_mode == VMODE_STOCK);
        if ((is_slot_mode(from_mode) || is_slot_mode(to_mode)) &&
            (shoot_selector_is(api, APPFW_SHOOT_STILL) ||
             settled_system_mode(api) == APPFW_MODE_REC_STILL)) {
            *preview_deferred = slot_preview;
            pm_emit_log(api, "VMOD_RELOAD deferred=STILL");
        } else {
            int reloaded = reload_movie_pipeline(api, is_boot,
                                                 is_slot_mode(from_mode) || is_slot_mode(to_mode));
            if (slot_preview) {
                *preview_deferred = !reloaded;
                if (reloaded)
                    log_movie_preview_panel(api);
            }
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L;

    char line[160];
    snprintf(line, sizeof(line), "VMOD_SWITCH %s -> %s ok=%d ms=%ld",
             kModeNames[from_mode], kModeNames[to_mode], ok, ms);
    pm_emit_log(api, line);

    if (!quiet) {
        char toast[96];
        if (ok)
            snprintf(toast, sizeof(toast), "Video Mode: %s", kModeNames[to_mode]);
        else
            snprintf(toast, sizeof(toast), "Video Mode err (%s)", kModeNames[to_mode]);
        show_toast(toast, 4000u);
    }
    return ok;
}

/* Returns 1 when the restore ran successfully, 0 to re-evaluate the request,
 * and -1 after an attempted trip failed. Never revert live on this path. */
static int restore_open_gate_through_photo(const PilotApi *api, int current, int desired, int slots) {
    ModeTransition native = open_gate_mode_transition();
    if (!native.manager || !is_mr2_movie(api) || !open_gate_movie_idle(api) ||
        !mode_change_idle(api, &native) || !rear_monitor_active(api))
        return 0;

    pm_emit_log(api, "VMOD_MR_EXIT photo_requested");
    request_shooting_mode(api, &native, APPFW_MODE_REC_STILL);
    int restored = -1;
    for (unsigned i = 0; i < 80u; ++i) {
        pthread_mutex_lock(&g_state_lock);
        int same_request = g_desired_mode == desired && g_apply_slots == slots;
        pthread_mutex_unlock(&g_state_lock);
        if (!same_request || !is_mr2_movie(api) || effective_mode(api, desired, slots) != VMODE_STOCK) {
            restored = 0;
            break;
        }
        if (buffer_prepare_phase(api, OG_BUFFER_AUTO_STILL) && mode_change_idle(api, &native) &&
            !validate_open_gate_allocations(api, 1, 0) &&
            buffer_prepare_phase(api, OG_BUFFER_AUTO_STILL) && mode_change_idle(api, &native) &&
            is_mr2_movie(api)) {
            pthread_mutex_lock(&g_state_lock);
            same_request = g_desired_mode == desired && g_apply_slots == slots;
            pthread_mutex_unlock(&g_state_lock);
            if (!same_request || effective_mode(api, desired, slots) != VMODE_STOCK) {
                restored = 0;
                break;
            }
            pm_emit_log(api, "VMOD_MR_EXIT raw_released restore=stock");
            int deferred = 0;
            if (!switch_mode(api, current, VMODE_STOCK, 0, 0, &deferred)) {
                pm_emit_log(api, "VMOD_MR_EXIT restore_failed photo_held");
                return -1;
            }
            restored = 1;
            break;
        }
        usleep(80000);
    }
    if (restored < 0)
        pm_emit_log(api, "VMOD_MR_EXIT stock_restore_failed");
    return_to_movie_after_photo(api, &native);
    return restored;
}

static int recall_shooting_ready(const PilotApi *api) {
    return shoot_selector_is(api, APPFW_SHOOT_MOVIE)
               ? open_gate_movie_idle(api)
               : shooting_system_settled(api) && movie_pipeline_idle(api);
}

static int settle_recall_mode(const PilotApi *api, const ModeTransition *native,
                              u32 target) {
    PreviewOutput preview = {0};
    unsigned requests = 0, request_tick = 0;
    for (unsigned i = 0; i < 125u; ++i) {
        u32 mode = settled_system_mode(api);
        int idle = mode_change_idle(api, native);
        if (idle && mode == target && requested_system_mode_is(api, target)) {
            if (target == APPFW_MODE_REC_MOVIE ||
                (!validate_open_gate_allocations(api, 1, 0) &&
                 settled_system_mode(api) == target &&
                 requested_system_mode_is(api, target) && mode_change_idle(api, native)))
                return 1;
        }
        int movie_selected = shoot_selector_is(api, APPFW_SHOOT_MOVIE);
        if (!movie_selected && target == APPFW_MODE_REC_MOVIE)
            return 1;

        int native_display_idle = idle &&
                                  !native->find(native->manager, APPFW_SEQ_ID_DISP_UPDATE);
        int output_ready = wait_preview_output(api, &preview, native_display_idle,
                                               requests ? RECALL_RETRY_SETTLE_MS : PREVIEW_SETTLE_MS);
        u32 opposite = target == APPFW_MODE_REC_MOVIE ? APPFW_MODE_REC_STILL
                                                      : APPFW_MODE_REC_MOVIE;
        if (movie_selected && mode == opposite && output_ready && requests < 2u &&
            (!requests || i - request_tick >= 15u) && mode_change_idle(api, native)) {
            if (requests)
                pm_emit_log(api, target == APPFW_MODE_REC_STILL ? "VMOD_EVF_RECALL retry_photo"
                                                               : "VMOD_EVF_RECALL retry_movie");
            request_shooting_mode(api, native, target);
            request_tick = i;
            ++requests;
            preview.valid = 0;
        }
        usleep(80000);
    }
    return 0;
}

static enum RecallState retry_pending_recall(const PilotApi *api, PreviewOutput *preview) {
    ModeTransition native = open_gate_mode_transition();
    int idle = native.manager && shooting_system_settled(api) &&
               mode_change_idle(api, &native) && !native.find(native.manager, APPFW_SEQ_ID_DISP_UPDATE);
    if (!wait_preview_output(api, preview, idle, RECALL_RETRY_SETTLE_MS))
        return RECALL_WAIT_RETRY;

    int replay_ready = recall_shooting_ready(api);
    pthread_mutex_lock(&g_state_lock);
    if (g_evf_recall.state == RECALL_WAIT_RETRY) {
        if (g_evf_recall.dial == APPFW_DIAL_MR1 + 1u)
            g_evf_recall.state = RECALL_HELD;
        else if (replay_ready)
            g_evf_recall.state = RECALL_READY;
    }
    enum RecallState state = g_evf_recall.state;
    pthread_mutex_unlock(&g_state_lock);
    if (state != RECALL_WAIT_RETRY)
        preview->valid = 0;
    if (state == RECALL_HELD)
        pm_emit_log(api, "VMOD_EVF_RECALL auto_retry output_stable");
    return state;
}

/* Only the video worker changes the patch tables. Keep the input held
 * until the native mode change back to Movie has actually completed. */
static enum RecallState restore_before_evf_recall(const PilotApi *api, int current) {
    pthread_mutex_lock(&g_state_lock);
    u32 key = g_evf_recall.key, value = g_evf_recall.value;
    enum InputTraceSource source = g_evf_recall.source;
    pthread_mutex_unlock(&g_state_lock);
    char line[120];
    snprintf(line, sizeof(line), "VMOD_EVF_RECALL held slot=2 key=0x%x value=%u source=%s",
             key, value, source == INPUT_TRACE_MAIN ? "main" : "group");
    pm_emit_log(api, line);
    if (current == VMODE_STOCK && recall_shooting_ready(api))
        return RECALL_RESTORED;
    ModeTransition native = open_gate_mode_transition();
    if (!native.manager)
        return RECALL_WAIT_RETRY;

    if (!settle_recall_mode(api, &native, APPFW_MODE_REC_STILL)) {
        u32 requested = UINT32_MAX, output[2] = {UINT32_MAX, UINT32_MAX};
        (void)api->memory_read(g_appfw_base + APPFW_REQUESTED_MODE_OFF, &requested, sizeof(requested));
        (void)api->memory_read(g_appfw_base + APPFW_DISPLAY_OUTPUT_OFF, output, sizeof(output));
        snprintf(line, sizeof(line), "VMOD_EVF_RECALL raw_release_timeout mode=%u req=%u output=%u/%u",
                 settled_system_mode(api), requested, output[0], output[1]);
        pm_emit_log(api, line);
        return_to_movie_after_photo(api, &native);
        return RECALL_WAIT_RETRY;
    }

    pm_emit_log(api, "VMOD_EVF_RECALL raw_released restore=stock");
    int deferred;
    if (!switch_mode(api, current, VMODE_STOCK, 0, 1, &deferred)) {
        pm_emit_log(api, "VMOD_EVF_RECALL restore_failed photo_held");
        return RECALL_BLOCKED;
    }
    pthread_mutex_lock(&g_state_lock);
    g_applied_mode = VMODE_STOCK;
    pthread_mutex_unlock(&g_state_lock);
    if (!settle_recall_mode(api, &native, APPFW_MODE_REC_MOVIE)) {
        pm_emit_log(api, "VMOD_EVF_RECALL movie_transition_wait");
        return_to_movie_after_photo(api, &native);
    }
    return RECALL_RESTORED;
}

static enum RecallState advance_evf_recall(const PilotApi *api, enum RecallState state) {
    if (state == RECALL_SENT) {
        u32 dial;
        if (api->memory_read(g_appfw_base + APPFW_DIAL_POSITION_OFF, &dial, sizeof(dial)) != PILOT_STATUS_OK)
            return state;
        pthread_mutex_lock(&g_state_lock);
        int recalled = g_evf_recall.state == RECALL_SENT && g_evf_recall.dial == dial;
        if (recalled)
            g_evf_recall.state = RECALL_IDLE;
        pthread_mutex_unlock(&g_state_lock);
        if (recalled) {
            char line[80];
            snprintf(line, sizeof(line), "VMOD_EVF_RECALL dial_replayed model_dial=%u", dial);
            pm_emit_log(api, line);
        }
    } else if (state == RECALL_RESTORED && recall_shooting_ready(api)) {
        pthread_mutex_lock(&g_state_lock);
        int ready = g_evf_recall.state == RECALL_RESTORED;
        if (ready)
            g_evf_recall.state = RECALL_READY;
        pthread_mutex_unlock(&g_state_lock);
        if (ready)
            pm_emit_log(api, "VMOD_EVF_RECALL stock_pipeline_ready release_input");
    }
    pthread_mutex_lock(&g_state_lock);
    state = g_evf_recall.state;
    pthread_mutex_unlock(&g_state_lock);
    return state;
}

/* --- Declarative Pilot Menu Option --- */
static void on_vmode_changed(PilotUiOption *opt, void *user) {
    (void)user;
    if (!opt || opt->value < 0 || opt->value >= VMODE_COUNT)
        return;
    pthread_mutex_lock(&g_state_lock);
    if (g_desired_mode != opt->value) {
        ++g_hd_rate_request.serial;
        g_hd_rate_request.mode = VMODE_STOCK;
    }
    g_desired_mode = opt->value;
    save_config(g_api, g_desired_mode, g_apply_slots);
    pthread_cond_signal(&g_state_cond);
    pthread_mutex_unlock(&g_state_lock);
}

static void on_apply_slots_changed(PilotUiOption *opt, void *user) {
    (void)user;
    if (!opt || opt->value < 0 || opt->value > 7)
        return;
    pthread_mutex_lock(&g_state_lock);
    g_apply_slots = opt->value;
    save_config(g_api, g_desired_mode, g_apply_slots);
    pthread_cond_signal(&g_state_cond);
    pthread_mutex_unlock(&g_state_lock);
}

/* Choice index is the bit mask for physical MR slots 1, 2 and 3. */
static const char *const kSlotChoices[] = {
    "Manual", "1", "2", "1 + 2", "3", "1 + 3", "2 + 3", "1 + 2 + 3",
};

static PilotUiOption g_vmode_options[] = {
    {
        .label = "Video Mode",
        .kind = PILOT_UI_OPT_ENUM,
        .value = VMODE_STOCK,
        .choices = kModeNames,
        .choice_count = VMODE_COUNT,
        .on_change = on_vmode_changed,
    },
    {
        .label = "Open Gate Slots",
        .kind = PILOT_UI_OPT_ENUM,
        .value = 0,
        .choices = kSlotChoices,
        .choice_count = COUNT_OF(kSlotChoices),
        .on_change = on_apply_slots_changed,
    },
};

/* Check whether CP RAM was wiped back to stock (e.g., after soft power-off/on
 * STR wake or Auto Power Off standby wake where AP stays alive while CP reboots).
 * Returns 1 ONLY when CP DMA read succeeds AND bytes explicitly match stock. */
static int check_cp_reset_to_stock(const PilotApi *api, int mode) {
    if (!api || !api->cp_mem || !api->cp_mem->read || mode == VMODE_STOCK)
        return 0;

    if (mode == VMODE_OG2K) {
        u8 b_dma[4] = {0}, b_uipc[4] = {0};
        const struct cp_2k_patch *p_dma  = &CP_2K_DMA[1];  /* DRVREC_idx10_0x054 (2B) */
        const struct cp_2k_patch *p_uipc = &CP_2K_UIPC[0]; /* DIST_ASP_0x4C9684  (1B) */
        if (api->cp_mem->read(p_dma->va, b_dma, p_dma->len) == PILOT_STATUS_OK &&
            memcmp(b_dma, p_dma->stock, p_dma->len) == 0)
            return 1;
        if (api->cp_mem->read(p_uipc->va, b_uipc, p_uipc->len) == PILOT_STATUS_OK &&
            memcmp(b_uipc, p_uipc->stock, p_uipc->len) == 0)
            return 1;
        return 0;
    }

    if (mode == VMODE_1080OS) {
        u8 b_dma[4] = {0}, b_uipc[4] = {0};
        const struct cp_2k_patch *p_dma  = &CP_1080OS_DMA[0];
        const struct cp_2k_patch *p_uipc = &CP_1080OS_UIPC[0];
        if (api->cp_mem->read(p_dma->va, b_dma, p_dma->len) == PILOT_STATUS_OK &&
            memcmp(b_dma, p_dma->stock, p_dma->len) == 0)
            return 1;
        if (api->cp_mem->read(p_uipc->va, b_uipc, p_uipc->len) == PILOT_STATUS_OK &&
            memcmp(b_uipc, p_uipc->stock, p_uipc->len) == 0)
            return 1;
        return 0;
    }

    if (is_slot_mode(mode)) {
        /* Open Gate patches the second IDX3 dimension word. The first word
         * is unchanged, so it cannot distinguish Open Gate from stock. */
        const al6k_cp_patch_t *sites = mode == VMODE_OG4K ? AL6K_4K_CP_RAM : AL6K_57K_CP_RAM;
        const size_t count = mode == VMODE_OG4K ? AL6K_4K_CP_RAM_COUNT : AL6K_57K_CP_RAM_COUNT;
        const u32 output_word = AL6K_4K_CP_RAM[0].addr;
        for (size_t i = 0; i < count; ++i) {
            const al6k_cp_patch_t *site = &sites[i];
            if (site->addr == output_word) {
                u8 current[sizeof(u32)];
                return site->len == sizeof(current) &&
                       api->cp_mem->read(site->addr, current, sizeof(current)) == PILOT_STATUS_OK &&
                       memcmp(current, site->old_b, sizeof(current)) == 0;
            }
        }
        return 0;
    }

    if (mode == VMODE_6K) {
        static const u8 idx3_4k[4] = {0x00, 0x0F, 0x70, 0x08};
        u8 cur[4] = {0};
        if (api->cp_mem->read(CP_IDX3_VA, cur, 4u) == PILOT_STATUS_OK &&
            memcmp(cur, idx3_4k, 4u) == 0)
            return 1;
        return 0;
    }

    return 0;
}

/* A mode applied in STILL needs one explicit layout rebuild once MOVIE has settled. */
static int refresh_deferred_movie_preview(const PilotApi *api) {
    u32 written = 0, skipped = 0;
    const char *status = apply_al_cp_ro_items(api, AL6K_LCD_CP_RO, AL6K_LCD_CP_RO_COUNT,
                                            1, &written, &skipped);
    const char *evf = strcmp(status, "APPLY_OK") == 0
                          ? apply_al_cp_ro_items(api, kOpenGateEvfDisplay, COUNT_OF(kOpenGateEvfDisplay),
                                                 1, &written, &skipped)
                          : "SKIP";
    char line[128];
    snprintf(line, sizeof(line), "VMOD_MOVIE_PREVIEW lcd=%s evf=%s written=%u unchanged=%u",
             status, evf, written, skipped);
    pm_emit_log(api, line);
    if (strcmp(status, "APPLY_OK") != 0 || strcmp(evf, "APPLY_OK") != 0)
        return 0;
    if (!reload_movie_pipeline(api, 0, 1))
        return 0;

    log_movie_preview_panel(api);
    return 1;
}

static int refresh_stock_movie_preview(const PilotApi *api, PreviewOutput *preview) {
    ModeTransition native = open_gate_mode_transition();
    int idle = native.manager && !native.find(native.manager, APPFW_SEQ_ID_DISP_UPDATE) &&
               shoot_selector_is(api, APPFW_SHOOT_MOVIE) && open_gate_movie_idle(api);
    if (!wait_preview_output(api, preview, idle, PREVIEW_SETTLE_MS))
        return 0;
    preview->valid = 0;
    u32 output;
    if (!reload_movie_pipeline(api, 0, 1) || !display_output_settled(api, &output) ||
        output != preview->output)
        return 0;

    pm_emit_log(api, "VMOD_STOCK_PREVIEW refreshed");
    log_movie_preview_panel(api);
    return 1;
}

typedef struct {
    int mode;
    u32 dial;
    unsigned attempts;
    time_t retry_at;
} OpenGateRateRequest;

static int request_open_gate_24p(const PilotApi *api, OpenGateRateRequest *request,
                                 int target, int slots, int current, time_t now) {
    MovieRate setting;
    u32 dial;
    if (!is_slot_mode(target) || !read_movie_rate(api, &setting) ||
        !needs_open_gate_24p(target, &setting) ||
        api->memory_read(g_appfw_base + APPFW_DIAL_POSITION_OFF, &dial,
                         sizeof(dial)) != PILOT_STATUS_OK) {
        *request = (OpenGateRateRequest){0};
        return 0;
    }
    if (request->mode != target || request->dial != dial)
        *request = (OpenGateRateRequest){.mode = target, .dial = dial};
    if (current != VMODE_STOCK || request->attempts >= 2u || now < request->retry_at ||
        !__atomic_load_n(&g_frame_rate_hooks_ready, __ATOMIC_ACQUIRE) ||
        !open_gate_movie_idle(api))
        return 0;

    /* Let the native recall and the Pilot picker finish before applying the
     * stock 24p setting. Recheck the dial even when several slots are enabled. */
    wait_appfw_settle(api, 150u);
    u32 confirmed_dial;
    if (!open_gate_movie_idle(api) ||
        api->memory_read(g_appfw_base + APPFW_DIAL_POSITION_OFF, &confirmed_dial,
                         sizeof(confirmed_dial)) != PILOT_STATUS_OK ||
        confirmed_dial != dial || configured_mode(api, target, slots, 0) != target ||
        !read_movie_rate(api, &setting) || !needs_open_gate_24p(target, &setting))
        return 0;

    pthread_mutex_lock(&g_state_lock);
    int current_request = g_desired_mode == target && g_apply_slots == slots &&
                          g_applied_mode == VMODE_STOCK && g_evf_recall.state == RECALL_IDLE;
    pthread_mutex_unlock(&g_state_lock);
    if (!current_request)
        return 0;

    /* The native row commit updates the frame-rate model and notifies the
     * recording pipeline just as a selection in Movie Settings does. */
    ++request->attempts;
    request->retry_at = now + 2;
    char line[112];
    snprintf(line, sizeof(line), "VMOD_AUTO_24P mode=%d dial=%u from=%u attempt=%u",
             target, dial, setting.rate, request->attempts);
    pm_emit_log(api, line);
    commit_hs4k_frame_rate(APPFW_HS4K_RATE_24P_ROW);
    return 1;
}

#include "pilot_video_rate_memory.inc"

/* --- Single Background Worker --- */
static void *vmode_worker(void *unused) {
    (void)unused;
    const PilotApi *api = g_api;
    pm_emit_log(api, "VMOD_REC_GUARD active");
    PilotStatus prc = pm_cp_wait_nonzero_u16(api, CP_IDX3_VA, 16u, 150u, 100u);
    if (prc != PILOT_STATUS_OK) {
        pm_emit_log(api, "VMOD_CP_NOT_READY");
        return 0;
    }

    pm_emit_log(api, "VMOD_DIAG_WORKER ready");
    char previous_request[112] = {0};
    int boot = 1;
    int buffer_prepared = 0;
    unsigned auto_photo_attempts = 0u;
    time_t auto_photo_retry_at = 0;
    int last_auto_photo_mode = VMODE_STOCK, last_auto_photo_slots = 0;
    const int auto_photo_supported = auto_photo_firmware_matches(api);
    if (!auto_photo_supported)
        pm_emit_log(api, "VMOD_AUTO_PHOTO firmware_signature");
    else
        pm_emit_log(api, install_evf_recall_hook(api) ? "VMOD_EVF_RECALL hook=ready"
                                                      : "VMOD_EVF_RECALL hook=unavailable");
    int preview_pending = 0;
    PreviewOutput stock_preview = {0};
    PreviewOutput recall_retry_output = {0};
    OpenGateRateRequest rate_request = {0};
    MovieRateMemory rate_memory = {0};
    load_movie_rate_memory(api, &rate_memory);
    unsigned playback_samples = 0;
    unsigned monitor_samples = 0;
    int rear_monitor_wait_logged = 0;
    time_t last_prepare_probe = -1;
    time_t last_movie_probe = -1;
    int blocked_target = -1, blocked_mode = -1, blocked_slots = -1;
    for (;;) {
        pthread_mutex_lock(&g_state_lock);
        int desired = g_desired_mode, slots = g_apply_slots, current = g_applied_mode;
        enum RecallState recall = g_evf_recall.state;
        pthread_mutex_unlock(&g_state_lock);
        if (recall == RECALL_WAIT_RETRY) {
            recall = retry_pending_recall(api, &recall_retry_output);
            if (recall == RECALL_WAIT_RETRY) {
                usleep(80000);
                continue;
            }
        } else {
            recall_retry_output.valid = 0;
        }
        if (recall == RECALL_HELD) {
            recall = restore_before_evf_recall(api, current);
            if (recall == RECALL_RESTORED) {
                buffer_prepared = 0;
                preview_pending = 1;
                stock_preview.valid = 0;
                auto_photo_attempts = 0u;
                auto_photo_retry_at = 0;
                playback_samples = 0;
                blocked_target = -1;
            }
            pthread_mutex_lock(&g_state_lock);
            g_evf_recall.state = recall;
            pthread_mutex_unlock(&g_state_lock);
            if (recall == RECALL_WAIT_RETRY)
                pm_emit_log(api, "VMOD_EVF_RECALL pending until_display_idle");
            else if (recall == RECALL_BLOCKED)
                pm_emit_log(api, "VMOD_EVF_RECALL blocked turn_dial_to_retry");
        }
        if (advance_evf_recall(api, recall) != RECALL_IDLE || recall != RECALL_IDLE) {
            usleep(25000);
            continue;
        }
        log_input_trace_on_dial_change(api, desired, current);
        struct timespec tick = {0};
        (void)clock_gettime(CLOCK_MONOTONIC, &tick);
        int requested = configured_mode(api, desired, slots, 1);
        enum MovieProfileResult profile = sync_movie_rate_memory(api, &rate_memory, desired,
                                                               requested, current, slots, tick.tv_sec);
        if (profile == PROFILE_COMMAND_SENT ||
            (profile == PROFILE_READY &&
             request_open_gate_24p(api, &rate_request, requested, slots, current, tick.tv_sec))) {
            usleep(150000);
            continue;
        }
        int profile_waiting = profile == PROFILE_WAITING;
        int target = profile_waiting ? VMODE_STOCK : eligible_video_mode(api, requested);
        if (target != last_auto_photo_mode || slots != last_auto_photo_slots) {
            auto_photo_attempts = 0u;
            auto_photo_retry_at = 0;
            last_auto_photo_mode = target;
            last_auto_photo_slots = slots;
        }
        if (is_slot_mode(current) && shoot_selector_is(api, APPFW_SHOOT_STILL))
            preview_pending = 1;
        char request[112];
        snprintf(request, sizeof(request),
                 "VMOD_DIAG_REQUEST desired=%d slots=%d applied=%d target=%d",
                 desired, slots, current, target);
        log_probe_change(api, previous_request, sizeof(previous_request), request);
        int slot_transition = slots && (is_slot_mode(desired) || is_slot_mode(current));
        int leaving_open_gate = slots && is_slot_mode(current) && target == VMODE_STOCK;
        int mr2_exit = leaving_open_gate && is_mr2_movie(api);
        if (!mr2_exit) {
            rear_monitor_wait_logged = 0;
            monitor_samples = 0;
        } else if (rear_monitor_active(api)) {
            if (monitor_samples < 2u)
                ++monitor_samples;
        } else {
            monitor_samples = 0;
            if (!rear_monitor_wait_logged) {
                pm_emit_log(api, "VMOD_MR_EXIT waiting_for_rear_monitor ui=silent");
                rear_monitor_wait_logged = 1;
            }
        }
        if (!profile_waiting && !buffer_prepared && current == VMODE_STOCK && is_slot_mode(desired)) {
            if (buffer_prepare_phase(api, APPFW_MODE_PLAY_STILL) && movie_pipeline_idle(api)) {
                if (playback_samples < 3u)
                    ++playback_samples;
            } else {
                playback_samples = 0;
            }

            u32 phase = playback_samples == 3u ? APPFW_MODE_PLAY_STILL : APPFW_MODE_REC_STILL;
            if (tick.tv_sec != last_prepare_probe && buffer_prepare_phase(api, phase)) {
                last_prepare_probe = tick.tv_sec;
                buffer_prepared = strcmp(probe_open_gate_buffer(api, phase, desired, slots), "READY") == 0;
                if (buffer_prepared) {
                    auto_photo_attempts = 0u;
                    auto_photo_retry_at = 0;
                }
            }
        } else {
            playback_samples = 0;
        }
        if (target != blocked_target || desired != blocked_mode || slots != blocked_slots)
            blocked_target = -1;

        int reapply = 0;
        if (target == current && current != VMODE_STOCK && blocked_target < 0 &&
            (!is_slot_mode(current) || open_gate_movie_idle(api)) &&
            check_cp_reset_to_stock(api, current)) {
            usleep(50000);
            reapply = (!is_slot_mode(current) || open_gate_movie_idle(api)) &&
                      check_cp_reset_to_stock(api, current);
        }

        if ((target != current || reapply) && blocked_target < 0) {
            /* Restore Open Gate in Photo when recalling the MR2 60p preset. */
            int guarded = slot_transition || is_frame_limited_mode(target) ||
                          is_frame_limited_mode(current) || is_hd_patch_mode(target) ||
                          is_hd_patch_mode(current);
            int safe = !guarded || shooting_system_settled(api);
            if (safe)
                wait_appfw_settle(api, guarded && !mr2_exit ? 150u : 0u);
            safe = safe && (!guarded || (movie_pipeline_idle(api) && shooting_system_settled(api)));
            pthread_mutex_lock(&g_state_lock);
            int same_request = desired == g_desired_mode && slots == g_apply_slots;
            pthread_mutex_unlock(&g_state_lock);
            u32 settled_dial;
            int target_confirmed = profile_waiting
                ? open_gate_movie_idle(api) &&
                  api->memory_read(g_appfw_base + APPFW_DIAL_POSITION_OFF, &settled_dial,
                                   sizeof(settled_dial)) == PILOT_STATUS_OK &&
                  settled_dial == APPFW_DIAL_MR1 + 2u
                : target == effective_mode(api, desired, slots);
            int ready = safe && same_request && target_confirmed;
            if (ready && is_slot_mode(target)) {
                ready = 0;
                if (last_movie_probe != tick.tv_sec && open_gate_movie_idle(api)) {
                    last_movie_probe = tick.tv_sec;
                    const char *status = probe_open_gate_buffer(api, APPFW_MODE_REC_MOVIE, desired, slots);
                    ready = strcmp(status, "MOVIE_POOL_READY") == 0;
                    if (ready) {
                        buffer_prepared = 1;
                        auto_photo_attempts = 0u;
                        auto_photo_retry_at = 0;
                    } else if (open_gate_pool_needs_photo(status)) {
                        buffer_prepared = 0;
                        int legacy_mode = current != VMODE_STOCK && !is_slot_mode(current);
                        if ((reapply || legacy_mode) && open_gate_movie_idle(api)) {
                            /* Prepare the new pool with the previous geometry reverted. */
                            pm_emit_log(api, reapply ? "VMOD_WAKE stock_pool_restore"
                                                     : "VMOD_OG_BUFFER restore_previous_for_photo");
                            int deferred = 0;
                            int restored = switch_mode(api, current, VMODE_STOCK, 0, 0, &deferred);
                            if (restored) {
                                pthread_mutex_lock(&g_state_lock);
                                g_applied_mode = VMODE_STOCK;
                                pthread_mutex_unlock(&g_state_lock);
                                auto_photo_attempts = 0u;
                                auto_photo_retry_at = 0;
                                preview_pending = 0;
                                boot = 1;
                            } else {
                                blocked_target = target;
                                blocked_mode = desired;
                                blocked_slots = slots;
                            }
                        } else if (auto_photo_supported && slots && current == VMODE_STOCK &&
                                   auto_photo_retry_due(auto_photo_attempts, auto_photo_retry_at,
                                                        tick.tv_sec) &&
                                   prepare_through_photo(api, desired, slots, &buffer_prepared)) {
                            ++auto_photo_attempts;
                            struct timespec finished = tick;
                            (void)clock_gettime(CLOCK_MONOTONIC, &finished);
                            auto_photo_retry_at = finished.tv_sec + AUTO_PHOTO_RETRY_SECONDS;
                            if (auto_photo_attempts > 1u)
                                pm_emit_log(api, buffer_prepared ? "VMOD_AUTO_PHOTO retry_buffer_ready"
                                                                 : "VMOD_AUTO_PHOTO retry_buffer_not_prepared");
                        }
                    }
                }
                pthread_mutex_lock(&g_state_lock);
                same_request = desired == g_desired_mode && slots == g_apply_slots;
                pthread_mutex_unlock(&g_state_lock);
                ready = ready && same_request && open_gate_movie_idle(api) &&
                        target == effective_mode(api, desired, slots);
            }
            if (ready) {
                if (!slot_transition) {
                    char busy[128];
                    snprintf(busy, sizeof(busy), "Switching to %s...\nPlease wait", kModeNames[target]);
                    (void)pilot_ui_show_busy(busy);
                }
                if (reapply)
                    pm_emit_log(api, "VMOD_CP_REAPPLY stock CP settings detected");
                int deferred = 0;
                int result;
                if (leaving_open_gate && is_mr2_movie(api)) {
                    /* Wait out the eye-sensor handoff before requesting Photo. */
                    if (monitor_samples < 2u) {
                        result = 0;
                    } else if (!rear_monitor_active(api)) {
                        monitor_samples = 0;
                        result = 0;
                    } else {
                        result = auto_photo_supported
                                     ? restore_open_gate_through_photo(api, current, desired, slots)
                                     : -1;
                        deferred = result > 0;
                    }
                } else {
                    result = switch_mode(api, reapply ? VMODE_STOCK : current, target,
                                         boot || reapply, profile_waiting, &deferred) ? 1 : -1;
                }
                if (!slot_transition)
                    (void)pilot_ui_hide_busy();
                if (result) {
                    boot = 0;
                    pthread_mutex_lock(&g_state_lock);
                    if (result > 0) {
                        g_applied_mode = target;
                        preview_pending = deferred;
                        stock_preview.valid = 0;
                    } else if (!slot_transition && !reapply &&
                               desired == g_desired_mode && slots == g_apply_slots) {
                        g_desired_mode = current;
                        g_vmode_options[0].value = current;
                        save_config(api, current, slots);
                    } else {
                        blocked_target = target;
                        blocked_mode = desired;
                        blocked_slots = slots;
                    }
                    pthread_mutex_unlock(&g_state_lock);
                }
            }
        } else if (preview_pending && target == current && current == VMODE_STOCK) {
            preview_pending = !refresh_stock_movie_preview(api, &stock_preview);
        } else if (preview_pending && target == current && is_slot_mode(current) &&
                   blocked_target < 0 && shoot_selector_is(api, APPFW_SHOOT_MOVIE) &&
                   open_gate_movie_idle(api)) {
            wait_appfw_settle(api, 250u);
            if (open_gate_movie_idle(api) &&
                strcmp(probe_open_gate_buffer(api, APPFW_MODE_REC_MOVIE, desired, slots), "MOVIE_POOL_READY") == 0) {
                pthread_mutex_lock(&g_state_lock);
                int same_request = desired == g_desired_mode && slots == g_apply_slots;
                pthread_mutex_unlock(&g_state_lock);
                if (same_request && shoot_selector_is(api, APPFW_SHOOT_MOVIE) &&
                    target == effective_mode(api, desired, slots) && open_gate_movie_idle(api)) {
                    preview_pending = !refresh_deferred_movie_preview(api);
                }
            }
        }

        pthread_mutex_lock(&g_state_lock);
        if (desired == g_desired_mode && slots == g_apply_slots &&
            g_evf_recall.state == RECALL_IDLE) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 250000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_nsec -= 1000000000L;
                ++ts.tv_sec;
            }
            (void)pthread_cond_timedwait(&g_state_cond, &g_state_lock, &ts);
        }
        pthread_mutex_unlock(&g_state_lock);
    }
    return 0;
}

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api) {
    if (!api || api->abi_version < PILOT_ABI_VERSION || api->struct_size < sizeof(PilotApi))
        return PILOT_STATUS_INVALID_ARGUMENT;

    pthread_mutex_lock(&g_init_lock);
    if (g_started) {
        pthread_mutex_unlock(&g_init_lock);
        return PILOT_STATUS_OK;
    }
    g_api = api;
    g_started = 1;

    g_appfw_base = pm_find_so_base("appFw.so");
    int saved, slots;
    load_config(api, &saved, &slots);
    g_desired_mode = saved;
    g_apply_slots = slots;
    g_vmode_options[0].value = saved;
    g_vmode_options[1].value = slots;
    install_frame_rate_hooks(api);

    /* Publish custom labels after the worker verifies the native format and
     * frame rate and applies the corresponding patch. */
    update_format_labels(VMODE_STOCK);

    PilotStatus ust = pilot_ui_register_options(
        MODULE_SO_NAME,
        g_vmode_options,
        sizeof(g_vmode_options) / sizeof(g_vmode_options[0]));
    if (ust != PILOT_STATUS_OK) {
        char msg[96];
        snprintf(msg, sizeof(msg), "VMOD_MENU_REG_FAIL status=%d", (int)ust);
        pm_emit_log(api, msg);
    } else {
        char msg[96];
        snprintf(msg, sizeof(msg), "VMOD_MENU_READY mode=%d(%s)", saved, kModeNames[saved]);
        pm_emit_log(api, msg);
    }
    pthread_mutex_unlock(&g_init_lock);

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&tid, &attr, vmode_worker, 0);
    pthread_attr_destroy(&attr);
    if (rc != 0) return PILOT_STATUS_SYSTEM;
    return PILOT_STATUS_OK;
}
