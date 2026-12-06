// Streamed audio on the PSP: the CRI ADXT player functions the game calls
// (MusicControl.cpp, SoundControlState.cpp, SoundPlayback.cpp), played with
// the PSP's MP3 decoder (sceMp3) and output channels (sceAudio).
//
// CRI's player, its ADX decoder and its GameCube output path are left out of
// the PSP build (psp/cmake/excluded_sources.cmake). CRI's file system (ADXF,
// CvFs) stays: the game reads other AFS archives through it, and the music's
// AFS entries are located through it here. adxt_init sets that file system up
// as CRI's own does, file server included; without it no ADXF read finishes.
//
// The streams are the MP3s psp/tools/psp_resources/formats/audio.py writes in
// place of the ADX files: 44.1 kHz stereo MPEG-1 Layer III after an ID3 tag
// that gives the exact sample count, the decoder delay to skip, and the loop
// points with where to restart decoding for them.
//
// Each player has a thread that plays its queue of sources: one file
// (ADXT_StartFname) or AFS entries joined without gaps (ADXT_EntryAfs and
// adxt_start_seamless, the music sequencer's blocks). The game's thread only
// changes the player's state; the player's thread does the reading, decoding
// and output. The PSP has two sceMp3 handles: they are reserved once and
// lent to a player while it plays a source (see Decoder).

#include <pspsdk.h>
#include "psp_profile.h"
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pspaudio.h>
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <pspmp3.h>
#include <psputility.h>

#include "pso/audio/AdxError.h"
#include "pso/audio/AdxFsServer.h"
#include "pso/audio/AdxLock.h"
#include "pso/audio/AdxManager.h"
#include "pso/audio/AdxStream.h"
#include "pso/audio/AixPlayer.h"
#include "pso/audio/SjMemoryBuffer.h"
#include "pso/audio/SjRingBuffer.h"
#include "pso/system/RefCountedWorkBuffer.h"
#include "pso/audio/AdxTalk.h"
#include "pso/audio/AdxUiBridge.h"
#include "pso/audio/Adxf.h"
#include "pso/audio/AdxtEntryAfs.h"
#include "pso/audio/AdxtInit.h"
#include "pso/audio/AdxtInternal.h"
#include "pso/audio/CriSvm.h"

extern "C" void psp_dvd_path(const char *name, char *out, size_t size); // dolphin/dvd.c

namespace {

// CRI's player states, which the game polls.
enum {
    STAT_STOP = 0,
    STAT_DECINFO = 1,
    STAT_PREP = 2,
    STAT_PLAYING = 3,
    STAT_DECEND = 4,
    STAT_PLAYEND = 5,
    STAT_ERROR = 6,
};

const int MAX_PLAYERS = 4;
const int MAX_QUEUE = 8;
const int OUT_SAMPLES = 1024;       // stereo samples per sceAudio output
const int MP3_BUF_SIZE = 16 * 1024; // sceMp3 wants >= 8192
const int PCM_BUF_SIZE = 16 * 1152; // >= 9216
const int THREAD_PRIORITY = 0x12;   // above the game's threads (GameCube priority 0)
const int IDLE_DELAY_US = 5000;
const int AFS_SECTOR = 2048;

struct Source {
    char path[160];
    u32 offset; // where the stream (its ID3 tag) starts in the file
};

// The stream description in the ID3 tag (see formats/audio.py).
struct StreamInfo {
    u32 data_start; // file offset of the first MPEG frame
    s32 samples, skip, bytes;
    s32 loop_start, loop_end, loop_offset, loop_discard; // loop_end 0: no loop
};

struct Player {
    bool used;
    SceUID thread;
    s32 audio_channel;
    s16 out[OUT_SAMPLES * 2] __attribute__((aligned(64)));

    // Set by the game's thread, read by the player's.
    volatile s32 stat;
    volatile bool paused;
    volatile bool running;     // the queue is to be played
    volatile u32 generation;   // bumped by stop: the player's thread drops what it plays
    volatile s32 volume;       // CRI's 0.1 dB steps: 0 is full, -999 silence
    volatile s32 auto_repeat;
    volatile s32 current_samples;

    Source queue[MAX_QUEUE];
    volatile int queue_head, queue_tail; // head is the source playing or next to play
    volatile bool quit;
};

Player players[MAX_PLAYERS] __attribute__((aligned(64)));
bool initialized;
volatile bool mono_output;
AdxMessageCallback error_callback;
s32 error_context;

void report(const char *fmt, const char *arg) {
    char message[256];
    snprintf(message, sizeof(message), fmt, arg);
    printf("mp3_stream: %s\n", message);
    if (error_callback != NULL) {
        error_callback(error_context, message);
    }
}

void report_code(const char *fmt, const char *arg, int code) {
    char message[256];
    snprintf(message, sizeof(message), fmt, arg, (unsigned)code);
    printf("mp3_stream: %s\n", message);
}

// Interrupts off only around a few loads and stores between the game's thread
// and the player's; nothing blocks inside.
struct Lock {
    unsigned int flags;
    Lock() : flags(sceKernelCpuSuspendIntr()) {}
    ~Lock() { sceKernelCpuResumeIntr(flags); }
};

int queue_count(Player *p) { return (p->queue_tail - p->queue_head + MAX_QUEUE) % MAX_QUEUE; }

bool enqueue(Player *p, const char *name, u32 offset) {
    char path[sizeof(p->queue[0].path)];
    psp_dvd_path(name, path, sizeof(path)); /* reads directories: not with interrupts off */
    Lock lock;
    int next = (p->queue_tail + 1) % MAX_QUEUE;
    if (next == p->queue_head) {
        return false;
    }
    memcpy(p->queue[p->queue_tail].path, path, sizeof(path));
    p->queue[p->queue_tail].offset = offset;
    p->queue_tail = next;
    return true;
}

void clear_queue(Player *p) {
    Lock lock;
    p->queue_head = p->queue_tail;
}

// ---------------------------------------------------------------------------
// Reading a stream
// ---------------------------------------------------------------------------

bool read_stream_info(SceUID fd, u32 offset, StreamInfo *info) {
    u8 header[10];
    u8 tag[512];
    u32 size, pos;

    memset(info, 0, sizeof(*info));
    if (sceIoLseek32(fd, (int)offset, PSP_SEEK_SET) != (int)offset || sceIoRead(fd, header, 10) != 10 ||
        memcmp(header, "ID3", 3) != 0) {
        return false;
    }
    size = (u32)header[6] << 21 | (u32)header[7] << 14 | (u32)header[8] << 7 | header[9];
    if (size > sizeof(tag) || sceIoRead(fd, tag, size) != (int)size) {
        return false;
    }
    info->data_start = offset + 10 + size;
    // TXXX frames: id, 4-byte size, 2 flag bytes, encoding, "NAME\0value".
    for (pos = 0; pos + 10 <= size;) {
        u32 len = (u32)tag[pos + 4] << 24 | (u32)tag[pos + 5] << 16 | (u32)tag[pos + 6] << 8 | tag[pos + 7];
        if (memcmp(tag + pos, "TXXX", 4) != 0 || pos + 10 + len > size || len < 2) {
            break;
        }
        char text[64];
        u32 n = len - 1 < sizeof(text) - 1 ? len - 1 : sizeof(text) - 1;
        memcpy(text, tag + pos + 11, n);
        text[n] = '\0';
        const char *value = text + strlen(text) + 1;
        if (value < text + n) {
            s32 v = atoi(value);
            if (strcmp(text, "SAMPLES") == 0) info->samples = v;
            else if (strcmp(text, "SKIP") == 0) info->skip = v;
            else if (strcmp(text, "BYTES") == 0) info->bytes = v;
            else if (strcmp(text, "LOOPSTART") == 0) info->loop_start = v;
            else if (strcmp(text, "LOOPEND") == 0) info->loop_end = v;
            else if (strcmp(text, "LOOPOFFSET") == 0) info->loop_offset = v;
            else if (strcmp(text, "LOOPDISCARD") == 0) info->loop_discard = v;
        }
        pos += 10 + len;
    }
    return info->samples > 0 && info->bytes > 0;
}

// The two sceMp3 decoders, reserved once and lent to the players. Handles
// are never released: PPSSPP numbers a new handle by how many are reserved,
// so after an out-of-order release (handle 0 while handle 1 plays) the next
// reservation got handle 1 again and two streams fed one decoder (garbage
// frames, then a crash in its MP3 decoder). Each decoder is reserved over a
// stream from 0 to the end of time; positions in it are offsets into the
// region the borrowing player points it at (`base`, `length`), and a new
// region starts with sceMp3ResetPlayPosition (all streams are 44.1 kHz
// stereo, which sceMp3Init read from the first).
const int DECODERS = 2;

struct Decoder {
    SceInt32 handle; // -1 until reserved
    bool initialized;
    Player *volatile owner;
    u8 *mp3_buf;
    u8 *pcm_buf;
    SceUID fd;
    u32 base, length; // the borrowed region: file offset of position 0, bytes
    int file_size;    // the file's size, to notice a descriptor another file took
    const char *path;
};

Decoder decoders[DECODERS];

int player_index(const Player *p) { return (int)(p - players); }

// A free decoder for the player, reserved if it is not yet, or NULL.
Decoder *acquire_decoder(Player *p) {
    for (int i = 0; i < DECODERS; i++) {
        Decoder *d = &decoders[i];
        {
            Lock lock;
            if (d->owner != NULL) {
                continue;
            }
            d->owner = p;
        }
        if (d->handle < 0) {
            SceMp3InitArg arg;
            memset(&arg, 0, sizeof(arg));
            arg.mp3StreamStart = 0;
            arg.mp3StreamEnd = 0x7FFFFFFF;
            arg.mp3Buf = d->mp3_buf;
            arg.mp3BufSize = MP3_BUF_SIZE;
            arg.pcmBuf = d->pcm_buf;
            arg.pcmBufSize = PCM_BUF_SIZE;
            d->handle = d->mp3_buf != NULL && d->pcm_buf != NULL ? sceMp3ReserveMp3Handle(&arg) : -1;
            if (d->handle < 0) {
                printf("mp3_stream: no sceMp3 handle for decoder %d (%08x)\n", i, (unsigned)d->handle);
                d->handle = -1;
                d->owner = NULL;
                continue;
            }
            for (int j = 0; j < DECODERS; j++) {
                if (j != i && decoders[j].handle == d->handle) {
                    printf("mp3_stream: decoders %d and %d got the same handle %d\n", j, i, (int)d->handle);
                }
            }
        }
        return d;
    }
    return NULL;
}

void release_decoder(Decoder *d) {
    if (d != NULL) {
        d->fd = -1;
        d->owner = NULL;
    }
}

// Returns false when the descriptor no longer reads the stream's file (its
// size changed: something closed it and another file got its number).
bool feed(Decoder *d) {
    SceInt32 h = d->handle;
    if (sceMp3CheckStreamDataNeeded(h) > 0) {
        SceUChar8 *dst;
        SceInt32 towrite, srcpos;
        if (sceMp3GetInfoToAddStreamData(h, &dst, &towrite, &srcpos) >= 0) {
            int size = sceIoLseek32(d->fd, 0, PSP_SEEK_END);
            if (size != d->file_size) {
                static int reported;
                if (reported < 8) {
                    printf("mp3_stream: descriptor %d of %s is %d bytes, not %d: another file took it\n",
                           (int)d->fd, d->path, size, d->file_size);
                    reported++;
                }
                return false;
            }
            int n = 0;
            if ((u32)srcpos < d->length) {
                u32 want = d->length - (u32)srcpos < (u32)towrite ? d->length - (u32)srcpos : (u32)towrite;
                sceIoLseek32(d->fd, (int)(d->base + (u32)srcpos), PSP_SEEK_SET);
                n = sceIoRead(d->fd, dst, (int)want);
                if (n < 0 || (n == 0 && want > 0)) {
                    static int reported;
                    if (reported < 8) {
                        printf("mp3_stream: read of %u bytes at %u failed (%08x)\n", (unsigned)want,
                               (unsigned)(d->base + (u32)srcpos), n);
                        reported++;
                    }
                }
            }
            sceMp3NotifyAddStreamData(h, n < 0 ? 0 : n);
        }
    }
    return true;
}

// Points the decoder at the `length` bytes of frames from file offset `base`
// and fills it (the first time, sceMp3Init reads the first frames).
bool start_stream(Decoder *d, SceUID fd, int file_size, const char *path, u32 base, u32 length) {
    d->fd = fd;
    d->file_size = file_size;
    d->path = path;
    d->base = base;
    d->length = length;
    if (d->initialized && sceMp3ResetPlayPosition(d->handle) < 0) {
        return false;
    }
    for (int i = 0; i < 16 && sceMp3CheckStreamDataNeeded(d->handle) > 0; i++) {
        if (!feed(d)) {
            return false;
        }
    }
    if (!d->initialized) {
        if (sceMp3Init(d->handle) < 0) {
            return false;
        }
        sceMp3SetLoopNum(d->handle, 0);
        d->initialized = true;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Output
// ---------------------------------------------------------------------------

int output_volume(Player *p) {
    s32 v = p->volume;
    if (v <= -960) {
        return 0;
    }
    double gain = pow(10.0, v / 200.0); // 0.1 dB steps
    int out = (int)(gain * PSP_AUDIO_VOLUME_MAX);
    return out > PSP_AUDIO_VOLUME_MAX ? PSP_AUDIO_VOLUME_MAX : out;
}

// Appends samples to the output buffer, sending it to the channel when full.
// Returns false when the player was stopped meanwhile.
bool put_samples(Player *p, u32 generation, const s16 *pcm, int count, int *fill) {
    while (count > 0) {
        int n = OUT_SAMPLES - *fill;
        if (n > count) {
            n = count;
        }
        memcpy(p->out + *fill * 2, pcm, n * 4);
        if (mono_output) {
            for (int i = *fill; i < *fill + n; i++) {
                s16 m = (s16)((p->out[i * 2] + p->out[i * 2 + 1]) / 2);
                p->out[i * 2] = p->out[i * 2 + 1] = m;
            }
        }
        *fill += n;
        pcm += n * 2;
        count -= n;
        if (*fill == OUT_SAMPLES) {
            while (p->paused && p->generation == generation && !p->quit) {
                sceKernelDelayThread(IDLE_DELAY_US);
            }
            if (p->generation != generation || p->quit) {
                return false;
            }
            int vol = output_volume(p);
            sceAudioOutputPannedBlocking(p->audio_channel, vol, vol, p->out);
            p->stat = STAT_PLAYING;
            *fill = 0;
        }
    }
    return true;
}

// Plays one source to its end (or forever, when it loops). Returns false when
// the player was stopped or the source could not be played.
bool play_source(Player *p, const Source *src, u32 generation, int *fill) {
    SceUID fd = sceIoOpen(src->path, PSP_O_RDONLY, 0);
    if (fd < 0) {
        report("cannot open %s", src->path);
        return false;
    }
    int file_size = sceIoLseek32(fd, 0, PSP_SEEK_END);
    StreamInfo info;
    if (!read_stream_info(fd, src->offset, &info)) {
        report("%s is not a converted stream", src->path);
        sceIoClose(fd);
        return false;
    }
    p->current_samples = info.samples;
    bool loops = info.loop_end > info.loop_start && p->auto_repeat != 0;

    // A decoder can be briefly unavailable (there are two, and a crossfade
    // holds both): try again for a while before giving up.
    Decoder *d = NULL;
    for (int attempt = 0; attempt < 20 && d == NULL && p->generation == generation && !p->quit; attempt++) {
        d = acquire_decoder(p);
        if (d == NULL) {
            sceKernelDelayThread(50000);
        }
    }
    bool ok = d != NULL && start_stream(d, fd, file_size, src->path, info.data_start, (u32)info.bytes);
    if (!ok) {
        if (p->generation == generation && !p->quit) {
            report("no MP3 decoder for %s", src->path);
        }
        release_decoder(d);
        sceIoClose(fd);
        return false;
    }

    // `position` counts decoder output samples; audio is [skip, skip + samples).
    s32 position = 0;
    s32 begin = info.skip;
    s32 end = info.skip + (loops ? info.loop_end : info.samples);
    int restarts = 0; // loop restarts since the last decoded frame
    while (ok) {
        SceShort16 *pcm;
#ifdef PSO_PSP_PROFILE
        unsigned int decode_start = psp_prof_now();
        unsigned int decode_cpu = psp_prof_thread_cpu();
#endif
        // A descriptor another file took is handled as a decoder failure:
        // the file is opened again.
        int bytes = feed(d) ? sceMp3Decode(d->handle, &pcm) : (int)0x80000000;
#ifdef PSO_PSP_PROFILE
        psp_prof_add("music thread: MP3 read and decode", psp_prof_now() - decode_start);
        psp_prof_add("music thread: CPU time (read and decode)", psp_prof_thread_cpu() - decode_cpu);
#endif
        if (bytes <= 0) {
            if (!loops) {
                if (bytes < 0) {
                    report_code("decoding %s failed (%08x)", src->path, bytes);
                }
                break; // the end of the frames
            }
            // A looping stream never ends: an error (a slow read leaves the
            // decoder without data) or frames that run out before the loop
            // end go back to the loop start, as the end of the loop would.
            report_code("%s stopped decoding (%08x); back to the loop start", src->path, bytes);
            if (++restarts > 5) {
                ok = false; // nothing decodes at all
                break;
            }
            // The file may be what failed (a USB read on host0): open it again.
            sceIoClose(fd);
            sceKernelDelayThread(100000 * restarts);
            fd = sceIoOpen(src->path, PSP_O_RDONLY, 0);
            if (fd < 0) {
                report_code("cannot open %s again (%08x)", src->path, fd);
                ok = false;
                break;
            }
            file_size = sceIoLseek32(fd, 0, PSP_SEEK_END);
            position = end;
        } else {
            int count = bytes / 4;
            restarts = 0;
            int from = begin > position ? begin - position : 0;
            int to = end - position < count ? end - position : count;
            if (to > from && !put_samples(p, generation, pcm + from * 2, to - from, fill)) {
                ok = false;
                break;
            }
            position += count;
        }
        if (position >= end) {
            if (!loops) {
                break;
            }
            // Back to the loop start: decoding restarts a few frames earlier.
            if (!start_stream(d, fd, file_size, src->path, info.data_start + (u32)info.loop_offset,
                              (u32)(info.bytes - info.loop_offset))) {
                report("cannot restart %s at its loop start", src->path);
                ok = false;
                break;
            }
            position = 0;
            begin = info.loop_discard;
            end = info.loop_discard + (info.loop_end - info.loop_start);
        }
    }
    release_decoder(d);
    if (fd >= 0) {
        sceIoClose(fd);
    }
    return ok;
}

int run_player(SceSize args, void *argp) {
    pspSdkDisableFPUExceptions(); /* NaN and overflow give NaN and infinity, as on the GameCube, instead of trapping */
    Player *p = *(Player **)argp;
    (void)args;
    while (!p->quit) {
        if (!p->running || queue_count(p) == 0) {
            sceKernelDelayThread(IDLE_DELAY_US);
            continue;
        }
        u32 generation = p->generation;
        int fill = 0;
        bool failed = false;
        while (p->generation == generation && queue_count(p) > 0 && !p->quit) {
            Source src = p->queue[p->queue_head];
            if (!play_source(p, &src, generation, &fill)) {
                failed = p->generation == generation;
                break;
            }
            Lock lock;
            if (p->generation == generation && queue_count(p) > 0) {
                p->queue_head = (p->queue_head + 1) % MAX_QUEUE;
            }
        }
        if (p->generation != generation) {
            continue; // stopped: the game set the state
        }
        if (fill > 0 && !failed) {
            memset(p->out + fill * 2, 0, (OUT_SAMPLES - fill) * 4);
            fill = OUT_SAMPLES;
            int vol = output_volume(p);
            sceAudioOutputPannedBlocking(p->audio_channel, vol, vol, p->out);
        }
        Lock lock;
        if (p->generation == generation) {
            p->running = false;
            p->stat = failed ? STAT_ERROR : STAT_PLAYEND;
        }
    }
    return 0;
}

Player *as_player(AdxtPlayer *adxt) { return reinterpret_cast<Player *>(adxt); }

void begin(Player *p) {
    p->stat = STAT_DECINFO;
    p->current_samples = 0;
    p->running = true;
}

} // namespace

// ---------------------------------------------------------------------------
// The CRI functions the game calls
// ---------------------------------------------------------------------------

extern "C" {

s32 adxt_vblank_count;

// CRI's server callbacks (SVM): the file server moves ADXF reads along; the
// vsync server runs the middleware's per-frame work.
static s32 fs_server(s32) {
    ADXT_ExecFsSvr();
    return 0;
}

static s32 vsync_server(s32) {
    if (is_adxm_initialized() != 1) {
        exec_vsync_servers();
    }
    aix_exec_server();
    return 0;
}

static s32 vsync_server_handle = -1;

void adxt_init(void) {
    if (initialized) {
        return;
    }
    // CRI's file system, as ADXT_Init sets it up (AdxtInit.cpp) without the player.
    reset_init_ref_count();
    adx_lock();
    ref_counted_work_buffer_init();
    sj_ring_buffer_init();
    sj_memory_buffer_init();
    adxerr_init();
    adxstm_clear_requests();
    adxf_init();
    SVM_SetCbSvrId(2, 3, fs_server, 0);
    vsync_server_handle = SVM_SetCbSvr(4, vsync_server, 0);
    adxt_vblank_count = 0;
    adx_unlock();

    printf("mp3_stream: loading the codec modules\n");
    sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC);
    sceUtilityLoadModule(PSP_MODULE_AV_MP3);
    printf("mp3_stream: codec modules loaded\n");
    if (sceMp3InitResource() < 0) {
        printf("mp3_stream: sceMp3InitResource failed\n");
    }
    for (int i = 0; i < DECODERS; i++) {
        decoders[i].handle = -1;
        decoders[i].initialized = false;
        decoders[i].owner = NULL;
        decoders[i].fd = -1;
        decoders[i].mp3_buf = (u8 *)memalign(64, MP3_BUF_SIZE);
        decoders[i].pcm_buf = (u8 *)memalign(64, PCM_BUF_SIZE);
    }
    initialized = true;
}

void adxt_finish(void) {
    for (int i = 0; i < MAX_PLAYERS; i++) {
        adx_destroy_stream_player(reinterpret_cast<AdxtPlayer *>(&players[i]));
    }
    if (initialized) {
        for (int i = 0; i < DECODERS; i++) {
            if (decoders[i].handle >= 0) {
                sceMp3ReleaseMp3Handle(decoders[i].handle);
            }
            free(decoders[i].mp3_buf);
            free(decoders[i].pcm_buf);
            memset(&decoders[i], 0, sizeof(decoders[i]));
            decoders[i].handle = -1;
        }
        sceMp3TermResource();
        adxf_finish();
        adxstm_finish_fs();
        adx_lock();
        SVM_DelCbSvr(2, 3);
        if (vsync_server_handle >= 0) {
            SVM_DelCbSvr(4, vsync_server_handle);
        }
        adx_unlock();
        initialized = false;
    }
}

// The players run in their own threads; there is no server to drive.
void adxt_exec_server(void) {}

// CRI's output buffers on the GameCube; the players keep their own.
void gcrna_bridge_init_buffers(u8 *buffer, u32 size, s32 count) {
    (void)buffer;
    (void)size;
    (void)count;
}

void flush_input(void) { svm_exec_group4(); }

// The cue stream's mix goes through a MusyX stream on the GameCube; here its
// volume is the player's own.
s32 adx_ui_bridge_get_stream_id(AdxtPlayer *player, s32 channel) {
    (void)player;
    (void)channel;
    return -1;
}

void adxt_set_error_callback(AdxMessageCallback callback, s32 context) {
    error_callback = callback;
    error_context = context;
}

void adxt_set_output_mono(s32 mode) { mono_output = mode != 0; }

AdxtPlayer *adx_create_stream_player(s32 n, void *work, s32 size) {
    (void)n;
    (void)work;
    (void)size;
    adxt_init();
    for (int i = 0; i < MAX_PLAYERS; i++) {
        Player *p = &players[i];
        if (p->used) {
            continue;
        }
        memset(p, 0, sizeof(*p));
        p->audio_channel = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, OUT_SAMPLES, PSP_AUDIO_FORMAT_STEREO);
        if (p->audio_channel < 0) {
            printf("mp3_stream: no audio channel for a player\n");
            return NULL;
        }
        p->auto_repeat = 1;
        p->stat = STAT_STOP;
        p->thread = sceKernelCreateThread("mp3 stream", run_player, THREAD_PRIORITY, 0x4000,
                                          PSP_THREAD_ATTR_USER, NULL);
        if (p->thread < 0) {
            sceAudioChRelease(p->audio_channel);
            return NULL;
        }
        p->used = true;
        Player *arg = p;
        sceKernelStartThread(p->thread, sizeof(arg), &arg);
        return reinterpret_cast<AdxtPlayer *>(p);
    }
    return NULL;
}

void adx_destroy_stream_player(AdxtPlayer *player) {
    Player *p = as_player(player);
    if (p == NULL || !p->used) {
        return;
    }
    stop_audio_stream(player);
    p->quit = true;
    sceKernelWaitThreadEnd(p->thread, NULL);
    sceKernelDeleteThread(p->thread);
    sceAudioChRelease(p->audio_channel);
    p->used = false;
}

s32 adxt_get_stat(AdxtPlayer *player) { return as_player(player)->stat; }

s32 adxt_get_num_samples(AdxtPlayer *player) {
    Player *p = as_player(player);
    return p->stat >= STAT_PREP ? p->current_samples : 0;
}

void adxt_pause(AdxtPlayer *player, s32 paused) { as_player(player)->paused = paused != 0; }

void set_auto_repeat(AdxtPlayer *player, s8 flag) { as_player(player)->auto_repeat = flag; }

void ADXT_StartFname(AdxtPlayer *player, const char *name) {
    Player *p = as_player(player);
    printf("mp3_stream: play %s\n", name);
    stop_audio_stream(player);
    if (!enqueue(p, name, 0)) {
        p->stat = STAT_ERROR;
        return;
    }
    begin(p);
}

// Plays entry `index` of a stream container (the .acx files start_bgm_stream
// names), converted offline (formats/audio.py): u32 0, u32 count, then
// {u32 offset, u32 size} per entry, little-endian, each entry a stream.
void psp_adxt_start_container(AdxtPlayer *player, const char *name, s32 index) {
    Player *p = as_player(player);
    char path[128];
    u32 header[2], entry[2];
    stop_audio_stream(player);
    psp_dvd_path(name, path, sizeof(path));
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    bool ok = fd >= 0 && sceIoRead(fd, header, sizeof(header)) == (int)sizeof(header) && index >= 0 &&
              (u32)index < header[1] && sceIoLseek32(fd, 8 + 8 * index, PSP_SEEK_SET) == 8 + 8 * index &&
              sceIoRead(fd, entry, sizeof(entry)) == (int)sizeof(entry);
    if (fd >= 0) {
        sceIoClose(fd);
    }
    if (!ok || !enqueue(p, name, entry[0])) {
        report("no stream container entry in %s", name);
        p->stat = STAT_ERROR;
        return;
    }
    begin(p);
}

// The game's in-memory form of the .acx streams; start_bgm_stream calls
// psp_adxt_start_container instead on the PSP.
void ADXT_StartMemIdx(AdxtPlayer *player, u8 *table_data, s32 entry_index) {
    (void)table_data;
    (void)entry_index;
    stop_audio_stream(player);
    PSP_UNIMPLEMENTED();
    as_player(player)->stat = STAT_ERROR;
}

s32 get_stream_queued_count(AdxtPlayer *player) { return queue_count(as_player(player)); }

void adxt_start_seamless(AdxtPlayer *player) {
    Player *p = as_player(player);
    {
        Lock lock;
        p->generation++;
    }
    begin(p);
}

} // extern "C"

void stop_audio_stream(AdxtPlayer *player) {
    Player *p = as_player(player);
    if (p == NULL) {
        return;
    }
    Lock lock;
    p->generation++;
    p->running = false;
    p->queue_head = p->queue_tail;
    p->stat = STAT_STOP;
}

void adxt_set_output_vol(AdxtPlayer *player, s32 volume) { as_player(player)->volume = volume; }

// Queues an entry of an AFS partition loaded through ADXF (the music blocks).
void ADXT_EntryAfs(AdxtPlayer *player, s32 partition_id, s32 file_id) {
    char name[256]; /* ADXF_GetFnameRangeEx copies (and zero-fills) a whole 256-byte name */
    s32 dir, sector, sectors;
    if (ADXF_GetFnameRangeEx(partition_id, file_id, name, &dir, &sector, &sectors) < 0) {
        char id[32];
        snprintf(id, sizeof(id), "%d/%d", (int)partition_id, (int)file_id);
        report("ADXT_EntryAfs: no AFS entry %s", id);
        return;
    }
    if (!enqueue(as_player(player), name, (u32)sector * AFS_SECTOR)) {
        report("ADXT_EntryAfs: queue full for %s", name);
    }
}
