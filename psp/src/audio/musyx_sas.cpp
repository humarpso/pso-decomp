/* MusyX's hardware layer on the PSP's sceSas mixer.
 *
 * On the GameCube, MusyX's synth (synth*.c, hardware.c) keeps a DSPvoice per
 * voice and, every 5 ms frame, salCtrlDsp turns the voices' changes into
 * parameter blocks for the DSP, which decodes and mixes the samples from
 * ARAM (hw_dspctrl.c, hw_dolphin.c, hw_aramdma.c, dsp_import.c). This file
 * replaces those four with the same entry points on sceSas, which plays VAG
 * samples (the resource converter re-encodes the banks: psp_resources/
 * formats/musyx.py) with per-voice pitch, volume and send:
 *
 * - every frame, salCtrlDsp starts new voices, applies breaks, releases and
 *   pitch changes, and runs each voice's ADSR envelope (synth_adsr.c) the
 *   five 1 ms steps of a frame, as the DSP path does; the envelope scales the
 *   voice's volume, so sceSas's own envelope is held at full; voices that end
 *   (their envelope, or a one-shot sample) send the synth the same messages;
 * - an audio thread mixes with sceSasCore in 256-sample grains at 44.1 kHz
 *   and calls the synth's frame handler (snd_handle_irq) at MusyX's 200 Hz;
 * - samples live in main memory (sceSas reads them there), in a pool
 *   reserved before the arena; a sample's "ARAM address" is its pointer;
 * - interrupt masking is a recursive lock shared by the game's threads and
 *   the audio thread; sceSas is only called from the audio thread (other
 *   threads mark a voice to stop).
 *
 * The aux buses (reverb, chorus) are not processed. */

#include <pspsdk.h>
#include "psp_loading.h"
#include <string.h>

#include <pspaudio.h>
#include <pspkernel.h>
#include <pspsascore.h>
#include <psputility.h>

#include <dolphin/os.h>

#include "musyx/runtime/musyx_internal.h"
#include "psp_profile.h"

extern "C" {

void *psp_alloc_block(const char *name, u32 size, u32 align); /* os.c */

#define SAS_VOICES 32
#define GRAIN 256
#define OUTPUT_RATE 44100
#define MUSYX_RATE 32000
#define FRAME_SAMPLES 160 /* one MusyX frame at 32 kHz: 5 ms */
#define SAMPLE_POOL_SIZE (2560u << 10) /* the title screen with every bank loaded: 1.8 MB */
#define SAMPLE_ALIGN 64
#define STREAM_BUFFERS 8

DSPstudioinfo dspStudio[8];
DSPvoice *dspVoice;
u32 dspHRTFOn;
SND_MESSAGE_CALLBACK salMessageCallback;

static SceSasCore sas_core __attribute__((aligned(64)));
static short output[2][GRAIN * 2] __attribute__((aligned(64)));
static void (*frame_callback)(void);
static int sas_ready;
static u8 voice_playing[SAS_VOICES]; /* keyed on in sceSas */
static u8 voice_fresh[SAS_VOICES];   /* started this frame: its end flag is stale */
static volatile u8 voice_stop[SAS_VOICES];

/* ---------------------------------------------------------------------------
 * Interrupt masking: a recursive lock
 * ------------------------------------------------------------------------- */

static SceUID lock_sema = -1;
static volatile SceUID lock_owner = -1;
static volatile int lock_depth;

static void lock(void) {
    SceUID self = sceKernelGetThreadId();
    if (lock_sema < 0) {
        lock_sema = sceKernelCreateSema("MusyX lock", 0, 1, 1, NULL);
    }
    if (lock_owner == self) {
        lock_depth++;
        return;
    }
    sceKernelWaitSema(lock_sema, 1, NULL);
    lock_owner = self;
    lock_depth = 1;
}

static void unlock(void) {
    if (lock_owner != sceKernelGetThreadId() || lock_depth <= 0) {
        return;
    }
    if (--lock_depth == 0) {
        lock_owner = -1;
        sceKernelSignalSema(lock_sema, 1);
    }
}

void hwInitIrq(void) {
    lock();
}

void hwEnableIrq(void) {
    unlock();
}

void hwDisableIrq(void) {
    lock();
}

void hwIRQEnterCritical(void) {
    lock();
}

void hwIRQLeaveCritical(void) {
    unlock();
}

/* ---------------------------------------------------------------------------
 * Sample memory (the GameCube's ARAM)
 * ------------------------------------------------------------------------- */

static u8 *pool;
static u32 pool_used, pool_peak;
/* The samples in the pool by offset, so a bank freed out of order frees its
 * own bytes (MusyX frees by address; a bump pointer took them off the top,
 * under samples still playing, which later uploads then overwrote). */
#define POOL_BLOCKS 2048
static struct {
    u32 offset;
    u32 length;
} pool_blocks[POOL_BLOCKS];
static u32 pool_block_count;
static struct {
    u8 *data;
    u32 length;
} streams[STREAM_BUFFERS];

/* Called by OSInit before the arena takes the free memory. */
void psp_musyx_reserve_memory(void) {
    if (pool == NULL) {
        pool = (u8 *)psp_alloc_block("MusyX samples", SAMPLE_POOL_SIZE, SAMPLE_ALIGN);
    }
}

void aramInit(u32 length) {
    (void)length;
    psp_musyx_reserve_memory();
    pool_used = 0;
    pool_block_count = 0;
}

void aramUploadData(u8 *src, u32 dst, u32 len, s32 dir, ARAMTransferCallback callback, u32 user) {
    if (dir == 0 || dir == 1) {
        u32 i;
        /* hwFlushStream rounds the offset down and the length up to 32 bytes:
         * up to 31 of them would land past a stream buffer (a heap block). */
        for (i = 0; i < STREAM_BUFFERS; i++) {
            uaddr base = (uaddr)streams[i].data;
            if (base != 0 && dst >= base && dst < base + streams[i].length) {
                if (dst + len > base + streams[i].length) {
                    len = (u32)(base + streams[i].length - dst);
                }
                break;
            }
        }
        memcpy((void *)dst, src, len);
    }
    if (callback != NULL) {
        callback(user);
    }
}

void aramSyncTransferQueue(void) {
}

s32 aramStoreData(u8 *src, u32 size) {
    u32 len = (size + SAMPLE_ALIGN - 1) & ~(SAMPLE_ALIGN - 1);
    u32 i, at = 0;
    u8 *dst;
    /* The first gap it fits, between the blocks (kept in offset order). */
    for (i = 0; i < pool_block_count; i++) {
        if (pool_blocks[i].offset - at >= len) {
            break;
        }
        at = pool_blocks[i].offset + pool_blocks[i].length;
    }
    if (pool == NULL || pool_block_count >= POOL_BLOCKS || at + len > SAMPLE_POOL_SIZE) {
        OSReport("MusyX: no sample memory for %u bytes (%u of %u KB used)\n", (unsigned)size,
                 (unsigned)(pool_used >> 10), (unsigned)(SAMPLE_POOL_SIZE >> 10));
        return 0;
    }
    memmove(&pool_blocks[i + 1], &pool_blocks[i], (pool_block_count - i) * sizeof(pool_blocks[0]));
    pool_blocks[i].offset = at;
    pool_blocks[i].length = len;
    pool_block_count++;
    dst = pool + at;
    memcpy(dst, src, size);
    sceKernelDcacheWritebackRange(dst, len);
    pool_used += len;
    if (pool_used > pool_peak && (pool_used >> 18) != (pool_peak >> 18)) {
        OSReport("MusyX: %u KB of samples\n", (unsigned)(pool_used >> 10));
    }
    if (pool_used > pool_peak) {
        pool_peak = pool_used;
    }
    return (s32)(uaddr)dst;
}

void aramRemoveData(s32 addr, s32 size) {
    u32 offset = (u32)((u8 *)(uaddr)addr - pool), i;
    (void)size; /* the block knows its length */
    for (i = 0; i < pool_block_count; i++) {
        if (pool_blocks[i].offset == offset) {
            pool_used -= pool_blocks[i].length;
            pool_block_count--;
            memmove(&pool_blocks[i], &pool_blocks[i + 1], (pool_block_count - i) * sizeof(pool_blocks[0]));
            return;
        }
    }
    OSReport("MusyX: removing samples at 0x%08x that are not in the pool\n", (unsigned)addr);
}

u8 aramAllocateStreamBuffer(u32 len) {
    u8 i;
    for (i = 0; i < STREAM_BUFFERS; i++) {
        if (streams[i].data == NULL) {
            streams[i].data = (u8 *)salMalloc((s32)len);
            if (streams[i].data == NULL) {
                return 0xFF;
            }
            streams[i].length = len;
            return i;
        }
    }
    return 0xFF;
}

u32 aramGetStreamBufferAddress(u8 i, u32 *out) {
    if (out != NULL) {
        *out = streams[i].length;
    }
    return (u32)(uaddr)streams[i].data;
}

void aramFreeStreamBuffer(u8 id) {
    if (id < STREAM_BUFFERS && streams[id].data != NULL) {
        salFree(streams[id].data);
        streams[id].data = NULL;
    }
}

/* ---------------------------------------------------------------------------
 * Studios and voices
 * ------------------------------------------------------------------------- */

static u32 send_message(DSPvoice *v, u32 mesg) {
    return salMessageCallback == NULL ? 0 : (u32)salMessageCallback(mesg, v->mesgCallBackUserValue);
}

static int voice_index(const DSPvoice *v) {
    return (int)(v - dspVoice);
}

u32 salInitDspCtrl(u8 numVoices, u8 numStudios, u32 defaultStudioDPL2) {
    u32 i;
    salNumVoices = numVoices;
    salMaxStudioNum = numStudios;
    dspVoice = (DSPvoice *)salMalloc(salNumVoices * sizeof(DSPvoice));
    if (dspVoice == NULL) {
        return 0;
    }
    memset(dspVoice, 0, salNumVoices * sizeof(DSPvoice));
    for (i = 0; i < salNumVoices; i++) {
        dspVoice[i].lastUpdate.pitch = 0xFF;
        dspVoice[i].lastUpdate.vol = 0xFF;
        dspVoice[i].lastUpdate.volA = 0xFF;
        dspVoice[i].lastUpdate.volB = 0xFF;
        dspVoice[i].virtualSampleID = 0xFFFFFFFF;
    }
    for (i = 0; i < salMaxStudioNum; i++) {
        dspStudio[i].state = 0;
    }
    salActivateStudio(0, 1, defaultStudioDPL2 ? SND_STUDIO_TYPE_DPL2 : SND_STUDIO_TYPE_STD);
    return 1;
}

void salActivateStudio(u8 studio, u32 isMaster, SND_STUDIO_TYPE type) {
    dspStudio[studio].voiceRoot = NULL;
    dspStudio[studio].alienVoiceRoot = NULL;
    dspStudio[studio].state = 1;
    dspStudio[studio].isMaster = isMaster;
    dspStudio[studio].numInputs = 0;
    dspStudio[studio].type = type;
    dspStudio[studio].auxAHandler = dspStudio[studio].auxBHandler = NULL;
}

void salDeactivateStudio(u8 i) {
    dspStudio[i].state = 0;
}

void salActivateVoice(DSPvoice *dsp_vptr, u8 studio) {
    if (dsp_vptr->state != 0) {
        salDeactivateVoice(dsp_vptr);
        dsp_vptr->changed[0] |= 0x20;
    }
    dsp_vptr->postBreak = 0;
    if ((dsp_vptr->next = dspStudio[studio].voiceRoot) != NULL) {
        dsp_vptr->next->prev = dsp_vptr;
    }
    dsp_vptr->prev = NULL;
    dspStudio[studio].voiceRoot = dsp_vptr;
    dsp_vptr->startupBreak = 0;
    dsp_vptr->state = 1;
    dsp_vptr->studio = studio;
}

void salDeactivateVoice(DSPvoice *dsp_vptr) {
    int i = voice_index(dsp_vptr);
    if (dsp_vptr->state != 0) {
        if (dsp_vptr->prev != NULL) {
            dsp_vptr->prev->next = dsp_vptr->next;
        } else {
            dspStudio[dsp_vptr->studio].voiceRoot = dsp_vptr->next;
        }
        if (dsp_vptr->next != NULL) {
            dsp_vptr->next->prev = dsp_vptr->prev;
        }
        dsp_vptr->state = 0;
    }
    if (i >= 0 && i < SAS_VOICES) {
        voice_stop[i] = 1;
    }
}

s32 salAddStudioInput(DSPstudioinfo *stp, SND_STUDIO_INPUT *desc) {
    if (stp->numInputs < 7) {
        stp->in[stp->numInputs].studio = desc->srcStudio;
        stp->in[stp->numInputs].vol = ((u16)desc->vol << 8) | ((u16)desc->vol << 1);
        stp->in[stp->numInputs].volA = ((u16)desc->volA << 8) | ((u16)desc->volA << 1);
        stp->in[stp->numInputs].volB = ((u16)desc->volB << 8) | ((u16)desc->volB << 1);
        stp->in[stp->numInputs].desc = desc;
        ++stp->numInputs;
        return 1;
    }
    return 0;
}

s32 salRemoveStudioInput(DSPstudioinfo *stp, SND_STUDIO_INPUT *desc) {
    s32 i;
    for (i = 0; i < stp->numInputs; i++) {
        if (stp->in[i].desc == desc) {
            for (; i <= stp->numInputs - 2; i++) {
                stp->in[i] = stp->in[i + 1];
            }
            stp->numInputs--;
            return 1;
        }
    }
    return 0;
}

void salHandleAuxProcessing(void) {
}

/* ---------------------------------------------------------------------------
 * The frame: MusyX's voices onto sceSas
 * ------------------------------------------------------------------------- */

/* MusyX's pitch is input samples per 32 kHz output sample (16.16); sceSas's
 * is 0x1000 for one input sample per 44.1 kHz output sample. */
static int sas_pitch(u32 pitch) {
    u32 p = (u32)(((unsigned long long)pitch * MUSYX_RATE) / ((unsigned long long)OUTPUT_RATE * 16));
    return p < PSP_SAS_PITCH_MIN ? PSP_SAS_PITCH_MIN : p > PSP_SAS_PITCH_MAX ? PSP_SAS_PITCH_MAX : (int)p;
}

/* A DSP volume (0x7FFF = 1) times the envelope (0x7FFF = 1), for sceSas (0x1000 = 1). */
static int sas_volume(u32 vol, u32 env) {
    u32 v = (vol * env) >> 18;
    return v > PSP_SAS_VOLUME_MAX ? PSP_SAS_VOLUME_MAX : (int)v;
}

static void stop_sas_voice(int i) {
    if (voice_playing[i]) {
        __sceSasSetVolume(&sas_core, i, 0, 0, 0, 0);
        __sceSasSetKeyOff(&sas_core, i);
        voice_playing[i] = 0;
    }
}

static void end_voice(DSPvoice *v, u32 mesg) {
    send_message(v, mesg);
    salDeactivateVoice(v);
}

static int start_voice(DSPvoice *v, int i) {
    const SAMPLE_INFO *s = &v->smp_info;
    u8 *data = (u8 *)(uaddr)s->addr;
    u32 frames = s->length / 28, skip = s->offset / 28;
    if (data == NULL || frames == 0 || skip >= frames) {
        return 0;
    }
    __sceSasSetKeyOff(&sas_core, i);
    if (__sceSasSetVoice(&sas_core, i, data + skip * 16, (int)((frames - skip) * 16), s->loopLength != 0) < 0) {
        return 0;
    }
    /* The envelope is MusyX's, in the volume: sceSas's stays at full. The
     * attack takes only increasing curves (sceSas refuses the whole call
     * otherwise): a linear one at the top rate is full on the first sample. */
    __sceSasSetADSRmode(&sas_core, i, PSP_SAS_ADSR_EVERYTHING, PSP_SAS_ADSR_CURVE_MODE_LINEAR_INCREASE,
                        PSP_SAS_ADSR_CURVE_MODE_LINEAR_DECREASE, PSP_SAS_ADSR_CURVE_MODE_LINEAR_DECREASE,
                        PSP_SAS_ADSR_CURVE_MODE_DIRECT);
    __sceSasSetADSR(&sas_core, i, PSP_SAS_ADSR_EVERYTHING, PSP_SAS_ENVELOPE_HEIGHT_MAX, 0, 0, 0);
    __sceSasSetSL(&sas_core, i, PSP_SAS_ENVELOPE_HEIGHT_MAX);
    __sceSasSetVolume(&sas_core, i, 0, 0, 0, 0);
    __sceSasSetKeyOn(&sas_core, i);
    voice_playing[i] = 1;
    voice_fresh[i] = 1;
    v->playInfo.posHi = s->offset;
    v->playInfo.posLo = 0;
    return 1;
}

static void update_voice(DSPvoice *v, int i, u32 env) {
    u32 pitch = v->playInfo.pitch;
    u64 advance;
    __sceSasSetPitch(&sas_core, i, sas_pitch(pitch));
    __sceSasSetVolume(&sas_core, i, sas_volume(v->volL, env), sas_volume(v->volR, env),
                      sas_volume(v->volLa, env), sas_volume(v->volRa, env));
    /* The play position (hwGetPos), as the DSP path keeps it. */
    advance = (u64)v->playInfo.posLo + (u64)pitch * FRAME_SAMPLES;
    v->playInfo.posHi += (u32)(advance >> 16);
    v->playInfo.posLo = (u32)(advance & 0xFFFF);
    if (v->smp_info.loopLength != 0) {
        while (v->playInfo.posHi >= v->smp_info.loop + v->smp_info.loopLength) {
            v->playInfo.posHi -= v->smp_info.loopLength;
        }
    }
}

void salCtrlDsp(s16 *dest) {
    u32 ended;
    u8 st;
    int i;
    (void)dest;
    if (!sas_ready) {
        return;
    }
    for (i = 0; i < SAS_VOICES; i++) {
        if (voice_stop[i]) {
            voice_stop[i] = 0;
            if (i >= salNumVoices || dspVoice[i].state == 0) {
                stop_sas_voice(i);
            }
        }
    }
    ended = __sceSasGetEndFlag(&sas_core);
    for (st = 0; st < salMaxStudioNum; st++) {
        DSPvoice *v, *next;
        if (dspStudio[st].state != 1) {
            continue;
        }
        for (v = dspStudio[st].voiceRoot; v != NULL; v = next) {
            u32 done = 0, s;
            u16 env = 0, delta;
            next = v->next;
            i = voice_index(v);
            if (v->postBreak || (v->changed[0] & 0x20)) {
                if (v->state != 1 || v->startupBreak) {
                    salDeactivateVoice(v);
                    v->startupBreak = 0;
                    if (i < SAS_VOICES) {
                        stop_sas_voice(i);
                    }
                    continue;
                }
            }
            if (i >= SAS_VOICES) {
                end_voice(v, 1); /* no sceSas voice for it */
                continue;
            }
            if (v->state == 1) {
                v->virtualSampleID = 0xFFFFFFFF;
                if (adsrSetup(&v->adsr) != 0 || !start_voice(v, i)) {
                    end_voice(v, 0);
                    stop_sas_voice(i);
                    continue;
                }
                v->state = 2;
            } else {
                if (!voice_fresh[i] && (ended & PSP_SAS_GET_VOICE_BIT(i)) && v->smp_info.loopLength == 0) {
                    end_voice(v, 0);
                    stop_sas_voice(i);
                    continue;
                }
                if ((v->changed[0] & 0x10) && adsrSetup(&v->adsr) != 0) {
                    end_voice(v, 0);
                    stop_sas_voice(i);
                    continue;
                }
            }
            voice_fresh[i] = 0;
            for (s = 0; s < 5 && !done; s++) {
                if (v->changed[s] & 0x20) {
                    adsrStartRelease(&v->adsr, 10);
                    v->postBreak = 1;
                } else if (!v->postBreak) {
                    if (v->changed[s] & 0x40) {
                        adsrRelease(&v->adsr);
                    }
                    if (v->changed[s] & 8) {
                        v->playInfo.pitch = v->pitch[s];
                    }
                }
                done = adsrHandle(&v->adsr, &env, &delta);
            }
            if (done) {
                end_voice(v, 0);
                stop_sas_voice(i);
                continue;
            }
            update_voice(v, i, env);
        }
    }
}

/* ---------------------------------------------------------------------------
 * Output
 * ------------------------------------------------------------------------- */

static int audio_thread(SceSize args, void *argp) {
    pspSdkDisableFPUExceptions(); /* NaN and overflow give NaN and infinity, as on the GameCube, instead of trapping */
    int channel = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, GRAIN, PSP_AUDIO_FORMAT_STEREO);
    u32 clock = 0, buffer = 0;
    (void)args;
    (void)argp;
    if (channel < 0) {
        OSReport("MusyX: no audio channel (0x%08x)\n", (unsigned)channel);
        return 0;
    }
#ifdef PSO_PSP_PROFILE
    u32 cpu_last = psp_prof_thread_cpu();
#endif
    for (;;) {
        /* MusyX frames due in this grain: 160 samples at 32 kHz each. */
#ifdef PSO_PSP_PROFILE
        u32 busy_start = psp_prof_now();
        {
            /* the thread's real CPU time over the last grain, all of it */
            u32 cpu = psp_prof_thread_cpu();
            psp_prof_add("audio thread: CPU time (all)", cpu - cpu_last);
            cpu_last = cpu;
        }
#endif
        clock += GRAIN * MUSYX_RATE;
        while (clock >= FRAME_SAMPLES * OUTPUT_RATE) {
            clock -= FRAME_SAMPLES * OUTPUT_RATE;
            if (frame_callback != NULL) {
                frame_callback();
            }
        }
#ifdef PSO_PSP_PROFILE
        u32 synth_end = psp_prof_now();
        psp_prof_add("audio thread: MusyX synth", synth_end - busy_start);
#endif
        __sceSasCore(&sas_core, output[buffer]);
#ifdef PSO_PSP_PROFILE
        psp_prof_add("audio thread: sceSasCore", psp_prof_now() - synth_end);
#endif
        sceAudioOutputBlocking(channel, PSP_AUDIO_VOLUME_MAX, output[buffer]);
        buffer ^= 1;
    }
    return 0;
}

u32 salInitAi(void (*callback)(void), u32 unk, u32 *outFreq) {
    (void)unk;
    frame_callback = callback;
    synthInfo.numSamples = 0x20;
    *outFreq = MUSYX_RATE;
    return 1;
}

u32 salInitDsp(u32 flags) {
    int r;
    (void)flags;
    sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC);
    sceUtilityLoadModule(PSP_MODULE_AV_SASCORE);
    r = __sceSasInit(&sas_core, GRAIN, SAS_VOICES, PSP_SAS_OUTPUTMODE_STEREO, OUTPUT_RATE);
    if (r < 0) {
        OSReport("MusyX: __sceSasInit failed (0x%08x)\n", (unsigned)r);
        return 0;
    }
    sas_ready = 1;
    return 1;
}

void salStartAi(void) {
    SceUID thread = sceKernelCreateThread("MusyX output", audio_thread, 0x12, 0x8000,
                                          PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU, NULL);
    if (thread >= 0) {
        sceKernelStartThread(thread, 0, NULL);
    }
}

void *salAiGetDest(void) {
    return output[0];
}

/* ---------------------------------------------------------------------------
 * sound.bin's file sizes, for SoundControlState: the converted banks' sizes
 * are in the archive's table, not the GameCube's.
 * ------------------------------------------------------------------------- */

void psp_dvd_path(const char *name, char *out, size_t size); /* dvd.c */

/* The archive's table: count, then {offset, size} per entry. One read for
 * all of it (a read is a round trip on a memory stick, an ISO driver or
 * PSPLink's USB). Returns the entries read. */
static u32 read_afs_table(SceUID fd, u32 *table, u32 max_entries) {
    u32 header[2], n;
    if (sceIoLseek32(fd, 0, PSP_SEEK_SET) != 0 || sceIoRead(fd, header, sizeof(header)) != (int)sizeof(header)) {
        return 0;
    }
    n = header[1] < max_entries ? header[1] : max_entries;
    if (n == 0 || sceIoRead(fd, table, n * 8) != (int)(n * 8)) {
        return 0;
    }
    return n;
}

void psp_umd_log(const char *format, ...);

#define AFS_TABLE_MAX 256

void psp_afs_file_sizes(const char *name, u32 *sizes, u32 count) {
    static u32 table[AFS_TABLE_MAX * 2];
    char path[256];
    u32 i, n;
    SceUID fd;
    psp_dvd_path(name, path, sizeof(path));
    fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    psp_umd_log("psp_afs_file_sizes %s: 0x%08x", path, (unsigned)fd);
    if (fd < 0) {
        OSReport("psp_afs_file_sizes: cannot open %s\n", path);
        return;
    }
    n = read_afs_table(fd, table, AFS_TABLE_MAX);
    for (i = 0; i < count && i < n; i++) {
        sizes[i] = table[i * 2 + 1];
    }
    sceIoClose(fd);
}

/* Entry `index` of an AFS archive into buf (at most size bytes) in one read,
 * for loading the sound banks at boot (SoundControlState) without CRI's
 * stream, which waits a frame per step. Returns the bytes read or -1. */
s32 psp_afs_read_entry(const char *name, u32 index, void *buf, u32 size) {
    static u32 table[AFS_TABLE_MAX * 2];
    char path[256];
    u32 n, length;
    s32 got = -1;
    SceUID fd;
    psp_loading_begin();
    psp_dvd_path(name, path, sizeof(path));
    fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    psp_umd_log("psp_afs_read_entry %s %u: 0x%08x", path, (unsigned)index, (unsigned)fd);
    if (fd < 0) {
        psp_loading_end();
        OSReport("psp_afs_read_entry: cannot open %s\n", path);
        return -1;
    }
    n = read_afs_table(fd, table, AFS_TABLE_MAX);
    if (index < n) {
        length = table[index * 2 + 1] < size ? table[index * 2 + 1] : size;
        if (sceIoLseek32(fd, (int)table[index * 2], PSP_SEEK_SET) == (int)table[index * 2]) {
            got = sceIoRead(fd, buf, length);
        }
    }
    sceIoClose(fd);
    psp_loading_end();
    return got;
}

} /* extern "C" */

// The memory report (psp/src/dolphin/os.c): the sample pool's size, use and peak.
extern "C" void psp_musyx_pool_usage(u32 *size, u32 *used, u32 *peak) {
    *size = SAMPLE_POOL_SIZE;
    *used = pool_used;
    *peak = pool_peak;
}
