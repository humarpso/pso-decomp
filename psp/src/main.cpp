// PSP entry point. Sets up the HOME-button exit callback, then runs the game's
// main(), which the build renames to pso_main.

#include <psppower.h>
#include <pspsdk.h>
#include <stdio.h>

#include <pspkernel.h>

PSP_MODULE_INFO("PSO", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
// The C library's heap: 2 MB for libc and small allocations. The large blocks
// (the arena, ARAM, the GE's vertices) are kernel memory blocks (dolphin/os.c).
PSP_HEAP_SIZE_KB(768); // peak 583 KB: the 480 KB card image, codec buffers, newlib

void pso_main();
extern "C" void psp_dvd_set_boot_path(const char *path); // dolphin/dvd.c
extern "C" void psp_trace_start(void);                    // trace.c

static int exit_callback(int, int, void *) {
    sceKernelExitGame();
    return 0;
}

static int callback_thread(SceSize, void *) {
    int id = sceKernelCreateCallback("Exit Callback", exit_callback, NULL);
    sceKernelRegisterExitCallback(id);
    sceKernelSleepThreadCB();
    return 0;
}

int main(int argc, char **argv) {
    pspSdkDisableFPUExceptions(); /* NaN and overflow give NaN and infinity, as on the GameCube, instead of trapping */
    printf("main: start (%s)\n", argc > 0 ? argv[0] : "?");
    int thread = sceKernelCreateThread("exit_callback", callback_thread, 0x11, 0xFA0, 0, NULL);
    if (thread >= 0) {
        sceKernelStartThread(thread, 0, NULL);
    }
    /* The PSP starts a game at 222 MHz (CPU) and 111 MHz (bus, which the GE
     * runs at); full speed is 333/166, as commercial games set it. */
    int clock = scePowerSetClockFrequency(333, 333, 166);
    printf("main: clock %d/%d MHz (%d)\n", scePowerGetCpuClockFrequencyInt(), scePowerGetBusClockFrequencyInt(), clock);
    psp_dvd_set_boot_path(argc > 0 ? argv[0] : NULL);
#ifdef PSO_PSP_TRACE
    psp_trace_start();
#endif
    printf("main: entering the game\n");
    pso_main();
    printf("main: the game returned\n");
    sceKernelExitGame();
    return 0;
}
