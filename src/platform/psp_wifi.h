#ifndef PSP_WIFI_H
#define PSP_WIFI_H

// Joins a Wi-Fi network on a PSP, using a connection saved in the PSP's own
// Network Settings, so the game's network play can reach other consoles on the
// same router. Only built for the PSP.

#ifdef __PSP__

#include <stdbool.h>
#include <stddef.h>

#define PSP_WIFI_MAX_CONFIGS 10
#define PSP_WIFI_NAME_LEN 64
// Pass to psp_wifi_connect() to use ad hoc mode (console to console, no router)
// instead of a saved connection.
#define PSP_WIFI_ADHOC 100

typedef enum
{
    PSP_WIFI_IDLE,       // Not connected and not trying.
    PSP_WIFI_CONNECTING, // Searching, joining or waiting for an address (or the ad hoc group).
    PSP_WIFI_CONNECTED,  // Connected, with an address from the router (or in the ad hoc group).
    PSP_WIFI_FAILED,     // The last attempt failed; see psp_wifi_error().
} psp_wifi_status;

typedef struct {
    int id; // The PSP's number for the saved connection, from 1.
    char name[PSP_WIFI_NAME_LEN];
} psp_wifi_config;

// Lists the connections saved in the PSP's Network Settings. Returns how many.
int psp_wifi_list_configs(psp_wifi_config *configs, int max);

// Whether the Wi-Fi (WLAN) switch is on. Always true on consoles without one.
bool psp_wifi_switch_on(void);

// Starts joining saved connection `config_id`, or the game's ad hoc group for
// PSP_WIFI_ADHOC. Returns false if it could not start.
bool psp_wifi_connect(int config_id);

// Checks how the connection is going. Call it often (every frame is fine).
psp_wifi_status psp_wifi_poll(void);

// The id passed to the last psp_wifi_connect(), or 0.
int psp_wifi_config_id(void);

// Whether ad hoc mode is in use (connecting or connected).
bool psp_wifi_is_adhoc(void);

// This console's address, like "192.168.1.23", once connected; else "".
// In ad hoc mode, an address made from the console's MAC address.
const char *psp_wifi_ip(void);

// The address that reaches every console on this network, like
// "192.168.1.255", once connected; else "". "255.255.255.255" in ad hoc mode.
const char *psp_wifi_broadcast_ip(void);

// A short reason for the last failure, for the screen.
const char *psp_wifi_error(void);

// Leaves the network (or ad hoc group) and shuts down the PSP's network libraries.
void psp_wifi_close(void);

#endif // __PSP__

#endif // PSP_WIFI_H
