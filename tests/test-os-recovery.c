
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
typedef uint32_t u32;
typedef uint8_t u8;
#define APPFW_DIAL_MR1 5u
typedef uint64_t u64;
typedef enum { PILOT_STATUS_OK, PILOT_STATUS_ERR } PilotStatus;
typedef struct PilotFileApi {
    PilotStatus (*read)(const struct PilotFileApi *, const char *, char *, size_t);
    PilotStatus (*write)(const struct PilotFileApi *, const char *, const char *);
} PilotFileApi;
typedef struct {
    PilotStatus (*memory_read)(u64, void *, size_t);
    PilotStatus (*memory_patch)(u64, const void *, const void *, size_t);
    const PilotFileApi *file;
} PilotApi;
enum { VMODE_STOCK, VMODE_OG2K, VMODE_6K, VMODE_1080OS, VMODE_OG4K, VMODE_OG57K, VMODE_COUNT };
#define APPFW_SHOOT_MOVIE 1u
#define pthread_mutex_lock(lock) ((void)(lock))
#define pthread_mutex_unlock(lock) ((void)(lock))
static u64 g_appfw_base=0x1000000000ULL;
static int g_applied_mode, g_desired_mode, g_apply_slots, g_state_lock;
static u32 selected = 1, slot = 3;
static const PilotApi *g_api;
static int is_slot_mode(int mode) { return mode==VMODE_OG4K || mode==VMODE_OG57K; }
static int shoot_selector_is(const PilotApi *api, u32 selector) { (void)api; return selected==selector; }
static void pm_emit_log(const PilotApi *api, const char *message) { (void)api; puts(message); }
static void log_probe_change(const PilotApi *api, char *old, size_t size, const char *message) {
    (void)api; snprintf(old, size, "%s", message);
}
static int configured_mode(const PilotApi *api, int mode, int slots, int trace) {
    (void)api; (void)trace;
    return !is_slot_mode(mode) || !slots || (slots & (1 << (slot-1))) ? mode : VMODE_STOCK;
}
#define APPFW_DIAL_POSITION_OFF 0x08D8D1B8ULL
#define pthread_cond_signal(cond) ((void)(cond))
static int g_state_cond;
enum { RECALL_IDLE, RECALL_HELD };
static struct { int state; } g_evf_recall;
#define commit_movie_record_setting original_commit_movie_record_setting
#define commit_hs4k_frame_rate original_commit_hs4k_frame_rate
#define commit_movie_format original_commit_movie_format
#include "../modules/video_modes/pilot_video_frame_rates.inc"
#undef commit_movie_format
#undef commit_movie_record_setting
#undef commit_hs4k_frame_rate

static u32 format[2], rate, hd_rate, s4k_rate, si_rate, tv;
static u32 dial = 7;

static int failed_patch = -1;
static const u64 locations[]={
    0x4c37b28,0x4c37bc8,0x4c37d08,0x4c37da8,0x4c35cc8,0x4c35cd0,
    0x4c2deb0,0x4c2deb8,0x4c31db8,0x4c31ef8,0x4c31f98,0x4c32038,
    APPFW_S_HD_60_RECORD_MENU-8,APPFW_S_HD_30_RECORD_MENU-8,APPFW_S_HD_24_RECORD_MENU-8,
    APPFW_S_HD_60_RECORD_MENU,APPFW_S_HD_30_RECORD_MENU,APPFW_S_HD_24_RECORD_MENU,
    0x4c52f98,0x4c53038,0x4c52d18,0x4c52db8,0x4c46768
};
static const u64 offsets[]={
    0x2351580,0x2351280,0x2351670,0x2350f7c,0x23685f4,0x23706bc,
    0x23684fc,0x23706bc,0x2351568,0x2351564,0x2351560,0x235126c,
    APPFW_S_HD_60_RECORD_SET_OFF,APPFW_S_HD_30_RECORD_SET_OFF,APPFW_S_HD_24_RECORD_SET_OFF,
    APPFW_RECORD_COMMIT_OFF,APPFW_RECORD_COMMIT_OFF,APPFW_RECORD_COMMIT_OFF,
    0x2351858,0x2351858,0x2351858,0x2351858,0x2351858
};
static u32 hd60_record=0x1c, hd30_record=0x1d, hd24_record=0x19;
static u32 hs60_record=0x0c, hs24_record=0x11, hs120_record=0x09;
enum { HOOK_COUNT=sizeof(locations)/sizeof(locations[0]) };
static uintptr_t installed[HOOK_COUNT];
static PilotStatus read_ap(u64 address, void *out, size_t n) {
    u64 offset=address-g_appfw_base;
    if(offset==APPFW_DIAL_POSITION_OFF && n==sizeof(dial)) memcpy(out,&dial,n);
    else if(offset==APPFW_MOVIE_FORMAT_OFF && n==sizeof(format)) memcpy(out,format,n);
    else if(offset==APPFW_HS4K_RATE_OFF && n==sizeof(rate)) memcpy(out,&rate,n);
    else if(offset==APPFW_S_HD_RATE_OFF && n==sizeof(hd_rate)) memcpy(out,&hd_rate,n);
    else if(offset==APPFW_S_4K_RATE_OFF && n==sizeof(s4k_rate)) memcpy(out,&s4k_rate,n);
    else if(offset==APPFW_SI_HD_RATE_OFF && n==sizeof(si_rate)) memcpy(out,&si_rate,n);
    else if(offset==APPFW_NTSC_PAL_OFF && n==sizeof(tv)) memcpy(out,&tv,n);
    else if(offset==0x08D3626C && n==4) memcpy(out,&hd60_record,n);
    else if(offset==0x08D36298 && n==4) memcpy(out,&hd30_record,n);
    else if(offset==0x08D362C4 && n==4) memcpy(out,&hd24_record,n);
    else if(offset==0x08D36138 && n==4) memcpy(out,&hs60_record,n);
    else if(offset==0x08D36164 && n==4) memcpy(out,&hs24_record,n);
    else if(offset==0x08D36190 && n==4) memcpy(out,&hs120_record,n);
    else {
        for (int i=0; i<HOOK_COUNT; ++i)
            if (offset==locations[i] && n==sizeof(installed[i])) {
                memcpy(out,&installed[i],n);
                return PILOT_STATUS_OK;
            }
        return PILOT_STATUS_ERR;
    }
    return PILOT_STATUS_OK;
}
static PilotStatus patch_ap(u64 address, const void *expected, const void *value, size_t n) {
    for (int i=0; i<HOOK_COUNT; ++i) {
        if (address!=g_appfw_base+locations[i]) continue;
        if(i==failed_patch || n!=sizeof(installed[i]) || memcmp(&installed[i],expected,n))
            return PILOT_STATUS_ERR;
        memcpy(&installed[i],value,n);
        return PILOT_STATUS_OK;
    }
    return PILOT_STATUS_ERR;
}

static unsigned commits;
static u32 stock_picker_row(void) { return 1; }
static int busy, turn_dial_on_wait, native_sets;
static int open_gate_movie_idle(const PilotApi *api) { (void)api; return selected == 1 && !busy; }
static void wait_appfw_settle(const PilotApi *api, u32 ms) {
    (void)api; assert(ms == 150);
    if (turn_dial_on_wait) --dial;
    if (native_sets) ++g_hd_rate_request.serial;
}

static unsigned format_commits;
static int reject_formats;
static int commit_movie_format(const PilotApi *api, u32 new_format) {
    (void)api;
    ++format_commits;
    if (reject_formats)
        return 0;
    format[0] = new_format;
    return 1;
}
static void commit_hs4k_frame_rate(u32 row) {
    u32 *target = format[0] == APPFW_FORMAT_HS4K ? &rate
                 : format[0] == APPFW_FORMAT_S_HD ? &hd_rate
                 : format[0] == APPFW_FORMAT_SI_HD ? &si_rate : &s4k_rate;
    for (u32 candidate = 0; candidate < APPFW_RATE_INVALID; ++candidate) {
        if (movie_rate_row(format[0], candidate) == row) {
            if (format[0] == APPFW_FORMAT_HS4K)
                assert(native_frame_rate_allowed(candidate));
            ++commits;
            *target = candidate;
            return;
        }
    }
    assert(!"invalid format/rate row");
}

static unsigned record_commits;
static int commit_movie_record_setting(const PilotApi *api, const MovieRate *setting, u32 quality) {
    (void)api;
    assert(g_applied_mode==VMODE_STOCK);
    assert(movie_record_row(movie_record_menu(setting->format, setting->rate), quality));
    ++record_commits;
    if (setting->format==APPFW_FORMAT_S_HD) {
        if (setting->rate==APPFW_RATE_24P) hd24_record=quality;
        else if (setting->rate==APPFW_RATE_30P || setting->rate==APPFW_RATE_25P) hd30_record=quality;
        else hd60_record=quality;
    } else {
        assert(setting->format==APPFW_FORMAT_HS4K);
        if (setting->rate==APPFW_RATE_60P || setting->rate==APPFW_RATE_50P) hs60_record=quality;
        else if (setting->rate==APPFW_RATE_24P) hs24_record=quality;
        else hs120_record=quality;
    }
    return 1;
}
#include "../modules/video_modes/pilot_video_rate_memory.inc"
static char stored[128];
static unsigned writes;
static PilotStatus fake_read(const PilotFileApi *file, const char *name, char *out, size_t size) {
    (void)file;
    assert(!strcmp(name,RATE_MEMORY_FILE));
    if (!stored[0])
        return PILOT_STATUS_ERR;
    assert(strlen(stored)<size);
    memcpy(out,stored,strlen(stored)+1);
    return PILOT_STATUS_OK;
}
static PilotStatus fake_write(const PilotFileApi *file, const char *name, const char *text) {
    (void)file;
    assert(!strcmp(name,RATE_MEMORY_FILE) && strlen(text)<sizeof(stored));
    strcpy(stored,text);
    ++writes;
    return PILOT_STATUS_OK;
}

static enum MovieProfileResult sample(const PilotApi *api, MovieRateMemory *memory,
                                      int desired, int current, int seconds) {
    g_desired_mode = desired;
    g_applied_mode = current;
    return sync_movie_rate_memory(api, memory, desired, desired, current, g_apply_slots, seconds);
}



int main(void) {
    PilotFileApi fs={fake_read,fake_write};
    PilotApi api={read_ap,patch_ap,&fs};
    g_api=&api;
    g_apply_slots=4;
    g_desired_mode=VMODE_STOCK;
    g_applied_mode=VMODE_STOCK;
    format[0]=APPFW_FORMAT_HS4K;
    rate=APPFW_RATE_60P;
    for (size_t i=0; i<HOOK_COUNT; ++i)
        installed[i]=g_appfw_base+offsets[i];
    failed_patch=16;
    install_frame_rate_hooks(&api);
    assert(!g_frame_rate_hooks_ready);
    for (size_t i=0; i<HOOK_COUNT; ++i)
        assert(installed[i]==g_appfw_base+offsets[i]);
    failed_patch=-1;
    install_frame_rate_hooks(&api);
    assert(g_frame_rate_hooks_ready);
    assert(!original_commit_movie_format(&api,APPFW_FORMAT_S_HD));
    assert(!original_commit_movie_record_setting(&api,&(MovieRate){0},0));
    assert(!frame_rate_permits_mode(&api,VMODE_OG57K,0));
    assert(needs_open_gate_24p(VMODE_OG57K,&(MovieRate){.format=6,.rate=0,.television=0}));


    strcpy(stored,"movie-v3\nG5----------------G0----------------G4HI2NG4-I2NG4-G4H------------------------------------------------------\n");
    MovieRateMemory saved30={0};
    load_movie_rate_memory(&api,&saved30);
    assert(saved30.saved[0][2][VMODE_OG2K].rate==APPFW_RATE_30P);
    assert(saved30.saved[0][2][VMODE_1080OS].rate==UINT8_MAX);
    strcpy(stored,"movie-v3\nG5----------------G0----------------I2NI4NG4-I4NG4-G4H------------------------------------------------------\n");
    MovieRateMemory mem={0};
    load_movie_rate_memory(&api,&mem);
    format[0]=8;
    hd_rate=APPFW_RATE_24P;
    hd24_record=APPFW_RECORD_HD_50M_422;
    for (int mode=VMODE_OG2K; mode<=VMODE_1080OS; mode+=2) {
        assert(mem.saved[0][2][mode].rate==UINT8_MAX);
        assert(!hd_source_permits_mode(&api,mode));
        assert(profile_rate_allowed(mode,8,0,APPFW_RATE_30P)==(mode==VMODE_OG2K));
        assert(profile_rate_allowed(mode,8,0,APPFW_RATE_60P));
        g_desired_mode=mode;
        unsigned before=g_hd_rate_request.serial;
        commit_hd_frame_rate(movie_rate_row(8,APPFW_RATE_24P));
        assert(g_hd_rate_request.serial==before);
    }
    hd_rate=APPFW_RATE_30P;
    hd30_record=APPFW_RECORD_HD_50M_422;
    assert(!hd_source_permits_mode(&api,VMODE_1080OS));
    assert(hd_source_permits_mode(&api,VMODE_OG2K));
    unsigned prev=g_hd_rate_request.serial;
    commit_hd_frame_rate(movie_rate_row(8,APPFW_RATE_30P));
    assert(g_hd_rate_request.serial==prev);
    assert(sample(&api,&mem,VMODE_1080OS,VMODE_STOCK,1)==PROFILE_COMMAND_SENT);
    assert(hd_rate==APPFW_RATE_60P && visible_s_hd_24p()==0 && visible_s_hd_30p()==0);
    assert(sample(&api,&mem,VMODE_1080OS,VMODE_STOCK,2)==PROFILE_COMMAND_SENT);
    assert(hd60_record==APPFW_RECORD_HD_50M_422);
    assert(sample(&api,&mem,VMODE_1080OS,VMODE_STOCK,3)==PROFILE_READY);
    assert(hd_source_permits_mode(&api,VMODE_1080OS));
    assert(profile_rate_allowed(VMODE_OG57K,6,0,APPFW_RATE_24P));
    (void)stock_picker_row;
    puts("PASS OS rejects saved and selected 30p, restores 60p, and preserves 2K OG 30p");
}
