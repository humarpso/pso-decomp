// PSP entry point. Sets up the HOME-button exit callback, then runs the game's
// main(), which the build renames to pso_main.

#include <pspkernel.h>

PSP_MODULE_INFO("PSO", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
// All memory to the C library heap (the arena comes from it, psp/src/dolphin/os.c)
// but 4 MB, which the kernel needs for thread stacks and I/O.
PSP_HEAP_SIZE_KB(-4096);

void pso_main();
extern "C" void psp_dvd_set_boot_path(const char *path); // dolphin/dvd.c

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
    int thread = sceKernelCreateThread("exit_callback", callback_thread, 0x11, 0xFA0, 0, NULL);
    if (thread >= 0) {
        sceKernelStartThread(thread, 0, NULL);
    }
    psp_dvd_set_boot_path(argc > 0 ? argv[0] : NULL);
    pso_main();
    sceKernelExitGame();
    return 0;
}
