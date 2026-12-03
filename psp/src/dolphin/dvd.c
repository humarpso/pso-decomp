/* Dolphin SDK DVD library on the PSP: the GameCube disc's files/ is the UMD's
 * PSP_GAME/USRDIR/ (or, for an EBOOT.PBP run from the Memory Stick, a USRDIR/
 * next to it). Files are read with sceIo.
 *
 * Asynchronous reads go to a worker thread that runs above the game's
 * threads and calls the completion callback when the read is done, where the
 * GameCube calls it from the DVD interrupt. */

#include <pspsdk.h>
#include "psp_loading.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <pspiofilemgr.h>
#include <pspumd.h>
#include <stdarg.h>
#include <pspkernel.h>
#include <pspthreadman.h>

#include <dolphin/dvd.h>

#include "psp_profile.h"
#include <dolphin/os.h>

#define MAX_PATH 256
#define QUEUE_SIZE 64
#define WORKER_PRIORITY 0x14 /* GameCube priority 2: above the game's threads */
#define COMPLETION_DELAY_US 100

/* The GameCube disc's ID (boot.bin): GPOE8P, disc 0, version 2, streaming
 * audio on. The game also reads it from low memory as DiskID. The headers
 * declare DiskID weak (psp_compat.h's AT_ADDRESS), which makes this
 * definition weak too, and the linker may keep a zeroed copy: DVDInit fills it
 * in. */
static const DVDDiskID disc_id = {{'G', 'P', 'O', 'E'}, {'8', 'P'}, 0, 2, 1, 0};
DVDDiskID DiskID;

static char root[MAX_PATH] = "disc0:/PSP_GAME/USRDIR";
static char current_dir[MAX_PATH] = "/";

/* Called from main() with the executable's path: the data is in the USRDIR
 * next to the SYSDIR the executable boots from (or next to the EBOOT.PBP). */
static void load_buckets(void);
void psp_dvd_path(const char *name, char *out, size_t size);
static int bucketed_count = -1;

/* Diagnostics of the UMD's files for hardware, where there is no PSPLink:
 * lines appended to ms0:/PSO_UMD.TXT (when the data is on disc0:), each
 * with the calling thread's name. */
static int umd_log_on;

/* Appends the text, after the thread's name, and a line end unless it has
 * one: the file is opened and closed each time, to survive a crash. */
void psp_umd_vlog(const char *format, va_list args) {
    char line[512];
    SceKernelThreadInfo info;
    int n;
    SceUID fd;
    if (!umd_log_on) {
        return;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (sceKernelReferThreadStatus(sceKernelGetThreadId(), &info) < 0) {
        info.name[0] = '\0';
    }
    n = snprintf(line, sizeof(line), "[%s] ", info.name);
    n += vsnprintf(line + n, sizeof(line) - (size_t)n, format, args);
    if (n > (int)sizeof(line) - 2) {
        n = (int)sizeof(line) - 2;
    }
    if (n > 0 && line[n - 1] != '\n') {
        line[n++] = '\n';
    }
    fd = sceIoOpen("ms0:/PSO_UMD.TXT", PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd >= 0) {
        sceIoWrite(fd, line, (SceSize)n);
        sceIoClose(fd);
    }
}

void psp_umd_log(const char *format, ...) {
    va_list args;
    va_start(args, format);
    psp_umd_vlog(format, args);
    va_end(args);
}

static void umd_probe_open(const char *path) {
    SceIoStat st;
    int s, fd;
    memset(&st, 0, sizeof(st));
    s = sceIoGetstat(path, &st);
    fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    psp_umd_log("probe %s: stat 0x%08x size %u, open 0x%08x", path, (unsigned)s, (unsigned)st.st_size, (unsigned)fd);
    if (fd >= 0) {
        sceIoClose(fd);
    }
}

static void umd_probe_list(const char *path) {
    SceIoDirent entry;
    SceUID dir = sceIoDopen(path);
    int n = 0;
    psp_umd_log("list %s: 0x%08x", path, (unsigned)dir);
    if (dir < 0) {
        return;
    }
    memset(&entry, 0, sizeof(entry));
    while (sceIoDread(dir, &entry) > 0) {
        psp_umd_log("  %s %u%s", entry.d_name, (unsigned)entry.d_stat.st_size,
                    FIO_S_ISDIR(entry.d_stat.st_mode) ? " dir" : "");
        memset(&entry, 0, sizeof(entry));
        n++;
    }
    sceIoDclose(dir);
    psp_umd_log("list %s: %d entries", path, n);
}

static void umd_probe(const char *boot) {
    sceIoRemove("ms0:/PSO_UMD.TXT");
    umd_log_on = 1;
    psp_umd_log("boot path %s, data from %s, %d split directories", boot ? boot : "(none)", root, bucketed_count);
    {
        static const char *const names[] = {"SOUND.BIN", "PSP_LOADING.BIN", "NowLoading.prs", "TITLE_ENG.PRS",
                                            "Scene/map_city00_00n.rel", "Quest/battle_mlt_stg1_e.bin"};
        char path[MAX_PATH];
        unsigned int i;
        for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            psp_dvd_path(names[i], path, sizeof(path));
            umd_probe_open(path);
        }
    }
    umd_probe_open("disc0:/PSP_GAME/SYSDIR/EBOOT.BIN");
    {
        /* Decoys (mkiso.py's PROBE_FILES): what about SOUND.BIN and
         * PSP_LOADING.BIN keeps them from opening. */
        static const char *const probes[] = {"SOUND.BIN", "PSP_LOADING.BIN", "SOUNDA.BIN", "X.BIN",
                                             "SOUND.DAT", "LOADING.BIN", "PSP_X.DAT", "PSPLOAD.DAT",
                                             "ALIGNED.DAT", "BIG.DAT", "BIGODD.DAT"};
        static const char *const others[] = {"dummy.bin", "map_labo_on_f.bin", "Title_eng.prs"};
        char path[MAX_PATH];
        unsigned int i;
        for (i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
            snprintf(path, sizeof(path), "%s/_PROBE/%s", root, probes[i]);
            umd_probe_open(path);
        }
        for (i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
            psp_dvd_path(others[i], path, sizeof(path));
            umd_probe_open(path);
        }
        umd_probe_list("disc0:/PSP_GAME/USRDIR/_PROBE");
        psp_dvd_path("SOUND.BIN", path, sizeof(path));
        *strrchr(path, '/') = '\0';
        umd_probe_list(path);
    }
}

/* A UMD (and the UMD a custom firmware's ISO driver makes of an image)
 * reads nothing until the game activates it: every disc0: open fails with
 * 80010002 until then. PSPLink's host0: needs none of it. */
static int umd_activate_result, umd_ready_result;

static void activate_umd(void) {
    int r;
    if (!sceUmdCheckMedium()) {
        r = sceUmdWaitDriveStatWithTimer(PSP_UMD_PRESENT, 5000000);
        printf("dvd: waiting for a UMD: 0x%08x\n", (unsigned)r);
    }
    r = sceUmdActivate(1, "disc0:");
    printf("dvd: UMD activated: 0x%08x\n", (unsigned)r);
    umd_activate_result = r;
    r = sceUmdWaitDriveStatWithTimer(PSP_UMD_READY, 5000000);
    printf("dvd: UMD ready: 0x%08x\n", (unsigned)r);
    umd_ready_result = r;
}

void psp_dvd_set_boot_path(const char *path) {
    char *slash;
    if (path == NULL || strncmp(path, "host", 4) != 0) {
        activate_umd();
    }
    if (path == NULL || path[0] == '\0') {
        return;
    }
    snprintf(root, sizeof(root), "%s", path);
    slash = strrchr(root, '/');
    if (slash == NULL) {
        return;
    }
    *slash = '\0';
    slash = strrchr(root, '/');
    if (slash != NULL && strcmp(slash + 1, "SYSDIR") == 0) {
        strcpy(slash + 1, "USRDIR");
    } else {
        strncat(root, "/USRDIR", sizeof(root) - strlen(root) - 1);
    }
    {
        /* Some custom firmware ISO drivers give the image's own path
         * (ms0:/ISO/PSO.ISO) as the boot path: its data is on disc0. */
        SceIoStat st;
        if (sceIoGetstat(root, &st) < 0) {
            printf("dvd: no %s (boot path %s): data from disc0\n", root, path);
            snprintf(root, sizeof(root), "disc0:/PSP_GAME/USRDIR");
        }
    }
    printf("dvd: data from %s\n", root);
    if (strncmp(root, "disc0:", 6) == 0) {
        load_buckets(); /* now, before other threads ask for paths */
        umd_probe(path);
        psp_umd_log("UMD activate 0x%08x, ready 0x%08x", (unsigned)umd_activate_result, (unsigned)umd_ready_result);
    }
}

/* The directories mkiso.py split (USRDIR/_BUCKETS.TXT: relative to USRDIR,
 * upper case, "" for USRDIR itself), as the PSP opens only files listed in
 * a directory's first sector: their files are in "_X/_Y", X and Y hex
 * digits of the FNV-1a hash h of the upper-case name (h % 16, h / 16 % 16),
 * as mkiso.py has it. */
#define MAX_BUCKETED 16
static char bucketed[MAX_BUCKETED][64];

static void load_buckets(void) {
    char text[MAX_BUCKETED * 64], path[MAX_PATH], *line, *next;
    SceUID fd;
    int n;
    bucketed_count = 0;
    snprintf(path, sizeof(path), "%s/_BUCKETS.TXT", root);
    fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0) {
        return;
    }
    n = sceIoRead(fd, text, sizeof(text) - 1);
    sceIoClose(fd);
    text[n > 0 ? n : 0] = '\0';
    for (line = text; line != NULL && *line != '\0' && bucketed_count < MAX_BUCKETED; line = next) {
        next = strchr(line, '\n');
        if (next != NULL) {
            *next++ = '\0';
        }
        snprintf(bucketed[bucketed_count++], sizeof(bucketed[0]), "%s", line);
    }
    printf("dvd: %d directories split\n", bucketed_count);
}

/* "<root>/<dir>/<NAME>" as "<root>/<dir>/_X/_Y/<NAME>" when <dir> was split. */
static void bucket_path(char *path, size_t size) {
    size_t root_len = strlen(root);
    char dir[MAX_PATH], name[MAX_PATH];
    unsigned int h = 2166136261u;
    static const char hex[] = "0123456789ABCDEF";
    const unsigned char *c;
    const char *rel, *slash;
    int i;
    if (bucketed_count < 0) {
        load_buckets();
    }
    if (bucketed_count == 0 || strncmp(path, root, root_len) != 0 || path[root_len] != '/') {
        return;
    }
    rel = path + root_len + 1;
    slash = strrchr(rel, '/');
    if (slash == NULL) {
        dir[0] = '\0';
        snprintf(name, sizeof(name), "%s", rel);
    } else {
        snprintf(dir, sizeof(dir), "%.*s", (int)(slash - rel), rel);
        snprintf(name, sizeof(name), "%s", slash + 1);
    }
    for (i = 0; i < bucketed_count && strcmp(bucketed[i], dir) != 0; i++) {
    }
    if (i == bucketed_count || name[0] == '\0') {
        return;
    }
    for (c = (const unsigned char *)name; *c != '\0'; c++) {
        h = (h ^ *c) * 16777619u;
    }
    if (dir[0] == '\0') {
        snprintf(path, size, "%s/_%c/_%c/%s", root, hex[h % 16], hex[h / 16 % 16], name);
    } else {
        snprintf(path, size, "%s/%s/_%c/_%c/%s", root, dir, hex[h % 16], hex[h / 16 % 16], name);
    }
}

/* The last file opened and how (the traced builds' screen overlay,
 * loading_indicator.c). */
char psp_dvd_last_path[MAX_PATH];
int psp_dvd_last_result;
int psp_dvd_open_count; /* files this file holds open at the last open */

/* The GameCube disc's file names are case-insensitive (the game opens
 * "SOUND.BIN" for sound.bin); the UMD's, as PPSSPP reads an ISO, are not.
 * When `path` (under root) does not exist, finds each component under
 * root case-insensitively and rewrites it; leaves it as it is when there is
 * no such file. */
static void resolve_case(char *path, size_t size) {
    SceIoStat st;
    char fixed[MAX_PATH];
    size_t root_len = strlen(root);
    const char *rest;
    if (sceIoGetstat(path, &st) >= 0 || strncmp(path, root, root_len) != 0) {
        return;
    }
    snprintf(fixed, sizeof(fixed), "%s", root);
    rest = path + root_len;
    while (*rest == '/') {
        const char *end = strchr(rest + 1, '/');
        size_t len = end != NULL ? (size_t)(end - rest - 1) : strlen(rest + 1);
        SceUID dir = sceIoDopen(fixed);
        SceIoDirent entry;
        int found = 0;
        if (dir < 0) {
            return;
        }
        memset(&entry, 0, sizeof(entry));
        while (sceIoDread(dir, &entry) > 0) {
            if (strlen(entry.d_name) == len && strncasecmp(entry.d_name, rest + 1, len) == 0) {
                strncat(fixed, "/", sizeof(fixed) - strlen(fixed) - 1);
                strncat(fixed, entry.d_name, sizeof(fixed) - strlen(fixed) - 1);
                found = 1;
                break;
            }
            memset(&entry, 0, sizeof(entry));
        }
        sceIoDclose(dir);
        if (!found) {
            return;
        }
        rest += 1 + len;
    }
    snprintf(path, size, "%s", fixed);
}

/* Removes "." components and "dir/.." pairs from the part of `path` after
 * root (the game opens "../PLATEX.AFS" from SCENE): resolve_case matches
 * each component against a directory listing, which has no "..". */
static void collapse_dots(char *path) {
    char *base = path + strlen(root), *p = base;
    while (*p == '/') {
        char *next = strchr(p + 1, '/');
        size_t len = next != NULL ? (size_t)(next - p - 1) : strlen(p + 1);
        if (len == 1 && p[1] == '.') {
            memmove(p, p + 2, strlen(p + 2) + 1);
        } else if (len == 2 && p[1] == '.' && p[2] == '.') {
            char *prev = p;
            while (prev > base && *--prev != '/') {
            }
            memmove(prev, p + 3, strlen(p + 3) + 1);
            p = prev;
        } else {
            p += 1 + len;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Caches
 *
 * The game's loaders open each file 4-6 times: CRI's stream open asks for the
 * size (an open and a close) before opening it, and TGStream opens a stream
 * once for the size and once to read. A GameCube open only looks the name up
 * in the disc's table in memory; here each is an sceIoOpen (a USB round trip
 * over PSPLink) after resolve_case's sceIoGetstat or directory listing. So
 * resolved paths are remembered, and DVDClose keeps the last few files open
 * for the next DVDOpen of the same file. The disc's files never change.
 * ------------------------------------------------------------------------- */

#define PATH_CACHE_SIZE 48
#define PATH_CACHE_CHARS 96 /* of the part after root; longer ones are not kept */
#define OPEN_FILES 24
#define IDLE_FILES 6 /* closed by the game, kept open here */

static struct {
    char asked[PATH_CACHE_CHARS];  /* as composed, before collapse_dots and resolve_case */
    char resolved[PATH_CACHE_CHARS];
} path_cache[PATH_CACHE_SIZE];
static int path_cache_next;

static struct {
    SceUID fd; /* 0: free */
    u32 length;
    u32 last_use;
    int idle;
    char path[MAX_PATH];
} open_files[OPEN_FILES];
static u32 use_clock;
static SceUID files_lock = -1;

static void lock_files(void) {
    if (files_lock < 0) {
        files_lock = sceKernelCreateSema("DVD files", 0, 1, 1, NULL);
    }
    sceKernelWaitSema(files_lock, 1, NULL);
}

static void unlock_files(void) {
    sceKernelSignalSema(files_lock, 1);
}

static int lookup_path(const char *asked, char *out, size_t size) {
    size_t root_len = strlen(root);
    int i;
    if (strncmp(asked, root, root_len) != 0 || strlen(asked + root_len) >= PATH_CACHE_CHARS) {
        return 0;
    }
    for (i = 0; i < PATH_CACHE_SIZE; i++) {
        if (path_cache[i].asked[0] && strcmp(path_cache[i].asked, asked + root_len) == 0) {
            snprintf(out, size, "%s%s", root, path_cache[i].resolved);
            return 1;
        }
    }
    return 0;
}

static void remember_path(const char *asked, const char *resolved) {
    size_t root_len = strlen(root);
    int i;
    if (strncmp(asked, root, root_len) != 0 || strncmp(resolved, root, root_len) != 0 ||
        strlen(asked + root_len) >= PATH_CACHE_CHARS || strlen(resolved + root_len) >= PATH_CACHE_CHARS) {
        return;
    }
    i = path_cache_next;
    path_cache_next = (path_cache_next + 1) % PATH_CACHE_SIZE;
    strcpy(path_cache[i].asked, asked + root_len);
    strcpy(path_cache[i].resolved, resolved + root_len);
}

/* A disc path, absolute or relative to the current directory, as a PSP path.
 * A CRI device prefix ("GCD:") is dropped. Also used by the audio player. */
void psp_dvd_path(const char *name, char *out, size_t size) {
    char asked[MAX_PATH];
    int found;
    const char *colon = strchr(name, ':');
    if (colon != NULL && colon - name <= 4) {
        name = colon + 1;
    }
    if (name[0] == '/') {
        snprintf(out, size, "%s%s", root, name);
    } else if (strcmp(current_dir, "/") == 0) {
        snprintf(out, size, "%s/%s", root, name);
    } else {
        snprintf(out, size, "%s%s/%s", root, current_dir, name);
    }
    if (strncmp(root, "disc0:", 6) == 0) {
        /* The UMD image (mkiso.py) names everything in upper case. */
        char *c;
        collapse_dots(out);
        for (c = out + 6; *c != '\0'; c++) {
            if (*c >= 'a' && *c <= 'z') {
                *c = (char)(*c - 'a' + 'A');
            }
        }
        bucket_path(out, size);
        return;
    }
    snprintf(asked, sizeof(asked), "%s", out);
    lock_files();
    found = lookup_path(asked, out, size);
    unlock_files();
    if (found) {
        return;
    }
    collapse_dots(out);
    resolve_case(out, size);
    lock_files();
    remember_path(asked, out);
    unlock_files();
}

BOOL DVDChangeDir(char *dirName) {
    if (dirName[0] == '/') {
        snprintf(current_dir, sizeof(current_dir), "%s", dirName);
    } else if (strcmp(current_dir, "/") == 0) {
        snprintf(current_dir, sizeof(current_dir), "/%s", dirName);
    } else {
        strncat(current_dir, "/", sizeof(current_dir) - strlen(current_dir) - 1);
        strncat(current_dir, dirName, sizeof(current_dir) - strlen(current_dir) - 1);
    }
    return TRUE;
}

/* ---------------------------------------------------------------------------
 * Files
 *
 * A DVDFileInfo keeps the open file's descriptor where the GameCube keeps its
 * disc offset (startAddr).
 * ------------------------------------------------------------------------- */

/* A file the game closed and the same path asks for again, or -1. */
static int take_idle(const char *path) {
    int i;
    for (i = 0; i < OPEN_FILES; i++) {
        if (open_files[i].fd > 0 && open_files[i].idle && strcmp(open_files[i].path, path) == 0) {
            open_files[i].idle = 0;
            open_files[i].last_use = ++use_clock;
            return i;
        }
    }
    return -1;
}

/* A slot for a new open file: a free one, else the oldest idle one, closed. */
static int free_slot(void) {
    int i, oldest = -1;
    for (i = 0; i < OPEN_FILES; i++) {
        if (open_files[i].fd <= 0) {
            return i;
        }
        if (open_files[i].idle && (oldest < 0 || open_files[i].last_use < open_files[oldest].last_use)) {
            oldest = i;
        }
    }
    if (oldest >= 0) {
        sceIoClose(open_files[oldest].fd);
        open_files[oldest].fd = 0;
    }
    return oldest;
}

static int slot_of(SceUID fd) {
    int i;
    for (i = 0; i < OPEN_FILES; i++) {
        if (open_files[i].fd == fd && !open_files[i].idle) {
            return i;
        }
    }
    return -1;
}

BOOL DVDOpen(char *filename, DVDFileInfo *fileInfo) {
    char path[MAX_PATH];
    SceUID fd;
    u32 length;
    int slot;

    psp_loading_begin();
    psp_dvd_path(filename, path, sizeof(path));
    lock_files();
    slot = take_idle(path);
    if (slot >= 0) {
        fd = open_files[slot].fd;
        length = open_files[slot].length;
        unlock_files();
    } else {
        unlock_files();
        fd = sceIoOpen(path, PSP_O_RDONLY, 0);
        if (fd < 0) {
            /* Perhaps too many files open (a UMD allows few): close the
             * idle ones and try once more. */
            int i, closed = 0;
            lock_files();
            for (i = 0; i < OPEN_FILES; i++) {
                if (open_files[i].fd > 0 && open_files[i].idle) {
                    sceIoClose(open_files[i].fd);
                    open_files[i].fd = 0;
                    closed++;
                }
            }
            unlock_files();
            if (closed) {
                fd = sceIoOpen(path, PSP_O_RDONLY, 0);
            }
        }
        snprintf(psp_dvd_last_path, sizeof(psp_dvd_last_path), "%s", path);
        psp_dvd_last_result = fd;
        psp_umd_log("DVDOpen %s (dir %s) -> %s: 0x%08x", filename, current_dir, path, (unsigned)fd);
        {
            int i, n = 0;
            for (i = 0; i < OPEN_FILES; i++) {
                n += open_files[i].fd > 0;
            }
            psp_dvd_open_count = n;
        }
        if (fd < 0) {
            psp_loading_end();
            OSReport("DVDOpen: cannot open %s (0x%08x)\n", path, (unsigned)fd);
            return FALSE;
        }
#ifdef PSO_PSP_TRACE
        OSReport("DVDOpen: %s\n", path);
#endif
        length = (u32)sceIoLseek(fd, 0, PSP_SEEK_END);
        lock_files();
        slot = free_slot();
        if (slot >= 0) {
            open_files[slot].fd = fd;
            open_files[slot].length = length;
            open_files[slot].idle = 0;
            open_files[slot].last_use = ++use_clock;
            snprintf(open_files[slot].path, sizeof(open_files[slot].path), "%s", path);
        }
        unlock_files();
    }
    psp_loading_end();
    memset(fileInfo, 0, sizeof(*fileInfo));
    fileInfo->startAddr = (u32)fd;
    fileInfo->length = length;
    fileInfo->cb.state = DVD_STATE_END;
    return TRUE;
}

/* Keeps the file open for the next DVDOpen of it, up to IDLE_FILES of them;
 * one with a read still in progress is closed. */
BOOL DVDClose(DVDFileInfo *fileInfo) {
    SceUID fd = (SceUID)fileInfo->startAddr;
    int slot, i, idle = 0, oldest = -1;
    DVDCancel(&fileInfo->cb);
    lock_files();
    slot = slot_of(fd);
    if (slot < 0 || fileInfo->cb.state == DVD_STATE_BUSY) {
        if (slot >= 0) {
            open_files[slot].fd = 0;
        }
        unlock_files();
        sceIoClose(fd);
        return TRUE;
    }
    open_files[slot].idle = 1;
    open_files[slot].last_use = ++use_clock;
    for (i = 0; i < OPEN_FILES; i++) {
        if (open_files[i].fd > 0 && open_files[i].idle) {
            idle++;
            if (oldest < 0 || open_files[i].last_use < open_files[oldest].last_use) {
                oldest = i;
            }
        }
    }
    /* None kept on a UMD, which allows few files open at once. */
    if (idle > (strncmp(root, "disc0:", 6) == 0 ? 0 : IDLE_FILES)) {
        sceIoClose(open_files[oldest].fd);
        open_files[oldest].fd = 0;
    }
    unlock_files();
    return TRUE;
}

static s32 read_file(DVDFileInfo *fileInfo, void *addr, s32 length, s32 offset) {
    SceUID fd = (SceUID)fileInfo->startAddr;
    int n;
    if (sceIoLseek32(fd, offset, PSP_SEEK_SET) != offset) {
        return DVD_RESULT_FATAL_ERROR;
    }
    n = sceIoRead(fd, addr, (SceSize)length);
    return n < 0 ? DVD_RESULT_FATAL_ERROR : n;
}

s32 DVDReadPrio(DVDFileInfo *fileInfo, void *addr, s32 length, s32 offset, s32 prio) {
    s32 n;
    (void)prio;
    fileInfo->cb.state = DVD_STATE_BUSY;
    PSP_PROF_PUSH("dvd: synchronous read");
    psp_loading_begin();
    n = read_file(fileInfo, addr, length, offset);
    psp_loading_end();
    PSP_PROF_POP();
    fileInfo->cb.transferredSize = n < 0 ? 0 : (u32)n;
    fileInfo->cb.state = n < 0 ? DVD_STATE_FATAL_ERROR : DVD_STATE_END;
    return n;
}

/* ---------------------------------------------------------------------------
 * Asynchronous reads
 * ------------------------------------------------------------------------- */

static DVDFileInfo *volatile queue[QUEUE_SIZE];
static volatile int queue_head, queue_tail;
static SceUID queue_sema = -1;
static DVDFileInfo *volatile running;

static int run_reads(SceSize args, void *argp) {
    pspSdkDisableFPUExceptions(); /* NaN and overflow give NaN and infinity, as on the GameCube, instead of trapping */
    (void)args;
    (void)argp;
    for (;;) {
        DVDFileInfo *fi;
        s32 n;
        sceKernelWaitSema(queue_sema, 1, NULL);
        if (queue_head == queue_tail) {
            continue; /* canceled while waiting */
        }
        fi = queue[queue_head];
        queue_head = (queue_head + 1) % QUEUE_SIZE;
        if (fi == NULL) {
            continue;
        }
        /* This thread outranks the game's, so it would run the read (and its
         * callback) before DVDReadAsyncPrio even returned; the GameCube's
         * completion comes later, from an interrupt, and callers rely on
         * returning first. */
        sceKernelDelayThread(COMPLETION_DELAY_US);
        running = fi;
        n = read_file(fi, fi->cb.addr, (s32)fi->cb.length, (s32)fi->cb.offset);
        running = NULL;
        fi->cb.transferredSize = n < 0 ? 0 : (u32)n;
        fi->cb.state = n < 0 ? DVD_STATE_FATAL_ERROR : DVD_STATE_END;
        if (fi->callback != NULL) {
            fi->callback(n, fi);
        }
    }
    return 0;
}

void DVDInit(void) {
    SceUID thread;
    if (queue_sema >= 0) {
        return;
    }
    DiskID = disc_id;
    queue_sema = sceKernelCreateSema("DVD queue", 0, 0, QUEUE_SIZE, NULL);
    thread = sceKernelCreateThread("DVD reads", run_reads, WORKER_PRIORITY, 0x4000,
                                   PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU, NULL);
    if (thread >= 0) {
        sceKernelStartThread(thread, 0, NULL);
    }
    OSReport("DVD: files from %s\n", root);
}

BOOL DVDReadAsyncPrio(DVDFileInfo *fileInfo, void *addr, s32 length, s32 offset, DVDCallback callback, s32 prio) {
    int next;
    (void)prio;
    DVDInit();
    next = (queue_tail + 1) % QUEUE_SIZE;
    if (next == queue_head) {
        OSReport("DVDReadAsyncPrio: more than %d reads queued\n", QUEUE_SIZE - 1);
        return FALSE;
    }
    fileInfo->cb.addr = addr;
    fileInfo->cb.length = (u32)length;
    fileInfo->cb.offset = (u32)offset;
    fileInfo->cb.transferredSize = 0;
    fileInfo->cb.state = DVD_STATE_BUSY;
    fileInfo->callback = callback;
    queue[queue_tail] = fileInfo;
    queue_tail = next;
    sceKernelSignalSema(queue_sema, 1);
    return TRUE;
}

/* Drops a read that has not started; one in progress finishes. */
s32 DVDCancel(volatile DVDCommandBlock *block) {
    int i;
    for (i = queue_head; i != queue_tail; i = (i + 1) % QUEUE_SIZE) {
        if (queue[i] != NULL && &queue[i]->cb == block) {
            queue[i] = NULL;
            block->state = DVD_STATE_CANCELED;
            return 0;
        }
    }
    if (running != NULL && &running->cb == block) {
        while (running != NULL && &running->cb == block) {
            sceKernelDelayThread(100);
        }
    }
    return 0;
}

s32 DVDGetCommandBlockStatus(const DVDCommandBlock *block) {
    return block->state;
}

s32 DVDGetTransferredSize(DVDFileInfo *fileInfo) {
    return (s32)fileInfo->cb.transferredSize;
}

s32 DVDGetDriveStatus(void) {
    return (queue_head != queue_tail || running != NULL) ? DVD_STATE_BUSY : DVD_STATE_END;
}

BOOL DVDCheckDisk(void) {
    return TRUE;
}

DVDDiskID *DVDGetCurrentDiskID(void) {
    return &DiskID;
}
