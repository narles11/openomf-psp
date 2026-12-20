#ifdef __PSP__

#include "platform/psp_wifi.h"

#include <arpa/inet.h>
#include <pspnet.h>
#include <pspnet_apctl.h>
#include <pspnet_inet.h>
#include <pspnet_resolver.h>
#include <psputility.h>
#include <pspwlan.h>
#include <stdio.h>
#include <string.h>

#include "platform/time.h"
#include "utils/log.h"

// Joining a router usually takes a few seconds; give up after this long.
#define CONNECT_TIMEOUT_MS 30000
// After asking to connect, the PSP can still report "disconnected" for a moment.
#define CONNECT_GRACE_MS 3000
// "Busy" errors from sceNetApctlConnect: the Wi-Fi is still finishing something
// else (seen on a PSP Go right after starting). Ask again until this long.
#define APCTL_ERROR_NOT_DISCONNECTED 0x80410A04
#define APCTL_ERROR_BUSY 0x80410A80
#define BUSY_RETRY_MS 500
#define BUSY_GIVE_UP_MS 15000

static bool modules_loaded = false;
static bool net_ready = false;
static psp_wifi_status status = PSP_WIFI_IDLE;
static int config_id = 0;
static bool left_idle = false;       // seen any state but "disconnected" since connecting
static bool connect_pending = false; // sceNetApctlConnect said "busy"; asking again
static uint64_t last_try = 0;
static int logged_state = -1; // last Wi-Fi state written to the log
static char error_buf[40];
static uint64_t connect_start = 0;
static char ip[16] = "";
static char broadcast_ip[16] = "";
static const char *error = "";

static bool wifi_init(void) {
    if(net_ready) {
        return true;
    }
    if(!modules_loaded) {
        int ret = sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
        if(ret < 0) {
            log_error("Wi-Fi: loading the PSP network module failed: 0x%08X", (unsigned)ret);
            error = "COULD NOT START NETWORKING";
            return false;
        }
        ret = sceUtilityLoadNetModule(PSP_NET_MODULE_INET);
        if(ret < 0) {
            log_error("Wi-Fi: loading the PSP internet module failed: 0x%08X", (unsigned)ret);
            sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON);
            error = "COULD NOT START NETWORKING";
            return false;
        }
        modules_loaded = true;
    }
    // Memory pool size and thread priorities as in the PSP SDK's network samples.
    int ret = sceNetInit(128 * 1024, 42, 4 * 1024, 42, 4 * 1024);
    if(ret < 0) {
        log_error("Wi-Fi: sceNetInit failed: 0x%08X", (unsigned)ret);
        error = "COULD NOT START NETWORKING";
        return false;
    }
    ret = sceNetInetInit();
    if(ret < 0) {
        log_error("Wi-Fi: sceNetInetInit failed: 0x%08X", (unsigned)ret);
        sceNetTerm();
        error = "COULD NOT START NETWORKING";
        return false;
    }
    ret = sceNetResolverInit();
    if(ret < 0) {
        log_warn("Wi-Fi: sceNetResolverInit failed: 0x%08X (names will not resolve)", (unsigned)ret);
    }
    ret = sceNetApctlInit(0x8000, 48);
    if(ret < 0) {
        log_error("Wi-Fi: sceNetApctlInit failed: 0x%08X", (unsigned)ret);
        sceNetResolverTerm();
        sceNetInetTerm();
        sceNetTerm();
        error = "COULD NOT START NETWORKING";
        return false;
    }
    net_ready = true;
    log_info("Wi-Fi: PSP network libraries started");
    return true;
}

int psp_wifi_list_configs(psp_wifi_config *configs, int max) {
    int count = 0;
    for(int id = 1; id <= PSP_WIFI_MAX_CONFIGS && count < max; id++) {
        if(sceUtilityCheckNetParam(id) != 0) {
            continue;
        }
        netData data;
        memset(&data, 0, sizeof(data));
        configs[count].id = id;
        if(sceUtilityGetNetParam(id, PSP_NETPARAM_NAME, &data) == 0 && data.asString[0]) {
            snprintf(configs[count].name, sizeof(configs[count].name), "%s", data.asString);
        } else {
            snprintf(configs[count].name, sizeof(configs[count].name), "CONNECTION %d", id);
        }
        count++;
    }
    return count;
}

bool psp_wifi_switch_on(void) {
    return sceWlanGetSwitchState() != 0;
}

// Fills in our address, and the address that reaches the whole network.
static void read_addresses(void) {
    SceNetApctlInfo info;
    ip[0] = '\0';
    broadcast_ip[0] = '\0';
    memset(&info, 0, sizeof(info));
    if(sceNetApctlGetInfo(PSP_NET_APCTL_INFO_IP, &info) != 0) {
        return;
    }
    snprintf(ip, sizeof(ip), "%s", info.ip);

    memset(&info, 0, sizeof(info));
    struct in_addr addr, mask;
    if(sceNetApctlGetInfo(PSP_NET_APCTL_INFO_SUBNETMASK, &info) == 0 && inet_aton(ip, &addr) &&
       inet_aton(info.subNetMask, &mask)) {
        struct in_addr bcast;
        bcast.s_addr = addr.s_addr | ~mask.s_addr;
        snprintf(broadcast_ip, sizeof(broadcast_ip), "%s", inet_ntoa(bcast));
    }
}

// Asks the PSP to join saved connection `config_id`. Returns false if it refused for good.
static bool try_connect(void) {
    last_try = time_ms();
    int ret = sceNetApctlConnect(config_id);
    if(ret >= 0) {
        log_info("Wi-Fi: connecting with saved connection %d", config_id);
        connect_pending = false;
        logged_state = -1;
        connect_start = time_ms();
        return true;
    }
    unsigned code = (unsigned)ret;
    if((code == APCTL_ERROR_BUSY || code == APCTL_ERROR_NOT_DISCONNECTED) &&
       time_ms() - connect_start < BUSY_GIVE_UP_MS) {
        int state = -1;
        sceNetApctlGetState(&state);
        log_debug("Wi-Fi: busy (0x%08X, state %d), asking again", code, state);
        if(code == APCTL_ERROR_NOT_DISCONNECTED) {
            sceNetApctlDisconnect();
        }
        return true;
    }
    log_error("Wi-Fi: sceNetApctlConnect(%d) failed: 0x%08X", config_id, code);
    connect_pending = false;
    status = PSP_WIFI_FAILED;
    // Show Sony's code on screen, so it can be reported without the log.
    snprintf(error_buf, sizeof(error_buf), "WI-FI ERROR %08X", code);
    error = error_buf;
    return false;
}

bool psp_wifi_connect(int id) {
    if(!psp_wifi_switch_on()) {
        status = PSP_WIFI_FAILED;
        error = "WI-FI SWITCH IS OFF";
        return false;
    }
    if(!wifi_init()) {
        status = PSP_WIFI_FAILED;
        return false;
    }
    int state = PSP_NET_APCTL_STATE_DISCONNECTED;
    sceNetApctlGetState(&state);
    if(state != PSP_NET_APCTL_STATE_DISCONNECTED) {
        if(id == config_id && state == PSP_NET_APCTL_STATE_GOT_IP) {
            status = PSP_WIFI_CONNECTED;
            return true;
        }
        sceNetApctlDisconnect();
    }
    config_id = id;
    ip[0] = '\0';
    broadcast_ip[0] = '\0';
    status = PSP_WIFI_CONNECTING;
    left_idle = false;
    connect_pending = true;
    connect_start = time_ms();
    error = "";
    return try_connect();
}

psp_wifi_status psp_wifi_poll(void) {
    if(!net_ready || (status != PSP_WIFI_CONNECTING && status != PSP_WIFI_CONNECTED)) {
        return status;
    }
    if(connect_pending) {
        if(time_ms() - last_try >= BUSY_RETRY_MS) {
            try_connect();
        }
        return status;
    }
    int state = PSP_NET_APCTL_STATE_DISCONNECTED;
    if(sceNetApctlGetState(&state) < 0) {
        return status;
    }
    if(state != logged_state) {
        // 0 disconnected, 1 scanning, 2 joining, 3 getting an address, 4 connected,
        // 5 checking the password (EAP), 6 exchanging keys (WPA).
        log_debug("Wi-Fi: state %d after %u ms", state, (unsigned)(time_ms() - connect_start));
        logged_state = state;
    }
    if(state == PSP_NET_APCTL_STATE_GOT_IP) {
        if(status != PSP_WIFI_CONNECTED) {
            read_addresses();
            log_info("Wi-Fi: connected, address %s, broadcast %s", ip, broadcast_ip);
            status = PSP_WIFI_CONNECTED;
        }
        return status;
    }
    if(status == PSP_WIFI_CONNECTED) {
        // We had a connection and lost it, e.g. out of range or the switch went off.
        log_warn("Wi-Fi: connection lost (state %d)", state);
        status = PSP_WIFI_FAILED;
        error = "WI-FI CONNECTION LOST";
        ip[0] = '\0';
        broadcast_ip[0] = '\0';
        return status;
    }
    uint64_t waited = time_ms() - connect_start;
    if(state != PSP_NET_APCTL_STATE_DISCONNECTED) {
        left_idle = true;
    } else if(left_idle || waited > CONNECT_GRACE_MS) {
        log_warn("Wi-Fi: could not connect with saved connection %d", config_id);
        status = PSP_WIFI_FAILED;
        error = "COULD NOT CONNECT";
        return status;
    }
    if(waited > CONNECT_TIMEOUT_MS) {
        log_warn("Wi-Fi: timed out connecting (state %d)", state);
        sceNetApctlDisconnect();
        status = PSP_WIFI_FAILED;
        error = "CONNECTING TIMED OUT";
    }
    return status;
}

int psp_wifi_config_id(void) {
    return config_id;
}

const char *psp_wifi_ip(void) {
    return status == PSP_WIFI_CONNECTED ? ip : "";
}

const char *psp_wifi_broadcast_ip(void) {
    return status == PSP_WIFI_CONNECTED ? broadcast_ip : "";
}

const char *psp_wifi_error(void) {
    return error;
}

void psp_wifi_close(void) {
    if(net_ready) {
        sceNetApctlDisconnect();
        sceNetApctlTerm();
        sceNetResolverTerm();
        sceNetInetTerm();
        sceNetTerm();
        net_ready = false;
    }
    if(modules_loaded) {
        sceUtilityUnloadNetModule(PSP_NET_MODULE_INET);
        sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON);
        modules_loaded = false;
    }
    status = PSP_WIFI_IDLE;
    connect_pending = false;
    config_id = 0;
    ip[0] = '\0';
    broadcast_ip[0] = '\0';
}

#endif // __PSP__
