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

/* sceNetInit's pool and threads, as the PSPSDK samples size them. */
#define NET_POOL_SIZE (128 << 10)
#define NET_CALLOUT_PRIORITY 0x2A
#define NET_INTERRUPT_PRIORITY 0x2A
#define NET_THREAD_STACK (4 << 10)
#define APCTL_STACK (12 << 10)
#define APCTL_PRIORITY 0x30

/* Where the game finds a server unless the player sets another: the
 * Schthack fan server's DNS. */
#define DEFAULT_DNS_GATEWAY "3.18.217.27"
#define SETTINGS_SAVE "NETCFG"
#define SETTINGS_MAGIC 0x50534F4Eu /* "PSON" */

static int net_ready;

typedef struct NetSettings {
    u32 magic;
    char dns_gateway[PSP_NET_GATEWAY_SIZE];
} NetSettings;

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

static int netconf_step(void *context) {
    (void)context;
    switch (sceUtilityNetconfGetStatus()) {
    case PSP_UTILITY_DIALOG_VISIBLE:
        sceUtilityNetconfUpdate(1);
        return 1;
    case PSP_UTILITY_DIALOG_QUIT:
        sceUtilityNetconfShutdownStart();
        return 1;
    case PSP_UTILITY_DIALOG_FINISHED:
    case PSP_UTILITY_DIALOG_NONE:
        return 0;
    default:
        return 1;
    }
}

static void load_settings(void);

int psp_net_connect(void) {
    pspUtilityNetconfData data;
    struct pspUtilityNetconfAdhoc adhoc;
    int rc;

    load_settings(); /* a savedata dialog: now, on the game thread, not in the resolver */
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
 * The DNS gateway setting, saved as SETTINGS_SAVE
 * ------------------------------------------------------------------------- */

static void load_settings(void) {
    NetSettings loaded;
    u32 size = 0;
    if (settings_loaded) {
        return;
    }
    settings_loaded = 1;
    memset(&settings, 0, sizeof(settings));
    settings.magic = SETTINGS_MAGIC;
    strcpy(settings.dns_gateway, DEFAULT_DNS_GATEWAY);
    memset(&loaded, 0, sizeof(loaded));
    if (psp_savedata_read(SETTINGS_SAVE, &loaded, sizeof(loaded), &size) == 0 && size == sizeof(loaded) &&
        loaded.magic == SETTINGS_MAGIC) {
        loaded.dns_gateway[sizeof(loaded.dns_gateway) - 1] = 0;
        settings = loaded;
    }
    OSReport("net: DNS gateway \"%s\"\n", settings.dns_gateway);
}

const char *psp_net_dns_gateway(void) {
    return settings.dns_gateway;
}

static int osk_step(void *context) {
    (void)context;
    switch (sceUtilityOskGetStatus()) {
    case PSP_UTILITY_DIALOG_VISIBLE:
        sceUtilityOskUpdate(1);
        return 1;
    case PSP_UTILITY_DIALOG_QUIT:
        sceUtilityOskShutdownStart();
        return 1;
    case PSP_UTILITY_DIALOG_FINISHED:
    case PSP_UTILITY_DIALOG_NONE:
        return 0;
    default:
        return 1;
    }
}

static void to_utf16(unsigned short *dst, const char *src, int n) {
    int i;
    for (i = 0; i < n - 1 && src[i] != 0; i++) {
        dst[i] = (unsigned char)src[i];
    }
    dst[i] = 0;
}

void psp_net_edit_dns_gateway(void) {
    static unsigned short desc[48];
    static unsigned short intext[PSP_NET_GATEWAY_SIZE];
    static unsigned short outtext[PSP_NET_GATEWAY_SIZE];
    SceUtilityOskData data;
    SceUtilityOskParams params;
    char text[PSP_NET_GATEWAY_SIZE];
    int i, j;

    load_settings();
    to_utf16(desc, "DNS gateway (IP address or host name)", 48);
    to_utf16(intext, settings.dns_gateway, PSP_NET_GATEWAY_SIZE);
    memset(outtext, 0, sizeof(outtext));
    memset(&data, 0, sizeof(data));
    data.language = PSP_UTILITY_OSK_LANGUAGE_DEFAULT; /* the system's */
    data.lines = 1;
    data.unk_24 = 1;
    data.inputtype = PSP_UTILITY_OSK_INPUTTYPE_LATIN_DIGIT | PSP_UTILITY_OSK_INPUTTYPE_LATIN_SYMBOL |
                     PSP_UTILITY_OSK_INPUTTYPE_LATIN_LOWERCASE | PSP_UTILITY_OSK_INPUTTYPE_LATIN_UPPERCASE;
    data.desc = desc;
    data.intext = intext;
    data.outtextlength = PSP_NET_GATEWAY_SIZE;
    data.outtextlimit = PSP_NET_GATEWAY_SIZE - 1;
    data.outtext = outtext;
    memset(&params, 0, sizeof(params));
    psp_dialog_init_common(&params.base, sizeof(params));
    params.datacount = 1;
    params.data = &data;
    if (!check(sceUtilityOskInitStart(&params), "sceUtilityOskInitStart")) {
        return;
    }
    psp_gx_run_dialog(osk_step, NULL);
    if (params.base.result != 0 || data.result == PSP_UTILITY_OSK_RESULT_CANCELLED) {
        return;
    }
    /* Host names and addresses are ASCII; spaces are dropped. */
    for (i = j = 0; outtext[i] != 0 && j < PSP_NET_GATEWAY_SIZE - 1; i++) {
        if (outtext[i] > ' ' && outtext[i] < 0x7F) {
            text[j++] = (char)outtext[i];
        }
    }
    text[j] = 0;
    if (strcmp(text, settings.dns_gateway) == 0) {
        return;
    }
    strcpy(settings.dns_gateway, text);
    OSReport("net: DNS gateway set to \"%s\"\n", settings.dns_gateway);
    psp_savedata_write(SETTINGS_SAVE, &settings, sizeof(settings), "Network settings",
                       settings.dns_gateway[0] ? settings.dns_gateway : "No DNS gateway");
}
