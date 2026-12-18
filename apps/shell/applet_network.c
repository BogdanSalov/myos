#include "panel_applets.h"

#include <arpa/inet.h>
#include <net/if.h>
#include <net/wireless.h>
#include <string.h>
#include <unistd.h>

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

static int is_wifi(const char *name) {
    return strncmp(name, "wlan", 4) == 0;
}

static net_state_t read_link(int fd, struct ifreq *req) {
    if(!(req->ifr_flags & IFF_UP))
        return NET_DOWN;
    if(req->ifr_flags & IFF_RUNNING)
        return NET_LINK;
    if(is_wifi(req->ifr_name)) {
        wifi_connect_status_t wifi;
        if(ioctl(fd, SIOCGWIFICONNECT, &wifi) == 0 &&
           wifi.state >= WIFI_CONNECT_AUTHENTICATING && wifi.state <= WIFI_CONNECT_WPA2)
            return NET_JOINING;
    }
    return NET_NO_LINK;
}

static network_status_t read_network(int fd) {
    network_status_t best = { .state = NET_NO_INTERFACE };
    /* MyOS assigns contiguous interface indices in registration order. */
    for(int index = 1; ; ++index) {
        struct ifreq req = { .ifr_ifindex = index };
        if(ioctl(fd, SIOCGIFNAME, &req) < 0)
            break;
        if(ioctl(fd, SIOCGIFFLAGS, &req) < 0 || (req.ifr_flags & IFF_LOOPBACK))
            continue;
        net_state_t state = read_link(fd, &req);
        uint32_t ipv4 = 0;
        if(state == NET_LINK && ioctl(fd, SIOCGIFADDR, &req) == 0) {
            struct sockaddr_in addr;
            memcpy(&addr, &req.ifr_addr, sizeof(addr));
            if(addr.sin_family == AF_INET && addr.sin_addr.s_addr) {
                ipv4 = addr.sin_addr.s_addr;
                state = NET_IPV4;
            }
        }
        if(state > best.state) {
            best.state = state;
            best.ipv4 = ipv4;
            memcpy(best.name, req.ifr_name, sizeof(best.name));
        }
    }
    return best;
}

static int update_network(void) {
    network_status_t current = { .state = NET_UNAVAILABLE };
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if(fd >= 0) {
        current = read_network(fd);
        close(fd);
    }
    int changed = current.state != network.state || current.ipv4 != network.ipv4 ||
                  strcmp(current.name, network.name) != 0;
    network = current;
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

static void draw_network_details(gui_window_t *popup) {
    static const char *const statuses[] = {
        [NET_UNAVAILABLE] = "Network status unavailable",
        [NET_NO_INTERFACE] = "No network interface",
        [NET_DOWN] = "Interface is down",
        [NET_NO_LINK] = "No link",
        [NET_JOINING] = "Connecting to Wi-Fi",
        [NET_LINK] = "Link active, no IPv4 address",
        [NET_IPV4] = "IPv4 address configured",
    };
    gui_canvas_t *canvas = &popup->canvas;
    int w = canvas->width, h = canvas->height;
    gui_canvas_fill(canvas, 0, 0, w, h, SHELL_PANEL_LINE);
    gui_canvas_fill(canvas, 1, 1, w - 2, h - 2, SHELL_PANEL_BG);
    gui_canvas_text_ellipsized(canvas, 12, 12, w - 24, network_label(), SHELL_PANEL_TEXT, 1);
    gui_canvas_text_ellipsized(canvas, 12, 31, w - 24, statuses[network.state], SHELL_PANEL_MUTED, 1);
    if(network.name[0])
        gui_canvas_text_ellipsized(canvas, 12, 50, w - 24, network.name, SHELL_PANEL_TEXT, 1);
    char ip[INET_ADDRSTRLEN];
    if(network.ipv4 && inet_ntop(AF_INET, &network.ipv4, ip, sizeof(ip)))
        gui_canvas_text_ellipsized(canvas, 12, 66, w - 24, ip, SHELL_PANEL_TEXT, 1);
}

const shell_applet_t shell_network_applet = {
    .width = 96,
    .interval_ms = 2000,
    .update = update_network,
    .draw = draw_network,
    .details_width = 244,
    .details_height = 88,
    .draw_details = draw_network_details,
};
