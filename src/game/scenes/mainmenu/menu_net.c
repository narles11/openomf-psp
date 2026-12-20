#include "game/scenes/mainmenu/menu_net.h"
#include "game/scenes/mainmenu/menu_connect.h"
#include "game/scenes/mainmenu/menu_listen.h"
#include "game/scenes/mainmenu/menu_netconfig.h"
#include "game/scenes/mainmenu/menu_widget_ids.h"

#include "game/gui/gui.h"

#ifdef __PSP__
#include "game/utils/settings.h"
#include "platform/psp_wifi.h"
#include "utils/allocator.h"
#include <stdio.h>

// On a PSP, network play goes through the console's Wi-Fi: this menu joins one
// of the connections saved in the PSP's Network Settings, and keeps the
// server buttons off until the console has an address on the network.
typedef struct {
    // The saved connections, then one more entry for ad hoc mode.
    psp_wifi_config configs[PSP_WIFI_MAX_CONFIGS + 1];
    int config_count;
    component *wifi_selector;
    component *status_label;
    component *connect_button;
    component *listen_button;
    psp_wifi_status shown_status;
} net_menu_psp;

static void menu_net_psp_show(net_menu_psp *local, psp_wifi_status status) {
    char buf[64];
    bool ready = status == PSP_WIFI_CONNECTED;
    switch(status) {
        case PSP_WIFI_CONNECTED:
            if(psp_wifi_is_adhoc()) {
                snprintf(buf, sizeof(buf), "AD HOC READY");
            } else {
                snprintf(buf, sizeof(buf), "ADDRESS %s", psp_wifi_ip());
            }
            break;
        case PSP_WIFI_CONNECTING:
            snprintf(buf, sizeof(buf), "%s", psp_wifi_is_adhoc() ? "STARTING AD HOC..." : "CONNECTING TO WI-FI...");
            break;
        case PSP_WIFI_FAILED:
            snprintf(buf, sizeof(buf), "%s", psp_wifi_error());
            break;
        default:
            snprintf(buf, sizeof(buf), "WI-FI NOT CONNECTED");
            break;
    }
    label_set_text(local->status_label, buf);
    component_disable(local->connect_button, !ready);
    component_disable(local->listen_button, !ready);
    local->shown_status = status;
}

static void menu_net_psp_connect(net_menu_psp *local) {
    int pos = textselector_get_pos(local->wifi_selector);
    if(pos < 0 || pos >= local->config_count) {
        return;
    }
    settings_get()->net.net_psp_wifi_config = local->configs[pos].id;
    psp_wifi_connect(local->configs[pos].id);
    menu_net_psp_show(local, psp_wifi_poll());
}

static void menu_net_psp_wifi_toggled(component *c, void *userdata, int pos) {
    menu_net_psp_connect(userdata);
}

static void menu_net_psp_tick(component *c) {
    net_menu_psp *local = menu_get_userdata(c);
    psp_wifi_status status = psp_wifi_poll();
    if(status != local->shown_status) {
        menu_net_psp_show(local, status);
    }
}

static void menu_net_psp_free(component *c) {
    net_menu_psp *local = menu_get_userdata(c);
    omf_free(local);
    menu_set_userdata(c, NULL);
}
#endif

void menu_net_done(component *c, void *userdata) {
    menu_finish(component_get_parent(c));
}

void menu_net_lobby(component *c, void *userdata) {
    scene *s = userdata;
    game_state_set_next(s->gs, SCENE_LOBBY);
}

void menu_net_connect(component *c, void *userdata) {
    scene *s = userdata;
    menu_set_submenu(component_get_parent(c), menu_connect_create(s));
}

void menu_net_listen(component *c, void *userdata) {
    scene *s = userdata;
    component *new_menu = menu_listen_create(s);
    if(new_menu != NULL) {
        menu_set_submenu(component_get_parent(c), new_menu);
    }
}

void menu_net_config(component *c, void *userdata) {
    scene *s = userdata;
    menu_set_submenu(component_get_parent(c), menu_netconfig_create(s));
}

component *menu_net_create(scene *s) {
    component *menu = menu_create();
    menu_attach(menu, label_create_title("NETWORK PLAY"));
    menu_attach(menu, filler_create());

#ifdef __PSP__
    // The internet lobby needs typing on a keyboard and is not set up for the PSP yet.
    net_menu_psp *local = omf_calloc(1, sizeof(net_menu_psp));
    local->config_count = psp_wifi_list_configs(local->configs, PSP_WIFI_MAX_CONFIGS);
    if(local->config_count == 0) {
        // None found: still offer the first slot, in case the console has one we cannot list.
        local->configs[0].id = 1;
        snprintf(local->configs[0].name, sizeof(local->configs[0].name), "CONNECTION 1");
        local->config_count = 1;
    }
    // Ad hoc: consoles talk to each other directly, with no router.
    local->configs[local->config_count].id = PSP_WIFI_ADHOC;
    snprintf(local->configs[local->config_count].name, sizeof(local->configs[0].name), "AD HOC");
    local->config_count++;
    local->wifi_selector = textselector_create("WI-FI",
                                               "Which Wi-Fi connection to use, or AD HOC to play a console "
                                               "nearby without a router. Add connections in the PSP's "
                                               "Settings, Network Settings, Infrastructure Mode.",
                                               menu_net_psp_wifi_toggled, local);
    int wanted = settings_get()->net.net_psp_wifi_config;
    if(psp_wifi_config_id() != 0) {
        wanted = psp_wifi_config_id();
    }
    int selected = 0;
    for(int i = 0; i < local->config_count; i++) {
        char name[16];
        // Keep long names from running off the menu.
        snprintf(name, sizeof(name), "%s", local->configs[i].name);
        textselector_add_option(local->wifi_selector, name);
        if(local->configs[i].id == wanted) {
            selected = i;
        }
    }
    textselector_set_pos(local->wifi_selector, selected);
    menu_attach(menu, local->wifi_selector);
    local->status_label = label_create("");
    label_set_text_horizontal_align(local->status_label, TEXT_ALIGN_CENTER);
    // Small letters: an address or an error message in the big font is wider than the menu and runs into the buttons.
    label_set_font(local->status_label, FONT_SMALL);
    menu_attach(menu, local->status_label);
#else
    component *lobby = button_create("LOBBY", "Join the OpenOMF network lobby to challenge other players.", false,
                                     false, menu_net_lobby, s);
    component_set_id(lobby, NETWORK_LOBBY_BUTTON_ID);
    menu_attach(menu, lobby);
#endif

    component *connect = button_create("CONNECT TO SERVER", "Connect to a specified IP address to play an opponent.",
                                       false, false, menu_net_connect, s);
    component_set_id(connect, NETWORK_CONNECT_BUTTON_ID);
    menu_attach(menu, connect);

    component *listen = button_create("START SERVER", "Start a server for other players to connect to.", false, false,
                                      menu_net_listen, s);
    component_set_id(listen, NETWORK_LISTEN_BUTTON_ID);
    menu_attach(menu, listen);

    component *config = button_create("CONFIGURATION", "Configure network options.", false, false, menu_net_config, s);
    menu_attach(menu, config);

    menu_attach(menu, button_create("DONE", "Return to main menu.", false, false, menu_net_done, NULL));

#ifdef __PSP__
    local->connect_button = connect;
    local->listen_button = listen;
    menu_set_userdata(menu, local);
    menu_set_free_cb(menu, menu_net_psp_free);
    menu_set_tick_cb(menu, menu_net_psp_tick);
    psp_wifi_status status = psp_wifi_poll();
    if(status == PSP_WIFI_CONNECTED || status == PSP_WIFI_CONNECTING) {
        menu_net_psp_show(local, status);
    } else {
        // Join the Wi-Fi as soon as the menu opens, so it is ready by the time a button is picked.
        menu_net_psp_connect(local);
    }
#endif
    return menu;
}
