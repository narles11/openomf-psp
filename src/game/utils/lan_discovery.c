#include "game/utils/lan_discovery.h"

#include <string.h>

#include "platform/time.h"
#include "utils/log.h"

// "OpenOMF game here", then the game's port as two bytes, high byte first.
static const char MAGIC[] = "OMF2097LAN1";
#define MAGIC_LEN (sizeof(MAGIC) - 1)
#define PACKET_LEN (MAGIC_LEN + 2)
#define ANNOUNCE_INTERVAL_MS 1000

// A joining player asking the host to answer, and the host's answer.
static const char ASK[] = "OMF2097ASK1";
static const char ANSWER[] = "OMF2097HEY1";
#define ASK_LEN (sizeof(ASK) - 1)
#define ANSWER_LEN (sizeof(ANSWER) - 1)

// the announcer whose counts lan_host_intercept adds to
static lan_announcer *intercept_announcer = NULL;

// Fills in the broadcast targets: 255.255.255.255 and, if given, `extra_target`.
static int set_broadcast_targets(ENetAddress *targets, uint16_t port, const char *extra_target) {
    int count = 0;
    targets[count].host = ENET_HOST_BROADCAST;
    targets[count].port = port;
    count++;
    if(extra_target && extra_target[0] && strcmp(extra_target, "255.255.255.255") != 0) {
        if(enet_address_set_host_ip(&targets[count], extra_target) == 0) {
            targets[count].port = port;
            count++;
        } else {
            log_warn("LAN: ignoring bad broadcast address %s", extra_target);
        }
    }
    return count;
}

// Opens a socket listening on the discovery port, or returns ENET_SOCKET_NULL.
static ENetSocket open_discovery_socket(void) {
    ENetSocket s = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if(s == ENET_SOCKET_NULL) {
        return s;
    }
    enet_socket_set_option(s, ENET_SOCKOPT_REUSEADDR, 1);
    enet_socket_set_option(s, ENET_SOCKOPT_NONBLOCK, 1);
    enet_socket_set_option(s, ENET_SOCKOPT_BROADCAST, 1);
    // Announcements are tiny and only the newest matters: keep few waiting, so unread ones
    // cannot use up a PSP's small network memory.
    enet_socket_set_option(s, ENET_SOCKOPT_RCVBUF, 2048);
    ENetAddress any;
    any.host = ENET_HOST_ANY;
    any.port = LAN_DISCOVERY_PORT;
    if(enet_socket_bind(s, &any) < 0) {
        enet_socket_destroy(s);
        return ENET_SOCKET_NULL;
    }
    return s;
}

static void answer_ask(ENetSocket from_socket, const ENetAddress *to) {
    ENetBuffer buf;
    buf.data = (void *)ANSWER;
    buf.dataLength = ANSWER_LEN;
    enet_socket_send(from_socket, to, &buf, 1);
}

bool lan_announce_start(lan_announcer *a, uint16_t game_port, const char *extra_target, ENetSocket via_socket) {
    memset(a, 0, sizeof(*a));
    a->probe = open_discovery_socket();
    if(a->probe == ENET_SOCKET_NULL) {
        log_info("LAN: could not listen on port %d while hosting", LAN_DISCOVERY_PORT);
    }
    if(via_socket != ENET_SOCKET_NULL) {
        // Sending from the game's own socket means the console has sent something from the game port
        // before anyone tries to connect to it.
        a->socket = via_socket;
        a->owns_socket = false;
    } else {
        a->socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
        if(a->socket == ENET_SOCKET_NULL) {
            log_warn("LAN: could not create the announcement socket");
            return false;
        }
        a->owns_socket = true;
        enet_socket_set_option(a->socket, ENET_SOCKOPT_NONBLOCK, 1);
    }
    if(enet_socket_set_option(a->socket, ENET_SOCKOPT_BROADCAST, 1) < 0) {
        log_warn("LAN: could not allow broadcast on the announcement socket");
    }
    a->game_port = game_port;
    a->target_count = set_broadcast_targets(a->targets, LAN_DISCOVERY_PORT, extra_target);
    log_info("LAN: announcing game port %u", game_port);
    lan_announce_tick(a);
    return true;
}

// Up to a /22 network (1022 addresses, common on mesh routers), nearest first, one address every 50 ms (the rate
// tested on a PSP Go). The sweep repeats 30 seconds after each round, to catch a console that joins the network later.
#define SWEEP_MAX 1022
#define SWEEP_PER_STEP 1
#define SWEEP_INTERVAL_MS 50
#define SWEEP_REPEAT_MS 30000

void lan_announce_sweep(lan_announcer *a, const char *own_ip, const char *broadcast_ip) {
    ENetAddress own, bcast;
    if(!own_ip || !broadcast_ip || enet_address_set_host_ip(&own, own_ip) != 0 ||
       enet_address_set_host_ip(&bcast, broadcast_ip) != 0) {
        return;
    }
    uint32_t o = ENET_NET_TO_HOST_32(own.host);
    uint32_t b = ENET_NET_TO_HOST_32(bcast.host);
    // own XOR broadcast leaves out host bits that are set in our own address, so fill in every bit
    // below the highest one: 192.168.4.67 with broadcast 192.168.7.255 gives 0x3BC, which becomes 0x3FF.
    uint32_t hostmask = o ^ b;
    hostmask |= hostmask >> 1;
    hostmask |= hostmask >> 2;
    hostmask |= hostmask >> 4;
    hostmask |= hostmask >> 8;
    hostmask |= hostmask >> 16;
    if(b == 0xFFFFFFFF || (hostmask & (hostmask + 1)) != 0 || hostmask < 2) {
        log_info("LAN: not introducing this console (address %s, broadcast %s)", own_ip, broadcast_ip);
        return; // not a usable network
    }
    a->sweep_own = o;
    a->sweep_lo = (o & ~hostmask) + 1;
    a->sweep_hi = b - 1;
    a->sweep_k = 0;
    a->sweep_sent = 0;
    a->sweep_last_ms = 0;
    a->sweep_done_ms = 0;
}

// Returns false once every address has been tried.
static bool sweep_send_one(lan_announcer *a, const ENetBuffer *buf) {
    // Nearest first: own+1, own-1, own+2, own-2, ...
    for(;;) {
        a->sweep_k++;
        int64_t d = (a->sweep_k + 1) / 2;
        int64_t target = (a->sweep_k & 1) ? (int64_t)a->sweep_own + d : (int64_t)a->sweep_own - d;
        bool past_lo = (int64_t)a->sweep_own - d < (int64_t)a->sweep_lo;
        bool past_hi = (int64_t)a->sweep_own + d > (int64_t)a->sweep_hi;
        if((past_lo && past_hi) || a->sweep_sent >= SWEEP_MAX) {
            return false;
        }
        if(target < (int64_t)a->sweep_lo || target > (int64_t)a->sweep_hi) {
            continue;
        }
        ENetAddress to;
        to.host = ENET_HOST_TO_NET_32((uint32_t)target);
        to.port = LAN_DISCOVERY_PORT;
        enet_socket_send(a->socket, &to, buf, 1);
        a->sweep_sent++;
        return true;
    }
}

static void sweep_step(lan_announcer *a, const ENetBuffer *buf) {
    if(a->sweep_hi == 0) {
        return;
    }
    uint64_t now = time_ms();
    if(a->sweep_done_ms != 0) {
        // finished a round: start the next one after a pause
        if(now - a->sweep_done_ms < SWEEP_REPEAT_MS) {
            return;
        }
        a->sweep_done_ms = 0;
        a->sweep_k = 0;
        a->sweep_sent = 0;
    }
    if(a->sweep_last_ms != 0 && now - a->sweep_last_ms < SWEEP_INTERVAL_MS) {
        return;
    }
    a->sweep_last_ms = now;
    for(int i = 0; i < SWEEP_PER_STEP; i++) {
        if(!sweep_send_one(a, buf)) {
            a->sweep_rounds++;
            if(a->sweep_rounds <= 2) {
                log_info("LAN: introduced this console to %d nearby addresses", a->sweep_sent);
            }
            a->sweep_done_ms = now;
            return;
        }
    }
}

void lan_announce_tick(lan_announcer *a) {
    if(a->socket == ENET_SOCKET_NULL) {
        return;
    }
    {
        unsigned char packet[PACKET_LEN];
        memcpy(packet, MAGIC, MAGIC_LEN);
        packet[MAGIC_LEN] = (unsigned char)(a->game_port >> 8);
        packet[MAGIC_LEN + 1] = (unsigned char)(a->game_port & 0xFF);
        ENetBuffer sbuf;
        sbuf.data = packet;
        sbuf.dataLength = sizeof(packet);
        sweep_step(a, &sbuf);
    }
    // Read the discovery port: our own announcements come back here, and joining players' asks.
    for(int i = 0; a->probe != ENET_SOCKET_NULL && i < 16; i++) {
        unsigned char packet[64];
        ENetBuffer rbuf;
        rbuf.data = packet;
        rbuf.dataLength = sizeof(packet);
        ENetAddress from;
        int len = enet_socket_receive(a->probe, &from, &rbuf, 1);
        if(len <= 0) {
            break;
        }
        bool is_ask = len == (int)ASK_LEN && memcmp(packet, ASK, ASK_LEN) == 0;
        bool is_announcement = len == (int)PACKET_LEN && memcmp(packet, MAGIC, MAGIC_LEN) == 0;
        if(is_announcement) {
            a->probe_own++; // most likely our own
            continue;
        }
        if(is_ask) {
            a->probe_asks++;
        } else {
            a->probe_other++;
        }
        if(a->probe_logged < 5) {
            a->probe_logged++;
            char ip[32] = "?";
            enet_address_get_host_ip(&from, ip, sizeof(ip));
            log_info("LAN: port %d received %d bytes from %s port %u%s", LAN_DISCOVERY_PORT, len, ip, from.port,
                     is_ask ? " (a player looking for games)" : "");
        }
        if(is_ask) {
            answer_ask(a->socket, &from);
        }
    }
    uint64_t now = time_ms();
    if(a->last_send_ms != 0 && now - a->last_send_ms < ANNOUNCE_INTERVAL_MS) {
        return;
    }
    a->last_send_ms = now;

    unsigned char packet[PACKET_LEN];
    memcpy(packet, MAGIC, MAGIC_LEN);
    packet[MAGIC_LEN] = (unsigned char)(a->game_port >> 8);
    packet[MAGIC_LEN + 1] = (unsigned char)(a->game_port & 0xFF);
    ENetBuffer buf;
    buf.data = packet;
    buf.dataLength = sizeof(packet);
    if(a->last_status_ms == 0) {
        a->last_status_ms = now;
    } else if(now - a->last_status_ms >= 5000) {
        a->last_status_ms = now;
        log_info("LAN host: sent %u (%u failed); port %d heard own %u, asks %u, other %u; game port heard %u (asks %u)",
                 a->sent, a->send_failed, LAN_DISCOVERY_PORT, a->probe_own, a->probe_asks, a->probe_other,
                 a->game_packets, a->game_asks);
    }
    for(int i = 0; i < a->target_count; i++) {
        a->sent++;
        if(enet_socket_send(a->socket, &a->targets[i], &buf, 1) < 0) {
            a->send_failed++;
            log_debug("LAN: announcement to target %d failed", i);
        }
    }
}

void lan_announce_stop(lan_announcer *a) {
    if(intercept_announcer == a) {
        intercept_announcer = NULL;
    }
    if(a->probe != ENET_SOCKET_NULL) {
        enet_socket_destroy(a->probe);
        a->probe = ENET_SOCKET_NULL;
    }
    if(a->socket != ENET_SOCKET_NULL && a->owns_socket) {
        enet_socket_destroy(a->socket);
    }
    a->socket = ENET_SOCKET_NULL;
}

void lan_host_intercept_set_announcer(lan_announcer *a) {
    intercept_announcer = a;
}

int ENET_CALLBACK lan_host_intercept(ENetHost *host, ENetEvent *event) {
    (void)event;
    if(intercept_announcer) {
        intercept_announcer->game_packets++;
    }
    // Log the first few packets of any kind, to see whether anything reaches the game port at all.
    static int logged_packets = 0;
    if(logged_packets < 5) {
        logged_packets++;
        char from[32] = "?";
        enet_address_get_host_ip(&host->receivedAddress, from, sizeof(from));
        log_info("LAN: game port received %u bytes from %s", (unsigned)host->receivedDataLength, from);
    }
    if(host->receivedDataLength != ASK_LEN || memcmp(host->receivedData, ASK, ASK_LEN) != 0) {
        return 0; // not ours, let ENet handle it
    }
    if(intercept_announcer) {
        intercept_announcer->game_asks++;
    }
    answer_ask(host->socket, &host->receivedAddress);

    // Log each asking player once, not every second.
    static enet_uint32 last_logged_host = 0;
    if(host->receivedAddress.host != last_logged_host) {
        last_logged_host = host->receivedAddress.host;
        char ip[32] = "?";
        enet_address_get_host_ip(&host->receivedAddress, ip, sizeof(ip));
        log_info("LAN: answered a player looking for games at %s", ip);
    }
    return 1;
}

static void lan_finder_ask(lan_finder *f, bool now_please) {
    if(f->game_port == 0 || f->ask_socket == ENET_SOCKET_NULL) {
        return;
    }
    uint64_t now = time_ms();
    if(!now_please && f->last_ask_ms != 0 && now - f->last_ask_ms < ANNOUNCE_INTERVAL_MS) {
        return;
    }
    f->last_ask_ms = now;
    ENetBuffer buf;
    buf.data = (void *)ASK;
    buf.dataLength = ASK_LEN;
    // Ask at the game's port and at the discovery port, in case one of them does not get through.
    for(int i = 0; i < f->ask_target_count; i++) {
        for(int p = 0; p < 2; p++) {
            f->ask_targets[i].port = p == 0 ? f->game_port : LAN_DISCOVERY_PORT;
            f->asks_sent++;
            if(enet_socket_send(f->ask_socket, &f->ask_targets[i], &buf, 1) < 0) {
                f->asks_failed++;
                if(!f->ask_failure_logged) {
                    f->ask_failure_logged = true;
                    log_info("LAN: could not send an ask to target %d port %u", i, f->ask_targets[i].port);
                }
            }
        }
    }
}

void lan_finder_set_game_port(lan_finder *f, uint16_t game_port) {
    if(f->game_port == 0) {
        f->game_port = game_port;
    }
    lan_finder_ask(f, true);
}

bool lan_finder_start(lan_finder *f, const char *extra_target) {
    memset(f, 0, sizeof(*f));
    f->ask_socket = ENET_SOCKET_NULL;
    f->ask_target_count = set_broadcast_targets(f->ask_targets, 0, extra_target);
    f->socket = open_discovery_socket();
    if(f->socket == ENET_SOCKET_NULL) {
        log_warn("LAN: could not listen on port %d for games", LAN_DISCOVERY_PORT);
        return false;
    }
    f->ask_socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if(f->ask_socket != ENET_SOCKET_NULL) {
        enet_socket_set_option(f->ask_socket, ENET_SOCKOPT_NONBLOCK, 1);
        enet_socket_set_option(f->ask_socket, ENET_SOCKOPT_BROADCAST, 1);
    }
    log_info("LAN: searching for games");
    return true;
}

bool lan_finder_poll(lan_finder *f, char *host_ip, size_t host_ip_len, uint16_t *game_port) {
    if(f->socket == ENET_SOCKET_NULL) {
        return false;
    }
    bool found = false;
    // Read everything waiting, keeping the newest valid announcement. Answers come to the ask socket.
    ENetSocket sockets[2] = {f->socket, f->ask_socket};
    for(int s = 0; s < 2; s++) {
        for(int i = 0; sockets[s] != ENET_SOCKET_NULL && i < 16; i++) {
            unsigned char packet[64];
            ENetBuffer buf;
            buf.data = packet;
            buf.dataLength = sizeof(packet);
            ENetAddress from;
            int len = enet_socket_receive(sockets[s], &from, &buf, 1);
            if(len <= 0) {
                break;
            }
            if(len == (int)ANSWER_LEN && memcmp(packet, ANSWER, ANSWER_LEN) == 0) {
                f->answers++;
                if(!f->host_answered) {
                    f->host_answered = true;
                    char ip[32] = "?";
                    enet_address_get_host_ip(&from, ip, sizeof(ip));
                    log_info("LAN: the game at %s answered", ip);
                }
                continue;
            }
            if(len == (int)ASK_LEN && memcmp(packet, ASK, ASK_LEN) == 0) {
                f->asks_seen++; // our own, come back
                continue;
            }
            if(len != (int)PACKET_LEN || memcmp(packet, MAGIC, MAGIC_LEN) != 0) {
                f->other++;
                continue;
            }
            f->announcements++;
            uint16_t port = (uint16_t)((packet[MAGIC_LEN] << 8) | packet[MAGIC_LEN + 1]);
            if(port == 0 || enet_address_get_host_ip(&from, host_ip, host_ip_len) != 0) {
                continue;
            }
            *game_port = port;
            f->game_port = port;
            found = true;
        }
    }
    lan_finder_ask(f, false);
    uint64_t now = time_ms();
    if(f->last_status_ms == 0) {
        f->last_status_ms = now;
    } else if(now - f->last_status_ms >= 5000) {
        f->last_status_ms = now;
        log_info("LAN search: heard %u announcements, %u answers, own asks back %u, other %u; asks sent %u (%u failed)",
                 f->announcements, f->answers, f->asks_seen, f->other, f->asks_sent, f->asks_failed);
    }
    return found;
}

void lan_finder_stop(lan_finder *f) {
    // one last ask, so the host has just answered when the connection starts
    lan_finder_ask(f, true);
    if(f->socket != ENET_SOCKET_NULL) {
        enet_socket_destroy(f->socket);
        f->socket = ENET_SOCKET_NULL;
    }
    if(f->ask_socket != ENET_SOCKET_NULL) {
        enet_socket_destroy(f->ask_socket);
        f->ask_socket = ENET_SOCKET_NULL;
    }
}
