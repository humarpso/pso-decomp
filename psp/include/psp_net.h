/* Online play on the PSP (psp/src/network/).
 *
 * The game believes a broadband adapter is plugged in (EXIGetType,
 * exi_read_status_byte) and set up for DHCP (network_info.cpp), and talks
 * to AVE-TCP, its TCP/IP stack, which avetcp.cpp implements on pspnet. When
 * the game brings the link up, the system's network dialog connects to an
 * access point. Host names go to the DNS server the player chose in the
 * options menu, the "DNS gateway": the fan servers answer the original
 * servers' names with their own addresses, as they do for GameCubes. */

#ifndef PSP_NET_H
#define PSP_NET_H

#include <dolphin/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Loads the network modules and starts pspnet. os.c calls it before it
 * sizes the arena, so the arena gets what they leave. */
void psp_net_boot(void);

/* Connects to an access point through the system dialog, unless connected
 * already. 0 once the PSP has an address. Game thread only. */
int psp_net_connect(void);
void psp_net_disconnect(void);
/* Nonzero while the PSP has an address. */
int psp_net_link_up(void);
/* The connection's addresses as numbers (a.b.c.d is a << 24 | ... | d);
 * 0 for what is unknown. */
void psp_net_get_info(u32 *ip, u32 *mask, u32 *gateway, u32 *dns1, u32 *dns2);

/* Delivers what arrived to the game's sockets. Once a frame, game thread. */
void psp_net_poll(void);

/* The DNS gateway: a DNS server's address or host name. */
#define PSP_NET_GATEWAY_SIZE 64
/* Reads the saved one (a savedata dialog, the first time); game thread. */
void psp_net_load_settings(void);
const char *psp_net_dns_gateway(void);
/* Sets it, and saves it when changed (the options menu's keyboard). */
void psp_net_set_dns_gateway(const char *text);

/* Looks a host name up through the DNS gateway (the system's DNS server
 * without one). Blocks; any thread. 0 and the address as a number, or < 0. */
int psp_net_resolve(const char *name, u32 *address);
#define PSP_NET_RESOLVE_NOT_FOUND (-1)
#define PSP_NET_RESOLVE_TIMEOUT (-2)

/* Writes a broadband adapter profile for DHCP to the game's network
 * settings (lobby_net_config_buffer), in place of the GameCube's settings
 * file. 1 when done. */
int psp_net_fill_network_info(void);

#ifdef __cplusplus
}
#endif

#endif
