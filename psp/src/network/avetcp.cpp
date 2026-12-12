// The AVE-TCP calls the game makes (ACCESS AVE-TCP 1.16.1, its TCP/IP
// stack), on pspnet. psp_net.h has the overview.
//
// The broadband adapter: EXIGetType (dolphin/exi.c) reports one in serial
// port 1 and exi_read_status_byte says it is the Ethernet kind (ntUtl.cpp,
// get_network_adapter_type). The link comes up in dix_init, where the
// system's network dialog connects to an access point; DHCP's answers are
// the access point's.
//
// Sockets are pspnet's, non-blocking. The game's AVE-TCP sockets complete
// receives through callbacks; psp_net_poll delivers them on the game thread
// once a frame (gx.c, GXCopyDisp), which is as often as the game takes them
// (TProtocol::run_task posts the next receive after parsing the last).
//
// Byte order: the packets are the GameCube's wire format, little endian,
// which the game's swap helpers (no-ops on the PSP) already leave them in;
// nothing here swaps payloads. Addresses and ports at this interface keep
// AVE-TCP's conventions as the game's code feeds them on a little-endian CPU:
// - IPv4 addresses are numbers: a.b.c.d is a << 24 | b << 16 | c << 8 | d
//   (TSocket::set_ip_address turns the wire's bytes into that), except what
//   dns_get_addr returns, which TSocket::resolve_domain byte-swaps with
//   bswap_32 before set_ip_address on the GameCube; bswap_32 does nothing on
//   the PSP, so the swap is done here instead.
// - TCP ports arrive byte-swapped (TSocket::set_port swaps unconditionally);
//   UDP ports arrive as numbers (TUdpSocket's bswap_16 does nothing here).

#include <errno.h>
#include <string.h>
#include <stdlib.h>

#include <pspkernel.h>
#include <pspnet_inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

#include <dolphin/os.h>

#include "psp_net.h"

#include "pso/network/NetApi.h"
#include "pso/network/NetArp.h"
#include "pso/network/NetDhcp.h"
#include "pso/network/NetDns.h"
#include "pso/network/NetIpv6Route.h"
#include "pso/network/NetStack.h"
#include "pso/network/NetworkMessageTransport.h"
#include "pso/network/NetworkRuntime.h"
#include "pso/network/NetworkTransport.h"
#include "pso/network/PppApi.h"
#include "pso/network/TTcpSocketTypes.h"
#include "pso/network/UdpRuntime.h"
#include "pso/network/eth.h"

// AVE-TCP's results (TUdpSocket.cpp, sock_status_names).
enum {
    API_SUCCESS = 0,
    API_PENDING = -1,
    API_PORTFULL = -2,
    API_INVALIDHANDLE = -4,
    API_CONNRESET = -6,
    API_UNREACHABLE = -7,
    API_RECVFIN = -8,
    API_TIMEOUT = -11,
    API_NOBUF = -12,
    API_GENERAL = -16,
};

// tcp_stat's connection states (RFC 793's, in its order).
enum {
    TCP_CLOSED = 0,
    TCP_SYN_SENT = 2,
    TCP_ESTABLISHED = 4,
    TCP_CLOSE_WAIT = 7,
};

// dns_get_addr's failures, as TSocket::resolve_domain tells them apart.
#define DNS_ERROR_NOT_FOUND (-68)
#define DNS_ERROR_TIMEOUT (-69)

#define MAX_TCP 4
#define MAX_UDP 4
#define UDP_HANDLE_BASE 1024 // TUdpSocket: udp_socket_slots[handle - 1024]
#define TCP_SEND_QUEUE (16 << 10)
#define SOCKET_BUFFER (32 << 10)
#define MAX_DNS 4

static u16 swap16(u16 v) {
    return (u16)(v << 8 | v >> 8);
}

static u32 swap32(u32 v) {
    return __builtin_bswap32(v);
}

static void set_nonblocking(int fd) {
    int one = 1;
    sceNetInetSetsockopt(fd, SOL_SOCKET, SO_NONBLOCK, &one, sizeof(one));
}

static void fill_sockaddr(struct sockaddr_in *sa, u32 address, u16 port) {
    memset(sa, 0, sizeof(*sa));
    sa->sin_len = sizeof(*sa);
    sa->sin_family = AF_INET;
    sa->sin_port = htons(port);
    sa->sin_addr.s_addr = swap32(address);
}

static int would_block(void) {
    int e = sceNetInetGetErrno();
    return e == EAGAIN || e == EWOULDBLOCK || e == EINPROGRESS || e == EALREADY;
}

// ---------------------------------------------------------------------------
// TCP
// ---------------------------------------------------------------------------

struct TcpSlot {
    int used;
    int fd;
    s16 state;
    s16 error; // tcp_stat's result once the connection failed
    u16 local_port;
    TcpCompletion rx_callback;
    u8 *rx_buffer;
    s32 rx_length;
    u8 *tx; // what the socket did not take yet
    u32 tx_length;
};

static TcpSlot tcp_slots[MAX_TCP];

static TcpSlot *tcp_slot(s32 nh) {
    if (nh < 0 || nh >= MAX_TCP || !tcp_slots[nh].used) {
        return NULL;
    }
    return &tcp_slots[nh];
}

static void tcp_fail(TcpSlot *s, s16 error) {
    if (s->state >= 0) {
        OSReport("net: TCP %d failed (%d, errno %d)\n", (int)(s - tcp_slots), error, sceNetInetGetErrno());
    }
    s->state = -1;
    s->error = error;
}

static void tcp_close_socket(TcpSlot *s) {
    if (s->fd >= 0) {
        sceNetInetClose(s->fd);
        s->fd = -1;
    }
    s->state = TCP_CLOSED;
    s->rx_callback = NULL;
    s->tx_length = 0;
}

// Checks whether a connection in progress is up.
static void tcp_update_connect(TcpSlot *s) {
    SceNetInetPollfd p;
    int error = 0;
    socklen_t len = sizeof(error);
    if (s->state != TCP_SYN_SENT) {
        return;
    }
    p.fd = s->fd;
    p.events = SCE_NET_INET_POLLOUT;
    p.revents = 0;
    if (sceNetInetPoll(&p, 1, 0) <= 0) {
        return;
    }
    if (sceNetInetGetsockopt(s->fd, SOL_SOCKET, SO_ERROR, &error, &len) < 0 || error != 0 ||
        (p.revents & (SCE_NET_INET_POLLERR | SCE_NET_INET_POLLHUP))) {
        OSReport("net: TCP %d: connection failed (%d)\n", (int)(s - tcp_slots), error);
        tcp_fail(s, API_UNREACHABLE);
        return;
    }
    OSReport("net: TCP %d connected\n", (int)(s - tcp_slots));
    s->state = TCP_ESTABLISHED;
}

static void tcp_flush(TcpSlot *s) {
    while (s->tx_length > 0 && s->state == TCP_ESTABLISHED) {
        int n = (int)sceNetInetSend(s->fd, s->tx, s->tx_length, 0);
        // Diagnostics (a login that stalls on hardware after the client's
        // first packet): what the socket took of what was queued.
        if (n != (int)s->tx_length) {
            OSReport("net: TCP %d sent %d of %u (errno %d)\n", (int)(s - tcp_slots), n, (unsigned)s->tx_length,
                     n < 0 ? sceNetInetGetErrno() : 0);
        } else {
            OSReport("net: TCP %d sent %d\n", (int)(s - tcp_slots), n);
        }
        if (n <= 0) {
            if (n < 0 && !would_block()) {
                tcp_fail(s, API_CONNRESET);
            }
            return;
        }
        s->tx_length -= (u32)n;
        memmove(s->tx, s->tx + n, s->tx_length);
    }
}

static void tcp_poll(TcpSlot *s, s16 nh) {
    TcpCompletion callback;
    int n;
    tcp_update_connect(s);
    tcp_flush(s);
    if (s->rx_callback == NULL || s->state == TCP_SYN_SENT) {
        return;
    }
    callback = s->rx_callback;
    if (s->state != TCP_ESTABLISHED) {
        s->rx_callback = NULL;
        callback(s->state == TCP_CLOSE_WAIT ? API_RECVFIN : s->error, nh);
        return;
    }
    n = (int)sceNetInetRecv(s->fd, s->rx_buffer, s->rx_length, 0);
    if (n < 0 && would_block()) {
        static int told;
        if (!told) {
            told = 1;
            OSReport("net: TCP receive would block (errno %d)\n", sceNetInetGetErrno());
        }
        return;
    }
    OSReport("net: TCP %d got %d (errno %d)\n", nh, n, n < 0 ? sceNetInetGetErrno() : 0);
    s->rx_callback = NULL;
    if (n > 0) {
        callback((s16)n, nh);
    } else if (n == 0) {
        OSReport("net: TCP %d closed by the server\n", nh);
        s->state = TCP_CLOSE_WAIT;
        callback(API_RECVFIN, nh);
    } else {
        tcp_fail(s, API_CONNRESET);
        callback(API_CONNRESET, nh);
    }
}

extern "C" {

s16 tcp_create(void) {
    for (s16 i = 0; i < MAX_TCP; i++) {
        TcpSlot *s = &tcp_slots[i];
        if (!s->used) {
            memset(s, 0, sizeof(*s));
            s->tx = (u8 *)malloc(TCP_SEND_QUEUE);
            if (s->tx == NULL) {
                return API_NOBUF;
            }
            s->used = 1;
            s->fd = -1;
            return i;
        }
    }
    return API_PORTFULL;
}

s16 tcp_get_opt(s16 nh, s16 type, u32 *opt) {
    (void)type;
    (void)opt;
    return tcp_slot(nh) ? API_SUCCESS : API_INVALIDHANDLE;
}

s32 tcp_bind(s32 nh, struct NetworkAddress *addr, u16 port) {
    TcpSlot *s = tcp_slot(nh);
    (void)addr;
    if (s == NULL) {
        return API_INVALIDHANDLE;
    }
    s->local_port = swap16(port);
    return API_SUCCESS;
}

short tcp_connect(short nh, struct at_ip_addr *addr, u16 port, struct at_ip_option *option) {
    TcpSlot *s = tcp_slot(nh);
    struct sockaddr_in sa;
    int size = SOCKET_BUFFER;
    int one = 1;
    u32 address;
    (void)option;
    if (s == NULL) {
        return API_INVALIDHANDLE;
    }
    tcp_close_socket(s);
    address = addr->ip46.ip4;
    port = swap16(port);
    OSReport("net: TCP %d connecting to %u.%u.%u.%u:%u\n", nh, (unsigned)(address >> 24),
             (unsigned)(address >> 16 & 0xFF), (unsigned)(address >> 8 & 0xFF), (unsigned)(address & 0xFF),
             (unsigned)port);
    s->fd = sceNetInetSocket(AF_INET, SOCK_STREAM, 0);
    if (s->fd < 0) {
        tcp_fail(s, API_NOBUF);
        return API_NOBUF;
    }
    sceNetInetSetsockopt(s->fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
    sceNetInetSetsockopt(s->fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
    sceNetInetSetsockopt(s->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    set_nonblocking(s->fd);
    if (s->local_port != 0) {
        fill_sockaddr(&sa, 0, s->local_port);
        sceNetInetBind(s->fd, (struct sockaddr *)&sa, sizeof(sa));
    }
    fill_sockaddr(&sa, address, port);
    s->error = API_SUCCESS;
    s->state = TCP_SYN_SENT;
    if (sceNetInetConnect(s->fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
        s->state = TCP_ESTABLISHED;
    } else if (!would_block()) {
        tcp_fail(s, API_UNREACHABLE);
    }
    return API_SUCCESS;
}

s32 tcp_stat(s32 nh, s16 *stat, s16 *backlog, u32 *sendwin, u32 *recvwin) {
    TcpSlot *s = tcp_slot(nh);
    if (s == NULL) {
        return API_INVALIDHANDLE;
    }
    tcp_update_connect(s);
    tcp_flush(s);
    if (stat != NULL) {
        *stat = s->state;
    }
    if (backlog != NULL) {
        *backlog = 0;
    }
    if (sendwin != NULL) {
        *sendwin = TCP_SEND_QUEUE - s->tx_length;
    }
    if (recvwin != NULL) {
        *recvwin = SOCKET_BUFFER;
    }
    return s->state < 0 ? s->error : API_SUCCESS;
}

s16 tcp_send(s32 nh, TcpCompletion notify, char bufnum, struct send_buffs *sb) {
    TcpSlot *s = tcp_slot(nh);
    u32 total = 0;
    if (s == NULL) {
        return API_INVALIDHANDLE;
    }
    if (s->state != TCP_ESTABLISHED) {
        return s->state < 0 ? s->error : API_GENERAL;
    }
    for (int i = 0; i < bufnum; i++) {
        total += (u16)sb[i].len;
    }
    if (s->tx_length + total > TCP_SEND_QUEUE) {
        return API_NOBUF;
    }
    for (int i = 0; i < bufnum; i++) {
        memcpy(s->tx + s->tx_length, sb[i].buff, (u16)sb[i].len);
        s->tx_length += (u16)sb[i].len;
    }
    tcp_flush(s);
    if (notify != NULL) {
        notify(API_SUCCESS, (s16)nh);
    }
    return s->state < 0 ? s->error : API_SUCCESS;
}

s16 tcp_receive(s32 handle, TcpCompletion callback, s32 length, void *buffer) {
    TcpSlot *s = tcp_slot(handle);
    if (s == NULL) {
        return API_INVALIDHANDLE;
    }
    s->rx_buffer = (u8 *)buffer;
    s->rx_length = length;
    s->rx_callback = callback;
    return API_SUCCESS;
}

s32 tcp_abort(s32 nh) {
    TcpSlot *s = tcp_slot(nh);
    if (s == NULL) {
        return API_INVALIDHANDLE;
    }
    if (s->fd >= 0) {
        OSReport("net: TCP %d closed\n", (int)nh);
    }
    tcp_close_socket(s);
    return API_SUCCESS;
}

s32 tcp_delete(s32 nh) {
    TcpSlot *s = tcp_slot(nh);
    if (s == NULL) {
        return API_INVALIDHANDLE;
    }
    tcp_close_socket(s);
    free(s->tx);
    s->tx = NULL;
    s->used = 0;
    return API_SUCCESS;
}

} // extern "C"

// ---------------------------------------------------------------------------
// UDP
// ---------------------------------------------------------------------------

struct UdpSlot {
    int used;
    int fd;
    NetUdpReceiveCallback callback;
};

static UdpSlot udp_slots[MAX_UDP];

static UdpSlot *udp_slot(s32 handle) {
    handle -= UDP_HANDLE_BASE;
    if (handle < 0 || handle >= MAX_UDP || !udp_slots[handle].used) {
        return NULL;
    }
    return &udp_slots[handle];
}

// A datagram goes to the callback as udp_deliver hands it: first to get a
// buffer (mode 0), then with its length once copied (mode 1).
static void udp_poll(UdpSlot *u, s16 handle) {
    static u8 datagram[2048];
    for (;;) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        UdpDatagram record;
        int n = (int)sceNetInetRecvfrom(u->fd, datagram, sizeof(datagram), 0, (struct sockaddr *)&from, &from_len);
        if (n <= 0) {
            return;
        }
        if (u->callback == NULL) {
            continue;
        }
        memset(&record, 0, sizeof(record));
        record.receive.socket = handle;
        record.receive.len = (s16)n;
        record.src.family = 4;
        record.src.ipv4 = swap32(from.sin_addr.s_addr);
        record.dst.family = 4;
        record.port = ntohs(from.sin_port);
        if (u->callback(0, &record.receive) != 0 || record.receive.buf == NULL) {
            continue;
        }
        if (record.receive.len > n) {
            record.receive.len = (s16)n;
        }
        memcpy(record.receive.buf, datagram, record.receive.len);
        u->callback(1, &record.receive);
    }
}

extern "C" {

s16 udp_open(void *src, s32 sport, void *dst, s32 dport, NetSocketEventCallback eventCallback,
             NetUdpReceiveCallback callback) {
    struct sockaddr_in sa;
    (void)src;
    (void)dst;
    (void)dport;
    (void)eventCallback;
    for (s16 i = 0; i < MAX_UDP; i++) {
        UdpSlot *u = &udp_slots[i];
        if (u->used) {
            continue;
        }
        u->fd = sceNetInetSocket(AF_INET, SOCK_DGRAM, 0);
        if (u->fd < 0) {
            return API_NOBUF;
        }
        set_nonblocking(u->fd);
        fill_sockaddr(&sa, 0, (u16)sport);
        if (sceNetInetBind(u->fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
            OSReport("net: UDP port %u is taken\n", (unsigned)(u16)sport);
        }
        u->used = 1;
        u->callback = callback;
        return (s16)(UDP_HANDLE_BASE + i);
    }
    return API_PORTFULL;
}

s16 udp_send(s32 handle, NetworkAddress *src, NetworkAddress *dst, u16 port, UdpSendOptions *options, s8 count,
             send_buffs *buffers) {
    UdpSlot *u = udp_slot(handle);
    struct sockaddr_in sa;
    u8 datagram[2048];
    u32 total = 0;
    (void)src;
    (void)options;
    if (u == NULL) {
        return API_INVALIDHANDLE;
    }
    for (int i = 0; i < count; i++) {
        u16 len = (u16)buffers[i].len;
        if (total + len > sizeof(datagram)) {
            return API_NOBUF;
        }
        memcpy(datagram + total, buffers[i].buff, len);
        total += len;
    }
    fill_sockaddr(&sa, dst->ipv4, port);
    if ((int)sceNetInetSendto(u->fd, datagram, total, 0, (struct sockaddr *)&sa, sizeof(sa)) < 0 && !would_block()) {
        return API_UNREACHABLE;
    }
    return API_SUCCESS;
}

s32 udp_close(s32 nh) {
    UdpSlot *u = udp_slot(nh);
    if (u == NULL) {
        return API_INVALIDHANDLE;
    }
    sceNetInetClose(u->fd);
    memset(u, 0, sizeof(*u));
    return API_SUCCESS;
}

} // extern "C"

// ---------------------------------------------------------------------------
// DNS: each lookup runs on a thread of its own (psp_net_resolve blocks);
// the game polls dns_get_addr.
// ---------------------------------------------------------------------------

struct DnsSlot {
    volatile int state; // 0 free, 1 running, 2 done
    int result;
    u32 address;
    char name[128];
};

static DnsSlot dns_slots[MAX_DNS];

static int dns_thread(SceSize args, void *argp) {
    DnsSlot *d = *(DnsSlot **)argp;
    (void)args;
    d->result = psp_net_resolve(d->name, &d->address);
    d->state = 2;
    sceKernelExitDeleteThread(0);
    return 0;
}

extern "C" {

s16 dns_init(void) {
    return API_SUCCESS;
}

s32 dns_term(void) {
    return API_SUCCESS;
}

// The servers the game found (DHCP's or its settings file's) are not used:
// lookups go to the DNS gateway (net_resolver.c).
s16 dns_set_server(NetworkAddress *server) {
    (void)server;
    return API_SUCCESS;
}

s32 dns_clear_server(void) {
    return API_SUCCESS;
}

s16 dns_open_addr(char *name, s16 len, s32 type) {
    (void)type;
    for (s16 i = 0; i < MAX_DNS; i++) {
        DnsSlot *d = &dns_slots[i];
        SceUID thread;
        if (d->state != 0) {
            continue;
        }
        if (len < 0 || len >= (s16)sizeof(d->name)) {
            return API_GENERAL;
        }
        memcpy(d->name, name, len);
        d->name[len] = 0;
        d->state = 1;
        thread = sceKernelCreateThread("net resolver", dns_thread, 0x17, 0x4000, PSP_THREAD_ATTR_USER, NULL);
        if (thread < 0) {
            d->state = 0;
            return API_NOBUF;
        }
        sceKernelStartThread(thread, sizeof(d), &d);
        return i;
    }
    return API_PORTFULL;
}

s16 dns_get_addr(s16 idx, NetworkAddress *buf, s16 *len, u8 *buf2, s16 *len2, DnsLookupCallback callback) {
    DnsSlot *d;
    (void)buf2;
    (void)callback;
    if (idx < 0 || idx >= MAX_DNS || dns_slots[idx].state == 0) {
        return API_INVALIDHANDLE;
    }
    d = &dns_slots[idx];
    if (d->state != 2) {
        return API_PENDING;
    }
    if (len2 != NULL) {
        *len2 = 0;
    }
    if (d->result != 0) {
        return d->result == PSP_NET_RESOLVE_TIMEOUT ? DNS_ERROR_TIMEOUT : DNS_ERROR_NOT_FOUND;
    }
    if (len != NULL && *len > 0) {
        buf->family = 4;
        buf->ipv4 = swap32(d->address); // see the top of the file: the game's bswap_32 is a no-op here
        *len = 1;
    }
    return API_SUCCESS;
}

s32 dns_close(s16 i) {
    if (i < 0 || i >= MAX_DNS) {
        return API_INVALIDHANDLE;
    }
    // A lookup still running finishes on its own; its slot is freed then.
    while (dns_slots[i].state == 1) {
        sceKernelDelayThread(10 * 1000);
    }
    dns_slots[i].state = 0;
    return API_SUCCESS;
}

} // extern "C"

// ---------------------------------------------------------------------------
// The stack, the interface and DHCP: what the access point gave
// ---------------------------------------------------------------------------

extern "C" {

// The work area the game allocates for the stack: pspnet has its own.
s32 AT_GetInitParam(NetTransportParams *out) {
    memset(out, 0, sizeof(*out));
    out->with_ethernet = 1;
    out->tcp_socket_count = MAX_TCP;
    out->udp_socket_count = MAX_UDP;
    return 32;
}

s32 AT_SetInitParam(NetTransportParams *params) {
    (void)params;
    return 0;
}

s32 AT_SetWorkArea(u8 *data, s32 size) {
    (void)data;
    (void)size;
    return 0;
}

s32 NetSetDefaultThreadPriority(s32 priority) {
    (void)priority;
    return 0;
}

u32 NetStringLength(const char *text) {
    return (u32)strlen(text);
}

s16 avetcp_init(void) {
    return API_SUCCESS;
}

s32 avetcp_term(void) {
    for (s32 i = 0; i < MAX_TCP; i++) {
        if (tcp_slots[i].used) {
            tcp_delete(i);
        }
    }
    for (s32 i = 0; i < MAX_UDP; i++) {
        if (udp_slots[i].used) {
            udp_close(UDP_HANDLE_BASE + i);
        }
    }
    return 0;
}

void arp_start(void) {
}

s32 arp_term(void) {
    return 0;
}

// The Ethernet interface coming up: the access point's connection.
s16 dix_init(void) {
    psp_net_connect();
    return 0;
}

void dix_term(void) {
    psp_net_disconnect();
}

s16 query_link_status(void) {
    return psp_net_link_up() ? 1 : 0;
}

s32 AT_SetEtherNegoMode(s32 mode) {
    (void)mode;
    return 0;
}

s16 init_loopback(void) {
    return 0;
}

s32 loopback_shutdown(void) {
    return 0;
}

s16 if_config(s16 iface, void *req) {
    (void)iface;
    (void)req;
    return 0;
}

s16 if_down(s16 idx, s32 op) {
    (void)idx;
    (void)op;
    return 0;
}

s32 route4_add(u32 dst, u32 mask, u32 gateway) {
    (void)dst;
    (void)mask;
    (void)gateway;
    return 0;
}

s32 route4_del(u32 dst, u32 mask, u32 gateway) {
    (void)dst;
    (void)mask;
    (void)gateway;
    return 0;
}

s16 DHCP_init(s16 iface) {
    (void)iface;
    return 0;
}

s16 DHCP_hostname(char *hostname) {
    (void)hostname;
    return 0;
}

s16 dhcp_discover_and_request(s16 iface, s32 reserved, s32 lease_time, void *ignored, s32 *address, s32 *netmask,
                              s32 *broadcast, s32 retries) {
    u32 ip, mask, gateway, dns1, dns2;
    (void)iface;
    (void)reserved;
    (void)lease_time;
    (void)ignored;
    (void)retries;
    psp_net_get_info(&ip, &mask, &gateway, &dns1, &dns2);
    if (ip == 0) {
        return -1;
    }
    *address = (s32)ip;
    *netmask = (s32)mask;
    *broadcast = (s32)(ip | ~mask);
    return 0;
}

s16 DHCP_get_gateway(void *ignored, s32 *router) {
    u32 ip, mask, gateway, dns1, dns2;
    (void)ignored;
    psp_net_get_info(&ip, &mask, &gateway, &dns1, &dns2);
    *router = (s32)gateway;
    return 0;
}

s16 DHCP_get_dns(void *ignored, char *domain, s32 *dns1, s32 *dns2) {
    u32 ip, mask, gateway, d1, d2;
    (void)ignored;
    psp_net_get_info(&ip, &mask, &gateway, &d1, &d2);
    if (domain != NULL) {
        domain[0] = 0;
    }
    *dns1 = (s32)d1;
    *dns2 = (s32)d2;
    return 0;
}

// The access point renews the lease; the game is told it is a day.
s16 dhcp_get_lease_times(s32 *lease, s32 *renew, s32 *rebind) {
    *lease = 86400;
    *renew = 43200;
    *rebind = 75600;
    return 0;
}

s32 DHCP_release(s32 session, s32 ip, s32 retries) {
    (void)session;
    (void)ip;
    (void)retries;
    return 0;
}

void dhcp_stop(void) {
}

s32 get_task_count(void) {
    return 0;
}

// The broadband adapter's status register: 0 is the Ethernet adapter (a
// modem reads otherwise).
u32 exi_read_status_byte(void) {
    return 0;
}

// PPP: the modem and PPPoE, which the PSP has neither of.
s16 ppp_init(void) {
    return -1;
}

s32 ppp_term(void) {
    return 0;
}

s32 ppp_get_opt(s32 cmd, s32 arg) {
    (void)cmd;
    (void)arg;
    return 0;
}

u8 *ppp_set_modem_property(void *src) {
    (void)src;
    return NULL;
}

s32 ppp_start(NetConnectCfg *cfg) {
    (void)cfg;
    return -1;
}

s16 ppp_stat(NetLinkStatus *status) {
    memset(status, 0, sizeof(*status));
    return -1;
}

s32 ppp_stop(NetWaitParam *param) {
    (void)param;
    return 0;
}

// How long the game thread sleeps each frame while a socket is open. The
// game's main thread runs a frame's CPU work without blocking (the lobby
// draws for 32 of 40 ms, and its waits are a fraction of a millisecond), so
// threads below it never run; one of the system's network threads, below it
// and beyond the game's reach, is what puts queued data on the air. Without
// this, on hardware, a packet the socket took stays queued until the game
// stops (the login's DB reached a server only when the game was closed).
#define NET_YIELD_US 1000

void psp_net_poll(void) {
    int open = 0;
    for (s16 i = 0; i < MAX_TCP; i++) {
        if (tcp_slots[i].used && tcp_slots[i].fd >= 0) {
            tcp_poll(&tcp_slots[i], i);
            open = 1;
        }
    }
    for (s16 i = 0; i < MAX_UDP; i++) {
        if (udp_slots[i].used) {
            udp_poll(&udp_slots[i], (s16)(UDP_HANDLE_BASE + i));
            open = 1;
        }
    }
    if (open) {
        sceKernelDelayThread(NET_YIELD_US);
    }
}

} // extern "C"
