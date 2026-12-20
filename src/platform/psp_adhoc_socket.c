#ifdef __PSP__

#include "platform/psp_adhoc_socket.h"

#include <enet/enet.h>
#include <pspnet_adhoc.h>
#include <psptypes.h>
// The PSP SDK's thread header has enum values too big for ISO C.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#include <pspthreadman.h>
#pragma GCC diagnostic pop
#include <stdio.h>
#include <string.h>

#include "platform/time.h"
#include "utils/log.h"

// ENet's own functions, which the linker renames when it redirects calls here.
ENetSocket __real_enet_socket_create(ENetSocketType type);
int __real_enet_socket_bind(ENetSocket socket, const ENetAddress *address);
int __real_enet_socket_get_address(ENetSocket socket, ENetAddress *address);
int __real_enet_socket_set_option(ENetSocket socket, ENetSocketOption option, int value);
int __real_enet_socket_get_option(ENetSocket socket, ENetSocketOption option, int *value);
int __real_enet_socket_send(ENetSocket socket, const ENetAddress *address, const ENetBuffer *buffers,
                            size_t buffer_count);
int __real_enet_socket_receive(ENetSocket socket, ENetAddress *address, ENetBuffer *buffers, size_t buffer_count);
int __real_enet_socket_wait(ENetSocket socket, enet_uint32 *condition, enet_uint32 timeout);
int __real_enet_socket_shutdown(ENetSocket socket, ENetSocketShutdown how);
void __real_enet_socket_destroy(ENetSocket socket);
int __real_enet_address_set_host_ip(ENetAddress *address, const char *name);
int __real_enet_address_set_host(ENetAddress *address, const char *name);
int __real_enet_address_get_host_ip(const ENetAddress *address, char *name, size_t name_length);

ENetSocket __wrap_enet_socket_create(ENetSocketType type);
int __wrap_enet_socket_bind(ENetSocket socket, const ENetAddress *address);
int __wrap_enet_socket_get_address(ENetSocket socket, ENetAddress *address);
int __wrap_enet_socket_set_option(ENetSocket socket, ENetSocketOption option, int value);
int __wrap_enet_socket_get_option(ENetSocket socket, ENetSocketOption option, int *value);
// Sends the datagrams waiting on socket `s`, if any.
int __wrap_enet_socket_send(ENetSocket socket, const ENetAddress *address, const ENetBuffer *buffers,
                            size_t buffer_count);
int __wrap_enet_socket_receive(ENetSocket socket, ENetAddress *address, ENetBuffer *buffers, size_t buffer_count);
int __wrap_enet_socket_wait(ENetSocket socket, enet_uint32 *condition, enet_uint32 timeout);
int __wrap_enet_socket_shutdown(ENetSocket socket, ENetSocketShutdown how);
void __wrap_enet_socket_destroy(ENetSocket socket);
int __wrap_enet_address_set_host_ip(ENetAddress *address, const char *name);
int __wrap_enet_address_set_host(ENetAddress *address, const char *name);
int __wrap_enet_address_get_host_ip(const ENetAddress *address, char *name, size_t name_length);

// Ad hoc socket handles start here, well above the numbers real sockets get.
#define SHIM_BASE 0x4000
#define SHIM_MAX 8
#define MAX_KNOWN 16
// The PSP keeps this much of what arrives for each socket until it is read. It comes out of
// the network library's memory, shared by every socket.
#define PDP_BUFFER_SIZE 0x2000
#define PDP_MAX_DATAGRAM 2048
// The PSP's ad hoc radio carries only so many packets a second, far fewer than over a router.
// So everything a socket sends to one place before it next looks for incoming packets goes out
// as one ad hoc packet: a header, then each datagram with its length in front. Kept under the
// size the PSP sends in one piece (1444 bytes).
#define BATCH_MAX 1440
static const uint8_t BATCH_MAGIC[2] = {0x0A, 0xDB};
#define ADHOC_ERROR_WOULD_BLOCK 0x80410709
// The PSP's send queue is full for now.
#define NET_ERROR_NO_SPACE 0x80410001
#define SEND_RETRIES 3
// How often to write each socket's traffic to the log.
#define STATS_INTERVAL_MS 10000
// Ports given to sockets bound to port 0.
#define EPHEMERAL_FIRST 50000
#define EPHEMERAL_COUNT 10000

typedef struct {
    bool used;
    int pdp;             // the PSP's id for the ad hoc socket, or -1 until it is opened
    unsigned short port; // our port, or 0 until bound
    // Traffic since the socket was opened, for the log.
    unsigned sent, send_failed, received, receive_failed;
    unsigned last_send_error, last_receive_error;
    unsigned logged_sent, logged_received;
    unsigned datagrams_sent; // before batching, for the log
    // Datagrams waiting to go out together, all to one place.
    uint8_t out[BATCH_MAX];
    size_t out_len;
    uint8_t out_mac[6];
    unsigned short out_port;
    // An ad hoc packet received, and how far through its datagrams we are.
    uint8_t in[PDP_MAX_DATAGRAM];
    size_t in_len, in_pos;
    uint8_t in_mac[6];
    unsigned short in_port;
} shim_socket;

static bool enabled = false;
static uint8_t own_mac[6];
static shim_socket shims[SHIM_MAX];
// MAC addresses heard from, so a reply can go back to the whole address.
static uint8_t known[MAX_KNOWN][6];
static int known_count = 0;
static int known_next = 0;
static unsigned next_ephemeral = 0;
static int send_errors = 0;
static int receive_errors = 0;
static uint64_t stats_logged_ms = 0;

static const uint8_t BROADCAST_MAC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static shim_socket *shim_get(ENetSocket socket) {
    if(socket < SHIM_BASE || socket >= SHIM_BASE + SHIM_MAX || !shims[socket - SHIM_BASE].used) {
        return NULL;
    }
    return &shims[socket - SHIM_BASE];
}

static uint32_t mac_to_host(const uint8_t mac[6]) {
    uint32_t host;
    memcpy(&host, mac + 2, 4);
    return host;
}

static void remember_mac(const uint8_t mac[6]) {
    for(int i = 0; i < known_count; i++) {
        if(memcmp(known[i], mac, 6) == 0) {
            return;
        }
    }
    memcpy(known[known_next], mac, 6);
    known_next = (known_next + 1) % MAX_KNOWN;
    if(known_count < MAX_KNOWN) {
        known_count++;
    }
    log_debug("Ad hoc: heard from %02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

// Finds the whole MAC address for an ENet address. Returns false if unknown.
static bool host_to_mac(uint32_t host, uint8_t mac[6]) {
    if(host == ENET_HOST_BROADCAST) {
        memcpy(mac, BROADCAST_MAC, 6);
        return true;
    }
    if(host == mac_to_host(own_mac)) {
        memcpy(mac, own_mac, 6);
        return true;
    }
    for(int i = 0; i < known_count; i++) {
        if(mac_to_host(known[i]) == host) {
            memcpy(mac, known[i], 6);
            return true;
        }
    }
    // Not heard from yet: guess that it was made by the same company as ours.
    mac[0] = own_mac[0];
    mac[1] = own_mac[1];
    memcpy(mac + 2, &host, 4);
    return false;
}

static bool shim_open(shim_socket *s) {
    if(s->pdp >= 0) {
        return true;
    }
    if(s->port == 0) {
        s->port = EPHEMERAL_FIRST + (next_ephemeral++ + own_mac[5] * 37) % EPHEMERAL_COUNT;
    }
    int id = sceNetAdhocPdpCreate(own_mac, s->port, PDP_BUFFER_SIZE, 0);
    if(id < 0) {
        log_error("Ad hoc: could not open port %u: 0x%08X", s->port, (unsigned)id);
        return false;
    }
    s->pdp = id;
    log_debug("Ad hoc: opened port %u", s->port);
    return true;
}

void psp_adhoc_socket_enable(bool on, const uint8_t mac[6]) {
    enabled = on;
    if(on) {
        memcpy(own_mac, mac, 6);
        known_count = 0;
        known_next = 0;
        send_errors = 0;
        receive_errors = 0;
    }
}

bool psp_adhoc_socket_enabled(void) {
    return enabled;
}

uint32_t psp_adhoc_socket_own_host(void) {
    return mac_to_host(own_mac);
}

static void log_traffic(const shim_socket *s) {
    log_info("Ad hoc: port %u sent %u packets holding %u (failed %u, last error %08X), received %u (failed %u, last "
             "error %08X)",
             s->port, s->sent, s->datagrams_sent, s->send_failed, s->last_send_error, s->received, s->receive_failed,
             s->last_receive_error);
}

// Every few seconds, writes the traffic of each socket that had any since last time.
static void log_traffic_now_and_then(void) {
    uint64_t now = time_ms();
    if(now - stats_logged_ms < STATS_INTERVAL_MS) {
        return;
    }
    stats_logged_ms = now;
    for(int i = 0; i < SHIM_MAX; i++) {
        shim_socket *s = &shims[i];
        if(s->used && s->pdp >= 0 && (s->sent != s->logged_sent || s->received != s->logged_received)) {
            log_traffic(s);
            s->logged_sent = s->sent;
            s->logged_received = s->received;
        }
    }
}

ENetSocket __wrap_enet_socket_create(ENetSocketType type) {
    if(!enabled) {
        return __real_enet_socket_create(type);
    }
    if(type != ENET_SOCKET_TYPE_DATAGRAM) {
        return ENET_SOCKET_NULL;
    }
    for(int i = 0; i < SHIM_MAX; i++) {
        if(!shims[i].used) {
            memset(&shims[i], 0, sizeof(shims[i]));
            shims[i].used = true;
            shims[i].pdp = -1;
            return SHIM_BASE + i;
        }
    }
    log_error("Ad hoc: out of sockets");
    return ENET_SOCKET_NULL;
}

int __wrap_enet_socket_bind(ENetSocket socket, const ENetAddress *address) {
    shim_socket *s = shim_get(socket);
    if(s == NULL) {
        return __real_enet_socket_bind(socket, address);
    }
    if(s->pdp >= 0) {
        return -1;
    }
    s->port = address ? address->port : 0;
    return shim_open(s) ? 0 : -1;
}

int __wrap_enet_socket_get_address(ENetSocket socket, ENetAddress *address) {
    shim_socket *s = shim_get(socket);
    if(s == NULL) {
        return __real_enet_socket_get_address(socket, address);
    }
    address->host = mac_to_host(own_mac);
    address->port = s->port;
    return 0;
}

int __wrap_enet_socket_set_option(ENetSocket socket, ENetSocketOption option, int value) {
    if(shim_get(socket) == NULL) {
        return __real_enet_socket_set_option(socket, option, value);
    }
    // Ad hoc sockets never block here, can always broadcast, and have a fixed buffer.
    return 0;
}

int __wrap_enet_socket_get_option(ENetSocket socket, ENetSocketOption option, int *value) {
    if(shim_get(socket) == NULL) {
        return __real_enet_socket_get_option(socket, option, value);
    }
    *value = (option == ENET_SOCKOPT_RCVBUF || option == ENET_SOCKOPT_SNDBUF) ? PDP_BUFFER_SIZE : 0;
    return 0;
}

static void batch_flush(shim_socket *s) {
    if(s == NULL || s->out_len == 0 || s->pdp < 0) {
        return;
    }
    int ret = sceNetAdhocPdpSend(s->pdp, s->out_mac, s->out_port, s->out, s->out_len, 0, 1);
    for(int tries = 0;
        tries < SEND_RETRIES && ((unsigned)ret == ADHOC_ERROR_WOULD_BLOCK || (unsigned)ret == NET_ERROR_NO_SPACE);
        tries++) {
        // The radio is still busy with earlier packets; give it a moment.
        sceKernelDelayThread(1000);
        ret = sceNetAdhocPdpSend(s->pdp, s->out_mac, s->out_port, s->out, s->out_len, 0, 1);
    }
    if(ret < 0) {
        // Treat it as lost on the way: ENet sends again what matters.
        s->send_failed++;
        s->last_send_error = (unsigned)ret;
        if(send_errors++ < 5) {
            log_warn("Ad hoc: sending to port %u failed: 0x%08X", s->out_port, (unsigned)ret);
        }
    } else {
        s->sent++;
    }
    s->out_len = 0;
}

// Sends what every socket has waiting. Some sockets only ever send (the game's announcements), so this runs
// whenever any socket looks for incoming packets, which the game does every frame.
static void batch_flush_all(void) {
    for(int i = 0; i < SHIM_MAX; i++) {
        if(shims[i].used) {
            batch_flush(&shims[i]);
        }
    }
}

int __wrap_enet_socket_send(ENetSocket socket, const ENetAddress *address, const ENetBuffer *buffers,
                            size_t buffer_count) {
    shim_socket *s = shim_get(socket);
    if(s == NULL) {
        return __real_enet_socket_send(socket, address, buffers, buffer_count);
    }
    if(address == NULL || !shim_open(s)) {
        return -1;
    }
    size_t len = 0;
    for(size_t i = 0; i < buffer_count; i++) {
        len += buffers[i].dataLength;
    }
    if(len + 4 > BATCH_MAX) {
        return -1; // ENet keeps its packets smaller than this
    }
    uint8_t mac[6];
    host_to_mac(address->host, mac);
    if(s->out_len > 0 &&
       (memcmp(mac, s->out_mac, 6) != 0 || address->port != s->out_port || s->out_len + 2 + len > BATCH_MAX)) {
        batch_flush(s);
    }
    if(s->out_len == 0) {
        memcpy(s->out, BATCH_MAGIC, 2);
        s->out_len = 2;
        memcpy(s->out_mac, mac, 6);
        s->out_port = address->port;
    }
    s->out[s->out_len++] = (uint8_t)(len >> 8);
    s->out[s->out_len++] = (uint8_t)len;
    for(size_t i = 0; i < buffer_count; i++) {
        memcpy(s->out + s->out_len, buffers[i].data, buffers[i].dataLength);
        s->out_len += buffers[i].dataLength;
    }
    s->datagrams_sent++;
    return (int)len;
}

// Hands out the next datagram of the last ad hoc packet received. Returns its length, or -1 if there are no more.
static int batch_next(shim_socket *s, ENetAddress *address, ENetBuffer *buffer) {
    if(s->in_pos + 2 > s->in_len) {
        return -1;
    }
    size_t len = ((size_t)s->in[s->in_pos] << 8) | s->in[s->in_pos + 1];
    s->in_pos += 2;
    if(s->in_pos + len > s->in_len || len > buffer->dataLength) {
        s->in_pos = s->in_len; // damaged: drop the rest
        return -1;
    }
    memcpy(buffer->data, s->in + s->in_pos, len);
    s->in_pos += len;
    if(address != NULL) {
        address->host = mac_to_host(s->in_mac);
        address->port = s->in_port;
    }
    return (int)len;
}

int __wrap_enet_socket_receive(ENetSocket socket, ENetAddress *address, ENetBuffer *buffers, size_t buffer_count) {
    shim_socket *s = shim_get(socket);
    if(s == NULL) {
        return __real_enet_socket_receive(socket, address, buffers, buffer_count);
    }
    if(buffer_count != 1 || !shim_open(s)) {
        return -1;
    }
    // Whatever was sent since the last look goes out now, one packet for each place.
    batch_flush_all();
    log_traffic_now_and_then();
    for(;;) {
        int len = batch_next(s, address, &buffers[0]);
        if(len >= 0) {
            return len;
        }
        int got = (int)sizeof(s->in);
        unsigned short port = 0;
        s->in_len = 0;
        s->in_pos = 0;
        int ret = sceNetAdhocPdpRecv(s->pdp, s->in_mac, &port, s->in, &got, 0, 1);
        if(ret < 0) {
            if((unsigned)ret != ADHOC_ERROR_WOULD_BLOCK) {
                s->receive_failed++;
                s->last_receive_error = (unsigned)ret;
                if(receive_errors++ < 5) {
                    log_warn("Ad hoc: receiving on port %u failed: 0x%08X", s->port, (unsigned)ret);
                }
            }
            return 0;
        }
        if(memcmp(s->in_mac, own_mac, 6) == 0) {
            continue; // our own broadcast
        }
        if(got < 2 || memcmp(s->in, BATCH_MAGIC, 2) != 0) {
            continue; // not from this game (or from an older version of it)
        }
        s->received++;
        remember_mac(s->in_mac);
        s->in_len = (size_t)got;
        s->in_pos = 2;
        s->in_port = port;
    }
}

int __wrap_enet_socket_wait(ENetSocket socket, enet_uint32 *condition, enet_uint32 timeout) {
    if(shim_get(socket) == NULL) {
        return __real_enet_socket_wait(socket, condition, timeout);
    }
    // The PSP has no way to wait for an ad hoc packet here, so nap briefly and
    // let ENet look again; ENet keeps calling until its own time runs out.
    batch_flush_all();
    if(timeout == 0) {
        *condition = ENET_SOCKET_WAIT_NONE;
        return 0;
    }
    sceKernelDelayThread((timeout < 2 ? timeout : 2) * 1000);
    *condition &= ENET_SOCKET_WAIT_RECEIVE;
    return 0;
}

int __wrap_enet_socket_shutdown(ENetSocket socket, ENetSocketShutdown how) {
    if(shim_get(socket) == NULL) {
        return __real_enet_socket_shutdown(socket, how);
    }
    return 0;
}

void __wrap_enet_socket_destroy(ENetSocket socket) {
    shim_socket *s = shim_get(socket);
    if(s == NULL) {
        __real_enet_socket_destroy(socket);
        return;
    }
    if(s->pdp >= 0) {
        batch_flush(s);
        sceNetAdhocPdpDelete(s->pdp, 0);
        log_traffic(s);
    }
    s->used = false;
    s->pdp = -1;
    s->port = 0;
}

// ENet reads and writes addresses with the PSP's internet library, which is not
// started in ad hoc mode, so do it here.
static int parse_dotted(ENetAddress *address, const char *name) {
    unsigned a, b, c, d;
    char extra;
    if(name == NULL || sscanf(name, "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) != 4 || a > 255 || b > 255 || c > 255 ||
       d > 255) {
        return -1;
    }
    uint8_t bytes[4] = {a, b, c, d};
    memcpy(&address->host, bytes, 4);
    return 0;
}

int __wrap_enet_address_set_host_ip(ENetAddress *address, const char *name) {
    if(!enabled) {
        return __real_enet_address_set_host_ip(address, name);
    }
    return parse_dotted(address, name);
}

int __wrap_enet_address_set_host(ENetAddress *address, const char *name) {
    if(!enabled) {
        return __real_enet_address_set_host(address, name);
    }
    return parse_dotted(address, name);
}

int __wrap_enet_address_get_host_ip(const ENetAddress *address, char *name, size_t name_length) {
    if(!enabled) {
        return __real_enet_address_get_host_ip(address, name, name_length);
    }
    uint8_t bytes[4];
    memcpy(bytes, &address->host, 4);
    int n = snprintf(name, name_length, "%u.%u.%u.%u", bytes[0], bytes[1], bytes[2], bytes[3]);
    return (n < 0 || (size_t)n >= name_length) ? -1 : 0;
}

#endif // __PSP__
