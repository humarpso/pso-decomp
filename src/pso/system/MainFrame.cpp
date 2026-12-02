#include "pso/system/ControllerInput.h"
#include "pso/system/task/TMainTask.h"
#include "types.h"
#include "pso/render/gjSystem.h"
#include "pso/system/MainFrame.h"
#include "pso/system/main_loop.h"
#include "pso/ui/frontend/TAdSinglePlyChrSelectGC.h"
#include "pso/quest/TQuestVmDownLoadServer.h"
#include "pso/ui/keyboard/TKeyBoardControl.h"
#include "pso/network/TLobby.h"
#include "pso/ui/keyboard/SystemBootInit.h"
#include "pso/audio/SoundRequests.h"
#include "pso/system/AsyncFileRead.h"
#include "pso/ui/charcreate/CreationResourceFree.h"
#include "pso/audio/MusicControl.h"
#include "pso/ui/TCharSaveSequence.h"
#include "pso/system/MallocLoadFilePrc.h"
#ifdef __PSP__
#include "psp_profile.h"
#else
#define PSP_PROF_PUSH(name)
#define PSP_PROF_POP()
#endif

void exit_char_create_scene(void) {
    s32 *task;
    stop_audio_streams();
    task = (s32 *)&main_task;
    task = (s32 *)&main_task;
    main_task.delete_layer_children();
    free_all_resources();
    render_tick();
}
extern "C" {
void run_main_frame(void) {
    s32 *task;
    PSP_PROF_PUSH("frame: input");
    begin_gx_frame();
    update_controller_input();
    update_keyboard_input_frame();
    PSP_PROF_POP();
    task = (s32 *)&main_task;
    task = (s32 *)&main_task;
    main_task.begin_frame();
    task = (s32 *)&main_task;
    task = (s32 *)&main_task;
    PSP_PROF_PUSH("frame: run tasks");
    main_task.run_task();
    PSP_PROF_POP();
    task = (s32 *)&main_task;
    task = (s32 *)&main_task;
    PSP_PROF_PUSH("frame: render");
    main_task.render();
    PSP_PROF_POP();
    task = (s32 *)&main_task;
    task = (s32 *)&main_task;
    PSP_PROF_PUSH("frame: overlay and I/O");
    main_task.render_screen_overlay();
    process_async_file_reads();
    update_sound_request_slots();
    TAdSinglePlyChrSelectGC::run_save_load_sequence();
    PSP_PROF_POP();
    noop();
    if (static_cast<s8>(poll_reset_request()) != 0) {
        switch_to_fallback_main_phase();
    }
    if (is_ready() != 0) {
        task = NULL;
        request_main_phase(MAIN_PHASE_RESET);
    }
    PSP_PROF_PUSH("frame: end (render_tick)");
    render_tick();
    PSP_PROF_POP();
}
}
