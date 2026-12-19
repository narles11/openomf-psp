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

// A joining player asking the host to connect to it: then the game's port (two bytes, high byte first).
static const char JOIN[] = "OMF2097JOIN1";
#define JOIN_MAGIC_LEN (sizeof(JOIN) - 1)
#define JOIN_LEN (JOIN_MAGIC_LEN + 2)
#define JOIN_INTERVAL_MS 500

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

// Connects the hosting ENetHost out to a player who asked to join, unless it is already connecting or connected.
static void connect_to_joiner(ENetHost *host, const ENetAddress *from, const unsigned char *packet) {
    if(host == NULL) {
        return;
    }
    for(size_t i = 0; i < host->peerCount; i++) {
        if(host->peers[i].state != ENET_PEER_STATE_DISCONNECTED) {
            return; // busy with a player already
        }
    }
    ENetAddress to = *from;
    to.port = (uint16_t)((packet[JOIN_MAGIC_LEN] << 8) | packet[JOIN_MAGIC_LEN + 1]);
    char ip[32] = "?";
    enet_address_get_host_ip(&to, ip, sizeof(ip));
    if(to.port == 0 || enet_host_connect(host, &to, 3, 0) == NULL) {
        log_info("LAN: could not connect to the player at %s port %u", ip, to.port);
        return;
    }
    log_info("LAN: a player at %s asked to join, connecting to them on port %u", ip, to.port);
}

static bool is_join(const unsigned char *packet, size_t len) {
    return len == JOIN_LEN && memcmp(packet, JOIN, JOIN_MAGIC_LEN) == 0;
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

void lan_announce_tick(lan_announcer *a) {
    if(a->socket == ENET_SOCKET_NULL) {
        return;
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
        if(is_join(packet, (size_t)len)) {
            a->joins++;
            connect_to_joiner(a->game_host, &from, packet);
            continue;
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
        log_info("LAN host: sent %u (%u failed); heard own %u, asks %u, joins %u, other %u; game port heard %u",
                 a->sent, a->send_failed, a->probe_own, a->probe_asks, a->joins, a->probe_other, a->game_packets);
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
    a->game_host = NULL;
    if(a->socket != ENET_SOCKET_NULL && a->owns_socket) {
        enet_socket_destroy(a->socket);
    }
    a->socket = ENET_SOCKET_NULL;
}

void lan_announce_set_game_host(lan_announcer *a, ENetHost *host) {
    a->game_host = host;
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
    if(is_join(host->receivedData, host->receivedDataLength)) {
        if(intercept_announcer) {
            intercept_announcer->joins++;
        }
        connect_to_joiner(host, &host->receivedAddress, host->receivedData);
        return 1;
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

static void lan_finder_send_join(lan_finder *f) {
    if(f->join_socket == ENET_SOCKET_NULL) {
        return;
    }
    uint64_t now = time_ms();
    if(f->last_join_ms != 0 && now - f->last_join_ms < JOIN_INTERVAL_MS) {
        return;
    }
    f->last_join_ms = now;
    unsigned char packet[JOIN_LEN];
    memcpy(packet, JOIN, JOIN_MAGIC_LEN);
    packet[JOIN_MAGIC_LEN] = (unsigned char)(f->join_port >> 8);
    packet[JOIN_MAGIC_LEN + 1] = (unsigned char)(f->join_port & 0xFF);
    ENetBuffer buf;
    buf.data = packet;
    buf.dataLength = sizeof(packet);
    // To the whole network and to the host directly, at both the discovery port and the game's port.
    ENetAddress to[LAN_DISCOVERY_MAX_TARGETS + 1];
    int count = 0;
    for(int i = 0; i < f->ask_target_count; i++) {
        to[count++] = f->ask_targets[i];
    }
    to[count++] = f->join_host;
    for(int i = 0; i < count; i++) {
        for(int p = 0; p < 2; p++) {
            to[i].port = p == 0 ? LAN_DISCOVERY_PORT : f->join_host_port;
            f->joins_sent++;
            if(enet_socket_send(f->join_socket, &to[i], &buf, 1) < 0) {
                f->joins_failed++;
            }
        }
    }
}

void lan_finder_request_join(lan_finder *f, ENetSocket game_socket, uint16_t own_game_port, const char *host_ip,
                             uint16_t host_port) {
    if(game_socket == ENET_SOCKET_NULL || own_game_port == 0 || enet_address_set_host_ip(&f->join_host, host_ip) != 0) {
        log_info("LAN: cannot ask the host to connect to us");
        return;
    }
    f->join_socket = game_socket;
    f->join_port = own_game_port;
    f->join_host_port = host_port;
    f->last_join_ms = 0;
    log_info("LAN: asking the game at %s to connect to us on port %u", host_ip, own_game_port);
    lan_finder_send_join(f);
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
    f->join_socket = ENET_SOCKET_NULL;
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
            if(is_join(packet, (size_t)len)) {
                f->asks_seen++; // our own, come back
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
    lan_finder_send_join(f);
    uint64_t now = time_ms();
    if(f->last_status_ms == 0) {
        f->last_status_ms = now;
    } else if(now - f->last_status_ms >= 5000) {
        f->last_status_ms = now;
        log_info("LAN search: heard %u announcements, %u answers, own back %u, other %u; asks %u (%u failed), joins %u "
                 "(%u failed)",
                 f->announcements, f->answers, f->asks_seen, f->other, f->asks_sent, f->asks_failed, f->joins_sent,
                 f->joins_failed);
    }
    return found;
}

void lan_finder_stop(lan_finder *f) {
    // one last ask, so the host has just answered when the connection starts
    lan_finder_ask(f, true);
    f->join_socket = ENET_SOCKET_NULL; // the game's socket, not ours to close
    if(f->socket != ENET_SOCKET_NULL) {
        enet_socket_destroy(f->socket);
        f->socket = ENET_SOCKET_NULL;
    }
    if(f->ask_socket != ENET_SOCKET_NULL) {
        enet_socket_destroy(f->ask_socket);
        f->ask_socket = ENET_SOCKET_NULL;
    }
}
