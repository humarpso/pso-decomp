#pragma defer_codegen on

#include "types.h"
#include "pso/ui/window/WindowMenuFactory.h"
#include "pso/ui/window/TWindowOptionCtrl.h"
#include "pso/ui/window/TSnapshotFileSetup.h"
#include "pso/ui/frontend/TAdSinglePlyChrSelectGC.h"
#include "pso/system/save/CharacterFile.h"
#include "pso/system/TLanguage.h"
#include "pso/ui/frontend/TAdMultiChgGameModeGC.h"
#include "pso/audio/MusicUnlockFlags.h"
#include "pso/network/TLobby.h"
#include "pso/ui/window/TWindowKeyBoardSoft.h"
#include "pso/system/task/TObject.h"
#include "pso/ui/keyboard/KeyBoardMenu.h"
#include "pso/ui/window/TWindowMessage.h"
#include "pso/ui/frontend/TAdEnterSerialAccessGC.h"
#include "pso/ui/window/TWindowSubStatusDisp.h"
#include "pso/ui/window/TWindowSubComCardList.h"
#include "pso/ui/window/TWindowSnapShot.h"
#include "pso/ui/window/TWindowSoundBalance.h"
#include "pso/ui/window/TWindowSubComCard.h"
#include "pso/ui/Language.h"
#include "pso/ui/window/TWindowMenuIconLine.h"
#include "pso/ui/window/TWindowBase.h"
#include "pso/boss/derolle/TObjBoss2Tunnel_Snapshot.h"
#include "pso/ui/keyboard/SystemBootInit.h"
#include "pso/audio/MusicControl.h"
#include "pso/ui/window/TWindowMenu.h"
#include "pso/ui/window/TWindowMessageYesNo.h"
#include "pso/boss/derolle/TObjBoss2Tunnel.h"
#include "pso/ui/frontend/TAdPlayerLoadGC.h"
#include "pso/math/TMath.h"
#include "pso/system/ControllerInput.h"
#include "pso/ui/window/TWindowCheckBox.h"
#include "pso/ui/keyboard/KeyBoardMenu.h"
#include "pso/ui/window/WindowLayout.h"
#include "pso/system/SoundEffect.h"
#include "pso/audio/SoundRequests.h"
#ifdef __PSP__
#include "psp_net.h"
// The network sub-menu's PSP entries: states of run_task's past the game's own.
#define PSP_OPTION_STATE_ADDRESS 28
#define PSP_OPTION_STATE_ADDRESS_INPUT 29
#define PSP_OPTION_STATE_CONNECTION_MODE 30
#define PSP_OPTION_STATE_CONNECTION_MODE_INPUT 31
#define PSP_OPTION_STATE_DELETE_SERIAL 32
#include <dolphin/os.h>
#include <string.h>
#include "pso/ui/frontend/TAdEnterBaseGC.h"
#include "pso/ui/frontend/TAdEnterPasswordGC.h"
// The serial number view's delete entry while open, and its position.
static TWindowMenu *psp_serial_menu;
static NJS_POINT2 psp_serial_menu_position;
#include "pso/ui/keyboard/TKeyBoardControl.h"
#include "pso/network/client_id.h"
// The address entry's keyboard while open (the class has no room of its own for one).
static TKeyBoardControl *psp_address_keyboard;
// The connection mode the choice window shows.
static s32 psp_mode_choice;
#endif

// The class name opens .rodata, then the menu window positions in this order, ahead of the
// strings of the functions.
const char *TWindowOptionCtrl::class_name = "TWindowOptionCtrl";
const vec2f select_menu_window_size = {470.0f, 124.0f};
const vec2f sound_mode_menu_window_size = {470.0f, 80.0f};
const vec2f option_menu_window_size = {470.0f, 80.0f};
const vec2f serial_info_window_size = {470.0f, 80.0f};


int TWindowSoundBalance::is_cancelled() { return result_flags & 0x2; }

s32 TWindowSoundBalance::get_music_gain() { return music_gain; }

s32 TWindowSoundBalance::get_sound_effect_gain() { return sound_effect_gain; }

int TWindowSoundBalance::is_active() { return this->result_flags & 0x1; }

int TWindowSnapShot::is_done() { return result_flags & 0x1; }

void TWindowMenu::clear_cancelled() { menu_flags &= ~4; }

void TWindowMenu::set_flag70_bit100() { this->menu_flags |= 0x100; }

void TWindowMenu::set_silent_cancel() { menu_flags |= 0x400; }

const char *TWindowOptionCtrl::get_saved_password() {
    return TAdSinglePlyChrSelectGC::get_instance()->password;
}

TWindowOptionCtrl::TWindowOptionCtrl(TObject *parent) : TObject(parent) {
    m_name = class_name;
    main_menu = NULL;
    sub_menu = NULL;
    confirm_menu = NULL;
    option_menu = NULL;
    sound_balance_window = NULL;
    snap_shot_window = NULL;
    yes_no_window = NULL;
    serial_info_window = NULL;
    card_format_dialog = NULL;
    player_load = new TAdPlayerLoadGC(this, 2);
    init_selection_indices();
    dial_selection = 4;
    flags = 0;
    state = 0;
}

TWindowOptionCtrl::~TWindowOptionCtrl() {
    apply_selection_change();
#ifdef __PSP__
    psp_address_keyboard = NULL; // a child of this window: destroyed with it
    if (psp_serial_menu != NULL) {
        psp_serial_menu->close();
        psp_serial_menu = NULL;
    }
#endif
    if (serial_info_window != NULL) {
        serial_info_window->close();
        serial_info_window = NULL;
    }
    if (yes_no_window != NULL) {
        yes_no_window->close();
        yes_no_window = NULL;
    }
    if (snap_shot_window != NULL) {
        snap_shot_window->close();
        snap_shot_window = NULL;
    }
    if (sound_balance_window != NULL) {
        sound_balance_window->close();
        sound_balance_window = NULL;
    }
    if (option_menu != NULL) {
        option_menu->close();
        option_menu = NULL;
    }
    if (confirm_menu != NULL) {
        confirm_menu->close();
        confirm_menu = NULL;
    }
    if (sub_menu != NULL) {
        sub_menu->close();
        sub_menu = NULL;
    }
    if (main_menu != NULL) {
        main_menu->close();
        main_menu = NULL;
    }
}

void TWindowOptionCtrl::run_task() {
    switch (state) {
    case 0:
    case 1:
        if (serial_info_window != NULL) {
            serial_info_window->close();
            serial_info_window = NULL;
        }
        if (yes_no_window != NULL) {
            yes_no_window->close();
            yes_no_window = NULL;
        }
        if (snap_shot_window != NULL) {
            snap_shot_window->close();
            snap_shot_window = NULL;
        }
        if (sound_balance_window != NULL) {
            sound_balance_window->close();
            sound_balance_window = NULL;
        }
        if (option_menu != NULL) {
            option_menu->close();
            option_menu = NULL;
        }
        if (sub_menu != NULL) {
            sub_menu->close();
            sub_menu = NULL;
        }
        if (main_menu == NULL) {
            main_menu = create_menu();
        }
        main_menu->clear_transition_flag();
        main_menu->clear_flag_and_release();
        state = 2;
    case 2:
        if (main_menu->is_cancelled()) {
            state = 27;
        } else if (main_menu->is_decided()) {
            state = main_menu->get_selected_value();
        }
        break;
    case 3:
        main_menu->open();
        if (option_menu == NULL) {
            option_menu = create_select_menu_window();
        }
        state = 4;
    case 4:
        if (option_menu->is_cancelled()) {
            state = 1;
        }
        if (handle_input(option_menu->update_selected_item()) != 0) {
            state = 1;
        }
        break;
    case 5:
        start_music_crossfade(30);
        main_menu->open();
        if (sub_menu == NULL) {
            sub_menu = create_list_window();
        }
        state = 6;
    case 6:
        if (sub_menu->is_cancelled()) {
            if (flags & 2) {
                start_music_crossfade(30);
                flags &= ~2;
                sub_menu->clear_cancelled();
            } else {
                stop_audio_streams();
                close_option_window();
                play_area_music("advr.adx");
                state = 1;
                break;
            }
        }
        if (sub_menu->is_decided()) {
            apply_and_close(sub_menu->get_selected_value());
            sub_menu->clear_flag_and_release();
        }
        break;
    case 7:
        main_menu->open();
        if (option_menu == NULL) {
            option_menu = create_sound_mode_menu();
        }
        state = 8;
    case 8:
        sound_mode = option_menu->update_selected_item();
        if (option_menu->is_cancelled()) {
            state = 1;
        }
        break;
    case 9:
        main_menu->open();
        if (sound_balance_window == NULL) {
            sound_balance_window = create_sound_balance_window();
        }
        state = 10;
    case 10:
        if (sound_balance_window->is_cancelled()) {
            s16 b = sound_balance_window->get_sound_effect_gain();
            set_sound_balance(sound_balance_window->get_music_gain(), b);
            state = 1;
        } else if (sound_balance_window->is_active()) {
            s16 b = sound_balance_window->get_sound_effect_gain();
            set_sound_balance(sound_balance_window->get_music_gain(), b);
            state = 1;
        }
        break;
    case 11:
        if (TObjBoss2Tunnel::save_snapshot() != 1) {
            state = 14;
        } else {
            save_screen_snapshot();
            state = 12;
        }
        break;
    case 12:
        if (TObjBoss2Tunnel::load_snapshot() != 0) {
            main_menu->open();
            if (snap_shot_window == NULL) {
                snap_shot_window = create_snap_shot_window();
            }
            state = 13;
        }
        break;
    case 13:
        if (snap_shot_window->is_done()) {
            state = 1;
        }
        break;
    case 14:
        if (card_format_dialog == NULL) {
            card_format_dialog = new TSnapshotFileSetup(this);
        }
        main_menu->open();
        state = 15;
    case 15: {
        s32 r = card_format_dialog->get_result();
        if (r == 1 || r == 2) {
            card_format_dialog->queue_destruction();
            card_format_dialog = NULL;
            if (r == 1) {
                state = 11;
            } else {
                state = 1;
            }
        } else if (r == 3) {
            request_main_phase(MAIN_PHASE_RESET);
        }
        break;
    }
    case 16:
        if (yes_no_window != NULL) {
            yes_no_window->close();
            yes_no_window = NULL;
        }
        if (option_menu != NULL) {
            option_menu->close();
            option_menu = NULL;
        }
        if (confirm_menu != NULL) {
            confirm_menu->close();
            confirm_menu = NULL;
        }
        if (sub_menu == NULL) {
#ifdef __PSP__
            psp_net_load_settings(); // the saved DNS gateway, for its keyboard
#endif
            sub_menu = create_sub_menu_window();
        }
        main_menu->open();
        sub_menu->clear_transition_flag();
        sub_menu->clear_flag_and_release();
        state = 17;
    case 17:
        if (sub_menu->is_cancelled()) {
            state = 1;
        } else if (sub_menu->is_decided()) {
            state = sub_menu->get_selected_value();
        }
        break;
    case 18:
        sub_menu->open();
        if (option_menu == NULL) {
            option_menu = create_udp_option_menu();
        }
        state = 19;
    case 19:
        set_udp_option(option_menu->update_selected_item());
        if (option_menu->is_cancelled()) {
            state = 16;
        }
        break;
    case 20:
    case 21:
        state = 23;
        break;
    case 22:
        if (confirm_menu->is_cancelled()) {
            state = 16;
        }
        if (confirm_menu->is_decided()) {
            state = 23;
        }
        break;
    case 23:
        if (yes_no_window == NULL) {
            switch (sub_menu->get_selected_value()) {
            case 20:
                yes_no_window = open_yes_no_window(34, 208);
                break;
            case 21:
                yes_no_window = open_yes_no_window(36, 208);
                break;
            }
        }
        sub_menu->open();
        state = 24;
    case 24:
        if (yes_no_window->is_cancelled()) {
            state = 16;
        } else if (yes_no_window->is_child_visible()) {
            if (yes_no_window->get_selected_value() == 0) {
                if (sub_menu->get_selected_value() == 20) {
                    dial_selection = 1;
                } else {
                    dial_selection = 3;
                }
                state = 27;
            } else {
                state = 16;
            }
        }
        break;
    case 25:
        if (serial_info_window == NULL) {
            serial_info_window = TWindowOptionCtrl::create_serial_info_window(TWindowOptionCtrl::get_option_entry(207), 1);
        }
        main_menu->open();
#ifdef __PSP__
        // Under the saved values, a way to delete them, so the next online
        // connection asks for them again.
        if (psp_serial_menu == NULL) {
            // Where the second-level windows open, 30 pixels lower: clear of
            // the values above it.
            psp_serial_menu_position = *TWindowOptionCtrl::get_option_entry(208);
            psp_serial_menu_position.y += 30.0f;
            psp_serial_menu = create_window_menu_default(&psp_serial_menu_position, 1);
            psp_serial_menu->add_text_entry("Delete Saved Values", 6, 1);
            psp_serial_menu->update_layout_height(470.0f);
            psp_serial_menu->align_menu_entry_positions();
        }
        psp_serial_menu->clear_transition_flag();
        psp_serial_menu->clear_flag_and_release();
#endif
        state = 26;
    case 26:
#ifdef __PSP__
        if (psp_serial_menu->is_cancelled()) {
            psp_serial_menu->close();
            psp_serial_menu = NULL;
            state = 1;
        } else if (psp_serial_menu->is_decided()) {
            psp_serial_menu->open();
            yes_no_window = TWindowMessageYesNo::create(this, 6, NULL, NULL);
            yes_no_window->open_yes_no_prompt_with_text(
                "Delete the saved serial number, access key and password?", get_window_layout_position(208), 470.0f);
            yes_no_window->set_menu_selected_index(1);
            state = PSP_OPTION_STATE_DELETE_SERIAL;
        }
#else
        if (test_pressed_buttons_packed(&controller_input_state.controllers[0], 6) ||
            test_controller_flag_4c_color(&controller_input_state.keyboard, 6)) {
            play_sound_effect(0x52F16, 0, 0, 0);
            state = 1;
        }
#endif
        break;
    case 27:
        flags |= 1;
        break;
#ifdef __PSP__
    case PSP_OPTION_STATE_ADDRESS:
        // The game's keyboard, as for a team name (TWindowMakeTeam), holding
        // the address in use.
        sub_menu->open();
        psp_address_keyboard = new TKeyBoardControl(this, PSP_NET_ADDRESS_SIZE - 1, 0, 0, local_client_id);
        psp_address_keyboard->set_sub_position((u8 *)TWindowOptionCtrl::get_option_entry(208));
        psp_address_keyboard->set_depth(38500.0f);
        psp_address_keyboard->set_composer_flag62_bit4();
        psp_address_keyboard->set_text(psp_net_address());
        state = PSP_OPTION_STATE_ADDRESS_INPUT;
    case PSP_OPTION_STATE_ADDRESS_INPUT:
        if (psp_address_keyboard->is_cancelled()) {
            psp_address_keyboard->queue_destruction();
            psp_address_keyboard = NULL;
            state = 16;
        } else if (psp_address_keyboard->is_confirmed()) {
            char *text = psp_address_keyboard->realloc_buffer();
            psp_address_keyboard->queue_destruction();
            psp_address_keyboard = NULL;
            psp_net_set_address(text);
            delete[] text;
            state = 16;
        }
        break;
    case PSP_OPTION_STATE_DELETE_SERIAL:
        if (yes_no_window->is_cancelled() || yes_no_window->is_child_visible()) {
            if (!yes_no_window->is_cancelled() && yes_no_window->get_selected_value() == 0) {
                // What the online screens skip by: the character file's copy
                // (TAdEnterSerialAccessGC, TAdEnterPasswordGC), written back
                // to the card (the options reload it when they open), and
                // what was typed this session. The frontend's frame runs the
                // write (run_save_load_sequence); leaving the options waits
                // for it (TAdDialingSelectGC).
                clear_state();
                if (!TAdSinglePlyChrSelectGC::encrypt_save_and_write()) {
                    OSReport("options: the cleared serial number was not written to the card (slot %d)\n",
                             (int)TAdSinglePlyChrSelectGC::get_chr_select_state());
                }
                memset(get_raw_serial_input_buffer(), 0, sizeof(TAdEnterSerialAccessGC::raw_serial_buffer));
                memset(get_access_key_input_buffer(), 0, sizeof(TAdEnterSerialAccessGC::access_key_input_buffer));
                memset(get_password_input_buffer(), 0, sizeof(TAdEnterPasswordGC::input_buffer));
                if (serial_info_window != NULL) {
                    serial_info_window->close();
                    serial_info_window = NULL;
                }
            }
            yes_no_window->close();
            yes_no_window = NULL;
            state = 25;
        }
        break;
    case PSP_OPTION_STATE_CONNECTION_MODE:
        // A choice like the UDP option's, taken when it closes.
        sub_menu->open();
        if (option_menu == NULL) {
            option_menu = create_check_box_window_for_local_client(
                (const NJS_POINT2 *)TWindowOptionCtrl::get_option_entry(208), &option_menu_window_size);
            option_menu->add_menu_item("DNS Gateway", PSP_NET_MODE_DNS);
            option_menu->add_menu_item("Server Address", PSP_NET_MODE_SERVER);
            option_menu->set_selected_index((s16)psp_net_mode());
        }
        state = PSP_OPTION_STATE_CONNECTION_MODE_INPUT;
    case PSP_OPTION_STATE_CONNECTION_MODE_INPUT:
        psp_mode_choice = option_menu->update_selected_item();
        if (option_menu->is_cancelled()) {
            if ((u32)psp_mode_choice != psp_net_mode()) {
                psp_net_set_mode((u32)psp_mode_choice);
                // The address entry's name follows the mode: a new sub-menu,
                // still on this entry. State 16 closes the choice.
                sub_menu->close();
                sub_menu = create_sub_menu_window();
                sub_menu->set_selected_index(1);
            }
            state = 16;
        }
        break;
#endif
    }
}

void TWindowOptionCtrl::render() {  }

TWindowMenu *TWindowOptionCtrl::create_menu() {
    TWindowMenu *menu;

    menu = create_window_menu_default(TWindowOptionCtrl::get_option_entry(206), 9);
    menu->add_text_entry(get_localized_text_entry(15, 0), 6, 3);
    menu->add_text_entry(get_localized_text_entry(15, 1), 6, 7);
    menu->add_text_entry(get_localized_text_entry(15, 2), 6, 5);
    menu->add_text_entry(get_localized_text_entry(15, 3), 6, 9);
    menu->add_text_entry(get_localized_text_entry(15, 4), 6, 11);
    menu->add_text_entry(get_localized_text_entry(15, 5), 6, 16);
    menu->add_text_entry(get_localized_text_entry(15, 6), 6, 25);
    menu->add_text_entry(get_localized_text_entry(15, 7), 6, 27);
    menu->update_layout_height(470.0f);
    menu->align_menu_entry_positions();
    return menu;
}

TWindowCheckBox *TWindowOptionCtrl::create_select_menu_window() {
    TWindowCheckBox *check_box_window;
    check_box_window = create_check_box_window_for_local_client((const NJS_POINT2 *)TWindowOptionCtrl::get_option_entry(207), &select_menu_window_size);
    check_box_window->add_menu_item(get_localized_text_entry(15, 8), 0);
    check_box_window->add_menu_item(get_localized_text_entry(15, 9), 1);
    check_box_window->add_menu_item(get_localized_text_entry(15, 10), 2);
    check_box_window->add_menu_item(get_localized_text_entry(15, 11), 3);
    check_box_window->add_menu_item(get_localized_text_entry(15, 12), 4);
    check_box_window->set_selected_index((s16)((s16) current_language));
    return check_box_window;
}

TWindowMenu *TWindowOptionCtrl::create_list_window() {
    s32 idx;
    TWindowMenu *list;

    unlock_music_flag(2);
    list = create_window_menu_default(TWindowOptionCtrl::get_option_entry(207), 49);
    list->set_flag70_bit100();
    idx = 0;
    do {
        if (is_music_flag_unlocked_stub(idx)) {
            if (!check_flag_index_set(idx)) {
                add_gray_text_entry(list, (const char *)("?????"), 0x26, idx);
            } else {
                list->add_text_entry(get_option_table_entry(idx), 0x26, idx);
            }
        }
        idx += 1;
    } while (idx < 49);
    list->set_silent_cancel();
    list->set_scroll_target(470.0f, 124.0f);
    list->align_menu_entry_positions();
    return list;
}

TWindowCheckBox *TWindowOptionCtrl::create_sound_mode_menu() {
    TWindowCheckBox *check_box_window;

    const NJS_POINT2 *option_position = TWindowOptionCtrl::get_option_entry(207);
    check_box_window = create_check_box_window_for_local_client(option_position, &sound_mode_menu_window_size);
    check_box_window->add_menu_item(get_localized_text_entry(15, 14), 0);
    check_box_window->add_menu_item(get_localized_text_entry(15, 13), 1);
    check_box_window->add_menu_item(get_localized_text_entry(15, 15), 2);
    switch (sound_mode) {
    case 0:
        check_box_window->set_selected_index(0);
        break;
    case 1:
        check_box_window->set_selected_index(1);
        break;
    case 2:
        check_box_window->set_selected_index(2);
        break;
    }
    return check_box_window;
}

TWindowSoundBalance *TWindowOptionCtrl::create_sound_balance_window() {
    return new TWindowSoundBalance(get_option_entry(207));
}

TWindowSnapShot *TWindowOptionCtrl::create_snap_shot_window() {
    return new TWindowSnapShot(TWindowOptionCtrl::get_option_entry(207));
}

TWindowMenu *TWindowOptionCtrl::create_sub_menu_window() {
    TWindowMenu *menu;
#ifdef __PSP__
    // The network setup entries start the GameCube's setup programs; the PSP
    // sets up its connection in the system's dialog. Its own settings pick
    // the server: the connection mode, and the mode's address (the DNS
    // gateway or the server's), psp/src/network/.
    menu = create_window_menu_default(TWindowOptionCtrl::get_option_entry(207), 3);
    menu->add_text_entry(get_localized_text_entry(15, 26), 6, 18);
    menu->add_text_entry("Connection Mode", 6, PSP_OPTION_STATE_CONNECTION_MODE);
    menu->add_text_entry(psp_net_mode() == PSP_NET_MODE_SERVER ? "Server Address" : "DNS Gateway", 6,
                         PSP_OPTION_STATE_ADDRESS);
#else
    menu = create_window_menu_default(TWindowOptionCtrl::get_option_entry(207), 3);
    menu->add_text_entry(get_localized_text_entry(15, 26), 6, 18);
    menu->add_text_entry(get_localized_text_entry(15, 27), 6, 20);
    menu->add_text_entry(get_localized_text_entry(15, 28), 6, 21);
#endif
    menu->update_layout_height(470.0f);
    menu->align_menu_entry_positions();
    return menu;
}

TWindowCheckBox *TWindowOptionCtrl::create_udp_option_menu() {
    TWindowCheckBox *check_box_window;

    check_box_window = create_check_box_window_for_local_client((const NJS_POINT2 *)TWindowOptionCtrl::get_option_entry(208), &option_menu_window_size);
    check_box_window->add_menu_item(get_localized_text_entry(15, 16), 0);
    check_box_window->add_menu_item(get_localized_text_entry(15, 17), 1);
    check_box_window->add_menu_item(get_localized_text_entry(15, 18), 2);
    check_box_window->set_selected_index((s16) TWindowOptionCtrl::get_udp_option());
    return check_box_window;
}

TWindowMessageYesNo *TWindowOptionCtrl::open_yes_no_window(s32 message_id, s32 index) {
  TWindowMessageYesNo *window;
  window = TWindowMessageYesNo::create(this, 6, NULL, NULL);
  window->open_yes_no_prompt_with_text(get_localized_text_entry(15, message_id), get_window_layout_position(index), 470.0f);
  window->set_menu_selected_index(1);
  return window;
}

TWindowMessage *TWindowOptionCtrl::create_serial_info_window(const NJS_POINT2 *pos, s32 kind) {
    TWindowMessage *w;
    w = TWindowMessage::create(pos, (const f32 *)(&serial_info_window_size), 3);
    switch (kind) {
    case 0:
        w->add_label_value_line(get_localized_text_entry(15, 22), TWindowOptionCtrl::text_or_default(format_entered_serial()), 0);
        w->add_label_value_line(get_localized_text_entry(15, 23), TWindowOptionCtrl::text_or_default(format_entered_access_key()), 0);
        w->add_label_value_line(get_localized_text_entry(15, 24), TWindowOptionCtrl::text_or_default((const char *)get_password_input_buffer()), 0);
        break;
    case 1:
        w->add_label_value_line(get_localized_text_entry(15, 22), TWindowOptionCtrl::text_or_default(format_saved_serial()), 0);
        w->add_label_value_line(get_localized_text_entry(15, 23), TWindowOptionCtrl::text_or_default(TAdEnterSerialAccessGC::get_formatted_serial()), 0);
        w->add_label_value_line(get_localized_text_entry(15, 24), TWindowOptionCtrl::text_or_default(TWindowOptionCtrl::get_saved_password()), 0);
        break;
    }
    w->complete_reveal();
    return w;
}

const char *TWindowOptionCtrl::text_or_default(const char *text) {
    if ((text == NULL) || ((s8) *text == 0)) {
        return get_localized_text_entry(15, 25);
    }
    return text;
}

s32 TWindowOptionCtrl::handle_input(s32 language) {
    if (TLanguage::set_language((s8) language) != 0) {
        unload_lobby_scene_resources();
        load_lobby_scene_resources();
        if (option_menu != NULL) {
            option_menu->queue_destruction();
            option_menu = NULL;
        }
        if (main_menu != NULL) {
            main_menu->queue_destruction();
            main_menu = NULL;
        }
        main_menu = create_menu();
        main_menu->request_refresh();
        return 1;
    }
    return 0;
}

void TWindowOptionCtrl::apply_and_close(s32 bgm_index) {
    stop_audio_streams();
    stop_audio_streams();
    close_option_window();
    play_area_music(get_bgm_filename(bgm_index));
    this->flags = (u8) (this->flags | 2);
}

void TWindowOptionCtrl::init_selection_indices() {
    s16 current_sound_mode;

    current_sound_mode = init_sound_mode();
    saved_sound_mode = current_sound_mode;
    sound_mode = current_sound_mode;
}

void TWindowOptionCtrl::apply_selection_change() {
    if (saved_sound_mode != sound_mode) {
        stop_audio_streams();
        set_sound_output_mode(sound_mode);
        init_layout_positions();
    }
}

void TWindowOptionCtrl::set_sound_balance(s16 music_gain, s16 sound_effect_gain) {
    SystemSaveData *save;

    save = TAdSinglePlyChrSelectGC::get_global_state();
    if (save != NULL) {
        save->music_stream_gain = music_gain;
        save->cue_stream_gain = sound_effect_gain;
    }
}

s32 TWindowOptionCtrl::get_udp_option() {
    return TAdSinglePlyChrSelectGC::get_global_state()->udp_option;
}

void TWindowOptionCtrl::set_udp_option(s32 option) {
    SystemSaveData *save = TAdSinglePlyChrSelectGC::get_global_state();
    save->udp_option = option;
}
