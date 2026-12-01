/* Dolphin SDK ARAM libraries (AR, ARQ) on the PSP. ARAM is the GameCube's
 * 16 MB of auxiliary memory, reachable only by DMA. The game reserves most
 * of it up front (MusyX's 12 MB sample pool, player motions, the item drop
 * pool, the kana-kanji dictionary, the warning screens) and fills only part.
 *
 * A PSP-1000 has 24 MB for everything, so ARAM is sparse: the game keeps the
 * whole 16 MB address space (its offsets and ARAlloc's layout are unchanged),
 * but memory backs it only in pages that have been written, carved from a
 * fixed budget reserved before the arena. Reading a page never written gives
 * zeros. When the budget runs out, writes to new pages are dropped and
 * reported: a missing sound, not a crash. The high-water mark is reported as
 * it grows, which shows what the budget has to hold.
 *
 * A DMA is a copy that completes at once. Main-memory addresses may come as
 * pointers or as GameCube physical addresses (the pointer minus 0x80000000,
 * OSCachedToPhysical); both are taken. */

#include <malloc.h>
#include <string.h>

#include <dolphin/ar.h>
#include <dolphin/os.h>

void *psp_alloc_block(const char *name, u32 size, u32 align); /* os.c */

#define ARAM_SIZE (16u << 20)          /* the address space the game sees */
#define ARAM_BUDGET (2u << 20)         /* the memory that backs it (MusyX samples are not here: audio/musyx_sas.c) */
#define ARAM_RESERVED 0x4000           /* the SDK keeps the first 16 KB */
#define PAGE_SHIFT 14                  /* 16 KB pages */
#define PAGE_SIZE (1u << PAGE_SHIFT)
#define PAGE_COUNT (ARAM_SIZE >> PAGE_SHIFT)
#define BUDGET_PAGES (ARAM_BUDGET >> PAGE_SHIFT)

static u8 *pool;                       /* BUDGET_PAGES pages */
static u8 *pages[PAGE_COUNT];          /* the page backing each 16 KB of ARAM, or NULL */
static u16 free_pages[BUDGET_PAGES];
static u32 free_count;
static u32 used_peak;
static BOOL budget_reported;

static u32 aram_next;                  /* ARAlloc's bump pointer */
static u32 *alloc_stack;               /* ARInit's stack of allocation sizes, for ARFree */
static u32 alloc_capacity, alloc_count;

/* Called by OSInit before the arena takes the free memory. */
void __ARReserveMemory(void) {
    u32 i;
    if (pool != NULL) {
        return;
    }
    pool = (u8 *)psp_alloc_block("ARAM", ARAM_BUDGET, 64);
    if (pool == NULL) {
        OSPanic(__FILE__, __LINE__, "no memory for ARAM\n");
    }
    for (i = 0; i < BUDGET_PAGES; i++) {
        free_pages[i] = (u16)(BUDGET_PAGES - 1 - i);
    }
    free_count = BUDGET_PAGES;
    OSReport("PSP ARAM: %u KB backing %u KB of address space\n", (unsigned)(ARAM_BUDGET >> 10),
             (unsigned)(ARAM_SIZE >> 10));
}

/* The page backing an ARAM address, made on first write. */
static u8 *page_for_write(u32 page) {
    if (pages[page] == NULL) {
        u32 used;
        if (free_count == 0) {
            if (!budget_reported) {
                OSReport("ARAM: budget of %u KB exhausted; writes to new pages are dropped\n",
                         (unsigned)(ARAM_BUDGET >> 10));
                budget_reported = TRUE;
            }
            return NULL;
        }
        pages[page] = pool + ((u32)free_pages[--free_count] << PAGE_SHIFT);
        memset(pages[page], 0, PAGE_SIZE);
        used = (BUDGET_PAGES - free_count) << PAGE_SHIFT;
        if (used > used_peak && (used >> 20) != (used_peak >> 20)) {
            OSReport("ARAM: %u KB in use\n", (unsigned)(used >> 10));
        }
        if (used > used_peak) {
            used_peak = used;
        }
    }
    return pages[page];
}

static void write_aram(u32 addr, const u8 *src, u32 length) {
    if (addr + length > ARAM_SIZE) {
        OSReport("ARAM write out of range: 0x%08x + 0x%x\n", (unsigned)addr, (unsigned)length);
        return;
    }
    while (length > 0) {
        u32 offset = addr & (PAGE_SIZE - 1);
        u32 n = PAGE_SIZE - offset < length ? PAGE_SIZE - offset : length;
        u8 *page = page_for_write(addr >> PAGE_SHIFT);
        if (page != NULL) {
            memcpy(page + offset, src, n);
        }
        addr += n;
        src += n;
        length -= n;
    }
}

static void read_aram(u8 *dst, u32 addr, u32 length) {
    if (addr + length > ARAM_SIZE) {
        OSReport("ARAM read out of range: 0x%08x + 0x%x\n", (unsigned)addr, (unsigned)length);
        memset(dst, 0, length);
        return;
    }
    while (length > 0) {
        u32 offset = addr & (PAGE_SIZE - 1);
        u32 n = PAGE_SIZE - offset < length ? PAGE_SIZE - offset : length;
        u8 *page = pages[addr >> PAGE_SHIFT];
        if (page != NULL) {
            memcpy(dst, page + offset, n);
        } else {
            memset(dst, 0, n);
        }
        addr += n;
        dst += n;
        length -= n;
    }
}

/* Gives the pages wholly inside [addr, addr + length) back to the budget. */
static void release_aram(u32 addr, u32 length) {
    u32 first = (addr + PAGE_SIZE - 1) >> PAGE_SHIFT;
    u32 end = (addr + length) >> PAGE_SHIFT;
    u32 page;
    for (page = first; page < end && page < PAGE_COUNT; page++) {
        if (pages[page] != NULL) {
            free_pages[free_count++] = (u16)((pages[page] - pool) >> PAGE_SHIFT);
            pages[page] = NULL;
        }
    }
}

/* A main-memory address as a pointer: GameCube physical addresses have the
 * top bit set once a PSP pointer has 0x80000000 subtracted from it. */
static u8 *mram(uaddr addr) {
    if (addr & 0x80000000u) {
        addr += 0x80000000u;
    }
    return (u8 *)addr;
}

u32 ARInit(u32 *stack_index_addr, u32 num_entries) {
    __ARReserveMemory();
    alloc_stack = stack_index_addr;
    alloc_capacity = num_entries;
    alloc_count = 0;
    aram_next = ARAM_RESERVED;
    return ARAM_RESERVED;
}

u32 ARAlloc(u32 length) {
    u32 addr = aram_next;
    if (aram_next + length > ARAM_SIZE) {
        OSReport("ARAlloc: 0x%x bytes do not fit in ARAM\n", (unsigned)length);
        return 0;
    }
    aram_next += length;
    if (alloc_stack != NULL && alloc_count < alloc_capacity) {
        alloc_stack[alloc_count++] = length;
    }
    return addr;
}

/* Frees the last allocation (and the memory behind it); returns its address
 * and stores its size. */
u32 ARFree(u32 *length) {
    u32 size = 0;
    if (alloc_stack != NULL && alloc_count > 0) {
        size = alloc_stack[--alloc_count];
        aram_next -= size;
        release_aram(aram_next, size);
    }
    if (length != NULL) {
        *length = size;
    }
    return aram_next;
}

u32 ARGetBaseAddress(void) {
    return ARAM_RESERVED;
}

u32 ARGetSize(void) {
    return ARAM_SIZE;
}

void ARQInit(void) {
}

void ARQPostRequest(ARQRequest *request, uaddr owner, u32 type, u32 priority, uaddr source, uaddr dest, u32 length,
                    ARQCallback callback) {
    request->next = NULL;
    request->owner = owner;
    request->type = type;
    request->priority = priority;
    request->source = source;
    request->dest = dest;
    request->length = length;
    request->callback = callback;
    if (type == ARQ_TYPE_MRAM_TO_ARAM) {
        write_aram(dest, mram(source), length);
    } else {
        read_aram(mram(dest), source, length);
    }
    if (callback != NULL) {
        callback((uaddr)request);
    }
}

/* Requests complete as they are posted: nothing is left to remove. */
void ARQRemoveRequest(ARQRequest *request) {
    (void)request;
}

/* The memory report (os.c): the budget and the pages written so far. */
void psp_aram_usage(u32 *budget, u32 *used) {
    *budget = ARAM_BUDGET;
    *used = (BUDGET_PAGES - free_count) << PAGE_SHIFT;
}
