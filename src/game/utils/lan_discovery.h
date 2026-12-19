#ifndef LAN_DISCOVERY_H
#define LAN_DISCOVERY_H

// Finds network games on the same local network (the same router), so a player
// can join without typing the host's address. The host sends a small "a game
// is waiting here" message to the whole network about once a second; a joining
// player listens for it.

#include <enet/enet.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LAN_DISCOVERY_PORT 2098
#define LAN_DISCOVERY_MAX_TARGETS 2

typedef struct {
    ENetSocket socket;
    bool owns_socket;
    // Also listens on the discovery port, where joining players' asks arrive too, in case they do not
    // reach the game socket. An ask is answered from the game socket.
    ENetSocket probe;
    int probe_logged;
    // counts for the status log
    unsigned sent, send_failed, probe_own, probe_asks, probe_other, game_packets, game_asks;
    uint64_t last_status_ms;
    ENetAddress targets[LAN_DISCOVERY_MAX_TARGETS];
    int target_count;
    uint16_t game_port;
    uint64_t last_send_ms;
    // Introducing ourselves to the nearby addresses one by one (see lan_announce_sweep)
    uint32_t sweep_own, sweep_lo, sweep_hi; // host byte order; sweep_hi == 0 when off
    int sweep_k, sweep_sent;
    uint64_t sweep_last_ms;
    uint64_t sweep_done_ms; // when the last round finished, 0 while one is running
    unsigned sweep_rounds;
} lan_announcer;

typedef struct {
    ENetSocket socket;
    // asks are sent from a separate, unbound socket, the same kind that sends announcements
    ENetSocket ask_socket;
    unsigned asks_sent, asks_failed, asks_seen, answers, announcements, other;
    uint64_t last_status_ms;
    ENetAddress ask_targets[LAN_DISCOVERY_MAX_TARGETS];
    int ask_target_count;
    uint16_t game_port; // port of the last game seen, 0 for none yet
    uint64_t last_ask_ms;
    bool host_answered;
    bool ask_failure_logged;
} lan_finder;

// Starts announcing a game that accepts connections on `game_port`. It always
// announces to 255.255.255.255; `extra_target` adds another address, such as
// the network's own broadcast address ("192.168.1.255"), and may be NULL.
// `via_socket` is a socket to send from, normally the game's own; with
// ENET_SOCKET_NULL the announcer makes its own.
bool lan_announce_start(lan_announcer *a, uint16_t game_port, const char *extra_target, ENetSocket via_socket);
// A PSP Go host ignored a joining console until it had once looked that
// console up itself. So send the announcement directly to the addresses near
// our own (`own_ip`, in the network whose broadcast address is `broadcast_ip`),
// 20 a second and again every so often, which makes this console look each of them up.
void lan_announce_sweep(lan_announcer *a, const char *own_ip, const char *broadcast_ip);
// Sends the announcement if a second has passed since the last one.
void lan_announce_tick(lan_announcer *a);
void lan_announce_stop(lan_announcer *a);

// Some consoles (seen on a PSP Go) do not receive a joining player's first
// packets until they have sent something to that player themselves. So once a
// game is seen, the finder asks for it by broadcast once a second, and the
// host answers directly, which opens the way for the real connection.
// Install this as the hosting ENetHost's `intercept` to answer those asks.
int ENET_CALLBACK lan_host_intercept(ENetHost *host, ENetEvent *event);
// The announcer whose counts lan_host_intercept adds to; may be NULL.
void lan_host_intercept_set_announcer(lan_announcer *a);

// Starts listening for announcements. `extra_target` is as for
// lan_announce_start, and is used for the asks.
bool lan_finder_start(lan_finder *f, const char *extra_target);
// Sets the game port to ask on, for a game that was typed in rather than found.
void lan_finder_set_game_port(lan_finder *f, uint16_t game_port);
// Reads waiting announcements. Returns true and fills in the host's address
// and game port when one has arrived since the last call.
bool lan_finder_poll(lan_finder *f, char *host_ip, size_t host_ip_len, uint16_t *game_port);
void lan_finder_stop(lan_finder *f);

#endif // LAN_DISCOVERY_H
