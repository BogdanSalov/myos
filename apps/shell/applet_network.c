#include "panel_applets.h"

#include <arpa/inet.h>
#include <gui_controls.h>
#include <net/netd_client.h>
#include <net/wireless.h>
#include <input.h>
#include <stdio.h>
#include <string.h>

#define NETWORK_LIST_TOP 52
#define NETWORK_ROW_HEIGHT 34
#define NETWORK_DETAILS_WIDTH 320
#define NETWORK_DETAILS_HEIGHT 188

typedef enum {
    NET_UNAVAILABLE, NET_NO_INTERFACE, NET_DOWN, NET_NO_LINK, NET_JOINING,
    NET_LINK, NET_IPV4
} net_state_t;

typedef struct {
    net_state_t state;
    char name[IFNAMSIZ];
    uint32_t ipv4;
} network_status_t;

static network_status_t network;
static netd_client_t netd = NETD_CLIENT_INITIALIZER;
static int netd_connected;
static netd_interface_t interfaces[NETD_MAX_INTERFACES];
static uint32_t interface_count;
static netd_interface_t previous_interfaces[NETD_MAX_INTERFACES];
static uint32_t previous_interface_count;
static int network_selected = -1;
static int network_scroll;
static gui_widgets_t network_widgets;
static gui_list_view_t interface_list;
static gui_renderer_t network_renderer;
static int network_popup_open;

static int is_wifi(const char *name) {
    return strncmp(name, "wlan", 4) == 0;
}

static net_state_t read_link(const netd_interface_t *interface) {
    if(!(interface->flags & IFF_UP))
        return NET_DOWN;
    if(interface->flags & IFF_RUNNING)
        return NET_LINK;
    if(is_wifi(interface->name) && interface->wifi_status_valid) {
        if(interface->wifi_status.state >= WIFI_CONNECT_AUTHENTICATING &&
           interface->wifi_status.state <= WIFI_CONNECT_WPA2)
            return NET_JOINING;
        if(interface->wifi_status.state == WIFI_CONNECT_CONNECTED)
            return NET_LINK;
    }
    return NET_NO_LINK;
}

static int connect_netd(void) {
    if(netd_connected)
        return 1;
    mx_status_t status = netd_client_open(&netd);
    if(status != MX_OK)
        return 0;
    netd_connected = 1;
    return 1;
}

static network_status_t read_network(void) {
    network_status_t best = { .state = NET_NO_INTERFACE };
    interface_count = 0;
    if(!connect_netd())
        return (network_status_t){ .state = NET_UNAVAILABLE };

    uint32_t count = 0;
    mx_status_t status = netd_client_get_interfaces(&netd, interfaces,
                                                    NETD_MAX_INTERFACES,
                                                    &count);
    if(status != MX_OK) {
        netd_client_close(&netd);
        netd_connected = 0;
        return (network_status_t){ .state = NET_UNAVAILABLE };
    }
    for(uint32_t i = 0; i < count; i++) {
        const netd_interface_t *interface = &interfaces[i];
        if(interface->flags & IFF_LOOPBACK)
            continue;
        interfaces[interface_count++] = *interface;
        net_state_t state = read_link(interface);
        uint32_t ipv4 = 0;
        if(state == NET_LINK && interface->ipv4_address != 0) {
            ipv4 = interface->ipv4_address;
            state = NET_IPV4;
        }
        if(state > best.state) {
            best.state = state;
            best.ipv4 = ipv4;
            memcpy(best.name, interface->name, sizeof(best.name));
        }
    }
    return best;
}

static int update_network(void) {
    network_status_t current = read_network();
    int changed = current.state != network.state || current.ipv4 != network.ipv4 ||
                  strcmp(current.name, network.name) != 0;
    if(previous_interface_count != interface_count ||
       memcmp(previous_interfaces, interfaces,
              interface_count * sizeof(*interfaces)) != 0)
        changed = 1;
    network = current;
    memcpy(previous_interfaces, interfaces, sizeof(previous_interfaces));
    previous_interface_count = interface_count;
    if(network_selected < 0 && interface_count)
        network_selected = 0;
    if(network_selected >= (int)interface_count)
        network_selected = interface_count ? (int)interface_count - 1 : -1;
    int visible = interface_count
        ? gui_list_rows(NETWORK_DETAILS_HEIGHT - NETWORK_LIST_TOP - 10,
                        NETWORK_ROW_HEIGHT)
        : 0;
    network_scroll = gui_list_scroll(network_scroll, interface_count, visible);
    return changed;
}

static const char *network_label(void) {
    if(is_wifi(network.name))
        return "Wi-Fi";
    return network.name[0] ? "Ethernet" : "Network";
}

static void draw_network(gui_canvas_t *canvas, gui_rect_t area) {
    const char *status = "Offline";
    if(network.state == NET_IPV4)
        status = "IPv4";
    else if(network.state == NET_LINK)
        status = "No address";
    else if(network.state == NET_JOINING)
        status = "Connecting";
    shell_applet_center_text(canvas, area, area.y + area.h / 2 - 10,
                             network_label(), SHELL_PANEL_TEXT);
    shell_applet_center_text(canvas, area, area.y + area.h / 2 + 2, status,
                             network.state == NET_IPV4 ? 0x75D6AA : SHELL_PANEL_MUTED);
}

static void paint_interface_row(gui_renderer_t *renderer, gui_rect_t bounds,
                               int index, int selected) {
    (void)selected;
    if(index < 0 || (uint32_t)index >= interface_count)
        return;

    const netd_interface_t *interface = &interfaces[index];
    const char *status = "Down";
    if(interface->flags & IFF_UP) {
        status = interface->flags & IFF_RUNNING ? "Link" : "No link";
        if(interface->ipv4_address)
            status = "IPv4";
        if(is_wifi(interface->name) && interface->wifi_status_valid &&
           interface->wifi_status.state >= WIFI_CONNECT_AUTHENTICATING &&
           interface->wifi_status.state <= WIFI_CONNECT_WPA2)
            status = "Connecting";
    }

    gui_render_text(renderer, bounds.x + 8, bounds.y + 3,
                    bounds.w - 16, interface->name, SHELL_PANEL_TEXT, 1);
    char details[64];
    if(interface->ipv4_address) {
        char ip[INET_ADDRSTRLEN];
        if(inet_ntop(AF_INET, &interface->ipv4_address, ip, sizeof(ip)))
            snprintf(details, sizeof(details), "%s  %s", status, ip);
        else
            snprintf(details, sizeof(details), "%s", status);
    } else {
        snprintf(details, sizeof(details), "%s", status);
    }
    gui_render_text(renderer, bounds.x + 8, bounds.y + 17,
                    bounds.w - 16, details,
                    interface->ipv4_address ? 0x75D6AA : SHELL_PANEL_MUTED, 1);
}

static void select_interface(int index) {
    network_selected = index;
    gui_list_view_update(&interface_list, interface_count, network_scroll,
                         network_selected);
    gui_widget_invalidate(&interface_list.widget);
}

static void open_network_details(gui_window_t *popup, gui_redraw_t *dirty) {
    gui_widgets_init(&network_widgets, popup, dirty);
    gui_list_view_init(&interface_list, NETWORK_ROW_HEIGHT,
                       paint_interface_row, select_interface);
    interface_list.inset = 2;
    interface_list.selection = SHELL_PANEL_HOVER;
    interface_list.stripe = 0x1A2230;
    interface_list.scrollbar = 1;
    interface_list.track = SHELL_PANEL_LINE;
    interface_list.thumb = SHELL_PANEL_MUTED;
    gui_widget_set_bounds(&interface_list.widget,
        (gui_rect_t){10, NETWORK_LIST_TOP, popup->canvas.width - 20,
                     popup->canvas.height - NETWORK_LIST_TOP - 10});
    gui_widget_attach(&network_widgets.root, &interface_list.widget);
    gui_renderer_init_software(&network_renderer, &popup->canvas);
    network_popup_open = 1;
}

static void close_network_details(void) {
    if(!network_popup_open)
        return;
    gui_widget_detach(&interface_list.widget);
    gui_renderer_destroy(&network_renderer);
    network_popup_open = 0;
}

static void draw_network_details(gui_window_t *popup) {
    gui_canvas_t *canvas = &popup->canvas;
    int w = canvas->width, h = canvas->height;
    gui_canvas_fill(canvas, 0, 0, w, h, SHELL_PANEL_LINE);
    gui_canvas_fill(canvas, 1, 1, w - 2, h - 2, SHELL_PANEL_BG);
    gui_canvas_text_ellipsized(canvas, 12, 12, w - 24, "NETWORKS",
                               SHELL_PANEL_TEXT, 1);
    gui_canvas_text_ellipsized(canvas, 12, 32, w - 24,
                               network_label(), SHELL_PANEL_MUTED, 1);

    if(interface_count == 0) {
        gui_canvas_text_ellipsized(canvas, 12, NETWORK_LIST_TOP,
                                   w - 24, "No network interface",
                                   SHELL_PANEL_MUTED, 1);
    } else if(network_popup_open) {
        int visible = gui_list_rows(interface_list.widget.bounds.h,
                                    interface_list.row_height);
        network_scroll = gui_list_scroll(network_scroll, interface_count, visible);
        gui_list_view_update(&interface_list, interface_count,
                             network_scroll, network_selected);
        gui_rect_t clip = canvas->clip_stack[canvas->clip_depth - 1];
        if(gui_renderer_begin(&network_renderer, clip) == 0) {
            gui_widgets_paint(&network_widgets, &network_renderer);
            gui_renderer_end(&network_renderer);
        }
    }
}

static int network_details_event(gui_window_t *popup, gui_redraw_t *dirty,
                                 const gui_event_t *ev) {
    (void)popup;
    int visible = gui_list_rows(interface_list.widget.bounds.h,
                                interface_list.row_height);
    if(gui_widgets_event(&network_widgets, ev)) {
        gui_list_view_update(&interface_list, interface_count, network_scroll,
                             network_selected);
        return 1;
    }
    if(ev->type == GUI_WHEEL && ev->value) {
        int offset = gui_list_scroll((int64_t)network_scroll -
                                     (int64_t)ev->value,
                                     interface_count, visible);
        if(offset != network_scroll) {
            network_scroll = offset;
            gui_list_view_update(&interface_list, interface_count,
                                 network_scroll, network_selected);
            gui_widget_invalidate(&interface_list.widget);
        }
        return 1;
    }
    if(ev->type == GUI_KEY && ev->value) {
        int index = network_selected;
        if(ev->code == KC_UP)
            index--;
        else if(ev->code == KC_DOWN)
            index++;
        else
            return 0;
        if(index < 0)
            index = 0;
        if(index >= (int)interface_count)
            index = (int)interface_count - 1;
        if(index != network_selected) {
            network_selected = index;
            network_scroll = gui_list_reveal(network_scroll, index,
                                             interface_count, visible);
            gui_list_view_update(&interface_list, interface_count,
                                 network_scroll, network_selected);
            gui_widget_invalidate(&interface_list.widget);
        }
        return 1;
    }
    (void)dirty;
    return 0;
}

const shell_applet_t shell_network_applet = {
    .width = 96,
    .interval_ms = 2000,
    .update = update_network,
    .draw = draw_network,
    .details_width = NETWORK_DETAILS_WIDTH,
    .details_height = NETWORK_DETAILS_HEIGHT,
    .open_details = open_network_details,
    .draw_details = draw_network_details,
    .event_details = network_details_event,
    .close_details = close_network_details,
};
