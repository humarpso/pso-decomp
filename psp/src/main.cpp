// PSP entry point. Sets up the HOME-button exit callback, then runs the game's
// main(), which the build renames to pso_main.

#include <pspkernel.h>

PSP_MODULE_INFO("PSO", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-1024);

void pso_main();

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

int main(int, char **) {
    int thread = sceKernelCreateThread("exit_callback", callback_thread, 0x11, 0xFA0, 0, NULL);
    if (thread >= 0) {
        sceKernelStartThread(thread, 0, NULL);
    }
    pso_main();
    sceKernelExitGame();
    return 0;
}
