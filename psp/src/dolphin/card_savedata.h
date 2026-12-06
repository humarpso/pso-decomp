/* The memory card image in the PSP's save data (card_savedata.c). Each call
 * shows the system's savedata dialog over the game and returns once it is
 * gone: 0 on success, 1 when the player cancelled, or the utility's error. */

#ifndef PSP_CARD_SAVEDATA_H
#define PSP_CARD_SAVEDATA_H

#include <dolphin/types.h>

/* The player picks a saved card; its image is read into buf. */
int psp_card_save_pick(void *buf, u32 buf_size, u32 *size, char slot[20]);
/* The player picks where a new card goes; the image is saved there. */
int psp_card_save_create(const void *buf, u32 size, char slot[20], const char *detail);
/* Saves the image over the card in slot, without a list. */
int psp_card_save_write(const char *slot, const void *buf, u32 size, const char *detail);

/* A save of the port's own, save_name (up to 19 characters), holding one
 * file of up to buf_size bytes; the same results. */
int psp_savedata_read(const char *save_name, void *buf, u32 buf_size, u32 *size);
int psp_savedata_write(const char *save_name, const void *buf, u32 size, const char *title, const char *detail);

#endif
