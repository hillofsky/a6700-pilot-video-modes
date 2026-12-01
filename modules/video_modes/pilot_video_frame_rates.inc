/* ILCE-6700 2.00 Movie Settings models and native menu callbacks. */
#define APPFW_MOVIE_FORMAT_OFF 0x08D36024ULL
#define APPFW_HS4K_RATE_OFF 0x08D36068ULL
#define APPFW_S_4K_RATE_OFF 0x08D36080ULL
#define APPFW_S_HD_RATE_OFF 0x08D36098ULL
#define APPFW_SI_4K_RATE_OFF 0x08D360B0ULL
#define APPFW_SI_HD_RATE_OFF 0x08D360C8ULL
#define APPFW_NTSC_PAL_OFF 0x08D3E19CULL
#define APPFW_HS4K_RATE_SET_OFF 0x23685F4ULL
#define APPFW_S_HD_RATE_SET_OFF 0x23684FCULL
#define APPFW_HS4K_RATE_COMMIT_OFF 0x23706BCULL
#define APPFW_RECORD_COMMIT_OFF 0x23706FCULL
#define APPFW_S_HD_60_RECORD_MENU 0x4C50AF0ULL
#define APPFW_S_HD_30_RECORD_MENU 0x4C50A40ULL
#define APPFW_S_HD_24_RECORD_MENU 0x4C43CD0ULL
#define APPFW_S_HD_60_RECORD_SET_OFF 0x2368D8CULL
#define APPFW_S_HD_30_RECORD_SET_OFF 0x2368D10ULL
#define APPFW_S_HD_24_RECORD_SET_OFF 0x2368C94ULL
#define APPFW_FORMAT_COMMIT_OFF 0x236CE84ULL
#define APPFW_FORMAT_COMMIT_PTR_OFF 0x4BF8B60ULL
#define APPFW_FORMAT_FIRST_ROW 0x7Cu

enum {
    APPFW_FORMAT_HS4K = 6u,
    APPFW_FORMAT_S_HD = 8u,
    APPFW_FORMAT_SI_HD = 10u,
    APPFW_FORMAT_USE_PUBLISHED = 11u,
    APPFW_RATE_60P = 0u,
    APPFW_RATE_50P = 1u,
    APPFW_RATE_30P = 2u,
    APPFW_RATE_25P = 3u,
    APPFW_RATE_24P = 4u,
    APPFW_RATE_120P = 5u,
    APPFW_RATE_100P = 6u,
    APPFW_RATE_INVALID = 7u,
    APPFW_RECORD_HD_50M_422 = 0x17u,
    APPFW_RECORD_INVALID = 0x1Eu,
    APPFW_HS4K_RATE_FIRST_ROW = 0x8cu,
    APPFW_HS4K_RATE_24P_ROW = 0x8eu,
};

static int g_frame_rate_hooks_ready;
static const u32 kHs4kRates[] = {APPFW_RATE_60P, APPFW_RATE_50P, APPFW_RATE_24P,
                                APPFW_RATE_120P, APPFW_RATE_100P, APPFW_RATE_INVALID};

static const struct MovieFormatRate {
    u64 offset;
    u8 rows[APPFW_RATE_INVALID];
} kMovieFormatRates[] = {
    {APPFW_HS4K_RATE_OFF, {0x8C, 0x8D, 0, 0, 0x8E, 0x8F, 0x90}},
    {APPFW_S_4K_RATE_OFF, {0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98}},
    {APPFW_S_HD_RATE_OFF, {0x9A, 0x9B, 0x9C, 0x9D, 0x9E, 0x9F, 0xA0}},
    {APPFW_SI_4K_RATE_OFF, {0xA2, 0xA3, 0xA4, 0xA5, 0xA6}},
    {APPFW_SI_HD_RATE_OFF, {0xA8, 0xA9, 0xAA, 0xAB, 0xAC}},
};

static const struct MovieFormatRate *movie_format_rate(u32 format) {
    return format >= APPFW_FORMAT_HS4K && format <= APPFW_FORMAT_SI_HD
               ? &kMovieFormatRates[format - APPFW_FORMAT_HS4K] : NULL;
}

static u32 movie_rate_row(u32 format, u32 rate) {
    const struct MovieFormatRate *table = movie_format_rate(format);
    return table && rate < APPFW_RATE_INVALID ? table->rows[rate] : 0u;
}

/* Record Setting is stored separately for each format and frame-rate group.
 * Each row in the native picker maps to one of the setting values below. */
enum {
    RATE_60_50 = (1u << APPFW_RATE_60P) | (1u << APPFW_RATE_50P),
    RATE_30_25 = (1u << APPFW_RATE_30P) | (1u << APPFW_RATE_25P),
    RATE_24 = 1u << APPFW_RATE_24P,
    RATE_120_100 = (1u << APPFW_RATE_120P) | (1u << APPFW_RATE_100P),
};

static const struct MovieRecordMenu {
    u8 format, rates, first_row, count;
    u32 offset, commit_pointer;
    u8 values[5];
} kMovieRecordMenus[] = {
    {6, RATE_60_50,   0xB4, 5, 0x08D36138, 0x4C542C0, {0x08, 0x0C, 0x10, 0x15, 0x1A}},
    {6, RATE_24,      0xBA, 5, 0x08D36164, 0x4C47A30, {0x10, 0x11, 0x17, 0x18, 0x1B}},
    {6, RATE_120_100, 0xC0, 2, 0x08D36190, 0x4C592B0, {0x04, 0x09}},
    {7, RATE_60_50,   0xC3, 2, 0x08D361BC, 0x4C50990, {0x08, 0x0D}},
    {7, RATE_30_25,   0xC6, 3, 0x08D361E8, 0x4C508E0, {0x0E, 0x12, 0x16}},
    {7, RATE_24,      0xCA, 3, 0x08D36214, 0x4C43C20, {0x10, 0x12, 0x16}},
    {7, RATE_120_100, 0xCE, 2, 0x08D36240, 0x4C56270, {0x04, 0x0A}},
    {8, RATE_60_50,   0xD1, 3, 0x08D3626C, APPFW_S_HD_60_RECORD_MENU, {0x17, 0x19, 0x1C}},
    {8, RATE_30_25,   0xD5, 3, 0x08D36298, APPFW_S_HD_30_RECORD_MENU, {0x17, 0x19, 0x1D}},
    {8, RATE_24,      0xD9, 2, 0x08D362C4, APPFW_S_HD_24_RECORD_MENU, {0x17, 0x19}},
    {8, RATE_120_100, 0xDC, 2, 0x08D362F0, 0x4C56320, {0x12, 0x16}},
    {9, 1u << 0, 0xDF, 1, 0x08D3631C, 0x4C49E90, {0x00}},
    {9, 1u << 1, 0xE1, 1, 0x08D36348, 0x4C49DE0, {0x01}},
    {9, 1u << 2, 0xE3, 1, 0x08D36374, 0x4C49D30, {0x03}},
    {9, 1u << 3, 0xE5, 1, 0x08D363A0, 0x4C49C80, {0x05}},
    {9, 1u << 4, 0xE7, 1, 0x08D363CC, 0x4C49BD0, {0x06}},
    {10, 1u << 0, 0xE9, 1, 0x08D363F8, 0x4C4A200, {0x07}},
    {10, 1u << 1, 0xEB, 1, 0x08D36424, 0x4C4A150, {0x0B}},
    {10, 1u << 2, 0xED, 1, 0x08D36450, 0x4C4A0A0, {0x0F}},
    {10, 1u << 3, 0xEF, 1, 0x08D3647C, 0x4C49FF0, {0x13}},
    {10, 1u << 4, 0xF1, 1, 0x08D364A8, 0x4C49F40, {0x14}},
};

static const struct MovieRecordMenu *movie_record_menu(u32 format, u32 rate) {
    if (rate >= APPFW_RATE_INVALID)
        return NULL;
    for (size_t i = 0; i < sizeof(kMovieRecordMenus) / sizeof(kMovieRecordMenus[0]); ++i) {
        const struct MovieRecordMenu *menu = &kMovieRecordMenus[i];
        if (menu->format == format && (menu->rates & (1u << rate)))
            return menu;
    }
    return NULL;
}

static u32 movie_record_row(const struct MovieRecordMenu *menu, u32 record) {
    if (menu)
        for (u32 i = 0; i < menu->count; ++i)
            if (menu->values[i] == record)
                return menu->first_row + i;
    return 0u;
}

typedef struct {
    u32 format, rate, television, record;
} MovieRate;

static int read_movie_format(const PilotApi *api, u32 *format_id) {
    u32 format[2] = {UINT32_MAX, UINT32_MAX};
    int valid = g_appfw_base && api->memory_read &&
                api->memory_read(g_appfw_base + APPFW_MOVIE_FORMAT_OFF, format,
                                 sizeof(format)) == PILOT_STATUS_OK;
    *format_id = format[0] == APPFW_FORMAT_USE_PUBLISHED ? format[1] : format[0];
    return valid;
}

static int read_movie_rate(const PilotApi *api, MovieRate *setting) {
    *setting = (MovieRate){UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
    if (!read_movie_format(api, &setting->format))
        return 0;
    const struct MovieFormatRate *format = movie_format_rate(setting->format);
    if (!format ||
        api->memory_read(g_appfw_base + format->offset, &setting->rate,
                         sizeof(setting->rate)) != PILOT_STATUS_OK ||
        api->memory_read(g_appfw_base + APPFW_NTSC_PAL_OFF, &setting->television,
                         sizeof(setting->television)) != PILOT_STATUS_OK)
        return 0;

    const struct MovieRecordMenu *record = movie_record_menu(setting->format, setting->rate);
    if (record && api->memory_read(g_appfw_base + record->offset, &setting->record,
                                   sizeof(setting->record)) != PILOT_STATUS_OK)
        setting->record = UINT32_MAX;
    return 1;
}

static int commit_movie_format(const PilotApi *api, u32 format) {
    uintptr_t native_commit;
    if (!movie_format_rate(format) ||
        api->memory_read(g_appfw_base + APPFW_FORMAT_COMMIT_PTR_OFF, &native_commit,
                         sizeof(native_commit)) != PILOT_STATUS_OK ||
        native_commit != g_appfw_base + APPFW_FORMAT_COMMIT_OFF)
        return 0;
    ((void (*)(u32))native_commit)(APPFW_FORMAT_FIRST_ROW + format);
    return 1;
}

static void commit_hd_record_setting(u32 row);

static int commit_movie_record_setting(const PilotApi *api, const MovieRate *setting, u32 record) {
    const struct MovieRecordMenu *menu = movie_record_menu(setting->format, setting->rate);
    u32 row = movie_record_row(menu, record);
    uintptr_t native_commit;
    if (!row ||
        api->memory_read(g_appfw_base + menu->commit_pointer, &native_commit,
                         sizeof(native_commit)) != PILOT_STATUS_OK)
        return 0;

    /* The S HD pickers can be hooked below. The worker must call the original
     * after it has taken the patch offline and checked the active format/rate. */
    if (native_commit != g_appfw_base + APPFW_RECORD_COMMIT_OFF &&
        !(setting->format == APPFW_FORMAT_S_HD &&
          native_commit == (uintptr_t)commit_hd_record_setting))
        return 0;
    ((void (*)(u32))(uintptr_t)(g_appfw_base + APPFW_RECORD_COMMIT_OFF))(row);
    return 1;
}

static int is_hd_patch_mode(int mode) {
    return mode == VMODE_OG2K || mode == VMODE_1080OS;
}

static int hd_patch_rate_allowed(int mode, u32 television, u32 rate) {
    return television == 0u ? rate == APPFW_RATE_60P || (mode == VMODE_OG2K && rate == APPFW_RATE_30P)
                            : television == 1u && (rate == APPFW_RATE_25P || rate == APPFW_RATE_50P);
}

static int hd_patch_settings_match(int mode, const MovieRate *setting) {
    return setting->format == APPFW_FORMAT_S_HD &&
           hd_patch_rate_allowed(mode, setting->television, setting->rate) &&
           setting->record == APPFW_RECORD_HD_50M_422;
}

static int hd_source_permits_mode(const PilotApi *api, int mode) {
    if (!is_hd_patch_mode(mode))
        return 1;
    if (!shoot_selector_is(api, APPFW_SHOOT_MOVIE))
        return 0;

    MovieRate setting;
    int allowed = read_movie_rate(api, &setting) && hd_patch_settings_match(mode, &setting);
    static char previous[112];
    char line[112];
    snprintf(line, sizeof(line), "VMOD_HD_SOURCE mode=%d allowed=%d format=%u rate=%u record=%u",
             mode, allowed, setting.format, setting.rate, setting.record);
    log_probe_change(api, previous, sizeof(previous), line);
    return allowed;
}

static int needs_open_gate_24p(int mode, const MovieRate *setting) {
    return is_slot_mode(mode) && setting->format == APPFW_FORMAT_HS4K &&
           setting->television == 0u && setting->rate != APPFW_RATE_24P &&
           setting->rate < APPFW_RATE_INVALID;
}

static int is_frame_limited_mode(int mode) {
    return mode == VMODE_6K || is_slot_mode(mode);
}

static int mode_allows_frame_rate(int mode, u32 rate) {
    if (!is_frame_limited_mode(mode))
        return 1;
    return rate == APPFW_RATE_24P || (mode == VMODE_6K && rate == APPFW_RATE_50P);
}

static int frame_rate_permits_mode(const PilotApi *api, int mode, int trace) {
    if (!is_frame_limited_mode(mode))
        return 1;
    if (!shoot_selector_is(api, APPFW_SHOOT_MOVIE))
        return 0;

    MovieRate setting;
    int allowed = read_movie_rate(api, &setting) && setting.format == APPFW_FORMAT_HS4K &&
                  ((setting.television == 0u && setting.rate == APPFW_RATE_24P) ||
                   (setting.television == 1u && setting.rate == APPFW_RATE_50P)) &&
                  mode_allows_frame_rate(mode, setting.rate);
    if (trace) {
        static char previous[120];
        char message[120];
        snprintf(message, sizeof(message),
                 "VMOD_FRAME_RATE mode=%d allowed=%d format=%u rate=%u tv=%u",
                 mode, allowed, setting.format, setting.rate, setting.television);
        log_probe_change(api, previous, sizeof(previous), message);
    }
    return allowed;
}

static int native_frame_rate_allowed(u32 rate) {
    if (!__atomic_load_n(&g_frame_rate_hooks_ready, __ATOMIC_ACQUIRE) ||
        !shoot_selector_is(g_api, APPFW_SHOOT_MOVIE))
        return 1;

    pthread_mutex_lock(&g_state_lock);
    int applied = g_applied_mode, desired = g_desired_mode, slots = g_apply_slots;
    pthread_mutex_unlock(&g_state_lock);
    int target = configured_mode(g_api, desired, slots, 0);
    if (!is_frame_limited_mode(applied) && is_slot_mode(target)) {
        /* NTSC/PAL is a separate stock setting. Keep its PAL rate menu usable
         * while a 24p-only mode is waiting for NTSC. */
        u32 tv;
        if (g_api->memory_read(g_appfw_base + APPFW_NTSC_PAL_OFF, &tv, sizeof(tv)) != PILOT_STATUS_OK ||
            tv != 0u)
            return 1;
    }
    return mode_allows_frame_rate(applied, rate) && mode_allows_frame_rate(target, rate);
}

static int native_frame_rate_visible(u32 rate) {
    if (native_frame_rate_allowed(rate))
        return 1;

    /* The stock picker uses the current setting to place its cursor. Keep
     * that row available for focus until the user selects a supported rate.
     * The setter and commit hooks still reject unsupported choices. */
    u32 current;
    return g_api->memory_read(g_appfw_base + APPFW_HS4K_RATE_OFF, &current,
                              sizeof(current)) == PILOT_STATUS_OK && current == rate;
}

static uint32_t visible_frame_rate(u32 rate, uintptr_t original) {
    uint32_t (*visible)(void) = (uint32_t (*)(void))(uintptr_t)(g_appfw_base + original);
    return native_frame_rate_visible(rate) && visible();
}

static uint32_t visible_hs4k_60p(void) { return visible_frame_rate(APPFW_RATE_60P, 0x2351580ULL); }
static uint32_t visible_hs4k_50p(void) { return visible_frame_rate(APPFW_RATE_50P, 0x2351280ULL); }
static uint32_t visible_hs4k_120p(void) { return visible_frame_rate(APPFW_RATE_120P, 0x2351670ULL); }
static uint32_t visible_hs4k_100p(void) { return visible_frame_rate(APPFW_RATE_100P, 0x2350F7CULL); }

static void set_hs4k_frame_rate(u32 rate) {
    if (native_frame_rate_allowed(rate))
        ((void (*)(u32))(uintptr_t)(g_appfw_base + APPFW_HS4K_RATE_SET_OFF))(rate);
}

static void commit_hs4k_frame_rate(u32 row) {
    if (row >= APPFW_HS4K_RATE_FIRST_ROW &&
        row - APPFW_HS4K_RATE_FIRST_ROW < sizeof(kHs4kRates) / sizeof(kHs4kRates[0]) &&
        !native_frame_rate_allowed(kHs4kRates[row - APPFW_HS4K_RATE_FIRST_ROW]))
        return;
    ((void (*)(u32))(uintptr_t)(g_appfw_base + APPFW_HS4K_RATE_COMMIT_OFF))(row);
}

typedef struct {
    unsigned serial;
    int mode;
    u32 television, rate;
} HdRateRequest;

static HdRateRequest g_hd_rate_request; /* guarded by g_state_lock */

static int hd_picker_context(u32 *television) {
    if (!__atomic_load_n(&g_frame_rate_hooks_ready, __ATOMIC_ACQUIRE) ||
        !shoot_selector_is(g_api, APPFW_SHOOT_MOVIE))
        return 0;
    u32 dial, format;
    if (g_api->memory_read(g_appfw_base + APPFW_DIAL_POSITION_OFF, &dial, sizeof(dial)) != PILOT_STATUS_OK ||
        dial != APPFW_DIAL_MR1 + 2u ||
        !read_movie_format(g_api, &format) || format != APPFW_FORMAT_S_HD ||
        g_api->memory_read(g_appfw_base + APPFW_NTSC_PAL_OFF, television, sizeof(*television)) != PILOT_STATUS_OK ||
        *television > 1u)
        return 0;

    pthread_mutex_lock(&g_state_lock);
    int managed = is_hd_patch_mode(g_applied_mode) || is_hd_patch_mode(g_desired_mode);
    pthread_mutex_unlock(&g_state_lock);
    return managed;
}

static uint32_t visible_unsupported_hd_rate(u32 rate, uintptr_t original) {
    u32 television, current;
    /* Sony uses the current row for cursor placement during the switch. */
    if (hd_picker_context(&television) &&
        g_api->memory_read(g_appfw_base + APPFW_S_HD_RATE_OFF, &current, sizeof(current)) == PILOT_STATUS_OK &&
        current != rate)
        return 0;
    return ((uint32_t (*)(void))(uintptr_t)(g_appfw_base + original))();
}

static uint32_t visible_s_hd_30p(void) {
    pthread_mutex_lock(&g_state_lock);
    int os = g_desired_mode == VMODE_1080OS || g_applied_mode == VMODE_1080OS;
    pthread_mutex_unlock(&g_state_lock);
    if (os)
        return visible_unsupported_hd_rate(APPFW_RATE_30P, 0x2351568ULL);
    return ((uint32_t (*)(void))(uintptr_t)(g_appfw_base + 0x2351568ULL))();
}

static uint32_t visible_s_hd_24p(void) { return visible_unsupported_hd_rate(APPFW_RATE_24P, 0x2351564ULL); }
static uint32_t visible_s_hd_120p(void) { return visible_unsupported_hd_rate(APPFW_RATE_120P, 0x2351560ULL); }
static uint32_t visible_s_hd_100p(void) { return visible_unsupported_hd_rate(APPFW_RATE_100P, 0x235126CULL); }

static void set_s_hd_frame_rate(u32 rate) {
    u32 television;
    if (!hd_picker_context(&television))
        ((void (*)(u32))(uintptr_t)(g_appfw_base + APPFW_S_HD_RATE_SET_OFF))(rate);
}

static void commit_hd_frame_rate(u32 row) {
    u32 television;
    if (!hd_picker_context(&television)) {
        ((void (*)(u32))(uintptr_t)(g_appfw_base + APPFW_HS4K_RATE_COMMIT_OFF))(row);
        return;
    }
    u32 rate = row - movie_rate_row(APPFW_FORMAT_S_HD, APPFW_RATE_60P);

    pthread_mutex_lock(&g_state_lock);
    if (is_hd_patch_mode(g_desired_mode) && hd_patch_rate_allowed(g_desired_mode, television, rate) &&
        g_evf_recall.state == RECALL_IDLE) {
        ++g_hd_rate_request.serial;
        g_hd_rate_request.mode = g_desired_mode;
        g_hd_rate_request.television = television;
        g_hd_rate_request.rate = rate;
        pthread_cond_signal(&g_state_cond);
    }
    pthread_mutex_unlock(&g_state_lock);
}

/* The other S HD Record Setting rows have the same native visibility callback. */
static uint32_t visible_other_hd_record_setting(void) {
    u32 television;
    MovieRate setting;
    if (hd_picker_context(&television) && read_movie_rate(g_api, &setting) &&
        setting.record == APPFW_RECORD_HD_50M_422)
        return 0;
    return ((uint32_t (*)(void))(uintptr_t)(g_appfw_base + 0x2351858ULL))();
}

static void set_hd_record_setting(u32 record, uintptr_t original) {
    u32 television;
    if (!hd_picker_context(&television))
        ((void (*)(u32))(uintptr_t)(g_appfw_base + original))(record);
}

static void set_hd_60_record(u32 record) { set_hd_record_setting(record, APPFW_S_HD_60_RECORD_SET_OFF); }
static void set_hd_30_record(u32 record) { set_hd_record_setting(record, APPFW_S_HD_30_RECORD_SET_OFF); }
static void set_hd_24_record(u32 record) { set_hd_record_setting(record, APPFW_S_HD_24_RECORD_SET_OFF); }

static void commit_hd_record_setting(u32 row) {
    u32 television;
    if (!hd_picker_context(&television))
        ((void (*)(u32))(uintptr_t)(g_appfw_base + APPFW_RECORD_COMMIT_OFF))(row);
}

static void install_frame_rate_hooks(const PilotApi *api) {
    const struct { u64 offset, original; uintptr_t replacement; } patches[] = {
        {0x4C37B28ULL, 0x2351580ULL, (uintptr_t)visible_hs4k_60p},
        {0x4C37BC8ULL, 0x2351280ULL, (uintptr_t)visible_hs4k_50p},
        {0x4C37D08ULL, 0x2351670ULL, (uintptr_t)visible_hs4k_120p},
        {0x4C37DA8ULL, 0x2350F7CULL, (uintptr_t)visible_hs4k_100p},
        {0x4C35CC8ULL, APPFW_HS4K_RATE_SET_OFF, (uintptr_t)set_hs4k_frame_rate},
        {0x4C35CD0ULL, APPFW_HS4K_RATE_COMMIT_OFF, (uintptr_t)commit_hs4k_frame_rate},
        {0x4C2DEB0ULL, APPFW_S_HD_RATE_SET_OFF, (uintptr_t)set_s_hd_frame_rate},
        {0x4C2DEB8ULL, APPFW_HS4K_RATE_COMMIT_OFF, (uintptr_t)commit_hd_frame_rate},
        {0x4C31DB8ULL, 0x2351568ULL, (uintptr_t)visible_s_hd_30p},
        {0x4C31EF8ULL, 0x2351564ULL, (uintptr_t)visible_s_hd_24p},
        {0x4C31F98ULL, 0x2351560ULL, (uintptr_t)visible_s_hd_120p},
        {0x4C32038ULL, 0x235126CULL, (uintptr_t)visible_s_hd_100p},
        {APPFW_S_HD_60_RECORD_MENU - 8u, APPFW_S_HD_60_RECORD_SET_OFF, (uintptr_t)set_hd_60_record},
        {APPFW_S_HD_30_RECORD_MENU - 8u, APPFW_S_HD_30_RECORD_SET_OFF, (uintptr_t)set_hd_30_record},
        {APPFW_S_HD_24_RECORD_MENU - 8u, APPFW_S_HD_24_RECORD_SET_OFF, (uintptr_t)set_hd_24_record},
        {APPFW_S_HD_60_RECORD_MENU, APPFW_RECORD_COMMIT_OFF, (uintptr_t)commit_hd_record_setting},
        {APPFW_S_HD_30_RECORD_MENU, APPFW_RECORD_COMMIT_OFF, (uintptr_t)commit_hd_record_setting},
        {APPFW_S_HD_24_RECORD_MENU, APPFW_RECORD_COMMIT_OFF, (uintptr_t)commit_hd_record_setting},
        {0x4C52F98ULL, 0x2351858ULL, (uintptr_t)visible_other_hd_record_setting},
        {0x4C53038ULL, 0x2351858ULL, (uintptr_t)visible_other_hd_record_setting},
        {0x4C52D18ULL, 0x2351858ULL, (uintptr_t)visible_other_hd_record_setting},
        {0x4C52DB8ULL, 0x2351858ULL, (uintptr_t)visible_other_hd_record_setting},
        {0x4C46768ULL, 0x2351858ULL, (uintptr_t)visible_other_hd_record_setting},
    };
    const size_t count = sizeof(patches) / sizeof(patches[0]);
    if (!g_appfw_base || !api->memory_read || !api->memory_patch)
        return;

    for (size_t i = 0; i < count; ++i) {
        uintptr_t value;
        if (api->memory_read(g_appfw_base + patches[i].offset, &value,
                             sizeof(value)) != PILOT_STATUS_OK ||
            value != g_appfw_base + patches[i].original) {
            pm_emit_log(api, "VMOD_FRAME_RATE menu_signature_mismatch");
            return;
        }
    }
    size_t patched = 0;
    for (; patched < count; ++patched) {
        uintptr_t expected = g_appfw_base + patches[patched].original;
        if (api->memory_patch(g_appfw_base + patches[patched].offset, &expected,
                              &patches[patched].replacement, sizeof(expected)) != PILOT_STATUS_OK)
            break;
    }
    if (patched == count) {
        __atomic_store_n(&g_frame_rate_hooks_ready, 1, __ATOMIC_RELEASE);
        pm_emit_log(api, "VMOD_FRAME_RATE menu_ready");
    } else {
        while (patched > 0) {
            --patched;
            uintptr_t expected = g_appfw_base + patches[patched].original;
            (void)api->memory_patch(g_appfw_base + patches[patched].offset,
                                    &patches[patched].replacement, &expected, sizeof(expected));
        }
        pm_emit_log(api, "VMOD_FRAME_RATE menu_patch_failed");
    }
}
