// Minimal headless libretro host used to test the ROM with the DeSmuME core.
// usage: retrohost <core.so> <rom.nds> <script>
// script lines:
//   run N              run N frames
//   press KEYS N       hold keys (e.g. A+RIGHT) for N frames, then release
//   touch X,Y N        touch the bottom screen at X,Y for N frames
//   shot FILE.ppm      save the current frame (both screens)
//   audio FILE.raw     start dumping audio to file
#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

struct retro_game_info { const char *path; const void *data; size_t size; const char *meta; };
struct retro_system_info { const char *library_name, *library_version, *valid_extensions; bool need_fullpath, block_extract; };
struct retro_game_geometry { unsigned base_width, base_height, max_width, max_height; float aspect_ratio; };
struct retro_system_timing { double fps, sample_rate; };
struct retro_system_av_info { struct retro_game_geometry geometry; struct retro_system_timing timing; };
struct retro_variable { const char *key; const char *value; };
struct retro_log_callback { void (*log)(int level, const char *fmt, ...); };

static int pixfmt = 0;
static const void *last_frame;
static unsigned fw, fh;
static size_t fpitch;
static uint8_t *framecopy;
static uint32_t held = 0;
static FILE *audiof;

static void logcb(int level, const char *fmt, ...)
{
    if (level < 2) return;
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
}

static bool env(unsigned cmd, void *data)
{
    switch (cmd) {
    case 10: pixfmt = *(int *)data; return true;               // SET_PIXEL_FORMAT
    case 27: ((struct retro_log_callback *)data)->log = logcb; return true;
    case 15: {                                                   // GET_VARIABLE
        struct retro_variable *v = data;
        v->value = NULL;
        if (!strcmp(v->key, "desmume_screens_layout")) { v->value = "top/bottom"; return true; }
        if (!strcmp(v->key, "desmume_cpu_mode")) { v->value = "interpreter"; return true; }
        if (!strcmp(v->key, "desmume_load_to_memory")) { v->value = "disabled"; return true; }
        if (!strcmp(v->key, "desmume_pointer_mouse")) { v->value = "enable"; return true; }
        if (!strcmp(v->key, "desmume_pointer_type")) { v->value = "touch"; return true; }
        return false;
    }
    case 17: *(bool *)data = false; return true;                 // VARIABLE_UPDATE
    case 9: case 31: *(const char **)data = "/tmp"; return true; // system/save dir
    case 3: *(bool *)data = true; return true;                   // CAN_DUPE
    default: return false;
    }
}

static void video(const void *data, unsigned w, unsigned h, size_t pitch)
{
    if (!data) return;
    fw = w; fh = h; fpitch = pitch;
    size_t n = pitch * h;
    framecopy = realloc(framecopy, n);
    memcpy(framecopy, data, n);
    last_frame = framecopy;
}

static void audio1(int16_t l, int16_t r) { if (audiof) { int16_t s[2] = {l, r}; fwrite(s, 4, 1, audiof); } }
static size_t audiob(const int16_t *d, size_t frames) { if (audiof) fwrite(d, 4, frames, audiof); return frames; }
static void poll(void) {}
static int touching = 0, touch_x = 0, touch_y = 0; // bottom screen pixels
static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id)
{
    if (port == 0 && device == 6) { // RETRO_DEVICE_POINTER, whole frame -0x7fff..0x7fff
        if (id == 2) return touching;
        if (id == 0) return (int16_t)((touch_x * 2 + 1) * 0x7fff / 256 - 0x7fff);
        if (id == 1) return (int16_t)(((192 + touch_y) * 2 + 1) * 0x7fff / 384 - 0x7fff);
        return 0;
    }
    if (port != 0 || device != 1) return 0;
    return (held >> id) & 1;
}

static void save_ppm(const char *file)
{
    if (!last_frame) { fprintf(stderr, "no frame\n"); return; }
    FILE *f = fopen(file, "wb");
    fprintf(f, "P6\n%u %u\n255\n", fw, fh);
    for (unsigned y = 0; y < fh; y++) {
        const uint8_t *row = (const uint8_t *)last_frame + y * fpitch;
        for (unsigned x = 0; x < fw; x++) {
            uint8_t rgb[3];
            if (pixfmt == 1) {
                uint32_t p = ((const uint32_t *)row)[x];
                rgb[0] = p >> 16; rgb[1] = p >> 8; rgb[2] = p;
            } else if (pixfmt == 2) {
                uint16_t p = ((const uint16_t *)row)[x];
                rgb[0] = ((p >> 11) & 31) << 3; rgb[1] = ((p >> 5) & 63) << 2; rgb[2] = (p & 31) << 3;
            } else {
                uint16_t p = ((const uint16_t *)row)[x];
                rgb[0] = ((p >> 10) & 31) << 3; rgb[1] = ((p >> 5) & 31) << 3; rgb[2] = (p & 31) << 3;
            }
            fwrite(rgb, 3, 1, f);
        }
    }
    fclose(f);
}

static uint32_t parse_keys(char *s)
{
    static const char *names[] = {"B", "Y", "SELECT", "START", "UP", "DOWN", "LEFT", "RIGHT", "A", "X", "L", "R"};
    uint32_t m = 0;
    for (char *t = strtok(s, "+"); t; t = strtok(NULL, "+"))
        for (int i = 0; i < 12; i++) if (!strcmp(t, names[i])) m |= 1u << i;
    return m;
}

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage\n"); return 1; }
    void *h = dlopen(argv[1], RTLD_NOW);
    if (!h) { fprintf(stderr, "%s\n", dlerror()); return 1; }
#define SYM(n) n = dlsym(h, #n)
    void (*retro_set_environment)(void *); void (*retro_set_video_refresh)(void *);
    void (*retro_set_audio_sample)(void *); void (*retro_set_audio_sample_batch)(void *);
    void (*retro_set_input_poll)(void *); void (*retro_set_input_state)(void *);
    void (*retro_init)(void); bool (*retro_load_game)(const struct retro_game_info *);
    void (*retro_run)(void); void (*retro_get_system_info)(struct retro_system_info *);
    SYM(retro_set_environment); SYM(retro_set_video_refresh); SYM(retro_set_audio_sample);
    SYM(retro_set_audio_sample_batch); SYM(retro_set_input_poll); SYM(retro_set_input_state);
    SYM(retro_init); SYM(retro_load_game); SYM(retro_run); SYM(retro_get_system_info);
    retro_set_environment(env);
    retro_init();
    retro_set_video_refresh(video);
    retro_set_audio_sample(audio1);
    retro_set_audio_sample_batch(audiob);
    retro_set_input_poll(poll);
    retro_set_input_state(input);
    struct retro_system_info si;
    retro_get_system_info(&si);
    struct retro_game_info gi = {argv[2], NULL, 0, NULL};
    if (!si.need_fullpath) {
        FILE *f = fopen(argv[2], "rb");
        fseek(f, 0, SEEK_END); gi.size = ftell(f); fseek(f, 0, SEEK_SET);
        void *buf = malloc(gi.size); fread(buf, 1, gi.size, f); fclose(f); gi.data = buf;
    }
    if (!retro_load_game(&gi)) { fprintf(stderr, "load failed\n"); return 1; }
    FILE *sc = fopen(argv[3], "r");
    char line[256];
    long frame = 0;
    while (fgets(line, sizeof line, sc)) {
        char cmd[32], a[200]; int n = 0;
        a[0] = 0;
        if (sscanf(line, "%31s %199s %d", cmd, a, &n) < 1) continue;
        if (!strcmp(cmd, "run")) {
            n = atoi(a);
            for (int i = 0; i < n; i++, frame++) retro_run();
        } else if (!strcmp(cmd, "press")) {
            held = parse_keys(a);
            for (int i = 0; i < n; i++, frame++) retro_run();
            held = 0;
        } else if (!strcmp(cmd, "hold")) {
            held = parse_keys(a);
        } else if (!strcmp(cmd, "touch")) {   // touch X,Y N (bottom screen)
            sscanf(a, "%d,%d", &touch_x, &touch_y);
            touching = 1;
            for (int i = 0; i < n; i++, frame++) retro_run();
            touching = 0;
        } else if (!strcmp(cmd, "release")) {
            held = 0;
        } else if (!strcmp(cmd, "shot")) {
            save_ppm(a);
            fprintf(stderr, "[frame %ld] shot %s\n", frame, a);
        } else if (!strcmp(cmd, "audio")) {
            audiof = fopen(a, "wb");
        }
    }
    if (audiof) fclose(audiof);
    return 0;
}
