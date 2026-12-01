/* The context the GameCube keeps in low memory (0x80003100) across DOL
 * launches: the shared memory block (connection parameters, disc error
 * messages) and the DOL to launch. On the PSP it is a static block, zeroed
 * at start, which init_shared_memory then fills. */

#include "types.h"
#include "pso/network/ModemRuntime.h"
#include "pso/system/SharedMemory.h"

static LaunchDolContext launch_dol_context_block __attribute__((aligned(32)));

extern "C" struct LaunchDolContext *get_launch_dol_context(void) {
    return &launch_dol_context_block;
}
