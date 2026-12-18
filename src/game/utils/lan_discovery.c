#include "game/utils/lan_discovery.h"

#include <string.h>

#include "platform/time.h"
#include "utils/log.h"

// "OpenOMF game here", then the game's port as two bytes, high byte first.
static const char MAGIC[] = "OMF2097LAN1";
#define MAGIC_LEN (sizeof(MAGIC) - 1)
#define PACKET_LEN (MAGIC_LEN + 2)
#define ANNOUNCE_INTERVAL_MS 1000

bool lan_announce_start(lan_announcer *a, uint16_t game_port, const char *extra_target) {
    memset(a, 0, sizeof(*a));
    a->socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if(a->socket == ENET_SOCKET_NULL) {
        log_warn("LAN: could not create the announcement socket");
        return false;
    }
    enet_socket_set_option(a->socket, ENET_SOCKOPT_NONBLOCK, 1);
    if(enet_socket_set_option(a->socket, ENET_SOCKOPT_BROADCAST, 1) < 0) {
        log_warn("LAN: could not allow broadcast on the announcement socket");
    }
    a->game_port = game_port;
    a->targets[0].host = ENET_HOST_BROADCAST;
    a->targets[0].port = LAN_DISCOVERY_PORT;
    a->target_count = 1;
    if(extra_target && extra_target[0] && strcmp(extra_target, "255.255.255.255") != 0) {
        ENetAddress *t = &a->targets[a->target_count];
        if(enet_address_set_host_ip(t, extra_target) == 0) {
            t->port = LAN_DISCOVERY_PORT;
            a->target_count++;
        } else {
            log_warn("LAN: ignoring bad announcement address %s", extra_target);
        }
    }
    log_info("LAN: announcing game port %u", game_port);
    lan_announce_tick(a);
    return true;
}

void lan_announce_tick(lan_announcer *a) {
    if(a->socket == ENET_SOCKET_NULL) {
        return;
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
    for(int i = 0; i < a->target_count; i++) {
        if(enet_socket_send(a->socket, &a->targets[i], &buf, 1) < 0) {
            log_debug("LAN: announcement to target %d failed", i);
        }
    }
}

void lan_announce_stop(lan_announcer *a) {
    if(a->socket != ENET_SOCKET_NULL) {
        enet_socket_destroy(a->socket);
        a->socket = ENET_SOCKET_NULL;
    }
}

bool lan_finder_start(lan_finder *f) {
    f->socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if(f->socket == ENET_SOCKET_NULL) {
        log_warn("LAN: could not create the search socket");
        return false;
    }
    enet_socket_set_option(f->socket, ENET_SOCKOPT_REUSEADDR, 1);
    enet_socket_set_option(f->socket, ENET_SOCKOPT_NONBLOCK, 1);
    enet_socket_set_option(f->socket, ENET_SOCKOPT_BROADCAST, 1);
    // Announcements are tiny and only the newest matters: keep few waiting, so unread ones
    // cannot use up a PSP's small network memory.
    enet_socket_set_option(f->socket, ENET_SOCKOPT_RCVBUF, 2048);
    ENetAddress any;
    any.host = ENET_HOST_ANY;
    any.port = LAN_DISCOVERY_PORT;
    if(enet_socket_bind(f->socket, &any) < 0) {
        log_warn("LAN: could not listen on port %d for games", LAN_DISCOVERY_PORT);
        enet_socket_destroy(f->socket);
        f->socket = ENET_SOCKET_NULL;
        return false;
    }
    log_info("LAN: searching for games");
    return true;
}

bool lan_finder_poll(lan_finder *f, char *host_ip, size_t host_ip_len, uint16_t *game_port) {
    if(f->socket == ENET_SOCKET_NULL) {
        return false;
    }
    bool found = false;
    // Read everything waiting, keeping the newest valid announcement.
    for(int i = 0; i < 16; i++) {
        unsigned char packet[64];
        ENetBuffer buf;
        buf.data = packet;
        buf.dataLength = sizeof(packet);
        ENetAddress from;
        int len = enet_socket_receive(f->socket, &from, &buf, 1);
        if(len <= 0) {
            break;
        }
        if(len != (int)PACKET_LEN || memcmp(packet, MAGIC, MAGIC_LEN) != 0) {
            continue;
        }
        uint16_t port = (uint16_t)((packet[MAGIC_LEN] << 8) | packet[MAGIC_LEN + 1]);
        if(port == 0 || enet_address_get_host_ip(&from, host_ip, host_ip_len) != 0) {
            continue;
        }
        *game_port = port;
        found = true;
    }
    return found;
}

void lan_finder_stop(lan_finder *f) {
    if(f->socket != ENET_SOCKET_NULL) {
        enet_socket_destroy(f->socket);
        f->socket = ENET_SOCKET_NULL;
    }
}
