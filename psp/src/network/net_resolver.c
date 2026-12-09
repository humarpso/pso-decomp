/* Host name lookups (psp_net_resolve), as the connection mode says.
 *
 * DNS mode: the original servers' names only lead somewhere when the DNS
 * server the console asks is a fan server's, which answers them with its
 * own addresses. So the question goes to the DNS gateway the player set (an
 * address, or a host name the access point's DNS server finds), as one A
 * query over UDP.
 *
 * Server mode: whatever name the game asks for, the answer is the server
 * address the player set.
 *
 * With no address set, the system's resolver answers. */

#include <string.h>

#include <pspkernel.h>
#include <pspnet_inet.h>
#include <pspnet_resolver.h>
#include <netinet/in.h>

#include <dolphin/os.h>

#include "psp_net.h"

u32 psp_net_parse_ipv4(const char *s); /* net_platform.c */

#define DNS_PORT 53
#define DNS_TRIES 3
#define DNS_WAIT_MS 2000
#define RESOLVER_TIMEOUT_US 3000000
#define RESOLVER_RETRIES 3

static u32 swap32(u32 v) {
    return __builtin_bswap32(v);
}

/* The system resolver (the access point's DNS server). */
static int system_resolve(const char *name, u32 *address) {
    static char buf[1024];
    struct in_addr addr;
    int rid = -1;
    int rc;
    if (sceNetResolverCreate(&rid, buf, sizeof(buf)) < 0) {
        return PSP_NET_RESOLVE_NOT_FOUND;
    }
    rc = sceNetResolverStartNtoA(rid, name, &addr, RESOLVER_TIMEOUT_US, RESOLVER_RETRIES);
    sceNetResolverDelete(rid);
    if (rc < 0) {
        OSReport("net: system resolver: %s not found (0x%08x)\n", name, (unsigned)rc);
        return PSP_NET_RESOLVE_NOT_FOUND;
    }
    *address = swap32(addr.s_addr);
    return 0;
}

/* The query: header, the name as labels, type A, class IN. */
static int build_query(u8 *q, u16 id, const char *name) {
    int n = 12;
    memset(q, 0, 12);
    q[0] = (u8)(id >> 8);
    q[1] = (u8)id;
    q[2] = 0x01; /* recursion desired */
    q[5] = 1;    /* one question */
    while (*name != 0) {
        const char *dot = strchr(name, '.');
        int len = dot ? (int)(dot - name) : (int)strlen(name);
        if (len == 0 || len > 63 || n + len + 6 > 300) {
            return -1;
        }
        q[n++] = (u8)len;
        memcpy(q + n, name, len);
        n += len;
        name += len;
        if (*name == '.') {
            name++;
        }
    }
    q[n++] = 0;
    q[n++] = 0;
    q[n++] = 1; /* A */
    q[n++] = 0;
    q[n++] = 1; /* IN */
    return n;
}

/* Past the name at r[i] (labels, or a pointer that ends it). */
static int skip_name(const u8 *r, int len, int i) {
    while (i < len) {
        u8 c = r[i];
        if (c == 0) {
            return i + 1;
        }
        if ((c & 0xC0) == 0xC0) {
            return i + 2;
        }
        i += c + 1;
    }
    return -1;
}

/* 0 and the first A record's address, NOT_FOUND, or 1 for a reply that is
 * not this query's. */
static int parse_reply(const u8 *r, int len, u16 id, u32 *address) {
    int qd, an, i;
    if (len < 12 || r[0] != (u8)(id >> 8) || r[1] != (u8)id || !(r[2] & 0x80)) {
        return 1;
    }
    if ((r[3] & 0x0F) != 0) { /* rcode: NXDOMAIN, refused... */
        return PSP_NET_RESOLVE_NOT_FOUND;
    }
    qd = r[4] << 8 | r[5];
    an = r[6] << 8 | r[7];
    i = 12;
    while (qd-- > 0 && i >= 0) {
        i = skip_name(r, len, i);
        i = i < 0 ? -1 : i + 4;
    }
    while (an-- > 0 && i >= 0) {
        int type, rdlength;
        i = skip_name(r, len, i);
        if (i < 0 || i + 10 > len) {
            break;
        }
        type = r[i] << 8 | r[i + 1];
        rdlength = r[i + 8] << 8 | r[i + 9];
        i += 10;
        if (i + rdlength > len) {
            break;
        }
        if (type == 1 && rdlength == 4) {
            *address = (u32)r[i] << 24 | (u32)r[i + 1] << 16 | (u32)r[i + 2] << 8 | r[i + 3];
            return 0;
        }
        i += rdlength;
    }
    return PSP_NET_RESOLVE_NOT_FOUND;
}

static int dns_query(u32 server, const char *name, u32 *address) {
    static u16 next_id = 0x5053;
    u8 query[300];
    u8 reply[512];
    struct sockaddr_in to;
    int fd, len, try_, rc = PSP_NET_RESOLVE_TIMEOUT;
    u16 id = next_id++;
    int one = 1;

    len = build_query(query, id, name);
    if (len < 0) {
        return PSP_NET_RESOLVE_NOT_FOUND;
    }
    fd = sceNetInetSocket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        return PSP_NET_RESOLVE_TIMEOUT;
    }
    sceNetInetSetsockopt(fd, SOL_SOCKET, SO_NONBLOCK, &one, sizeof(one));
    memset(&to, 0, sizeof(to));
    to.sin_len = sizeof(to);
    to.sin_family = AF_INET;
    to.sin_port = htons(DNS_PORT);
    to.sin_addr.s_addr = swap32(server);
    for (try_ = 0; try_ < DNS_TRIES && rc == PSP_NET_RESOLVE_TIMEOUT; try_++) {
        int waited;
        sceNetInetSendto(fd, query, len, 0, (struct sockaddr *)&to, sizeof(to));
        for (waited = 0; waited < DNS_WAIT_MS; waited += 20) {
            int n = (int)sceNetInetRecv(fd, reply, sizeof(reply), 0);
            if (n > 0) {
                int r = parse_reply(reply, n, id, address);
                if (r <= 0) {
                    rc = r;
                    break;
                }
                continue;
            }
            sceKernelDelayThread(20 * 1000);
        }
    }
    sceNetInetClose(fd);
    return rc;
}

static void report(const char *name, u32 address, int rc) {
    OSReport("net: %s -> %u.%u.%u.%u (%d)\n", name, (unsigned)(address >> 24), (unsigned)(address >> 16 & 0xFF),
             (unsigned)(address >> 8 & 0xFF), (unsigned)(address & 0xFF), rc);
}

int psp_net_resolve(const char *name, u32 *address) {
    const char *setting = psp_net_address();
    u32 server;
    int rc;

    if ((*address = psp_net_parse_ipv4(name)) != 0) {
        return 0;
    }
    if (setting == NULL || setting[0] == 0) {
        return system_resolve(name, address);
    }
    server = psp_net_parse_ipv4(setting);
    if (server == 0 && system_resolve(setting, &server) != 0) {
        OSReport("net: %s not found\n", setting);
        return PSP_NET_RESOLVE_NOT_FOUND;
    }
    if (psp_net_mode() == PSP_NET_MODE_SERVER) {
        *address = server;
        report(name, *address, 0);
        return 0;
    }
    rc = dns_query(server, name, address);
    if (rc == PSP_NET_RESOLVE_TIMEOUT) {
        /* Nothing answers DNS there: take the gateway for the server
         * itself, which lets the player enter a game server's address. */
        OSReport("net: no DNS answer from %s; connecting to it directly\n", setting);
        *address = server;
        rc = 0;
    }
    report(name, *address, rc);
    return rc;
}
