#ifdef __PSP__

#include "platform/psp_wifi.h"

#include <arpa/inet.h>
#include <pspnet.h>
#include <pspnet_adhoc.h>
#include <pspnet_adhocctl.h>
#include <pspnet_apctl.h>
#include <pspnet_inet.h>
#include <pspnet_resolver.h>
#include <psputility.h>
#include <pspwlan.h>
#include <stdio.h>
#include <string.h>

#include "platform/psp_adhoc_socket.h"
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

// Every copy of the game joins this ad hoc group, so they find each other.
#define ADHOC_GROUP "OMF2097"
#define ADHOC_PRODUCT "OMFG02097"
#define ADHOC_STATE_CONNECTED 1

static bool modules_loaded = false;
static bool adhoc_loaded = false; // ad hoc modules loaded and libraries started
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

static void adhoc_close(void);

static bool wifi_init(void) {
    if(net_ready) {
        return true;
    }
    adhoc_close();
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

// Starts the PSP's ad hoc libraries and asks to join the game's group.
static bool adhoc_start(void) {
    if(adhoc_loaded) {
        sceNetAdhocctlDisconnect();
    } else {
        int ret = sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
        if(ret < 0) {
            log_error("Ad hoc: loading the PSP network module failed: 0x%08X", (unsigned)ret);
            error = "COULD NOT START AD HOC";
            return false;
        }
        ret = sceUtilityLoadNetModule(PSP_NET_MODULE_ADHOC);
        if(ret < 0) {
            log_error("Ad hoc: loading the PSP ad hoc module failed: 0x%08X", (unsigned)ret);
            sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON);
            error = "COULD NOT START AD HOC";
            return false;
        }
        ret = sceNetInit(128 * 1024, 42, 4 * 1024, 42, 4 * 1024);
        if(ret >= 0) {
            ret = sceNetAdhocInit();
            if(ret >= 0) {
                struct productStruct product;
                memset(&product, 0, sizeof(product));
                memcpy(product.product, ADHOC_PRODUCT, sizeof(product.product));
                ret = sceNetAdhocctlInit(0x2000, 0x30, &product);
                if(ret < 0) {
                    log_error("Ad hoc: sceNetAdhocctlInit failed: 0x%08X", (unsigned)ret);
                    sceNetAdhocTerm();
                    sceNetTerm();
                }
            } else {
                log_error("Ad hoc: sceNetAdhocInit failed: 0x%08X", (unsigned)ret);
                sceNetTerm();
            }
        } else {
            log_error("Ad hoc: sceNetInit failed: 0x%08X", (unsigned)ret);
        }
        if(ret < 0) {
            sceUtilityUnloadNetModule(PSP_NET_MODULE_ADHOC);
            sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON);
            error = "COULD NOT START AD HOC";
            return false;
        }
        adhoc_loaded = true;
        log_info("Ad hoc: PSP ad hoc libraries started");
    }
    int ret = sceNetAdhocctlConnect(ADHOC_GROUP);
    if(ret < 0) {
        log_error("Ad hoc: sceNetAdhocctlConnect failed: 0x%08X", (unsigned)ret);
        snprintf(error_buf, sizeof(error_buf), "AD HOC ERROR %08X", (unsigned)ret);
        error = error_buf;
        return false;
    }
    log_info("Ad hoc: joining group %s", ADHOC_GROUP);
    return true;
}

static void adhoc_close(void) {
    psp_adhoc_socket_enable(false, NULL);
    if(!adhoc_loaded) {
        return;
    }
    sceNetAdhocctlDisconnect();
    sceNetAdhocctlTerm();
    sceNetAdhocTerm();
    sceNetTerm();
    sceUtilityUnloadNetModule(PSP_NET_MODULE_ADHOC);
    sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON);
    adhoc_loaded = false;
    log_info("Ad hoc: stopped");
}

static bool adhoc_connect(void) {
    // Ad hoc and infrastructure mode cannot run at the same time.
    psp_wifi_close();
    config_id = PSP_WIFI_ADHOC;
    status = PSP_WIFI_CONNECTING;
    connect_start = time_ms();
    error = "";
    if(!adhoc_start()) {
        status = PSP_WIFI_FAILED;
        return false;
    }
    return true;
}

static psp_wifi_status adhoc_poll(void) {
    if(status != PSP_WIFI_CONNECTING && status != PSP_WIFI_CONNECTED) {
        return status;
    }
    int state = 0;
    if(sceNetAdhocctlGetState(&state) < 0) {
        return status;
    }
    if(state != logged_state) {
        // 0 disconnected, 1 in a group, 2 scanning, 3 game mode.
        log_debug("Ad hoc: state %d after %u ms", state, (unsigned)(time_ms() - connect_start));
        logged_state = state;
    }
    if(state == ADHOC_STATE_CONNECTED) {
        if(status != PSP_WIFI_CONNECTED) {
            uint8_t mac[6] = {0};
            if(sceWlanGetEtherAddr(mac) < 0) {
                sceNetGetLocalEtherAddr(mac);
            }
            psp_adhoc_socket_enable(true, mac);
            // Shown as the console's address: the last four bytes of its MAC address.
            snprintf(ip, sizeof(ip), "%u.%u.%u.%u", mac[2], mac[3], mac[4], mac[5]);
            snprintf(broadcast_ip, sizeof(broadcast_ip), "255.255.255.255");
            log_info("Ad hoc: in group %s after %u ms, address %s", ADHOC_GROUP, (unsigned)(time_ms() - connect_start),
                     ip);
            status = PSP_WIFI_CONNECTED;
        }
        return status;
    }
    if(status == PSP_WIFI_CONNECTED) {
        log_warn("Ad hoc: left the group (state %d)", state);
        psp_adhoc_socket_enable(false, NULL);
        status = PSP_WIFI_FAILED;
        error = "AD HOC CONNECTION LOST";
        ip[0] = '\0';
        broadcast_ip[0] = '\0';
        return status;
    }
    if(time_ms() - connect_start > CONNECT_TIMEOUT_MS) {
        log_warn("Ad hoc: timed out joining the group (state %d)", state);
        sceNetAdhocctlDisconnect();
        status = PSP_WIFI_FAILED;
        error = "AD HOC TIMED OUT";
    }
    return status;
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
    logged_state = -1;
    if(id == PSP_WIFI_ADHOC) {
        if(adhoc_loaded && config_id == PSP_WIFI_ADHOC &&
           (status == PSP_WIFI_CONNECTED || status == PSP_WIFI_CONNECTING)) {
            return true;
        }
        return adhoc_connect();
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
    if(adhoc_loaded) {
        return adhoc_poll();
    }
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

bool psp_wifi_is_adhoc(void) {
    return adhoc_loaded;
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
    adhoc_close();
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
