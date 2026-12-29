#include <gui_theme.h>
#include "panel_applets.h"

#include <arpa/inet.h>
#include <errno.h>
#include <gui_controls.h>
#include <net/netd_client.h>
#include <net/wireless.h>
#include <input.h>
#include <libsys.h>
#include <stdio.h>
#include <string.h>

#define POPUP_WIDTH 340
#define POPUP_MARGIN 10
#define IFACE_TOP 48
#define IFACE_ROW_HEIGHT 34
#define IFACE_MAX_ROWS 2
#define WIFI_ROW_HEIGHT 34
#define WIFI_ROWS 5
#define BUTTON_HEIGHT 24
#define MESSAGE_MS 6000
#define RECONNECT_MS 2000
/* An older network list is refreshed when the popup opens */
#define LIST_FRESH_MS 30000

#define COLOR_GOOD  0x75D6AA
#define COLOR_ERROR 0xF08080
#define COLOR_WARN  0xE8C070
#define COLOR_FIELD (gui_theme_default()->colors[GUI_COLOR_BACKGROUND])
#define COLOR_ACCENT (gui_theme_default()->colors[GUI_COLOR_ACCENT])

typedef enum {
    NET_UNAVAILABLE, NET_NO_INTERFACE, NET_DOWN, NET_NO_LINK, NET_JOINING,
    NET_LINK, NET_IPV4, NET_LIMITED, NET_ONLINE
} net_state_t;

typedef struct {
    net_state_t state;
    char name[IFNAMSIZ];
    int wifi;
    uint32_t ipv4;
} network_status_t;

/* Data from netd. */
static network_status_t network;
static netd_client_t netd = NETD_CLIENT_INITIALIZER;
static int netd_connected;
/* netd's change events: the panel waits on it, and the state is read again
 * when one came */
static mx_handle_t netd_watch = MX_HANDLE_INVALID;
static netd_interface_t interfaces[NETD_MAX_INTERFACES];
static uint32_t interface_count;
static netd_interface_t previous_interfaces[NETD_MAX_INTERFACES];
static uint32_t previous_interface_count;
static netd_wifi_state_t wifi, previous_wifi;
static int wifi_valid, previous_wifi_valid;
static uint32_t wifi_ipv4;          /* address of the Wi-Fi interface */
static uint8_t wifi_connectivity;   /* NETD_NET_* of it */

/* Popup state. */
static int network_popup_open;
static gui_window_t *network_popup;
static gui_redraw_t *network_dirty;
static gui_widgets_t network_widgets;
static gui_renderer_t network_renderer;
static int popup_has_wifi;
static int wifi_top, wifi_list_top, details_top;

static gui_list_view_t interface_list;
static int interface_selected = -1, interface_scroll;

static gui_list_view_t wifi_list;
static int wifi_scroll;
static uint8_t selected_ssid[WIFI_SCAN_MAX_SSID_LEN];
static uint8_t selected_ssid_length;   /* 0: nothing selected */

static gui_button_t scan_button, primary_button, secondary_button;
static gui_text_field_t password_field;
static gui_check_box_t show_check, remember_check;
static char password[WIFI_CONNECT_PASSPHRASE_MAX + 1];
static char details_text[96];
static gui_label_t title_label, summary_label, empty_label, wifi_label;
static gui_label_t details_label, status_label;
static char summary_text[96], status_text[128];

static char message[96];
static uint32_t message_color;
static mx_time_t message_until;

static int is_wifi(const netd_interface_t *interface) {
    return (interface->features & NETD_IF_WIRELESS) != 0;
}

static int wifi_joining(uint32_t state) {
    return state >= WIFI_CONNECT_AUTHENTICATING && state <= WIFI_CONNECT_WPA2;
}

static void wipe(void *data, size_t size) {
    volatile uint8_t *p = data;
    while(size--)
        *p++ = 0;
}

static net_state_t read_link(const netd_interface_t *interface) {
    if(!(interface->flags & IFF_UP))
        return NET_DOWN;
    if(interface->flags & IFF_RUNNING)
        return NET_LINK;
    if(is_wifi(interface) && interface->wifi_status_valid) {
        if(wifi_joining(interface->wifi_status.state))
            return NET_JOINING;
        if(interface->wifi_status.state == WIFI_CONNECT_CONNECTED)
            return NET_LINK;
    }
    return NET_NO_LINK;
}

static int connect_netd(void) {
    if(netd_connected)
        return 1;
    if(netd_client_open(&netd) != MX_OK)
        return 0;
    netd_connected = 1;
    if(netd_client_watch(&netd, NETD_EVENT_INTERFACES | NETD_EVENT_DHCP |
                         NETD_EVENT_WIFI_SCAN | NETD_EVENT_WIFI_CONNECT |
                         NETD_EVENT_WIFI_SAVED, &netd_watch) != MX_OK)
        netd_watch = MX_HANDLE_INVALID;
    return 1;
}

static void lost_netd(void) {
    netd_client_close(&netd);
    if(netd_watch != MX_HANDLE_INVALID)
        mx_handle_close(netd_watch);
    netd_watch = MX_HANDLE_INVALID;
    netd_connected = 0;
}

/* The events only say that something changed: the whole state is read anyway */
static void take_events(void) {
    netd_event_t event;
    mx_status_t status;
    while((status = netd_watch_read(netd_watch, 0, &event)) == MX_OK)
        ;
    if(status == MX_ERR_PEER_CLOSED || status == MX_ERR_BAD_HANDLE)
        lost_netd();
}

static network_status_t read_network(void) {
    network_status_t best = { .state = NET_NO_INTERFACE };
    interface_count = 0;
    wifi_ipv4 = 0;
    wifi_connectivity = NETD_NET_UNKNOWN;
    if(!connect_netd())
        return (network_status_t){ .state = NET_UNAVAILABLE };

    uint32_t count = 0;
    mx_status_t status = netd_client_get_interfaces(&netd, interfaces,
                                                    NETD_MAX_INTERFACES,
                                                    &count);
    if(status != MX_OK) {
        lost_netd();
        return (network_status_t){ .state = NET_UNAVAILABLE };
    }
    for(uint32_t i = 0; i < count; i++) {
        const netd_interface_t *interface = &interfaces[i];
        if(interface->flags & IFF_LOOPBACK)
            continue;
        interfaces[interface_count++] = *interface;
        uint32_t address = netd_interface_ipv4(interface, NULL);
        if(is_wifi(interface) && !wifi_ipv4) {
            wifi_ipv4 = address;
            wifi_connectivity = interface->connectivity;
        }
        net_state_t state = read_link(interface);
        uint32_t ipv4 = 0;
        if(state == NET_LINK && address != 0) {
            ipv4 = address;
            state = interface->connectivity == NETD_NET_ONLINE ? NET_ONLINE :
                    interface->connectivity == NETD_NET_LIMITED ? NET_LIMITED : NET_IPV4;
        }
        if(state > best.state) {
            best.state = state;
            best.ipv4 = ipv4;
            best.wifi = is_wifi(interface);
            memcpy(best.name, interface->name, sizeof(best.name));
        }
    }
    return best;
}

static int have_wifi_interface(void) {
    for(uint32_t i = 0; i < interface_count; i++)
        if(is_wifi(&interfaces[i]))
            return 1;
    return 0;
}

static void read_wifi(void) {
    wifi_valid = 0;
    if(!netd_connected || !have_wifi_interface()) {
        memset(&wifi, 0, sizeof(wifi));
        return;
    }
    /* Only the popup shows the network list. */
    uint32_t flags = network_popup_open ? 0 : NETD_WIFI_STATE_NO_LIST;
    mx_status_t status = netd_client_wifi_state(&netd, flags, &wifi);
    if(status == MX_OK)
        wifi_valid = 1;
    else
        memset(&wifi, 0, sizeof(wifi));
    if(status == MX_ERR_PEER_CLOSED)
        lost_netd();
}

static int selected_network(void) {
    if(!selected_ssid_length)
        return -1;
    for(uint32_t i = 0; i < wifi.count; i++)
        if(wifi.networks[i].ssid_length == selected_ssid_length &&
           memcmp(wifi.networks[i].ssid, selected_ssid, selected_ssid_length) == 0)
            return (int) i;
    return -1;
}

static void ssid_text(const uint8_t *ssid, size_t length, char *out, size_t size) {
    netd_wifi_ssid_text(ssid, length, out, size);
}

static void set_message(uint32_t color, const char *text) {
    snprintf(message, sizeof(message), "%s", text);
    message_color = color;
    message_until = mx_clock_get_monotonic() + MX_MSEC(MESSAGE_MS);
}

static void redraw_popup(void) {
    if(network_popup_open)
        gui_redraw_all(network_dirty);
}

/* Show a widget at r (attached in the fixed tab order), or hide it. */
static void place(gui_widget_t *widget, int visible, gui_rect_t r) {
    if(!visible) {
        gui_widget_detach(widget);
        return;
    }
    if(!widget->tree)
        gui_widget_attach(&network_widgets.root, widget);
    gui_widget_set_bounds(widget, r);
}

static void layout_details(void);
static void connect_selected(void *unused);

/* Give both lists the current data (they hit-test against it too). */
static void refresh_lists(void) {
    if(!network_popup_open)
        return;
    int visible = gui_list_rows(interface_list.widget.bounds.h, IFACE_ROW_HEIGHT);
    interface_scroll = gui_list_scroll(interface_scroll, interface_count, visible);
    gui_list_view_update(&interface_list, interface_count, interface_scroll,
                         interface_selected);
    if(!popup_has_wifi)
        return;
    int selected = selected_network();
    visible = gui_list_rows(wifi_list.widget.bounds.h, WIFI_ROW_HEIGHT);
    if(selected >= 0)
        wifi_scroll = gui_list_reveal(wifi_scroll, selected, wifi.count, visible);
    wifi_scroll = gui_list_scroll(wifi_scroll, wifi.count, visible);
    gui_list_view_update(&wifi_list, wifi.count, wifi_scroll, selected);
    scan_button.disabled = !wifi_valid || wifi.scan.state == WIFI_SCAN_ACTIVE;
}

static void update_connect_button(void) {
    int index = selected_network();
    int saved = index >= 0 && (wifi.networks[index].flags & NETD_WIFI_NETWORK_SAVED);
    int disabled = index >= 0 && wifi.networks[index].security != 0U && password_field.widget.tree &&
                   password_field.length < NETD_WIFI_PASSPHRASE_MIN &&
                   !(saved && password_field.length == 0);
    if(primary_button.activate == connect_selected && primary_button.disabled != disabled) {
        primary_button.disabled = disabled;
        gui_widget_invalidate(&primary_button.widget);
    }
}

static void password_changed(void *unused) {
    (void) unused;
    update_connect_button();
}

static void show_toggled(void *unused) {
    (void) unused;
    gui_text_field_set_reveal(&password_field, show_check.checked);
}

static const char *action_error(mx_status_t status, const char *other) {
    return status == -EPERM ? "This user may not change the network" : other;
}

static const char *join_error(mx_status_t status) {
    switch(status) {
    case -EBUSY:      return "The adapter is busy: try again";
    case -ENOENT:     return "The network is out of range: scan again";
    case -EOPNOTSUPP: return "Only open and WPA2-PSK networks are supported";
    case -EACCES:     return "This channel is not allowed in the regulatory profile";
    case -EINVAL:     return "The password must have 8 to 63 characters";
    case -ENODEV:     return "The Wi-Fi adapter is not ready";
    default:          return action_error(status, "Could not start the connection");
    }
}

static void connect_selected(void *unused) {
    (void) unused;
    int index = selected_network();
    if(index < 0 || primary_button.disabled)
        return;
    const netd_wifi_network_t *n = &wifi.networks[index];
    /* No password typed: netd takes the one it saved */
    uint32_t flags = n->security && password_field.length && remember_check.checked ? NETD_WIFI_JOIN_SAVE : 0;
    mx_status_t status = netd_client_wifi_join(&netd, n->ssid, n->ssid_length,
                                               n->security && password_field.length ? password : NULL,
                                               flags);
    gui_text_field_set_text(&password_field, "");
    if(status != MX_OK)
        set_message(COLOR_ERROR, join_error(status));
    else
        message_until = 0; /* the connection state takes over */
    shell_applets_refresh(&shell_network_applet);
    redraw_popup();
}

static void disconnect_current(void *unused) {
    (void) unused;
    mx_status_t status = netd_client_wifi_disconnect(&netd);
    if(status != MX_OK)
        set_message(COLOR_ERROR, action_error(status, "Could not disconnect"));
    shell_applets_refresh(&shell_network_applet);
    redraw_popup();
}

static void forget_selected(void *unused) {
    (void) unused;
    int index = selected_network();
    if(index < 0)
        return;
    const netd_wifi_network_t *n = &wifi.networks[index];
    char name[WIFI_SCAN_MAX_SSID_LEN * 3 + 1];
    ssid_text(n->ssid, n->ssid_length, name, sizeof(name));
    mx_status_t status = netd_client_wifi_forget(&netd, n->ssid, n->ssid_length);
    if(status == MX_OK) {
        char text[sizeof(message)];
        snprintf(text, sizeof(text), "Forgot the password of %s", name);
        set_message(SHELL_PANEL_MUTED, text);
        wifi.networks[index].flags &= (uint8_t) ~NETD_WIFI_NETWORK_SAVED;
    } else {
        set_message(COLOR_ERROR, action_error(status, "Could not forget the network"));
    }
    shell_applets_refresh(&shell_network_applet);
    layout_details();
    redraw_popup();
}

static mx_status_t request_scan(void) {
    wifi_scan_request_t request;
    memset(&request, 0, sizeof(request));
    request.passive = 1; /* every allowed channel */
    return netd_client_wifi_scan(&netd, &request);
}

static void start_scan(void *unused) {
    (void) unused;
    mx_status_t status = request_scan();
    if(status == -EBUSY)
        set_message(SHELL_PANEL_MUTED, "A scan or connection is in progress");
    else if(status != MX_OK)
        set_message(COLOR_ERROR, action_error(status, "Could not start a scan"));
    else
        message_until = 0;
    shell_applets_refresh(&shell_network_applet);
    redraw_popup();
}

static void set_buttons(void (*primary)(void *), const char *primary_label,
                        void (*secondary)(void *), const char *secondary_label) {
    primary_button.activate = primary;
    primary_button.label = primary_label;
    primary_button.disabled = 0;
    secondary_button.activate = secondary;
    secondary_button.label = secondary_label;
}

/* Widgets and text of the area under the network list for the selection. */
static void layout_details(void) {
    if(!network_popup_open || !popup_has_wifi)
        return;
    gui_widget_t *focus = network_widgets.focus;
    int w = network_popup->canvas.width - 2 * POPUP_MARGIN;
    int index = selected_network();
    const netd_wifi_network_t *n = index >= 0 ? &wifi.networks[index] : NULL;
    int field = 0, primary = 0, secondary = 0;
    char name[WIFI_SCAN_MAX_SSID_LEN * 3 + 1] = "";
    if(n)
        ssid_text(n->ssid, n->ssid_length, name, sizeof(name));

    if(n == NULL) {
        snprintf(details_text, sizeof(details_text), "%s",
                 wifi.count ? "Select a network to connect" : "");
    } else if(n->flags & NETD_WIFI_NETWORK_CURRENT) {
        snprintf(details_text, sizeof(details_text), "%s  %s  channel %u  %d dBm", name,
                 netd_wifi_security_text(n->security), n->channel, n->rssi_dbm);
        set_buttons(disconnect_current, "Disconnect", forget_selected, "Forget");
        primary = 1;
        secondary = (n->flags & NETD_WIFI_NETWORK_SAVED) != 0;
    } else if(!(n->flags & NETD_WIFI_NETWORK_SUPPORTED)) {
        snprintf(details_text, sizeof(details_text), "%s: %s is not supported (open or WPA2-PSK only)",
                 name, netd_wifi_security_text(n->security));
    } else if(n->security == 0U) {
        snprintf(details_text, sizeof(details_text), "%s: open network (not encrypted)", name);
        set_buttons(connect_selected, "Connect", forget_selected, "Forget");
        primary = 1;
        secondary = (n->flags & NETD_WIFI_NETWORK_SAVED) != 0;
    } else {
        int saved = (n->flags & NETD_WIFI_NETWORK_SAVED) != 0;
        int refused = (n->flags & NETD_WIFI_NETWORK_REFUSED) != 0;
        /* The password is asked for only when netd has none that works. */
        field = !saved || refused;
        if(!field)
            snprintf(details_text, sizeof(details_text), "%s: the password is saved", name);
        else
            snprintf(details_text, sizeof(details_text), refused ? "New password for %s" :
                     "Password for %s", name);
        password_field.placeholder = saved ? "Saved password" : "At least 8 characters";
        set_buttons(connect_selected, "Connect", forget_selected, "Forget");
        primary = 1;
        secondary = saved;
    }

    int y = details_top + 18;
    int check_w = 70;
    place(&password_field.widget, field,
          (gui_rect_t){POPUP_MARGIN, y, w - check_w - 8, BUTTON_HEIGHT});
    place(&show_check.widget, field,
          (gui_rect_t){POPUP_MARGIN + w - check_w, y, check_w, BUTTON_HEIGHT});
    y += BUTTON_HEIGHT + 8;
    place(&remember_check.widget, field,
          (gui_rect_t){POPUP_MARGIN, y, 120, BUTTON_HEIGHT});
    int button_w = 96;
    /* Keep the Tab order secondary, primary when the secondary appears. */
    if(secondary && !secondary_button.widget.tree)
        place(&primary_button.widget, 0, (gui_rect_t){0});
    place(&secondary_button.widget, secondary,
          (gui_rect_t){POPUP_MARGIN + w - 2 * button_w - 8, y, button_w, BUTTON_HEIGHT});
    place(&primary_button.widget, primary,
          (gui_rect_t){POPUP_MARGIN + w - button_w, y, button_w, BUTTON_HEIGHT});
    if(primary)
        update_connect_button();
    if(focus && focus->tree)
        gui_widget_focus(&network_widgets, focus);
    else if(field)
        gui_widget_focus(&network_widgets, &password_field.widget);
}

static void select_network(int index) {
    if(index < 0 || (uint32_t) index >= wifi.count)
        return;
    const netd_wifi_network_t *n = &wifi.networks[index];
    if(n->ssid_length != selected_ssid_length ||
       memcmp(n->ssid, selected_ssid, n->ssid_length) != 0) {
        gui_text_field_set_text(&password_field, "");
        show_check.checked = 0;
        gui_text_field_set_reveal(&password_field, 0);
    }
    selected_ssid_length = n->ssid_length;
    memcpy(selected_ssid, n->ssid, n->ssid_length);
    gui_widget_focus(&network_widgets, NULL);
    layout_details();
    refresh_lists();
    redraw_popup();
}

static void sync_selection(void) {
    if(selected_ssid_length && selected_network() < 0 &&
       wifi.scan.state == WIFI_SCAN_COMPLETE)
        selected_ssid_length = 0;   /* gone from the new scan */
    /* Select the current network when nothing else is. */
    if(!selected_ssid_length && wifi.count &&
       (wifi.networks[0].flags & NETD_WIFI_NETWORK_CURRENT)) {
        selected_ssid_length = wifi.networks[0].ssid_length;
        memcpy(selected_ssid, wifi.networks[0].ssid, selected_ssid_length);
    }
}

static int update_network(void) {
    network_status_t current = read_network();
    read_wifi();
    int changed = current.state != network.state || current.ipv4 != network.ipv4 ||
                  strcmp(current.name, network.name) != 0;
    if(previous_interface_count != interface_count ||
       memcmp(previous_interfaces, interfaces,
              interface_count * sizeof(*interfaces)) != 0)
        changed = 1;
    if(wifi_valid != previous_wifi_valid ||
       memcmp(&wifi, &previous_wifi, sizeof(wifi)) != 0)
        changed = 1;
    if(message_until && mx_clock_get_monotonic() >= message_until) {
        message_until = 0;
        changed = 1;
    }
    network = current;
    memcpy(previous_interfaces, interfaces, sizeof(previous_interfaces));
    previous_interface_count = interface_count;
    previous_wifi = wifi;
    previous_wifi_valid = wifi_valid;

    if(interface_selected < 0 && interface_count)
        interface_selected = 0;
    if(interface_selected >= (int) interface_count)
        interface_selected = interface_count ? (int) interface_count - 1 : -1;
    if(changed && network_popup_open) {
        sync_selection();
        layout_details();
        refresh_lists();
    }
    return changed;
}

/* The panel's update: after an event of netd, an action, or the interval */
static int poll_network(void) {
    if(netd_connected && netd_watch != MX_HANDLE_INVALID)
        take_events();
    return update_network();
}

static mx_handle_t network_events(void) {
    return netd_connected ? netd_watch : MX_HANDLE_INVALID;
}

static unsigned network_interval(void) {
    /* Without netd or its events: look for it again */
    if(!netd_connected || netd_watch == MX_HANDLE_INVALID)
        return RECONNECT_MS;
    /* Else only the end of a message is not an event */
    mx_time_t now = mx_clock_get_monotonic();
    if(message_until)
        return message_until > now ? (unsigned) ((message_until - now) / MX_MSEC(1)) + 1 : 0;
    return 60000;
}

static const char *network_label(void) {
    if(network.wifi)
        return "Wi-Fi";
    return network.name[0] ? "Ethernet" : "Network";
}

static void draw_network(gui_canvas_t *canvas, gui_rect_t area) {
    const char *status = "Offline";
    uint32_t color = SHELL_PANEL_MUTED;
    switch(network.state) {
    case NET_ONLINE:  status = "Online"; color = COLOR_GOOD; break;
    case NET_LIMITED: status = "No internet"; color = COLOR_WARN; break;
    case NET_IPV4:    status = "Connected"; color = COLOR_GOOD; break;
    case NET_LINK:    status = "No address"; break;
    case NET_JOINING: status = "Connecting"; break;
    default: break;
    }
    const char *label = network_label();
    char ssid[WIFI_SCAN_MAX_SSID_LEN * 3 + 1];
    if(network.wifi && wifi_valid && wifi.current_ssid_length &&
       network.state >= NET_JOINING) {
        ssid_text(wifi.current_ssid, wifi.current_ssid_length, ssid, sizeof(ssid));
        label = ssid;
    }
    shell_applet_center_text(canvas, area, area.y + area.h / 2 - 13,
                             label, SHELL_PANEL_TEXT);
    shell_applet_center_text(canvas, area, area.y + area.h / 2 - 1, status, color);
}

static void paint_interface_row(gui_renderer_t *renderer, gui_rect_t bounds,
                               int index, int selected) {
    (void)selected;
    if(index < 0 || (uint32_t)index >= interface_count)
        return;

    const netd_interface_t *interface = &interfaces[index];
    uint32_t address = netd_interface_ipv4(interface, NULL);
    const char *status = "Down";
    uint32_t color = SHELL_PANEL_MUTED;
    switch(read_link(interface)) {
    case NET_JOINING:
        status = "Connecting";
        break;
    case NET_LINK:
        status = "Link";
        if(address) {
            int limited = interface->connectivity == NETD_NET_LIMITED;
            status = limited ? "No internet" :
                     interface->connectivity == NETD_NET_ONLINE ? "Internet" : "IPv4";
            color = limited ? COLOR_WARN : COLOR_GOOD;
        } else if(interface->mode == NETD_MODE_DHCP) {
            status = "DHCP...";
        }
        break;
    case NET_NO_LINK:
        status = "No link";
        break;
    default:
        break;
    }

    gui_render_text(renderer, bounds.x + 8, bounds.y + 3,
                    bounds.w - 16, interface->name, SHELL_PANEL_TEXT, 1);
    char details[64];
    char ip[INET_ADDRSTRLEN];
    if(address && inet_ntop(AF_INET, &address, ip, sizeof(ip)))
        snprintf(details, sizeof(details), "%s  %s", status, ip);
    else
        snprintf(details, sizeof(details), "%s", status);
    gui_render_text(renderer, bounds.x + 8, bounds.y + 17,
                    bounds.w - 16, details, color, 1);
}

static void paint_signal(gui_renderer_t *renderer, int right, int bottom, int level) {
    for(int i = 0; i < 4; i++) {
        int h = 4 + i * 3;
        gui_rect_t bar = {right - (4 - i) * 5, bottom - h, 3, h};
        gui_render_fill(renderer, bar, i < level ? SHELL_PANEL_TEXT : SHELL_PANEL_LINE);
    }
}

static void paint_wifi_row(gui_renderer_t *renderer, gui_rect_t bounds,
                           int index, int selected) {
    (void) selected;
    if(index < 0 || (uint32_t) index >= wifi.count)
        return;
    const netd_wifi_network_t *n = &wifi.networks[index];
    char name[WIFI_SCAN_MAX_SSID_LEN * 3 + 1];
    ssid_text(n->ssid, n->ssid_length, name, sizeof(name));
    int text_w = bounds.w - 16 - 28;
    gui_render_text(renderer, bounds.x + 8, bounds.y + 3, text_w, name,
                    SHELL_PANEL_TEXT, 1);

    char details[80];
    uint32_t color = SHELL_PANEL_MUTED;
    const char *band = n->band == 2 ? "5 GHz" : n->band == 3 ? "6 GHz" : "2.4 GHz";
    if(n->flags & NETD_WIFI_NETWORK_CURRENT) {
        if(wifi.connect.state == WIFI_CONNECT_CONNECTED) {
            char ip[INET_ADDRSTRLEN];
            if(wifi_ipv4 && inet_ntop(AF_INET, &wifi_ipv4, ip, sizeof(ip)))
                snprintf(details, sizeof(details), "Connected  %s", ip);
            else
                snprintf(details, sizeof(details), "Connected, waiting for DHCP");
        } else {
            snprintf(details, sizeof(details), "%s...",
                     netd_wifi_state_text(wifi.connect.state));
        }
        color = COLOR_GOOD;
    } else {
        snprintf(details, sizeof(details), "%s  %s%s",
                 netd_wifi_security_text(n->security), band,
                 n->flags & NETD_WIFI_NETWORK_SAVED ? "  Saved" : "");
    }
    gui_render_text(renderer, bounds.x + 8, bounds.y + 17, text_w, details, color, 1);
    paint_signal(renderer, bounds.x + bounds.w - 10, bounds.y + 24,
                 netd_wifi_signal_level(n->rssi_dbm));
}

static void select_interface(int index) {
    interface_selected = index;
    gui_list_view_update(&interface_list, interface_count, interface_scroll,
                         interface_selected);
    gui_widget_invalidate(&interface_list.widget);
}

/* Labels go first: they take no input and stay out of the Tab order. */
static void init_label(gui_label_t *label, const char *text, uint32_t color, gui_rect_t r) {
    gui_label_init(label, r, text, color);
    gui_widget_attach(&network_widgets.root, &label->widget);
}

static void init_list(gui_list_view_t *list, int row_height,
                      void (*paint)(gui_renderer_t *, gui_rect_t, int, int),
                      void (*select)(int)) {
    gui_list_view_init(list, row_height, paint, select);
    list->inset = 2;
    list->selection = SHELL_PANEL_HOVER;
    list->stripe = 0x1A2230;
    list->scrollbar = 1;
    list->track = SHELL_PANEL_LINE;
    list->thumb = SHELL_PANEL_MUTED;
}

static void init_button(gui_button_t *button, const char *label,
                        void (*activate)(void *)) {
    gui_button_init_variant(button,(gui_rect_t){0},label,GUI_BUTTON_SECONDARY,activate,NULL);
}

static void init_check(gui_check_box_t *check, const char *label, int checked,
                       void (*toggled)(void *)) {
    gui_check_box_init(check, (gui_rect_t){0}, label, checked, toggled, NULL);
    check->box = COLOR_FIELD;
    check->mark = COLOR_ACCENT;
    check->foreground = SHELL_PANEL_TEXT;
    check->highlight = COLOR_ACCENT;
}

static int interface_rows(void) {
    int rows = (int) interface_count;
    if(rows < 1)
        rows = 1;
    return rows > IFACE_MAX_ROWS ? IFACE_MAX_ROWS : rows;
}

static void network_details_size(int *width, int *height) {
    /* Fresh data decides whether the popup has a Wi-Fi section. */
    update_network();
    int h = IFACE_TOP + interface_rows() * IFACE_ROW_HEIGHT + POPUP_MARGIN;
    if(have_wifi_interface())
        h += 26 + WIFI_ROWS * WIFI_ROW_HEIGHT + 8 + 18 + 2 * BUTTON_HEIGHT + 8 + 26;
    *width = POPUP_WIDTH;
    *height = h;
}

static void open_network_details(gui_window_t *popup, gui_redraw_t *dirty) {
    network_popup = popup;
    network_dirty = dirty;
    gui_widgets_init(&network_widgets, popup, dirty);
    gui_renderer_init_software(&network_renderer, &popup->canvas);
    network_popup_open = 1;
    int w = popup->canvas.width - 2 * POPUP_MARGIN;
    int h = popup->canvas.height;

    popup_has_wifi = have_wifi_interface();
    wifi_top = IFACE_TOP + interface_rows() * IFACE_ROW_HEIGHT + POPUP_MARGIN;
    wifi_list_top = wifi_top + 26;
    details_top = wifi_list_top + WIFI_ROWS * WIFI_ROW_HEIGHT + 8;
    summary_text[0] = status_text[0] = 0;
    init_label(&title_label, "NETWORKS", SHELL_PANEL_TEXT, (gui_rect_t){12, 12, w - 4, 16});
    init_label(&summary_label, summary_text, SHELL_PANEL_MUTED, (gui_rect_t){12, 28, w - 4, 16});
    init_label(&empty_label, "", SHELL_PANEL_MUTED, (gui_rect_t){12, IFACE_TOP + 10, w - 4, 16});
    if(popup_has_wifi) {
        init_label(&wifi_label, "WI-FI", SHELL_PANEL_TEXT,
                   (gui_rect_t){12, wifi_top + 3, w - 90, 16});
        init_label(&details_label, details_text, SHELL_PANEL_TEXT,
                   (gui_rect_t){12, details_top, w - 4, 16});
        init_label(&status_label, status_text, SHELL_PANEL_MUTED,
                   (gui_rect_t){12, h - 22, w - 4, 16});
    }

    init_list(&interface_list, IFACE_ROW_HEIGHT, paint_interface_row, select_interface);
    gui_widget_attach(&network_widgets.root, &interface_list.widget);
    gui_widget_set_bounds(&interface_list.widget,
        (gui_rect_t){POPUP_MARGIN, IFACE_TOP, w, interface_rows() * IFACE_ROW_HEIGHT});

    if(!popup_has_wifi)
        return;

    init_button(&scan_button, "Scan", start_scan);
    gui_widget_attach(&network_widgets.root, &scan_button.widget);
    gui_widget_set_bounds(&scan_button.widget,
        (gui_rect_t){POPUP_MARGIN + w - 72, wifi_top - 2, 72, 22});
    init_list(&wifi_list, WIFI_ROW_HEIGHT, paint_wifi_row, select_network);
    gui_widget_attach(&network_widgets.root, &wifi_list.widget);
    gui_widget_set_bounds(&wifi_list.widget,
        (gui_rect_t){POPUP_MARGIN, wifi_list_top, w, WIFI_ROWS * WIFI_ROW_HEIGHT});

    memset(password, 0, sizeof(password));
    gui_text_field_init(&password_field, (gui_rect_t){0}, password, sizeof(password),
                        GUI_TEXT_FIELD_PASSWORD | GUI_TEXT_FIELD_ASCII);
    password_field.background = COLOR_FIELD;
    password_field.border = SHELL_PANEL_LINE;
    password_field.focus_border = COLOR_ACCENT;
    password_field.changed = password_changed;
    password_field.activate = connect_selected;
    init_check(&show_check, "Show", 0, show_toggled);
    init_check(&remember_check, "Remember", 1, NULL);
    init_button(&primary_button, "Connect", connect_selected);
    init_button(&secondary_button, "Forget", forget_selected);

    read_wifi(); /* with the network list now that the popup is open */
    previous_wifi = wifi;
    selected_ssid_length = 0;
    message_until = 0;
    sync_selection();
    layout_details();
    refresh_lists();
    /* No list or an old one: ask for a new one right away. */
    mx_time_t now = mx_clock_get_monotonic();
    if(wifi_valid && wifi.scan.state != WIFI_SCAN_ACTIVE && !wifi_joining(wifi.connect.state) &&
       (wifi.list_time == 0 || now - (mx_time_t) wifi.list_time >= MX_MSEC(LIST_FRESH_MS)) &&
       request_scan() == MX_OK)
        shell_applets_refresh(&shell_network_applet);
}

static void close_network_details(void) {
    if(!network_popup_open)
        return;
    gui_widget_t *widgets[] = {
        &title_label.widget, &summary_label.widget, &empty_label.widget,
        &wifi_label.widget, &details_label.widget, &status_label.widget,
        &interface_list.widget, &scan_button.widget, &wifi_list.widget,
        &password_field.widget, &show_check.widget, &remember_check.widget,
        &secondary_button.widget, &primary_button.widget,
    };
    for(size_t i = 0; i < sizeof(widgets) / sizeof(widgets[0]); i++)
        gui_widget_detach(widgets[i]);
    wipe(password, sizeof(password));
    gui_renderer_destroy(&network_renderer);
    network_popup_open = 0;
    network_popup = NULL;
    network_dirty = NULL;
}

/* One status line: a recent action's result, else the Wi-Fi state. */
static const char *status_line(uint32_t *color, char *buffer, size_t size) {
    *color = SHELL_PANEL_MUTED;
    if(message_until && mx_clock_get_monotonic() < message_until) {
        *color = message_color;
        return message;
    }
    char name[WIFI_SCAN_MAX_SSID_LEN * 3 + 1];
    ssid_text(wifi.current_ssid, wifi.current_ssid_length, name, sizeof(name));
    if(!wifi_valid)
        return "The Wi-Fi adapter does not answer";
    if(wifi.connect.state == WIFI_CONNECT_FAILED) {
        *color = COLOR_ERROR;
        if(wifi.connect.failed_stage != WIFI_CONNECT_CONNECTED)
            return netd_wifi_failure_text(&wifi.connect);
        snprintf(buffer, size, "Lost the connection to %s", name);
        return buffer;
    }
    if(wifi_joining(wifi.connect.state)) {
        snprintf(buffer, size, "Connecting to %s: %s...", name,
                 netd_wifi_state_text(wifi.connect.state));
        return buffer;
    }
    if(wifi.connect.state == WIFI_CONNECT_CONNECTED) {
        int limited = wifi_connectivity == NETD_NET_LIMITED;
        *color = limited ? COLOR_WARN : COLOR_GOOD;
        snprintf(buffer, size, !wifi_ipv4 ? "Connected to %s, waiting for DHCP..." :
                 limited ? "Connected to %s, no internet" : "Connected to %s", name);
        return buffer;
    }
    if(wifi.scan.state == WIFI_SCAN_ACTIVE)
        return "Scanning...";
    if(wifi.scan.state == WIFI_SCAN_FAILED) {
        *color = COLOR_ERROR;
        return "The scan failed";
    }
    if(wifi.list_time == 0)
        return "Press Scan to look for networks";
    return wifi.count == 0 ? "No networks found" : "";
}

static void draw_network_details(gui_window_t *popup) {
    gui_canvas_t *canvas = &popup->canvas;
    int w = canvas->width, h = canvas->height;
    gui_canvas_fill(canvas, 0, 0, w, h, SHELL_PANEL_LINE);
    gui_canvas_fill(canvas, 1, 1, w - 2, h - 2, SHELL_PANEL_BG);
    if(!network_popup_open)
        return;

    /* The labels show these buffers: fill them before painting. */
    char ip[INET_ADDRSTRLEN];
    if(network.state >= NET_IPV4 && inet_ntop(AF_INET, &network.ipv4, ip, sizeof(ip)))
        snprintf(summary_text, sizeof(summary_text), "%s (%s)  %s", network_label(),
                 network.name, ip);
    else
        snprintf(summary_text, sizeof(summary_text), "%s", network_label());
    empty_label.text = interface_count ? "" : "No network interface";

    refresh_lists();
    if(popup_has_wifi) {
        char buffer[128];
        uint32_t color;
        const char *line = status_line(&color, buffer, sizeof(buffer));
        snprintf(status_text, sizeof(status_text), "%s", line);
        status_label.color = color;
    }

    gui_rect_t clip = canvas->clip_stack[canvas->clip_depth - 1];
    if(gui_renderer_begin(&network_renderer, clip) == 0) {
        gui_widgets_paint(&network_widgets, &network_renderer);
        gui_renderer_end(&network_renderer);
    }
}

static int point_in(const gui_widget_t *widget, int x, int y) {
    gui_rect_t r = widget->bounds;
    return widget->tree && x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

static void move_wifi_selection(int delta) {
    if(wifi.count == 0)
        return;
    int index = selected_network();
    index = index < 0 ? 0 : index + delta;
    if(index < 0)
        index = 0;
    if(index >= (int) wifi.count)
        index = (int) wifi.count - 1;
    select_network(index);
}

static void move_interface_selection(int delta) {
    int index = interface_selected + delta;
    if(index < 0)
        index = 0;
    if(index >= (int) interface_count)
        index = (int) interface_count - 1;
    if(index == interface_selected)
        return;
    interface_selected = index;
    int visible = gui_list_rows(interface_list.widget.bounds.h, IFACE_ROW_HEIGHT);
    interface_scroll = gui_list_reveal(interface_scroll, index, interface_count, visible);
    gui_list_view_update(&interface_list, interface_count, interface_scroll,
                         interface_selected);
    gui_widget_invalidate(&interface_list.widget);
}

static int network_details_event(gui_window_t *popup, gui_redraw_t *dirty,
                                 const gui_event_t *ev) {
    (void) popup;
    (void) dirty;
    if(gui_widgets_event(&network_widgets, ev))
        return 1;
    if(ev->type == GUI_WHEEL && ev->value) {
        if(popup_has_wifi && point_in(&wifi_list.widget, ev->x, ev->y)) {
            int visible = gui_list_rows(wifi_list.widget.bounds.h, WIFI_ROW_HEIGHT);
            wifi_scroll = gui_list_scroll((int64_t) wifi_scroll - ev->value,
                                          wifi.count, visible);
            gui_list_view_update(&wifi_list, wifi.count, wifi_scroll, selected_network());
            gui_widget_invalidate(&wifi_list.widget);
        } else {
            int visible = gui_list_rows(interface_list.widget.bounds.h, IFACE_ROW_HEIGHT);
            interface_scroll = gui_list_scroll((int64_t) interface_scroll - ev->value,
                                               interface_count, visible);
            gui_list_view_update(&interface_list, interface_count, interface_scroll,
                                 interface_selected);
            gui_widget_invalidate(&interface_list.widget);
        }
        return 1;
    }
    if(ev->type == GUI_KEY && ev->value) {
        if(ev->code == KC_UP || ev->code == KC_DOWN) {
            int delta = ev->code == KC_UP ? -1 : 1;
            if(popup_has_wifi)
                move_wifi_selection(delta);
            else
                move_interface_selection(delta);
            return 1;
        }
        if(ev->code == KC_ENTER && popup_has_wifi && primary_button.widget.tree &&
           !primary_button.disabled && ev->value == 1) {
            primary_button.activate(NULL);
            return 1;
        }
    }
    return 0;
}

const shell_applet_t shell_network_applet = {
    .width = 96,
    .interval_ms = 2000,
    .interval = network_interval,
    .event_handle = network_events,
    .update = poll_network,
    .draw = draw_network,
    .details_width = POPUP_WIDTH,
    .details_height = IFACE_TOP + IFACE_ROW_HEIGHT + POPUP_MARGIN,
    .details_size = network_details_size,
    .open_details = open_network_details,
    .draw_details = draw_network_details,
    .event_details = network_details_event,
    .close_details = close_network_details,
};
