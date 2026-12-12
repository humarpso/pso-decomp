/* The PSP's side of online play: the network modules, the access point
 * (the system's network dialog) and the DNS gateway setting (psp_net.h). */

#include <stdio.h>
#include <string.h>

#include <pspkernel.h>
#include <pspnet.h>
#include <pspnet_apctl.h>
#include <pspnet_inet.h>
#include <pspnet_resolver.h>
#include <psputility.h>
#include <psputility_netmodules.h>
#include <pspwlan.h>

#include <dolphin/os.h>

#include "psp_dialog.h"
#include "psp_net.h"
#include "../dolphin/card_savedata.h"

void psp_gx_run_dialog(int (*step)(void *), void *context); /* gx.c */

/* sceNetInit's pool and threads. The stack's threads (callout, interrupt,
 * apctl) carry every packet between the Wi-Fi and the sockets: they run
 * above the game's threads (0x12 + GameCube priority, the main thread 0x22),
 * which use all the CPU a frame leaves; below them (the PSPSDK samples' 0x2A
 * and 0x30) the main thread starves them on hardware and replies stop
 * arriving. They sleep until there is traffic. */
#define NET_POOL_SIZE (128 << 10)
#define NET_CALLOUT_PRIORITY 0x15
#define NET_INTERRUPT_PRIORITY 0x15
#define NET_THREAD_STACK (4 << 10)
#define APCTL_STACK (12 << 10)
#define APCTL_PRIORITY 0x16

/* Where the game finds a server unless the player sets another (DNS mode):
 * the Schthack fan server's DNS. */
#define DEFAULT_DNS_GATEWAY "3.18.217.27"
#define SETTINGS_SAVE "NETCFG"
#define SETTINGS_MAGIC 0x50534F4Eu /* "PSON" */

static int net_ready;

typedef struct NetSettings {
    u32 magic;
    char dns_gateway[PSP_NET_ADDRESS_SIZE];
    /* Later additions: */
    u32 mode; /* PSP_NET_MODE_* */
    char server_address[PSP_NET_ADDRESS_SIZE];
} NetSettings;

/* The first saves' size: magic and the DNS gateway. */
#define NET_SETTINGS_V1_SIZE (4 + PSP_NET_ADDRESS_SIZE)

static NetSettings settings;
static int settings_loaded;

static int check(int rc, const char *call) {
    if (rc < 0) {
        OSReport("net: %s failed (0x%08x)\n", call, (unsigned)rc);
        return 0;
    }
    return 1;
}

void psp_net_boot(void) {
    u32 before = (u32)sceKernelTotalFreeMemSize();
    net_ready = check(sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON), "load COMMON") &&
                check(sceUtilityLoadNetModule(PSP_NET_MODULE_INET), "load INET") &&
                check(sceNetInit(NET_POOL_SIZE, NET_CALLOUT_PRIORITY, NET_THREAD_STACK, NET_INTERRUPT_PRIORITY,
                                 NET_THREAD_STACK),
                      "sceNetInit") &&
                check(sceNetInetInit(), "sceNetInetInit") && check(sceNetResolverInit(), "sceNetResolverInit") &&
                check(sceNetApctlInit(APCTL_STACK, APCTL_PRIORITY), "sceNetApctlInit");
    OSReport("net: modules %s, %u KB used (%u KB free)\n", net_ready ? "up" : "FAILED",
             (unsigned)((before - (u32)sceKernelTotalFreeMemSize()) >> 10),
             (unsigned)(sceKernelTotalFreeMemSize() >> 10));
}

/* ---------------------------------------------------------------------------
 * The access point
 * ------------------------------------------------------------------------- */

static int apctl_state(void) {
    int state = PSP_NET_APCTL_STATE_DISCONNECTED;
    if (!net_ready || sceNetApctlGetState(&state) < 0) {
        return PSP_NET_APCTL_STATE_DISCONNECTED;
    }
    return state;
}

int psp_net_link_up(void) {
    return apctl_state() == PSP_NET_APCTL_STATE_GOT_IP;
}

/* Until the utility is back to NONE: started again while it still says
 * FINISHED, it refuses (the next connection would get no dialog). */
static int netconf_step(void *context) {
    (void)context;
    switch (sceUtilityNetconfGetStatus()) {
    case PSP_UTILITY_DIALOG_VISIBLE:
        sceUtilityNetconfUpdate(1);
        return 1;
    case PSP_UTILITY_DIALOG_QUIT:
        sceUtilityNetconfShutdownStart();
        return 1;
    case PSP_UTILITY_DIALOG_NONE:
        return 0;
    default:
        return 1;
    }
}


int psp_net_connect(void) {
    pspUtilityNetconfData data;
    struct pspUtilityNetconfAdhoc adhoc;
    int rc;

    psp_net_load_settings(); /* a savedata dialog: now, on the game thread, not in the resolver */
    if (!net_ready) {
        return -1;
    }
    if (psp_net_link_up()) {
        return 0;
    }
    if (sceWlanGetSwitchState() == 0) {
        OSReport("net: the WLAN switch is off\n");
        return -1;
    }
    memset(&data, 0, sizeof(data));
    memset(&adhoc, 0, sizeof(adhoc));
    psp_dialog_init_common(&data.base, sizeof(data)); /* system language and confirm button */
    data.action = PSP_NETCONF_ACTION_CONNECTAP;
    data.adhocparam = &adhoc;
    rc = sceUtilityNetconfInitStart(&data);
    if (!check(rc, "sceUtilityNetconfInitStart")) {
        return -1;
    }
    psp_gx_run_dialog(netconf_step, NULL);
    OSReport("net: network dialog closed (result %d, apctl state %d)\n", data.base.result, apctl_state());
    return psp_net_link_up() ? 0 : -1;
}

void psp_net_disconnect(void) {
    if (net_ready && apctl_state() != PSP_NET_APCTL_STATE_DISCONNECTED) {
        OSReport("net: disconnecting from the access point\n");
        sceNetApctlDisconnect();
    }
}

/* "a.b.c.d" to a << 24 | b << 16 | c << 8 | d; 0 if it is not one. */
static u32 parse_ipv4(const char *s) {
    u32 parts[4];
    int n = 0;
    while (n < 4) {
        u32 v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 4) {
            v = v * 10 + (u32)(*s++ - '0');
            digits++;
        }
        if (digits == 0 || v > 255) {
            return 0;
        }
        parts[n++] = v;
        if (n < 4 && *s++ != '.') {
            return 0;
        }
    }
    if (*s != 0) {
        return 0;
    }
    return parts[0] << 24 | parts[1] << 16 | parts[2] << 8 | parts[3];
}

u32 psp_net_parse_ipv4(const char *s) {
    return parse_ipv4(s);
}

static u32 info_address(int code) {
    SceNetApctlInfo info;
    memset(&info, 0, sizeof(info));
    if (sceNetApctlGetInfo(code, &info) < 0) {
        return 0;
    }
    info.ip[sizeof(info.ip) - 1] = 0;
    return parse_ipv4(info.ip);
}

void psp_net_get_info(u32 *ip, u32 *mask, u32 *gateway, u32 *dns1, u32 *dns2) {
    int up = psp_net_link_up();
    *ip = up ? info_address(PSP_NET_APCTL_INFO_IP) : 0;
    *mask = up ? info_address(PSP_NET_APCTL_INFO_SUBNETMASK) : 0;
    *gateway = up ? info_address(PSP_NET_APCTL_INFO_GATEWAY) : 0;
    *dns1 = up ? info_address(PSP_NET_APCTL_INFO_PRIMDNS) : 0;
    *dns2 = up ? info_address(PSP_NET_APCTL_INFO_SECDNS) : 0;
}

/* ---------------------------------------------------------------------------
 * The connection settings, saved as SETTINGS_SAVE: the mode, and an address
 * for each (switching keeps the other's)
 * ------------------------------------------------------------------------- */

static void save_settings(void) {
    const char *address = psp_net_address();
    char detail[96];
    snprintf(detail, sizeof(detail), "%s: %s", settings.mode == PSP_NET_MODE_SERVER ? "Server address" : "DNS gateway",
             address[0] ? address : "(none)");
    psp_savedata_write(SETTINGS_SAVE, &settings, sizeof(settings), "Network settings", detail);
}

void psp_net_load_settings(void) {
    NetSettings loaded;
    u32 size = 0;
    if (settings_loaded) {
        return;
    }
    settings_loaded = 1;
    memset(&settings, 0, sizeof(settings));
    settings.magic = SETTINGS_MAGIC;
    settings.mode = PSP_NET_MODE_DNS;
    strcpy(settings.dns_gateway, DEFAULT_DNS_GATEWAY);
    memset(&loaded, 0, sizeof(loaded));
    /* The first saves held the DNS gateway alone (DNS mode, no server). */
    if (psp_savedata_read(SETTINGS_SAVE, &loaded, sizeof(loaded), &size) == 0 && loaded.magic == SETTINGS_MAGIC &&
        (size == sizeof(loaded) || size == NET_SETTINGS_V1_SIZE)) {
        if (size == NET_SETTINGS_V1_SIZE) {
            loaded.mode = PSP_NET_MODE_DNS;
            memset(loaded.server_address, 0, sizeof(loaded.server_address));
        }
        loaded.dns_gateway[sizeof(loaded.dns_gateway) - 1] = 0;
        loaded.server_address[sizeof(loaded.server_address) - 1] = 0;
        if (loaded.mode != PSP_NET_MODE_SERVER) {
            loaded.mode = PSP_NET_MODE_DNS;
        }
        settings = loaded;
    }
    OSReport("net: %s mode, DNS gateway \"%s\", server \"%s\"\n",
             settings.mode == PSP_NET_MODE_SERVER ? "server address" : "DNS gateway", settings.dns_gateway,
             settings.server_address);
}

u32 psp_net_mode(void) {
    return settings.mode;
}

void psp_net_set_mode(u32 mode) {
    psp_net_load_settings();
    mode = mode == PSP_NET_MODE_SERVER ? PSP_NET_MODE_SERVER : PSP_NET_MODE_DNS;
    if (mode == settings.mode) {
        return;
    }
    settings.mode = mode;
    OSReport("net: %s mode\n", mode == PSP_NET_MODE_SERVER ? "server address" : "DNS gateway");
    save_settings();
}

const char *psp_net_address(void) {
    return settings.mode == PSP_NET_MODE_SERVER ? settings.server_address : settings.dns_gateway;
}

/* Host names and addresses are ASCII without spaces; anything else is
 * dropped. An empty one leaves lookups to the access point's DNS. */
void psp_net_set_address(const char *text) {
    char clean[PSP_NET_ADDRESS_SIZE];
    char *address;
    int j = 0;
    psp_net_load_settings();
    address = settings.mode == PSP_NET_MODE_SERVER ? settings.server_address : settings.dns_gateway;
    for (; *text != 0 && j < PSP_NET_ADDRESS_SIZE - 1; text++) {
        if (*text > ' ' && *text < 0x7F) {
            clean[j++] = *text;
        }
    }
    clean[j] = 0;
    if (strcmp(clean, address) == 0) {
        return;
    }
    strcpy(address, clean);
    OSReport("net: %s set to \"%s\"\n", settings.mode == PSP_NET_MODE_SERVER ? "server address" : "DNS gateway",
             address);
    save_settings();
}
