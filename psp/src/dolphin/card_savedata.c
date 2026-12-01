/* The memory card image (card.c) in the PSP's save data, through the system
 * savedata utility, as the PSPSDK sample does (src/samples/savedata/utility):
 * one save per card, named PSO_DISC_ID + "CARDn", holding the image as
 * DATA.BIN. The player picks the card in the system's list when the game
 * first mounts slot A (LISTLOAD), or a place for a new one (LISTSAVE); later
 * saves go to the same one without a list (AUTOSAVE). */

#include <stdio.h>
#include <string.h>

#include <psputility.h>

#include "psp_dialog.h"

#include <dolphin/types.h>

#include "card_savedata.h"

#ifndef PSO_DISC_ID
#define PSO_DISC_ID "ULUS99999"
#endif

void psp_gx_run_dialog(int (*step)(void *), void *context); /* gx.c */

static char save_names[][20] = {"CARD0", "CARD1", "CARD2", "CARD3", "CARD4", ""};

static PspUtilitySavedataListSaveNewData new_card;
static char new_card_title[] = "New memory card";

static void init_param(SceUtilitySavedataParam *p, int mode, void *buf, u32 buf_size, u32 size) {
    memset(p, 0, sizeof(*p));
    psp_dialog_init_common(&p->base, sizeof(*p)); /* system language and confirm button */
    p->mode = (PspUtilitySavedataMode)mode;
    p->overwrite = 1;
    strcpy(p->gameName, PSO_DISC_ID);
    strcpy(p->saveName, save_names[0]);
    p->saveNameList = save_names;
    strcpy(p->fileName, "DATA.BIN");
    p->dataBuf = buf;
    p->dataBufSize = buf_size;
    p->dataSize = size;
    p->focus = PSP_UTILITY_SAVEDATA_FOCUS_LATEST;
}

static void describe(SceUtilitySavedataParam *p, const char *slot, const char *detail) {
    snprintf(p->sfoParam.title, sizeof(p->sfoParam.title), "Phantasy Star Online Episode I & II Plus");
    snprintf(p->sfoParam.savedataTitle, sizeof(p->sfoParam.savedataTitle), "Memory card %s",
             slot[0] ? slot + 4 : "");
    snprintf(p->sfoParam.detail, sizeof(p->sfoParam.detail), "%s", detail);
    p->sfoParam.parentalLevel = 1;
}

/* The status loop of the sample's ShowSaveDialog, one step per frame. */
static int step(void *context) {
    (void)context;
    switch (sceUtilitySavedataGetStatus()) {
    case PSP_UTILITY_DIALOG_VISIBLE:
        sceUtilitySavedataUpdate(1);
        return 1;
    case PSP_UTILITY_DIALOG_QUIT:
        sceUtilitySavedataShutdownStart();
        return 1;
    case PSP_UTILITY_DIALOG_FINISHED:
    case PSP_UTILITY_DIALOG_NONE:
        return 0;
    default: /* starting */
        return 1;
    }
}

static int run(SceUtilitySavedataParam *p) {
    int rc = sceUtilitySavedataInitStart(p);
    if (rc < 0) {
        printf("card: savedata utility did not start (%08x)\n", rc);
        return rc;
    }
    psp_gx_run_dialog(step, NULL);
    return p->base.result;
}

int psp_card_save_pick(void *buf, u32 buf_size, u32 *size, char slot[20]) {
    SceUtilitySavedataParam p;
    int rc;
    init_param(&p, PSP_UTILITY_SAVEDATA_LISTLOAD, buf, buf_size, buf_size);
    rc = run(&p);
    printf("card: list load -> %08x (%s)\n", rc, p.saveName);
    if (rc != 0) {
        return rc;
    }
    *size = p.dataSize;
    strncpy(slot, p.saveName, 20);
    return 0;
}

int psp_card_save_create(const void *buf, u32 size, char slot[20], const char *detail) {
    SceUtilitySavedataParam p;
    int rc;
    init_param(&p, PSP_UTILITY_SAVEDATA_LISTSAVE, (void *)buf, size, size);
    describe(&p, "", detail);
    new_card.title = new_card_title;
    p.newData = &new_card;
    p.focus = PSP_UTILITY_SAVEDATA_FOCUS_FIRSTEMPTY;
    rc = run(&p);
    printf("card: list save -> %08x (%s)\n", rc, p.saveName);
    if (rc != 0) {
        return rc;
    }
    strncpy(slot, p.saveName, 20);
    return 0;
}

int psp_card_save_write(const char *slot, const void *buf, u32 size, const char *detail) {
    SceUtilitySavedataParam p;
    int rc;
    init_param(&p, PSP_UTILITY_SAVEDATA_AUTOSAVE, (void *)buf, size, size);
    strncpy(p.saveName, slot, sizeof(p.saveName) - 1);
    describe(&p, slot, detail);
    rc = run(&p);
    if (rc != 0) {
        printf("card: save to %s failed (%08x)\n", slot, rc);
    }
    return rc;
}
