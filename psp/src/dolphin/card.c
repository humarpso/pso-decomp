/* Dolphin SDK memory cards on the PSP: slot A is a 4 Mbit card (59 blocks of
 * 8 KB) kept in memory and saved in the PSP's save data (card_savedata.c);
 * slot B holds no card. There is no EXI device behind it: the API works on
 * the card's directory and blocks directly, with the SDK's rules (libs/
 * dolphin/src/card: access by game name and company, file name matching,
 * the result codes) so the game sees what a real card would give it.
 *
 * The image: one system block (header, then the 127-entry directory), then
 * the data blocks. Files take consecutive blocks; deleting one moves the
 * later ones down. Every call completes at once: an Async call returns
 * CARD_RESULT_READY (or its error) and CARDGetResultCode has the outcome,
 * which is how the game polls. Changes are saved once the game has stopped
 * writing for a moment (psp_card_frame, called every frame). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dolphin/os.h>
#include <dolphin/dvd.h>
#include <dolphin/card.h>

#include "card_savedata.h"

#define SECTOR_SIZE 0x2000
#define MEM_SIZE_MBIT 4
#define USER_BLOCKS 59
#define IMAGE_BYTES ((1 + USER_BLOCKS) * SECTOR_SIZE)
#define SAVE_IDLE_FRAMES 20

typedef struct {
    char magic[8]; /* "PSOCARD1" */
    u32 used_blocks;
    u32 pad;
    u64 serial;
    u8 reserved[8];
    CARDDir dir[CARD_MAX_FILE];
} CardSystemBlock;

typedef char CardSystemBlockFits[sizeof(CardSystemBlock) <= SECTOR_SIZE ? 1 : -1];

static u8 *image;           /* IMAGE_BYTES: system block, then the data blocks */
static char slot_name[20];  /* the PSP save holding the card, "" before the first mount */
static BOOL mounted;
static BOOL dirty;
static int idle_frames;
static s32 result_code[2] = {CARD_RESULT_NOCARD, CARD_RESULT_NOCARD};
static const DVDDiskID *disk_id[2];

static CardSystemBlock *sys(void) { return (CardSystemBlock *)image; }
static u8 *block(u16 n) { return image + SECTOR_SIZE * (1 + n); }

static void format_image(void) {
    CardSystemBlock *s = sys();
    memset(image, 0, IMAGE_BYTES);
    memcpy(s->magic, "PSOCARD1", 8);
    memset(s->dir, 0xFF, sizeof(s->dir));
    s->serial = ((u64)OSGetTime() << 16) ^ (u64)(u32)rand() << 32 ^ (u32)rand();
}

static BOOL image_valid(u32 size) {
    CardSystemBlock *s = sys();
    return size >= SECTOR_SIZE && memcmp(s->magic, "PSOCARD1", 8) == 0 && s->used_blocks <= USER_BLOCKS &&
           size >= SECTOR_SIZE * (1 + s->used_blocks);
}

static u32 image_size(void) { return SECTOR_SIZE * (1 + sys()->used_blocks); }

static void changed(void) {
    dirty = TRUE;
    idle_frames = 0;
}

static u32 card_time(void) { return (u32)OSTicksToSeconds(OSGetTime()); }

/* What the PSP's save list shows for the card: the files on it. */
static void describe(char *out, size_t size) {
    int i, n = 0;
    size_t used = 0;
    out[0] = 0;
    for (i = 0; i < CARD_MAX_FILE && used + 40 < size; i++) {
        const CARDDir *e = &sys()->dir[i];
        if (e->gameName[0] == 0xFF) {
            continue;
        }
        used += (size_t)snprintf(out + used, size - used, "%s%.32s (%u blocks)", n ? "\n" : "", e->fileName,
                                 (unsigned)e->length);
        n++;
    }
    if (n == 0) {
        snprintf(out, size, "Empty memory card");
    }
}

static void save_now(void) {
    char detail[0x400];
    describe(detail, sizeof(detail));
    if (psp_card_save_write(slot_name, image, image_size(), detail) == 0) {
        dirty = FALSE;
    }
}

void psp_card_frame(void) {
    if (dirty && slot_name[0] && ++idle_frames >= SAVE_IDLE_FRAMES) {
        save_now();
        idle_frames = 0;
    }
}

/* ---------------------------------------------------------------------------
 * The SDK's directory rules (CARDOpen.c, CARDCreate.c)
 * ------------------------------------------------------------------------- */

static s32 check_chan(s32 chan) {
    if (chan < 0 || chan >= 2) {
        return CARD_RESULT_FATAL_ERROR;
    }
    if (chan != 0 || image == NULL) {
        return CARD_RESULT_NOCARD;
    }
    if (!mounted) {
        return CARD_RESULT_NOCARD;
    }
    return CARD_RESULT_READY;
}

static BOOL same_game(const CARDDir *e, s32 chan) {
    return memcmp(e->gameName, disk_id[chan]->gameName, 4) == 0 && memcmp(e->company, disk_id[chan]->company, 2) == 0;
}

static s32 access(const CARDDir *e, s32 chan) {
    if (e->gameName[0] == 0xFF) {
        return CARD_RESULT_NOFILE;
    }
    return same_game(e, chan) ? CARD_RESULT_READY : CARD_RESULT_NOPERM;
}

static s32 is_public(const CARDDir *e) {
    if (e->gameName[0] == 0xFF) {
        return CARD_RESULT_NOFILE;
    }
    return (e->permission & CARD_ATTR_PUBLIC) ? CARD_RESULT_READY : CARD_RESULT_NOPERM;
}

static BOOL name_matches(const CARDDir *e, const char *name) {
    const char *a = (const char *)e->fileName;
    int n = CARD_FILENAME_MAX;
    while (--n >= 0) {
        char c1 = *a++, c2 = *name++;
        if (c1 != c2) {
            return FALSE;
        }
        if (c2 == '\0') {
            return TRUE;
        }
    }
    return *name == '\0';
}

static s32 find_file(s32 chan, const char *name, s32 *file_no) {
    s32 i;
    for (i = 0; i < CARD_MAX_FILE; i++) {
        const CARDDir *e = &sys()->dir[i];
        if (access(e, chan) >= 0 && name_matches(e, name)) {
            *file_no = i;
            return CARD_RESULT_READY;
        }
    }
    return CARD_RESULT_NOFILE;
}

static s32 finish(s32 chan, s32 result, CARDCallback callback) {
    result_code[chan] = result;
    if (callback != NULL) {
        callback(chan, result);
    }
    return result;
}

/* Starts an Async call that completed: CARDGetResultCode has its result. */
static s32 complete(s32 chan, s32 result, CARDCallback callback) {
    finish(chan, result, callback);
    return CARD_RESULT_READY;
}

/* ---------------------------------------------------------------------------
 * The card
 * ------------------------------------------------------------------------- */

void CARDInit(void) {
    if (image == NULL) {
        image = (u8 *)malloc(IMAGE_BYTES);
        if (image == NULL) {
            printf("card: no memory for the card image\n");
            return;
        }
        format_image();
    }
    disk_id[0] = disk_id[1] = DVDGetCurrentDiskID();
}

BOOL CARDProbe(s32 chan) { return chan == 0 && image != NULL; }

s32 CARDProbeEx(s32 chan, s32 *memSize, s32 *sectorSize) {
    if (chan < 0 || chan >= 2) {
        return CARD_RESULT_FATAL_ERROR;
    }
    if (chan != 0 || image == NULL) {
        return CARD_RESULT_NOCARD;
    }
    if (memSize) {
        *memSize = MEM_SIZE_MBIT;
    }
    if (sectorSize) {
        *sectorSize = SECTOR_SIZE;
    }
    return CARD_RESULT_READY;
}

/* The first mount asks the player for the card: an existing one from the PSP's
 * save list, or a place for a new, empty one. */
static s32 choose_card(void) {
    u32 size = 0;
    char detail[0x400];
    int rc = psp_card_save_pick(image, IMAGE_BYTES, &size, slot_name);
    if (rc == 0 && image_valid(size)) {
        printf("card: slot A is %s (%u blocks used)\n", slot_name, (unsigned)sys()->used_blocks);
        return CARD_RESULT_READY;
    }
    if (rc == 0) {
        printf("card: %s does not hold a card image; starting a new card\n", slot_name);
    }
    slot_name[0] = 0;
    format_image();
    describe(detail, sizeof(detail));
    if (psp_card_save_create(image, image_size(), slot_name, detail) != 0) {
        /* The game still gets the card (an empty one, in memory); its saves
         * try to write it again. A card it cannot mount, it calls damaged. */
        printf("card: could not create the save; keeping the card in memory\n");
        strcpy(slot_name, "CARD0");
        return CARD_RESULT_READY;
    }
    printf("card: new card in %s\n", slot_name);
    return CARD_RESULT_READY;
}

/* Whether the player was asked for the card (psp_card_choose_at_boot): once,
 * at boot, alone on the screen; a mount after a cancel finds no card rather
 * than asking again in the middle of the game's loading. */
static BOOL card_asked;

/* Asks the player for the card before the game loads anything (from
 * init_game_systems, once the GE is up): the system dialog runs on its own,
 * not over the game's loading screens. */
void psp_card_choose_at_boot(void) {
    if (image == NULL) {
        CARDInit();
    }
    if (image != NULL && !slot_name[0] && !card_asked) {
        card_asked = TRUE;
        choose_card();
    }
}

s32 CARDMountAsync(s32 chan, void *workArea, CARDCallback detachCallback, CARDCallback attachCallback) {
    s32 result;
    (void)workArea;
    (void)detachCallback;
    if (chan < 0 || chan >= 2) {
        return CARD_RESULT_FATAL_ERROR;
    }
    if (chan != 0 || image == NULL) {
        return complete(chan, CARD_RESULT_NOCARD, attachCallback);
    }
    if (slot_name[0]) {
        result = CARD_RESULT_READY;
    } else if (card_asked) {
        result = CARD_RESULT_NOCARD;
    } else {
        card_asked = TRUE;
        result = choose_card();
    }
    mounted = result == CARD_RESULT_READY;
    return complete(chan, result, attachCallback);
}

s32 CARDUnmount(s32 chan) {
    if (chan < 0 || chan >= 2) {
        return CARD_RESULT_FATAL_ERROR;
    }
    if (chan == 0) {
        if (dirty && slot_name[0]) {
            save_now();
        }
        mounted = FALSE;
    }
    result_code[chan] = CARD_RESULT_NOCARD;
    return CARD_RESULT_READY;
}

s32 CARDGetResultCode(s32 chan) {
    if (chan < 0 || chan >= 2) {
        return CARD_RESULT_FATAL_ERROR;
    }
    return result_code[chan];
}

s32 CARDCheckAsync(s32 chan, CARDCallback callback) {
    s32 r = check_chan(chan);
    if (r == CARD_RESULT_FATAL_ERROR) {
        return r;
    }
    return complete(chan, r, callback);
}

s32 CARDCheck(s32 chan) {
    s32 r = check_chan(chan);
    if (r != CARD_RESULT_FATAL_ERROR) {
        result_code[chan] = r;
    }
    return r;
}

s32 CARDFormatAsync(s32 chan, CARDCallback callback) {
    s32 r = check_chan(chan);
    if (r < 0) {
        return r == CARD_RESULT_FATAL_ERROR ? r : complete(chan, r, callback);
    }
    {
        u64 serial = sys()->serial;
        format_image();
        sys()->serial = serial;
    }
    changed();
    return complete(chan, CARD_RESULT_READY, callback);
}

s32 CARDGetSectorSize(s32 chan, u32 *size) {
    s32 r = check_chan(chan);
    if (r < 0) {
        return r;
    }
    *size = SECTOR_SIZE;
    return CARD_RESULT_READY;
}

s32 CARDFreeBlocks(s32 chan, s32 *byteNotUsed, s32 *filesNotUsed) {
    s32 r = check_chan(chan), i;
    if (r < 0) {
        return r;
    }
    if (byteNotUsed) {
        *byteNotUsed = (s32)(SECTOR_SIZE * (USER_BLOCKS - sys()->used_blocks));
    }
    if (filesNotUsed) {
        *filesNotUsed = 0;
        for (i = 0; i < CARD_MAX_FILE; i++) {
            if (sys()->dir[i].fileName[0] == 0xFF) {
                ++*filesNotUsed;
            }
        }
    }
    return CARD_RESULT_READY;
}

s32 CARDGetSerialNo(s32 chan, u64 *serialNo) {
    s32 r = check_chan(chan);
    if (r < 0) {
        return r;
    }
    *serialNo = sys()->serial;
    return CARD_RESULT_READY;
}

s32 CARDGetUniqueCode(s32 chan, u64 *uniqueCode) {
    s32 r = check_chan(chan);
    if (r < 0) {
        return r;
    }
    *uniqueCode = sys()->serial;
    return CARD_RESULT_READY;
}

const DVDDiskID *CARDGetDiskID(s32 chan) {
    if (chan < 0 || chan >= 2) {
        return NULL;
    }
    if (disk_id[chan] == NULL) {
        disk_id[chan] = DVDGetCurrentDiskID();
    }
    return disk_id[chan];
}

s32 CARDSetDiskID(s32 chan, const DVDDiskID *diskID) {
    if (chan < 0 || chan >= 2) {
        return CARD_RESULT_FATAL_ERROR;
    }
    disk_id[chan] = diskID != NULL ? diskID : DVDGetCurrentDiskID();
    return CARD_RESULT_READY;
}

/* ---------------------------------------------------------------------------
 * Files
 * ------------------------------------------------------------------------- */

s32 CARDOpen(s32 chan, const char *fileName, CARDFileInfo *fileInfo) {
    s32 r = check_chan(chan), file_no;
    if (r < 0) {
        return r;
    }
    fileInfo->chan = -1;
    r = find_file(chan, fileName, &file_no);
    if (r < 0) {
        return r;
    }
    fileInfo->chan = chan;
    fileInfo->fileNo = file_no;
    fileInfo->offset = 0;
    fileInfo->length = 0;
    fileInfo->iBlock = sys()->dir[file_no].startBlock;
    return CARD_RESULT_READY;
}

s32 CARDClose(CARDFileInfo *fileInfo) {
    if (fileInfo->chan < 0 || fileInfo->chan >= 2) {
        return CARD_RESULT_NOFILE;
    }
    fileInfo->chan = -1;
    return CARD_RESULT_READY;
}

s32 CARDCreateAsync(s32 chan, const char *fileName, u32 size, CARDFileInfo *fileInfo, CARDCallback callback) {
    s32 r, i, free_no = -1;
    u16 blocks;
    CARDDir *e;
    if (strlen(fileName) > (u32)CARD_FILENAME_MAX) {
        return CARD_RESULT_NAMETOOLONG;
    }
    r = check_chan(chan);
    if (r < 0) {
        return r;
    }
    if (size == 0 || size % SECTOR_SIZE != 0) {
        return CARD_RESULT_FATAL_ERROR;
    }
    for (i = 0; i < CARD_MAX_FILE; i++) {
        e = &sys()->dir[i];
        if (e->gameName[0] == 0xFF) {
            if (free_no < 0) {
                free_no = i;
            }
        } else if (same_game(e, chan) && name_matches(e, fileName)) {
            return finish(chan, CARD_RESULT_EXIST, NULL);
        }
    }
    if (free_no < 0) {
        return finish(chan, CARD_RESULT_NOENT, NULL);
    }
    blocks = (u16)(size / SECTOR_SIZE);
    if (sys()->used_blocks + blocks > USER_BLOCKS) {
        return finish(chan, CARD_RESULT_INSSPACE, NULL);
    }
    e = &sys()->dir[free_no];
    memset(e, 0, sizeof(*e));
    memcpy(e->gameName, disk_id[chan]->gameName, 4);
    memcpy(e->company, disk_id[chan]->company, 2);
    strncpy((char *)e->fileName, fileName, CARD_FILENAME_MAX);
    e->time = card_time();
    /* CreateCallbackFat's defaults */
    e->iconAddr = 0xFFFFFFFF;
    e->iconSpeed = CARD_STAT_SPEED_FAST;
    e->commentAddr = 0xFFFFFFFF;
    e->permission = CARD_ATTR_PUBLIC;
    e->startBlock = (u16)sys()->used_blocks;
    e->length = blocks;
    memset(block(e->startBlock), 0, (u32)blocks * SECTOR_SIZE);
    sys()->used_blocks += blocks;
    fileInfo->chan = chan;
    fileInfo->fileNo = free_no;
    fileInfo->offset = 0;
    fileInfo->length = 0;
    fileInfo->iBlock = e->startBlock;
    changed();
    return complete(chan, CARD_RESULT_READY, callback);
}

s32 CARDCreate(s32 chan, const char *fileName, u32 size, CARDFileInfo *fileInfo) {
    s32 r = CARDCreateAsync(chan, fileName, size, fileInfo, NULL);
    return r < 0 ? r : result_code[chan];
}

static void remove_file(s32 file_no) {
    CARDDir *e = &sys()->dir[file_no];
    u16 start = e->startBlock, length = e->length;
    u32 after = sys()->used_blocks - start - length;
    s32 i;
    memmove(block(start), block((u16)(start + length)), after * SECTOR_SIZE);
    sys()->used_blocks -= length;
    memset(e, 0xFF, sizeof(*e));
    for (i = 0; i < CARD_MAX_FILE; i++) {
        CARDDir *o = &sys()->dir[i];
        if (o->gameName[0] != 0xFF && o->startBlock > start) {
            o->startBlock = (u16)(o->startBlock - length);
        }
    }
}

s32 CARDDeleteAsync(s32 chan, const char *fileName, CARDCallback callback) {
    s32 r = check_chan(chan), file_no;
    if (r < 0) {
        return r;
    }
    r = find_file(chan, fileName, &file_no);
    if (r < 0) {
        return finish(chan, r, NULL);
    }
    remove_file(file_no);
    changed();
    return complete(chan, CARD_RESULT_READY, callback);
}

s32 CARDDelete(s32 chan, const char *fileName) {
    s32 r = CARDDeleteAsync(chan, fileName, NULL);
    return r < 0 ? r : result_code[chan];
}

s32 CARDRenameAsync(s32 chan, const char *oldName, const char *newName, CARDCallback callback) {
    s32 r, i, old_no = -1, new_no = -1;
    CARDDir *e;
    if ((u8)oldName[0] == 0xFF || (u8)newName[0] == 0xFF || oldName[0] == 0 || newName[0] == 0) {
        return CARD_RESULT_FATAL_ERROR;
    }
    if (strlen(oldName) > (u32)CARD_FILENAME_MAX || strlen(newName) > (u32)CARD_FILENAME_MAX) {
        return CARD_RESULT_NAMETOOLONG;
    }
    r = check_chan(chan);
    if (r < 0) {
        return r;
    }
    for (i = 0; i < CARD_MAX_FILE; i++) {
        e = &sys()->dir[i];
        if (e->gameName[0] == 0xFF || !same_game(e, chan)) {
            continue;
        }
        if (name_matches(e, oldName)) {
            old_no = i;
        }
        if (name_matches(e, newName)) {
            new_no = i;
        }
    }
    if (old_no < 0) {
        return finish(chan, CARD_RESULT_NOFILE, NULL);
    }
    if (new_no >= 0) {
        return finish(chan, CARD_RESULT_EXIST, NULL);
    }
    e = &sys()->dir[old_no];
    strncpy((char *)e->fileName, newName, CARD_FILENAME_MAX);
    e->time = card_time();
    changed();
    return complete(chan, CARD_RESULT_READY, callback);
}

/* Read and write: within the file (CARDRead.c and CARDWrite.c check the same). */
static s32 file_range(CARDFileInfo *info, s32 length, s32 offset, CARDDir **out) {
    s32 r;
    CARDDir *e;
    if (info->chan < 0 || info->chan >= 2 || info->fileNo < 0 || info->fileNo >= CARD_MAX_FILE) {
        return CARD_RESULT_FATAL_ERROR;
    }
    r = check_chan(info->chan);
    if (r < 0) {
        return r;
    }
    e = &sys()->dir[info->fileNo];
    if (e->gameName[0] == 0xFF) {
        return CARD_RESULT_NOFILE;
    }
    if (offset < 0 || length < 0 || (u32)(offset + length) > (u32)e->length * SECTOR_SIZE) {
        return CARD_RESULT_LIMIT;
    }
    *out = e;
    return CARD_RESULT_READY;
}

s32 CARDReadAsync(CARDFileInfo *fileInfo, void *buf, s32 length, s32 offset, CARDCallback callback) {
    CARDDir *e;
    s32 r = file_range(fileInfo, length, offset, &e);
    if (r < 0) {
        return r;
    }
    memcpy(buf, block(e->startBlock) + offset, (u32)length);
    fileInfo->offset = offset + length;
    return complete(fileInfo->chan, CARD_RESULT_READY, callback);
}

s32 CARDWriteAsync(CARDFileInfo *fileInfo, const void *buf, s32 length, s32 offset, CARDCallback callback) {
    CARDDir *e;
    s32 r = file_range(fileInfo, length, offset, &e);
    if (r < 0) {
        return r;
    }
    memcpy(block(e->startBlock) + offset, buf, (u32)length);
    fileInfo->offset = offset + length;
    e->time = card_time();
    changed();
    return complete(fileInfo->chan, CARD_RESULT_READY, callback);
}

/* ---------------------------------------------------------------------------
 * Status (CARDStat.c)
 * ------------------------------------------------------------------------- */

static void update_icon_offsets(const CARDDir *e, CARDStat *stat) {
    u32 offset = e->iconAddr;
    BOOL icon_tlut = FALSE;
    int i;
    if (offset == 0xFFFFFFFF) {
        stat->bannerFormat = 0;
        stat->iconFormat = 0;
        stat->iconSpeed = 0;
        offset = 0;
    }
    switch (CARDGetBannerFormat(e)) {
    case CARD_STAT_BANNER_C8:
        stat->offsetBanner = offset;
        offset += CARD_BANNER_WIDTH * CARD_BANNER_HEIGHT;
        stat->offsetBannerTlut = offset;
        offset += 2 * 256;
        break;
    case CARD_STAT_BANNER_RGB5A3:
        stat->offsetBanner = offset;
        offset += 2 * CARD_BANNER_WIDTH * CARD_BANNER_HEIGHT;
        stat->offsetBannerTlut = 0xFFFFFFFF;
        break;
    default:
        stat->offsetBanner = 0xFFFFFFFF;
        stat->offsetBannerTlut = 0xFFFFFFFF;
        break;
    }
    for (i = 0; i < CARD_ICON_MAX; ++i) {
        switch (CARDGetIconFormat(e, i)) {
        case CARD_STAT_ICON_C8:
            stat->offsetIcon[i] = offset;
            offset += CARD_ICON_WIDTH * CARD_ICON_HEIGHT;
            icon_tlut = TRUE;
            break;
        case CARD_STAT_ICON_RGB5A3:
            stat->offsetIcon[i] = offset;
            offset += 2 * CARD_ICON_WIDTH * CARD_ICON_HEIGHT;
            break;
        default:
            stat->offsetIcon[i] = 0xFFFFFFFF;
            break;
        }
    }
    if (icon_tlut) {
        stat->offsetIconTlut = offset;
        offset += 2 * 256;
    } else {
        stat->offsetIconTlut = 0xFFFFFFFF;
    }
    stat->offsetData = offset;
}

s32 CARDGetStatus(s32 chan, s32 fileNo, CARDStat *stat) {
    s32 r;
    CARDDir *e;
    if (fileNo < 0 || fileNo >= CARD_MAX_FILE) {
        return CARD_RESULT_FATAL_ERROR;
    }
    r = check_chan(chan);
    if (r < 0) {
        return r;
    }
    e = &sys()->dir[fileNo];
    r = access(e, chan);
    if (r == CARD_RESULT_NOPERM) {
        r = is_public(e);
    }
    if (r >= 0) {
        memcpy(stat->gameName, e->gameName, 4);
        memcpy(stat->company, e->company, 2);
        stat->length = (u32)e->length * SECTOR_SIZE;
        memcpy(stat->fileName, e->fileName, CARD_FILENAME_MAX);
        stat->time = e->time;
        stat->bannerFormat = e->bannerFormat;
        stat->iconAddr = e->iconAddr;
        stat->iconFormat = e->iconFormat;
        stat->iconSpeed = e->iconSpeed;
        stat->commentAddr = e->commentAddr;
        update_icon_offsets(e, stat);
    }
    return r;
}

s32 CARDSetStatusAsync(s32 chan, s32 fileNo, CARDStat *stat, CARDCallback callback) {
    s32 r;
    CARDDir *e;
    if (fileNo < 0 || fileNo >= CARD_MAX_FILE || (stat->iconAddr != 0xFFFFFFFF && stat->iconAddr >= CARD_READ_SIZE) ||
        (stat->commentAddr != 0xFFFFFFFF &&
         stat->commentAddr % CARD_SYSTEM_BLOCK_SIZE > CARD_SYSTEM_BLOCK_SIZE - CARD_COMMENT_SIZE)) {
        return CARD_RESULT_FATAL_ERROR;
    }
    r = check_chan(chan);
    if (r < 0) {
        return r;
    }
    e = &sys()->dir[fileNo];
    r = access(e, chan);
    if (r < 0) {
        return finish(chan, r, NULL);
    }
    e->bannerFormat = stat->bannerFormat;
    e->iconAddr = stat->iconAddr;
    e->iconFormat = stat->iconFormat;
    e->iconSpeed = stat->iconSpeed;
    e->commentAddr = stat->commentAddr;
    update_icon_offsets(e, stat);
    if (e->iconAddr == 0xFFFFFFFF) {
        e->iconSpeed = (u16)((e->iconSpeed & ~CARD_STAT_SPEED_MASK) | CARD_STAT_SPEED_FAST);
    }
    e->time = card_time();
    changed();
    return complete(chan, CARD_RESULT_READY, callback);
}

s32 CARDSetStatus(s32 chan, s32 fileNo, CARDStat *stat) {
    s32 r = CARDSetStatusAsync(chan, fileNo, stat, NULL);
    return r < 0 ? r : result_code[chan];
}

s32 CARDSetAttributesAsync(s32 chan, s32 fileNo, u8 attr, CARDCallback callback) {
    s32 r;
    CARDDir *e;
    if (fileNo < 0 || fileNo >= CARD_MAX_FILE) {
        return CARD_RESULT_FATAL_ERROR;
    }
    r = check_chan(chan);
    if (r < 0) {
        return r;
    }
    e = &sys()->dir[fileNo];
    r = access(e, chan);
    if (r < 0) {
        return finish(chan, r, NULL);
    }
    e->permission = attr;
    e->time = card_time();
    changed();
    return complete(chan, CARD_RESULT_READY, callback);
}

s32 CARDSetAttributes(s32 chan, s32 fileNo, u8 attr) {
    s32 r = CARDSetAttributesAsync(chan, fileNo, attr, NULL);
    return r < 0 ? r : result_code[chan];
}
