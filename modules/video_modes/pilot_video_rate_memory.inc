/* Per-mode settings within the native MR presets. Automatic format and quality changes use MR3. */
#define RATE_MEMORY_FILE "movie_rates.txt"
#define RATE_MEMORY_HEADER "movie-v3\n"
#define RATE_MEMORY_V2_HEADER "movie-v2\n"
#define RATE_MEMORY_LEGACY_HEADER "hs4k-v1\n"
enum { RATE_MEMORY_REGIONS = 2, RATE_MEMORY_SLOTS = 3 };
enum MovieProfileResult { PROFILE_READY, PROFILE_WAITING, PROFILE_COMMAND_SENT };
enum ProfileChange { CHANGE_NONE, CHANGE_FORMAT, CHANGE_RATE, CHANGE_RECORD };

static const char kStoredRecordCodes[] = "0123456789ABCDEFGHIJKLMNOPQRST";

typedef struct {
    u8 format;
    u8 rate;
    u8 record;
} StoredMovieProfile;

typedef struct {
    StoredMovieProfile saved[RATE_MEMORY_REGIONS][RATE_MEMORY_SLOTS][VMODE_COUNT];
    int have_context, requested, desired, restore;
    u32 dial, television;
    unsigned attempts;
    time_t retry_at;
    enum ProfileChange change;
    unsigned handled_hd_rate_serial;
    u32 hd_requested_rate;
    int hd_rate_requested;
} MovieRateMemory;

static int profile_format_allowed(int mode, u32 format, u32 television) {
    if (is_hd_patch_mode(mode))
        return format == APPFW_FORMAT_S_HD;
    if (is_slot_mode(mode))
        return format == APPFW_FORMAT_HS4K && television == 0u;
    return mode == VMODE_6K ? format == APPFW_FORMAT_HS4K
                           : mode == VMODE_STOCK && movie_format_rate(format) != NULL;
}

static int profile_rate_allowed(int mode, u32 format, u32 television, u32 rate) {
    if (!profile_format_allowed(mode, format, television) || !movie_rate_row(format, rate) ||
        !mode_allows_frame_rate(mode, rate))
        return 0;
    if (is_hd_patch_mode(mode))
        return hd_patch_rate_allowed(mode, television, rate);
    return television == 0u ? rate == APPFW_RATE_60P || rate == APPFW_RATE_30P ||
                              rate == APPFW_RATE_24P || rate == APPFW_RATE_120P
                            : rate == APPFW_RATE_50P || rate == APPFW_RATE_25P ||
                              rate == APPFW_RATE_100P;
}

static u32 read_stored_record(char code) {
    const char *position = strchr(kStoredRecordCodes, code);
    return position ? (u32)(position - kStoredRecordCodes) : UINT32_MAX;
}

static void load_movie_rate_memory(const PilotApi *api, MovieRateMemory *memory) {
    memset(memory->saved, 0xff, sizeof(memory->saved));
    char text[sizeof(RATE_MEMORY_HEADER) + sizeof(memory->saved) + 1u] = {0};
    if (!api->file || !api->file->read ||
        api->file->read(api->file, RATE_MEMORY_FILE, text, sizeof(text)) != PILOT_STATUS_OK)
        return;

    const size_t header = sizeof(RATE_MEMORY_HEADER) - 1u;
    const size_t legacy_header = sizeof(RATE_MEMORY_LEGACY_HEADER) - 1u;
    const size_t v2_payload = RATE_MEMORY_REGIONS * RATE_MEMORY_SLOTS * VMODE_COUNT * 2u;
    int latest = memcmp(text, RATE_MEMORY_HEADER, header) == 0 &&
                 text[header + sizeof(memory->saved)] == '\n';
    int previous = memcmp(text, RATE_MEMORY_V2_HEADER, header) == 0 &&
                   text[header + v2_payload] == '\n';
    int legacy = memcmp(text, RATE_MEMORY_LEGACY_HEADER, legacy_header) == 0 &&
                 text[legacy_header + RATE_MEMORY_REGIONS * RATE_MEMORY_SLOTS * VMODE_OG4K] == '\n';
    if (!latest && !previous && !legacy)
        return;
    const char *row = text + (legacy ? legacy_header : header);
    for (u32 television = 0; television < RATE_MEMORY_REGIONS; ++television) {
        for (u32 slot = 0; slot < RATE_MEMORY_SLOTS; ++slot) {
            for (int mode = 0; mode < (legacy ? VMODE_OG4K : VMODE_COUNT); ++mode) {
                u32 format = legacy ? APPFW_FORMAT_HS4K : (u32)(*row++ - 'A');
                u32 rate = (u32)(*row++ - '0');
                u32 record = latest ? read_stored_record(*row++) : UINT32_MAX;
                if (profile_rate_allowed(mode, format, television, rate)) {
                    if (!movie_record_row(movie_record_menu(format, rate), record) ||
                        (is_hd_patch_mode(mode) && record != APPFW_RECORD_HD_50M_422))
                        record = UINT8_MAX;
                    memory->saved[television][slot][mode] =
                        (StoredMovieProfile){.format = (u8)format, .rate = (u8)rate, .record = (u8)record};
                }
            }
        }
    }
}

static void remember_movie_profile(const PilotApi *api, MovieRateMemory *memory,
                                   int mode, const MovieRate *setting) {
    if (!profile_rate_allowed(mode, setting->format, setting->television, setting->rate) ||
        (is_hd_patch_mode(mode) && !hd_patch_settings_match(mode, setting)))
        return;

    StoredMovieProfile *saved = &memory->saved[setting->television][memory->dial - APPFW_DIAL_MR1][mode];
    u32 record = movie_record_row(movie_record_menu(setting->format, setting->rate), setting->record)
                     ? setting->record : UINT8_MAX;
    if (saved->format == setting->format && saved->rate == setting->rate &&
        (saved->record == record || record == UINT8_MAX))
        return;
    *saved = (StoredMovieProfile){.format = (u8)setting->format, .rate = (u8)setting->rate,
                                  .record = (u8)record};
    if (!api->file || !api->file->write)
        return;

    char text[sizeof(RATE_MEMORY_HEADER) + sizeof(memory->saved) + 1u] = RATE_MEMORY_HEADER;
    char *out = text + sizeof(RATE_MEMORY_HEADER) - 1u;
    for (u32 television = 0; television < RATE_MEMORY_REGIONS; ++television) {
        for (u32 slot = 0; slot < RATE_MEMORY_SLOTS; ++slot) {
            for (int i = 0; i < VMODE_COUNT; ++i) {
                StoredMovieProfile profile = memory->saved[television][slot][i];
                *out++ = movie_format_rate(profile.format) ? (char)('A' + profile.format) : '-';
                *out++ = profile.rate < APPFW_RATE_INVALID ? (char)('0' + profile.rate) : '-';
                *out++ = profile.record < APPFW_RECORD_INVALID ? kStoredRecordCodes[profile.record] : '-';
            }
        }
    }
    *out = '\n';
    if (api->file->write(api->file, RATE_MEMORY_FILE, text) != PILOT_STATUS_OK)
        pm_emit_log(api, "VMOD_RATE_MEMORY save_failed");
}

static u32 preferred_movie_format(int mode, const MovieRate *setting,
                                  const StoredMovieProfile *saved, int slot3) {
    if (!slot3)
        return setting->format;
    if (is_hd_patch_mode(mode))
        return APPFW_FORMAT_S_HD;
    if (is_frame_limited_mode(mode))
        return APPFW_FORMAT_HS4K;
    return movie_format_rate(saved->format) ? saved->format : setting->format;
}

static u32 preferred_movie_rate(int mode, const MovieRate *setting,
                                const StoredMovieProfile *saved) {
    if (saved->format == setting->format &&
        profile_rate_allowed(mode, setting->format, setting->television, saved->rate))
        return saved->rate;
    if (profile_rate_allowed(mode, setting->format, setting->television, setting->rate))
        return setting->rate;
    if (is_hd_patch_mode(mode))
        return setting->television == 0u ? APPFW_RATE_60P : APPFW_RATE_50P;
    if (setting->television == 0u)
        return APPFW_RATE_24P;
    return mode == VMODE_6K ? APPFW_RATE_50P : APPFW_RATE_25P;
}

static void reset_profile_phase(MovieRateMemory *memory, enum ProfileChange change) {
    memory->change = change;
    memory->attempts = 0u;
    memory->retry_at = 0;
}

static enum MovieProfileResult sync_movie_rate_memory(const PilotApi *api, MovieRateMemory *memory,
                                                       int desired, int requested, int current, int slots,
                                                       time_t now) {
    pthread_mutex_lock(&g_state_lock);
    HdRateRequest hd_request = g_hd_rate_request;
    pthread_mutex_unlock(&g_state_lock);

    u32 dial;
    if (!shoot_selector_is(api, APPFW_SHOOT_MOVIE) ||
        api->memory_read(g_appfw_base + APPFW_DIAL_POSITION_OFF, &dial, sizeof(dial)) != PILOT_STATUS_OK ||
        dial < APPFW_DIAL_MR1 || dial >= APPFW_DIAL_MR1 + RATE_MEMORY_SLOTS) {
        memory->have_context = 0;
        memory->restore = 0;
        memory->hd_rate_requested = 0;
        memory->handled_hd_rate_serial = hd_request.serial;
        return PROFILE_READY;
    }
    int slot3 = dial == APPFW_DIAL_MR1 + 2u;
    MovieRate setting;
    if (!read_movie_rate(api, &setting) || setting.television >= RATE_MEMORY_REGIONS)
        return slot3 && memory->restore && memory->dial == dial ? PROFILE_WAITING : PROFILE_READY;

    int managed_hd = slot3 && is_hd_patch_mode(requested);
    if (!memory->have_context || memory->dial != dial || memory->television != setting.television) {
        memory->have_context = 1;
        memory->dial = dial;
        memory->television = setting.television;
        memory->requested = requested;
        memory->desired = desired;
        memory->restore = managed_hd;
        memory->hd_rate_requested = 0;
        reset_profile_phase(memory, CHANGE_NONE);
    } else if (memory->desired != desired || memory->requested != requested) {
        if (!memory->restore && memory->requested == current && open_gate_movie_idle(api))
            remember_movie_profile(api, memory, current, &setting);
        memory->restore = desired != memory->desired && requested != memory->requested &&
                          (slot3 || !is_slot_mode(requested));
        memory->requested = requested;
        memory->desired = desired;
        memory->hd_rate_requested = 0;
        reset_profile_phase(memory, CHANGE_NONE);
    }

    if (hd_request.serial != memory->handled_hd_rate_serial) {
        memory->handled_hd_rate_serial = hd_request.serial;
        if (managed_hd && hd_request.mode == requested && hd_request.television == setting.television) {
            memory->hd_requested_rate = hd_request.rate;
            memory->hd_rate_requested = 1;
            memory->restore = 1;
            reset_profile_phase(memory, CHANGE_NONE);
        }
    }
    if (managed_hd && !memory->restore && !hd_patch_settings_match(requested, &setting)) {
        memory->restore = 1;
        reset_profile_phase(memory, CHANGE_NONE);
    }
    if (!memory->restore) {
        if (current == requested && open_gate_movie_idle(api))
            remember_movie_profile(api, memory, current, &setting);
        return PROFILE_READY;
    }

    const StoredMovieProfile *saved = &memory->saved[setting.television][dial - APPFW_DIAL_MR1][requested];
    u32 format = preferred_movie_format(requested, &setting, saved, slot3);
    if (!profile_format_allowed(requested, format, setting.television)) {
        memory->restore = 0;
        return PROFILE_READY;
    }

    enum ProfileChange change = CHANGE_FORMAT;
    u32 rate = UINT32_MAX, record = UINT32_MAX;
    if (format == setting.format) {
        rate = memory->hd_rate_requested ? memory->hd_requested_rate :
                                         preferred_movie_rate(requested, &setting, saved);
        if (!profile_rate_allowed(requested, format, setting.television, rate)) {
            memory->restore = 0;
            memory->hd_rate_requested = 0;
            return PROFILE_READY;
        }

        change = CHANGE_RATE;
        if (rate == setting.rate) {
            if (managed_hd)
                record = APPFW_RECORD_HD_50M_422;
            else if (slot3 && saved->format == format && saved->rate == rate)
                record = saved->record;
            change = record != setting.record && movie_record_row(movie_record_menu(format, rate), record)
                         ? CHANGE_RECORD : CHANGE_NONE;
        }
    }

    if (change == CHANGE_NONE) {
        memory->restore = 0;
        memory->hd_rate_requested = 0;
        if (current == requested && open_gate_movie_idle(api))
            remember_movie_profile(api, memory, current, &setting);
        return PROFILE_READY;
    }
    if (memory->change != change)
        reset_profile_phase(memory, change);
    if (slot3 ? current != VMODE_STOCK
              : current != requested && !(requested == VMODE_6K && current == VMODE_STOCK))
        return slot3 ? PROFILE_WAITING : PROFILE_READY;
    if (memory->attempts >= 2u || now < memory->retry_at ||
        !__atomic_load_n(&g_frame_rate_hooks_ready, __ATOMIC_ACQUIRE) || !open_gate_movie_idle(api))
        return slot3 ? PROFILE_WAITING : PROFILE_READY;

    wait_appfw_settle(api, 150u);
    u32 confirmed_dial;
    MovieRate confirmed;
    if (!open_gate_movie_idle(api) ||
        api->memory_read(g_appfw_base + APPFW_DIAL_POSITION_OFF, &confirmed_dial,
                         sizeof(confirmed_dial)) != PILOT_STATUS_OK || confirmed_dial != dial ||
        !read_movie_rate(api, &confirmed) || confirmed.television != setting.television ||
        confirmed.format != setting.format || confirmed.rate != setting.rate ||
        confirmed.record != setting.record)
        return slot3 ? PROFILE_WAITING : PROFILE_READY;
    pthread_mutex_lock(&g_state_lock);
    int same_request = g_desired_mode == desired && g_apply_slots == slots &&
                       g_applied_mode == current && g_evf_recall.state == RECALL_IDLE &&
                       g_hd_rate_request.serial == hd_request.serial;
    pthread_mutex_unlock(&g_state_lock);
    if (!same_request)
        return slot3 ? PROFILE_WAITING : PROFILE_READY;

    ++memory->attempts;
    memory->retry_at = now + 2;
    int sent = 1;
    char line[144];
    if (change == CHANGE_FORMAT) {
        sent = commit_movie_format(api, format);
        snprintf(line, sizeof(line), "VMOD_RATE_MEMORY format mode=%d dial=%u from=%u to=%u sent=%d",
                 requested, dial, setting.format, format, sent);
    } else if (change == CHANGE_RECORD) {
        sent = commit_movie_record_setting(api, &setting, record);
        snprintf(line, sizeof(line), "VMOD_RATE_MEMORY record mode=%d dial=%u fps=%u from=%u to=%u sent=%d",
                 requested, dial, rate, setting.record, record, sent);
    } else {
        commit_hs4k_frame_rate(movie_rate_row(format, rate));
        snprintf(line, sizeof(line), "VMOD_RATE_MEMORY restore mode=%d dial=%u from=%u to=%u",
                 requested, dial, setting.rate, rate);
    }
    pm_emit_log(api, line);
    return sent ? PROFILE_COMMAND_SENT : PROFILE_WAITING;
}
