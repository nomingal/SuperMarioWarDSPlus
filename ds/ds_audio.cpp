// SDL_mixer emulation on maxmod for the DS port.
//  * sound effects: converted to IMA-ADPCM ("DSA1") and played directly by the
//    DS sound hardware on channels 8..15, locked away from maxmod (calico's
//    sound driver, the same path maxmod's own music stream uses).
//  * music: IMA-ADPCM blocks ("DSM1") read from NitroFS into a RAM ring buffer by
//    the main loop, decoded to PCM16 in the maxmod stream thread.
#include <nds.h>
#include <maxmod9.h>
#include <malloc.h>
#include "SDL.h"
#include "SDL_mixer.h"
#include "ds_port.h"

// ---------------------------------------------------------------------------
// IMA ADPCM tables
// ---------------------------------------------------------------------------
static const int16_t ima_step[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
    253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
    12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
static const int8_t ima_index[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};

// ---------------------------------------------------------------------------
// sound effects
// ---------------------------------------------------------------------------
struct Mix_Chunk {
    void *data;        // 32-bit aligned, written back from the data cache
    Uint32 words;      // length in 32-bit words
    Uint32 format;     // SoundFmt: 0 = pcm8, 1 = pcm16, 2 = ima adpcm
    Uint32 timer;      // sound timer for the sample rate
    Uint32 duration_ms;
};

struct DSAHeader {
    char magic[4];
    Uint8 format;   // 0 = pcm8, 1 = pcm16, 2 = adpcm
    Uint8 pad;
    Uint16 rate;
    Uint32 bytes;   // length of data in bytes (multiple of 4)
    Uint32 samples;
};

// SDL channel i plays on hardware channel SFX_HW_FIRST + i (the music stream
// uses hardware channel 0)
#define NUM_CH 8
#define SFX_HW_FIRST 8
#define SFX_HW_MASK (0xffu << SFX_HW_FIRST)
struct Slot {
    Mix_Chunk *chunk;
    Uint32 start;    // tick at which the sound started
    Uint32 end;      // tick at which the sound ends (0xffffffff = endless loop)
    bool active;
    bool paused;
};
static Slot s_slots[NUM_CH];
static void (*s_channel_cb)(int) = NULL;
static int s_sfx_volume = 128;
static bool s_audio_ok = false;

static mm_ds_system s_mmsys;

// ---------------------------------------------------------------------------
// music stream
// ---------------------------------------------------------------------------
#define RING_SIZE (32 * 1024)
#define BLOCK_BYTES 1024
#define BLOCK_SAMPLES ((BLOCK_BYTES - 4) * 2)
struct Mix_Music {
    char path[256];
    Uint32 rate;
    Uint32 blocks;
};

static Uint8 *s_ring = NULL;
static volatile Uint32 s_rhead = 0, s_rtail = 0; // byte counters (consumer/producer)
static FILE *s_mfile = NULL;
static Mix_Music *s_cur = NULL;
static Uint32 s_blocks_read = 0;
static volatile bool s_feed_eof = false;
static volatile bool s_music_playing = false;
static volatile bool s_music_paused = false;
static volatile bool s_music_done = false;
static bool s_loop = false;
static int s_loops_left = 0;
static volatile int s_music_volume = 128;
static void (*s_music_cb)(void) = NULL;
static bool s_stream_open = false;
static Uint32 s_stream_rate = 0;

// decoder state (stream thread)
static int d_pred = 0, d_index = 0, d_left = 0; // samples left in the current block
static Uint32 d_bytepos = 0;                     // bytes consumed in current block
static Uint8 d_byte = 0;
static bool d_high = false;

static inline Uint32 ring_used(void) { return s_rtail - s_rhead; }

static mm_word stream_cb(mm_word length, mm_addr dest, mm_stream_formats)
{
    s16 *out = (s16 *)dest;
    int vol = s_music_volume;
    for (mm_word i = 0; i < length; i++) {
        if (!s_music_playing || s_music_paused) { out[i] = 0; continue; }
        if (d_left == 0) {
            // need a new block
            if (ring_used() < BLOCK_BYTES) {
                if (s_feed_eof && ring_used() == 0) s_music_done = true;
                out[i] = 0;
                continue;
            }
            Uint32 h = s_rhead;
            Uint8 b0 = s_ring[h % RING_SIZE], b1 = s_ring[(h + 1) % RING_SIZE];
            Uint8 b2 = s_ring[(h + 2) % RING_SIZE];
            d_pred = (s16)(b0 | (b1 << 8));
            d_index = b2 > 88 ? 88 : b2;
            d_bytepos = 4;
            d_left = BLOCK_SAMPLES;
            d_high = false;
        }
        unsigned nib;
        if (!d_high) {
            d_byte = s_ring[(s_rhead + d_bytepos) % RING_SIZE];
            nib = d_byte & 15;
            d_high = true;
        } else {
            nib = d_byte >> 4;
            d_high = false;
            d_bytepos++;
        }
        int step = ima_step[d_index];
        int diff = step >> 3;
        if (nib & 1) diff += step >> 2;
        if (nib & 2) diff += step >> 1;
        if (nib & 4) diff += step;
        if (nib & 8) d_pred -= diff; else d_pred += diff;
        if (d_pred > 32767) d_pred = 32767; else if (d_pred < -32768) d_pred = -32768;
        d_index += ima_index[nib];
        if (d_index < 0) d_index = 0; else if (d_index > 88) d_index = 88;
        out[i] = (s16)((d_pred * vol) >> 7);
        if (--d_left == 0) {
            __sync_synchronize();
            s_rhead += BLOCK_BYTES;
        }
    }
    return length;
}

// reads up to max blocks into the ring, returns how many were read
static int feed_music(int max = 1 << 30)
{
    int nread = 0;
    if (!s_mfile || !s_music_playing) return 0;
    while (nread < max && !s_feed_eof && RING_SIZE - ring_used() >= BLOCK_BYTES) {
        if (s_blocks_read >= s_cur->blocks) {
            if (s_loop || s_loops_left > 0) {
                if (!s_loop) s_loops_left--;
                fseek(s_mfile, 16, SEEK_SET);
                s_blocks_read = 0;
            } else {
                s_feed_eof = true;
                break;
            }
        }
        Uint32 t = s_rtail % RING_SIZE;
        // blocks never straddle the ring end (RING_SIZE is a multiple of BLOCK_BYTES)
        if (fread(s_ring + t, 1, BLOCK_BYTES, s_mfile) != BLOCK_BYTES) {
            s_feed_eof = true;
            break;
        }
        s_blocks_read++;
        __sync_synchronize();
        s_rtail += BLOCK_BYTES;
        nread++;
    }
    return nread;
}

static void open_stream(Uint32 rate)
{
    if (s_stream_open && s_stream_rate == rate) return;
    if (s_stream_open) mmStreamClose();
    mm_stream st;
    memset(&st, 0, sizeof(st));
    st.sampling_rate = rate;
    st.buffer_length = 2048;
    st.callback = stream_cb;
    st.format = MM_STREAM_16BIT_MONO;
    st.timer = MM_TIMER0;
    // maxmod services the stream from its own thread. Its default priority
    // (29) is below the main thread's (28): the music stopped whenever the
    // game was busy loading. 16 preempts the main thread.
    st.minus_thread_prio = -16;
    DS_SetStage("mmStreamOpen");
    mmStreamOpen(&st);
    DS_SetStage("mmStreamOpen done");
    s_stream_open = true;
    s_stream_rate = rate;
}

// ---------------------------------------------------------------------------
// API
// ---------------------------------------------------------------------------
static SDL_version s_ver = {1, 2, 12};
extern "C" const SDL_version *Mix_Linked_Version(void) { return &s_ver; }
extern "C" const char *Mix_GetError(void) { return SDL_GetError(); }

extern "C" int Mix_OpenAudio(int, Uint16, int, int)
{
    if (s_audio_ok) return 0;
    memset(&s_mmsys, 0, sizeof(s_mmsys));
    s_mmsys.mod_count = 0;
    s_mmsys.samp_count = 0;
    s_mmsys.mem_bank = 0;
    DS_SetStage("mmInit");
    mmInit(&s_mmsys);
    DS_SetStage("mmInit done");
    mmLockChannels(SFX_HW_MASK); // sound effects (see Mix_PlayChannel)
    s_ring = (Uint8 *)memalign(32, RING_SIZE);
    memset(s_slots, 0, sizeof(s_slots));
    s_audio_ok = s_ring != NULL;
    return s_audio_ok ? 0 : -1;
}

extern "C" void Mix_CloseAudio(void) {}
extern "C" int Mix_AllocateChannels(int n) { return n; }
extern "C" int Mix_QuerySpec(int *f, Uint16 *fmt, int *ch)
{
    if (f) *f = 32768;
    if (fmt) *fmt = AUDIO_S16;
    if (ch) *ch = 1;
    return 1;
}

extern "C" Mix_Chunk *Mix_LoadWAV(const char *file)
{
    DS_SetStage(file);
    FILE *f = fopen(file, "rb");
    if (!f) { SDL_SetError("can't open %s", file); return NULL; }
    DSAHeader hd;
    if (fread(&hd, sizeof(hd), 1, f) != 1 || memcmp(hd.magic, "DSA1", 4)) {
        fclose(f);
        SDL_SetError("%s: not a DSA sound", file);
        return NULL;
    }
    Mix_Chunk *c = (Mix_Chunk *)calloc(1, sizeof(Mix_Chunk));
    void *data = memalign(4, hd.bytes);
    if (!c || !data) {
        free(c); free(data); fclose(f);
        DS_ReportOOM(hd.bytes);
        return NULL;
    }
    if (fread(data, 1, hd.bytes, f) != hd.bytes) {
        free(c); free(data); fclose(f);
        return NULL;
    }
    fclose(f);
    DC_FlushRange(data, hd.bytes);
    c->data = data;
    c->words = hd.bytes / 4;
    c->format = hd.format;
    c->timer = soundTimerFromHz(hd.rate ? hd.rate : 11025);
    c->duration_ms = hd.rate ? (Uint32)((Uint64)hd.samples * 1000 / hd.rate) : 0;
    return c;
}

static inline unsigned hw_volume(void)
{
    // 7 bit volume, divider 1 (the music stream plays at 0x7f0)
    return (unsigned)(s_sfx_volume * 127 / 128) << 4;
}

static void stop_slot(int ch)
{
    soundStop(1u << (SFX_HW_FIRST + ch));
}

extern "C" void Mix_FreeChunk(Mix_Chunk *c)
{
    if (!c) return;
    for (int i = 0; i < NUM_CH; i++) {
        if (s_slots[i].active && s_slots[i].chunk == c) {
            stop_slot(i);
            s_slots[i].active = false;
        }
    }
    free(c->data);
    free(c);
}

extern "C" int Mix_PlayChannel(int channel, Mix_Chunk *c, int loops)
{
    if (!s_audio_ok || !c || c->words < 2) return -1;
    int ch = channel;
    if (ch >= NUM_CH) return -1;
    if (ch < 0) {
        for (int i = 0; i < NUM_CH; i++) if (!s_slots[i].active) { ch = i; break; }
        if (ch < 0) {
            // all busy: take over the one-shot sound that started first
            for (int i = 0; i < NUM_CH; i++) {
                if (s_slots[i].end == 0xffffffffu || s_slots[i].paused) continue;
                if (ch < 0 || (Sint32)(s_slots[i].start - s_slots[ch].start) < 0) ch = i;
            }
            if (ch < 0) { SDL_SetError("no free channel"); return -1; }
            Slot &old = s_slots[ch];
            old.active = false;
            if (s_channel_cb) s_channel_cb(ch);
        }
    }
    if (s_slots[ch].active) {
        s_slots[ch].active = false;
        if (s_channel_cb) s_channel_cb(ch);
    }
    stop_slot(ch);
    // ADPCM: word 0 is the header (initial sample and index); looping
    // restarts after it, the hardware restores the state saved there
    SoundMode mode = loops != 0 ? SoundMode_Repeat : SoundMode_OneShot;
    unsigned pnt = c->format == 2 ? 1 : 0;
    soundPreparePcm((SFX_HW_FIRST + ch) | SOUND_START, hw_volume(), 64, c->timer,
                    mode, (SoundFmt)c->format, c->data, pnt, c->words - pnt);
    Slot &s = s_slots[ch];
    s.chunk = c;
    s.active = true;
    s.paused = false;
    Uint32 now = SDL_GetTicks();
    s.start = now;
    if (loops < 0) s.end = 0xffffffffu;
    else s.end = now + c->duration_ms * (loops + 1) + 20;
    return ch;
}

static void finish_slot(int ch, bool cancel)
{
    Slot &s = s_slots[ch];
    if (!s.active) return;
    if (cancel) stop_slot(ch);
    s.active = false;
    if (s_channel_cb) s_channel_cb(ch);
}

extern "C" int Mix_HaltChannel(int channel)
{
    if (channel < 0) {
        for (int i = 0; i < NUM_CH; i++) finish_slot(i, true);
    } else if (channel < NUM_CH) {
        finish_slot(channel, true);
    }
    return 0;
}

extern "C" void Mix_Pause(int channel)
{
    if (channel < 0 || channel >= NUM_CH || !s_slots[channel].active) return;
    soundChSetVolume(SFX_HW_FIRST + channel, 0);
    s_slots[channel].paused = true;
}

extern "C" void Mix_Resume(int channel)
{
    if (channel < 0 || channel >= NUM_CH || !s_slots[channel].active) return;
    soundChSetVolume(SFX_HW_FIRST + channel, hw_volume());
    s_slots[channel].paused = false;
}

extern "C" int Mix_Playing(int channel)
{
    if (channel < 0) {
        int n = 0;
        for (int i = 0; i < NUM_CH; i++) n += s_slots[i].active;
        return n;
    }
    return channel < NUM_CH && s_slots[channel].active;
}

extern "C" int Mix_Volume(int, int volume)
{
    if (volume >= 0) {
        s_sfx_volume = volume > 128 ? 128 : volume;
    }
    return s_sfx_volume;
}

extern "C" void Mix_ChannelFinished(void (*cb)(int)) { s_channel_cb = cb; }

// ---- music ----
struct DSMHeader {
    char magic[4];
    Uint32 rate;
    Uint32 blocks;
    Uint32 samples;
};

extern "C" Mix_Music *Mix_LoadMUS(const char *file)
{
    FILE *f = fopen(file, "rb");
    if (!f) { SDL_SetError("can't open %s", file); return NULL; }
    DSMHeader hd;
    bool ok = fread(&hd, sizeof(hd), 1, f) == 1 && !memcmp(hd.magic, "DSM1", 4);
    fclose(f);
    if (!ok) { SDL_SetError("%s: not a DSM stream", file); return NULL; }
    Mix_Music *m = (Mix_Music *)calloc(1, sizeof(Mix_Music));
    if (!m) return NULL;
    strncpy(m->path, file, sizeof(m->path) - 1);
    m->rate = hd.rate;
    m->blocks = hd.blocks;
    return m;
}

static void stop_music(void)
{
    s_music_playing = false;
    __sync_synchronize();
    if (s_mfile) { fclose(s_mfile); s_mfile = NULL; }
    s_cur = NULL;
}

extern "C" void Mix_FreeMusic(Mix_Music *m)
{
    if (!m) return;
    if (s_cur == m) stop_music();
    free(m);
}

extern "C" int Mix_PlayMusic(Mix_Music *m, int loops)
{
    DS_SetStage("Mix_PlayMusic");
    if (!s_audio_ok || !m) return -1;
    stop_music();
    s_mfile = fopen(m->path, "rb");
    if (!s_mfile) return -1;
    setvbuf(s_mfile, NULL, _IONBF, 0);
    fseek(s_mfile, 16, SEEK_SET);
    s_cur = m;
    s_blocks_read = 0;
    s_rhead = s_rtail = 0;
    d_left = 0;
    s_feed_eof = false;
    s_music_done = false;
    s_music_paused = false;
    s_loop = loops < 0;
    s_loops_left = loops > 0 ? loops : 0;
    open_stream(m->rate);
    s_music_playing = true;
    feed_music();
    return 0;
}

extern "C" int Mix_HaltMusic(void) { stop_music(); return 0; }
extern "C" void Mix_PauseMusic(void) { s_music_paused = true; }
extern "C" void Mix_ResumeMusic(void) { s_music_paused = false; }
extern "C" int Mix_PlayingMusic(void) { return s_music_playing ? 1 : 0; }
extern "C" int Mix_VolumeMusic(int v)
{
    if (v >= 0) s_music_volume = v > 128 ? 128 : v;
    return s_music_volume;
}
extern "C" void Mix_HookMusicFinished(void (*cb)(void)) { s_music_cb = cb; }

// called by the file loaders between reads: keeps the music ring filled
// while the game is busy loading (the stream thread keeps decoding it)
extern "C" void DS_AudioPump(void)
{
    if (s_audio_ok) feed_music();
}

// End of a frame, before waiting for the vblank: the music file is read
// while at least ~50 scanlines (3 ms) are left, so the SD card accesses of
// flashcarts (slow, the CPU waits for the card) don't delay a frame.
extern "C" void DS_AudioIdleFeed(void)
{
    if (!s_audio_ok) return;
    while (REG_VCOUNT < 140 && feed_music(1)) {}
}

// below ~1.1 s of music left (no idle time for a while): read anyway, a
// little per frame
#define MUSIC_LOW_WATER (12 * 1024)

extern "C" void DS_AudioUpdate(void)
{
    if (!s_audio_ok) return;
    if (ring_used() < MUSIC_LOW_WATER) feed_music(2);
    if (s_music_playing && s_music_done) {
        stop_music();
        if (s_music_cb) s_music_cb();
    }
    Uint32 now = SDL_GetTicks();
    for (int i = 0; i < NUM_CH; i++) {
        Slot &s = s_slots[i];
        // looping sounds use the hardware loop and are stopped when they expire
        if (s.active && s.end != 0xffffffffu && (Sint32)(now - s.end) >= 0)
            finish_slot(i, true);
    }
}
