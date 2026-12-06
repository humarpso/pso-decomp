// The game's network settings (the ntInf library's NetworkInfoConfig) without
// the GameCube's settings file: on the console, a separate program on the
// disc wrote "sega_network_information" to the memory card, which the PSP
// cannot run. In its place: one broadband adapter connection set to DHCP, so
// the game takes the addresses the access point gave (avetcp.cpp).

#include <string.h>

#include "psp_net.h"

#include "pso/network/NetworkInfoCodec.h"
#include "pso/network/NetworkInfoLoader.h"

extern "C" int psp_net_fill_network_info(void) {
    NetworkInfoConfig *cfg = lobby_net_config_buffer;
    NetworkInfoConnectionConfig *b;
    if (cfg == NULL || get_network_config_mode() == 0) {
        return 0;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->cnum = 0; // the connection in use: a[0], whose pan picks b[0]
    strcpy(cfg->a[0].name, "PSP");
    cfg->a[0].pan = 0;
    b = &cfg->b[0];
    strcpy(b->provider_name, "PSP");
    b->device_type = 4; // broadband adapter
    b->ip_set_type = 0; // DHCP
    strcpy(b->pc_name, "PSP");
    get_or_set_network_config_mode(2); // loaded, as take_network_info_request_result leaves it
    return 1;
}
