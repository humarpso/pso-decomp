/* The memory card image (card.c) in the PSP's save data, through the system
 * savedata utility, as the PSPSDK sample does (src/samples/savedata/utility):
 * one save per card, named PSO_DISC_ID + "CARDn", holding the image as
 * DATA.BIN. The card is CARD0: loaded at boot (AUTOLOAD), or created empty
 * when there is none; saves go to it (AUTOSAVE). */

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

static const char save_key[16] = {'P', 'S', 'O', '-', 'E', 'P', '1', '&', '2', '-', 'G', 'C', '-', 'P', 'S', 'P'};
static char save_names[][20] = {"CARD0", "CARD1", "CARD2", "CARD3", "CARD4", ""};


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
    /* Real firmware refuses a save without an encryption key ("invalid
     * parameter", 0x80110388; PPSSPP lets it through). Any fixed 16 bytes
     * do, the same for loading; the PSPSDK sample sets one too. */
    memcpy(p->key, save_key, sizeof(p->key));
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

/* The card is always the save CARD0 (AUTOLOAD, AUTOSAVE: no list to pick
 * from). The list dialogs (LISTLOAD, LISTSAVE) answered "invalid parameter"
 * (0x80110308, 0x80110388) on a real PSP, which PPSSPP lets through. */
int psp_card_save_pick(void *buf, u32 buf_size, u32 *size, char slot[20]) {
    SceUtilitySavedataParam p;
    int rc;
    init_param(&p, PSP_UTILITY_SAVEDATA_AUTOLOAD, buf, buf_size, buf_size);
    rc = run(&p);
    printf("card: load %s -> %08x%s\n", p.saveName, rc,
           rc == (int)0x80110307 ? " (no such save)" : rc == (int)0x80110308 ? " (invalid parameter)" : "");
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
    init_param(&p, PSP_UTILITY_SAVEDATA_AUTOSAVE, (void *)buf, size, size);
    describe(&p, save_names[0], detail);
    rc = run(&p);
    printf("card: create %s -> %08x%s\n", p.saveName, rc,
           rc == (int)0x80110385 ? " (no space)" : rc == (int)0x80110388 ? " (invalid parameter)" : "");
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

/* A small save of the port's own (the network settings, say), apart from the
 * card images: save_name under this game's name, holding DATA.BIN. */
int psp_savedata_read(const char *save_name, void *buf, u32 buf_size, u32 *size) {
    SceUtilitySavedataParam p;
    int rc;
    init_param(&p, PSP_UTILITY_SAVEDATA_AUTOLOAD, buf, buf_size, buf_size);
    strncpy(p.saveName, save_name, sizeof(p.saveName) - 1);
    rc = run(&p);
    printf("savedata: load %s -> %08x\n", save_name, rc);
    if (rc == 0) {
        *size = p.dataSize;
    }
    return rc;
}

int psp_savedata_write(const char *save_name, const void *buf, u32 size, const char *title, const char *detail) {
    SceUtilitySavedataParam p;
    int rc;
    init_param(&p, PSP_UTILITY_SAVEDATA_AUTOSAVE, (void *)buf, size, size);
    strncpy(p.saveName, save_name, sizeof(p.saveName) - 1);
    describe(&p, "", detail);
    snprintf(p.sfoParam.savedataTitle, sizeof(p.sfoParam.savedataTitle), "%s", title);
    rc = run(&p);
    printf("savedata: save %s -> %08x\n", save_name, rc);
    return rc;
}
