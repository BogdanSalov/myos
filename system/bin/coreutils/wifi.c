#include "util.h"
#include <vtscreen.h>
#include <errno.h>
#include <net/netd_client.h>

static void usage(void) {
    fprintf(stderr,
        "usage:\n"
        "  wifi                         interactive command prompt\n"
        "  wifi scan                    scan all available channels passively\n"
        "  wifi scan active             send probes on 2.4 GHz channels 1-11\n"
        "  wifi list                    list the latest scan results\n"
        "  wifi status                  show connection status\n"
        "  wifi connect <SSID> [[--password] <passphrase>] [--channel N]\n"
        "                               (open network or saved passphrase; new passwords are saved)\n"
        "  wifi saved                   list the networks with a saved passphrase\n"
        "  wifi forget <SSID>           drop the saved passphrase\n"
        "  wifi disconnect              disconnect from the current network\n");
}

static void print_ssid(const uint8_t *ssid, uint8_t length) {
    putchar('"');
    for(uint8_t i = 0; i < length; i++) {
        uint8_t c = ssid[i];
        if(c >= 32U && c < 127U && c != '"' && c != '\\')
            putchar(c);
        else {
            /* An SSID is arbitrary bytes. Keep controls and malformed input
             * escaped while displaying printable Unicode as written. */
            int n;
            uint32_t cp = utf8_decode((const char *)ssid + i, length - i, &n);
            if(cp >= 0xa0 && cp != 0xfffd &&
               !(cp >= 0x2028 && cp <= 0x202e) &&
               !(cp >= 0x2066 && cp <= 0x2069)) {
                for(int j = 0; j < n; j++) putchar(ssid[i + j]);
                i += n - 1;
            } else {
                printf("\\x%02x", c);
            }
        }
    }
    putchar('"');
}

static int report_status(const char *what, mx_status_t status) {
    if(status == MX_OK)
        return 0;
    if(status == -ENODEV) {
        fprintf(stderr, "wifi: no Wi-Fi adapter\n");
        return 1;
    }
    fprintf(stderr, "wifi: %s: %s (status %d)\n",
            what, strerror(status < 0 ? -status : status), status);
    return 1;
}

/*
 * Progress comes from a netd watch channel: wait_change sleeps until netd
 * reports a Wi-Fi, interface or DHCP change (or a second passes, for the dots).
 */
static mx_handle_t watch = MX_HANDLE_INVALID;

static void wait_change(netd_client_t *client) {
    netd_event_t event;
    if(watch == MX_HANDLE_INVALID &&
       netd_client_watch(client, NETD_EVENT_WIFI_SCAN | NETD_EVENT_WIFI_CONNECT |
                         NETD_EVENT_INTERFACES | NETD_EVENT_DHCP, &watch) != MX_OK)
        watch = MX_HANDLE_INVALID;
    if(watch == MX_HANDLE_INVALID) {
        sleep(1);
        return;
    }
    if(netd_watch_read(watch, MX_SEC(1), &event) == MX_OK) {
        while(netd_watch_read(watch, 0, &event) == MX_OK)
            ;
    }
}

static void print_result(const wifi_scan_result_t *result) {
    print_ssid(result->ssid, result->ssid_length);
    printf("  %02x:%02x:%02x:%02x:%02x:%02x  ",
           result->bssid[0], result->bssid[1], result->bssid[2],
           result->bssid[3], result->bssid[4], result->bssid[5]);
    printf("%3d dBm  ", result->rssi_dbm);
    if(result->band == 1)
        printf("2.4 GHz ch %u  ", result->channel);
    else if(result->band == 2)
        printf("5 GHz ch %u  ", result->channel);
    else if(result->band == 3)
        printf("6 GHz ch %u  ", result->channel);
    else
        printf("band/channel ?  ");
    printf("%s\n", netd_wifi_security_text(result->security));
}

/* Calls fn for every BSS of the latest scan; -1 when there is none */
static int each_result(netd_client_t *client,
                       int (*fn)(const wifi_scan_result_t *, void *), void *data) {
    static wifi_scan_result_t batch[16];
    uint32_t first = 0, count = 0, total = 0;
    do {
        mx_status_t st = netd_client_wifi_results(client, first, batch, 16, &count, &total);
        if(st == -EAGAIN) {
            fprintf(stderr, "wifi: no completed scan is available; run 'wifi scan' first\n");
            return -1;
        }
        if(report_status("read scan results", st))
            return -1;
        for(uint32_t i = 0; i < count; i++)
            if(batch[i].valid && fn(&batch[i], data))
                return 0;
        first += count;
    } while(count && first < total);
    return 0;
}

static int print_one(const wifi_scan_result_t *result, void *data) {
    (*(uint32_t *) data)++;
    print_result(result);
    return 0;
}

static int print_scan_results(netd_client_t *client) {
    uint32_t shown = 0;
    if(each_result(client, print_one, &shown) < 0)
        return 1;
    printf("%u network(s)\n", shown);
    return 0;
}

static int scan_networks(netd_client_t *client, int active) {
    wifi_scan_request_t request;
    memset(&request, 0, sizeof(request));
    request.passive = !active;
    if(active) {
        request.ssid_count = 1; /* Empty SSID requests wildcard probing. */
        request.channel_count = 11;
        for(uint8_t i = 0; i < request.channel_count; i++)
            request.channels[i] = (wifi_scan_channel_t){1U, i + 1U};
    }
    mx_status_t st = netd_client_wifi_scan(client, &request);
    if(report_status("start scan", st))
        return 1;

    printf("Scanning");
    mx_time_t deadline = mx_deadline_after(MX_SEC(60));
    while(mx_clock_get_monotonic() < deadline) {
        netd_wifi_state_t state;
        st = netd_client_wifi_state(client, NETD_WIFI_STATE_NO_LIST, &state);
        if(report_status("read scan status", st))
            return 1;
        if(state.scan.state == WIFI_SCAN_COMPLETE) {
            printf("\n");
            return print_scan_results(client);
        }
        if(state.scan.state == WIFI_SCAN_FAILED) {
            fprintf(stderr, "\nwifi: scan failed or firmware did not finish\n");
            return 1;
        }
        if(state.scan.state != WIFI_SCAN_ACTIVE) {
            fprintf(stderr, "\nwifi: scan stopped unexpectedly (state %u)\n",
                    state.scan.state);
            return 1;
        }
        putchar('.');
        wait_change(client);
    }
    fprintf(stderr, "\nwifi: scan timed out after 60 seconds\n");
    return 1;
}

static void print_failure(FILE *out, const wifi_connect_status_t *status) {
    fprintf(out, "wifi: %s (stage: %s, error %d)\n", netd_wifi_failure_text(status),
            netd_wifi_state_text(status->failed_stage), status->error);
}

/* The wireless interface's IPv4 address, 0 when none yet */
static uint32_t wireless_ipv4(netd_client_t *client, uint32_t ifindex, uint32_t *mask) {
    netd_interface_t interface;
    if(netd_client_get_interface(client, NULL, ifindex, &interface) != MX_OK)
        return 0;
    return netd_interface_ipv4(&interface, mask);
}

static void print_ipv4(const char *label, uint32_t value) {
    netd_addr_t a;
    char text[48];
    netd_addr_ipv4(&a, value, 32);
    printf("%s%s", label, netd_addr_format(&a, 0, text, sizeof(text)));
}

static int show_status(netd_client_t *client) {
    netd_wifi_state_t state;
    mx_status_t st = netd_client_wifi_state(client, NETD_WIFI_STATE_NO_LIST, &state);
    if(report_status("read connection status", st))
        return 1;
    const wifi_connect_status_t *status = &state.connect;
    if(status->state == WIFI_CONNECT_FAILED)
        print_failure(stdout, status);
    else
        printf("Wi-Fi: %s\n", netd_wifi_state_text(status->state));
    if(state.current_ssid_length) {
        printf("Network: ");
        print_ssid(state.current_ssid, state.current_ssid_length);
        printf("%s\n", state.autojoin & NETD_WIFI_AUTO_JOINED ? " (joined automatically)" : "");
    }
    if(status->state == WIFI_CONNECT_CONNECTED ||
       status->state == WIFI_CONNECT_FAILED) {
        printf("BSSID: %02x:%02x:%02x:%02x:%02x:%02x\n",
               status->bssid[0], status->bssid[1], status->bssid[2],
               status->bssid[3], status->bssid[4], status->bssid[5]);
    }
    if(status->state == WIFI_CONNECT_CONNECTED) {
        uint32_t mask = 0, address = wireless_ipv4(client, state.ifindex, &mask);
        if(address) {
            print_ipv4("IPv4: ", address);
            print_ipv4("  netmask: ", mask);
            putchar('\n');
        } else {
            printf("IPv4: not configured (DHCP may still be pending)\n");
        }
    }
    return status->state == WIFI_CONNECT_FAILED ? 1 : 0;
}

typedef struct {
    const char *ssid;
    size_t ssid_len;
    int channel;
    int selected;
    int want_open;
} pick_t;

static int pick_channel(const wifi_scan_result_t *result, void *data) {
    pick_t *p = data;
    if(result->channel == p->channel && result->ssid_length == p->ssid_len &&
       memcmp(result->ssid, p->ssid, p->ssid_len) == 0 &&
       (result->security == 0U) == p->want_open) {
        p->selected = (int) result->index;
        return 1;
    }
    return 0;
}

static int show_saved(netd_client_t *client) {
    netd_wifi_saved_t saved[NETD_MAX_WIFI_SAVED];
    uint32_t count = 0;
    mx_status_t st = netd_client_wifi_saved(client, saved, NETD_MAX_WIFI_SAVED, &count);
    if(report_status("read saved networks", st))
        return 1;
    for(uint32_t i = 0; i < count; i++) {
        print_ssid(saved[i].ssid, saved[i].ssid_length);
        putchar('\n');
    }
    printf("%u saved network(s)\n", count);
    return 0;
}

static int connect_network(netd_client_t *client, const char *ssid,
                           const char *password, int channel) {
    size_t ssid_len = strlen(ssid);
    size_t pass_len = password ? strlen(password) : 0;
    if(ssid_len == 0 || ssid_len > WIFI_SCAN_MAX_SSID_LEN) {
        fprintf(stderr, "wifi: SSID must contain 1..%u bytes\n",
                WIFI_SCAN_MAX_SSID_LEN);
        return 1;
    }
    if(pass_len > WIFI_CONNECT_PASSPHRASE_MAX) {
        fprintf(stderr, "wifi: passphrase is too long (maximum %u bytes)\n",
                WIFI_CONNECT_PASSPHRASE_MAX);
        return 1;
    }

    if(channel) {
        /* Join one channel's BSS by scan index (the network is not saved). */
        pick_t pick = {ssid, ssid_len, channel, -1, pass_len == 0};
        if(each_result(client, pick_channel, &pick) < 0)
            return 1;
        if(pick.selected < 0 || (pass_len && pass_len < NETD_WIFI_PASSPHRASE_MIN)) {
            fprintf(stderr, pick.selected < 0 ?
                    "wifi: network not found on that channel; run 'wifi scan'\n" :
                    "wifi: WPA2 passphrase must contain at least 8 bytes\n");
            return 1;
        }
        wifi_connect_request_t request;
        memset(&request, 0, sizeof(request));
        request.index = (uint32_t) pick.selected;
        request.passphrase_length = (uint8_t) pass_len;
        if(pass_len)
            memcpy(request.passphrase, password, pass_len);
        mx_status_t st = netd_client_wifi_connect_bss(client, &request);
        memset(&request, 0, sizeof(request));
        if(report_status("start connection", st))
            return 1;
    } else {
        if(pass_len && pass_len < NETD_WIFI_PASSPHRASE_MIN) {
            fprintf(stderr, "wifi: WPA2 passphrase must contain at least 8 bytes\n");
            return 1;
        }
        mx_status_t st = netd_client_wifi_join(client, (const uint8_t *) ssid, ssid_len,
                                               password, NETD_WIFI_JOIN_SAVE);
        switch(st) {
        case MX_OK: break;
        case -EBUSY: fprintf(stderr, "wifi: the adapter is busy\n"); return 1;
        case -ENOENT: fprintf(stderr, "wifi: network not found in the latest scan; run 'wifi scan'\n"); return 1;
        case -EOPNOTSUPP: fprintf(stderr, "wifi: no matching open or WPA2-PSK network for these credentials\n"); return 1;
        case -EACCES: fprintf(stderr, "wifi: the channel does not allow joining in the current regulatory profile\n"); return 1;
        case -EINVAL:
            if(!pass_len) {
                fprintf(stderr, "wifi: no saved passphrase for this network; give one\n");
                return 1;
            }
            /* fall through */
        default:
            return report_status("start connection", st);
        }
    }

    printf("Connecting to ");
    print_ssid((const uint8_t *) ssid, (uint8_t) ssid_len);
    printf("...\n");
    mx_time_t deadline = mx_deadline_after(MX_SEC(45));
    while(mx_clock_get_monotonic() < deadline) {
        netd_wifi_state_t state;
        mx_status_t st = netd_client_wifi_state(client, NETD_WIFI_STATE_NO_LIST, &state);
        if(report_status("read connection status", st))
            return 1;
        const wifi_connect_status_t *status = &state.connect;
        if(status->state == WIFI_CONNECT_CONNECTED) {
            printf("Wi-Fi link established. BSSID: %02x:%02x:%02x:%02x:%02x:%02x\n",
                   status->bssid[0], status->bssid[1], status->bssid[2],
                   status->bssid[3], status->bssid[4], status->bssid[5]);
            printf("Waiting for DHCP");
            mx_time_t dhcp_deadline = mx_deadline_after(MX_SEC(30));
            while(mx_clock_get_monotonic() < dhcp_deadline) {
                uint32_t address = wireless_ipv4(client, state.ifindex, NULL);
                if(address) {
                    print_ipv4("\nIPv4 address: ", address);
                    putchar('\n');
                    return 0;
                }
                putchar('.');
                wait_change(client);
            }
            printf("\nWi-Fi is connected, but DHCP did not configure IPv4 within 30 seconds.\n");
            return 0;
        }
        if(status->state == WIFI_CONNECT_FAILED) {
            print_failure(stderr, status);
            return 1;
        }
        wait_change(client);
    }
    fprintf(stderr, "wifi: connection is still pending; use 'wifi status' to check it\n");
    return 1;
}

static int execute(netd_client_t *client, int argc, char **argv) {
    if(argc == 0 || strcmp(argv[0], "help") == 0) {
        usage();
        return 0;
    }
    if(strcmp(argv[0], "scan") == 0) {
        if(argc == 1)
            return scan_networks(client, 0);
        if(argc == 2 && strcmp(argv[1], "active") == 0)
            return scan_networks(client, 1);
    }
    if(strcmp(argv[0], "list") == 0 && argc == 1)
        return print_scan_results(client);
    if(strcmp(argv[0], "status") == 0 && argc == 1)
        return show_status(client);
    if(strcmp(argv[0], "saved") == 0 && argc == 1)
        return show_saved(client);
    if(strcmp(argv[0], "forget") == 0 && argc == 2) {
        mx_status_t st = netd_client_wifi_forget(client, (const uint8_t *) argv[1],
                                                 strlen(argv[1]));
        if(st == -ENOENT) {
            fprintf(stderr, "wifi: no saved network with that name\n");
            return 1;
        }
        if(report_status("forget", st))
            return 1;
        printf("Forgot the saved passphrase.\n");
        return 0;
    }
    if(strcmp(argv[0], "disconnect") == 0 && argc == 1) {
        mx_status_t st = netd_client_wifi_disconnect(client);
        if(report_status("disconnect", st))
            return 1;
        printf("Wi-Fi disconnected.\n");
        return 0;
    }
    if(strcmp(argv[0], "connect") == 0 && argc >= 2) {
        const char *password = NULL;
        int channel = 0;
        for(int i = 2; i < argc; i++) {
            if(strcmp(argv[i], "--password") == 0 && !password && i + 1 < argc) {
                password = argv[++i];
            } else if(strcmp(argv[i], "--channel") == 0 && !channel && i + 1 < argc) {
                char *end;
                long value = strtol(argv[++i], &end, 10);
                if(*end || value < 1 || value > 165) {
                    fprintf(stderr, "wifi: invalid channel: %s\n", argv[i]);
                    return 1;
                }
                channel = (int)value;
            } else if(argv[i][0] != '-' && !password) {
                password = argv[i];
            } else {
                fprintf(stderr, "wifi: invalid or incomplete option: %s\n", argv[i]);
                usage();
                return 1;
            }
        }
        return connect_network(client, argv[1], password, channel);
    }
    usage();
    return 1;
}

static int interactive(netd_client_t *client) {
    char line[256];
    printf("MyOS Wi-Fi manager. Type 'help' or 'quit'.\n");
    for(;;) {
        printf("wifi> ");
        if(fgets(line, sizeof(line), stdin) == NULL)
            return 0;
        char *newline = strchr(line, '\n');
        if(newline) *newline = 0;
        char *args[8];
        int argc = 0;
        char *p = line;
        int invalid = 0;
        while(*p) {
            while(*p == ' ' || *p == '\t')
                p++;
            if(!*p) break;
            if(argc == 8) { invalid = 1; break; }
            char *out = p;
            args[argc++] = out;
            char quote = 0;
            while(*p && (quote || (*p != ' ' && *p != '\t'))) {
                if(*p == '\'' || *p == '"') {
                    if(!quote) { quote = *p++; continue; }
                    if(*p == quote) { quote = 0; p++; continue; }
                }
                *out++ = *p++;
            }
            if(quote) { invalid = 1; break; }
            while(*p == ' ' || *p == '\t') p++;
            *out = 0;
        }
        if(invalid) {
            fprintf(stderr, "wifi: too many arguments or unterminated quote\n");
            continue;
        }
        if(argc == 0)
            continue;
        if(strcmp(args[0], "wifi") == 0) {
            for(int i = 1; i < argc; i++) args[i - 1] = args[i];
            if(--argc == 0) continue;
        }
        if(strcmp(args[0], "quit") == 0 || strcmp(args[0], "exit") == 0)
            return 0;
        if(strcmp(args[0], "help") == 0) {
            printf("Commands: scan [active], list, status, connect <SSID> [--password <passphrase>], saved, forget <SSID>, disconnect, quit\n");
            continue;
        }
        execute(client, argc, args);
    }
}

int main(int argc, char **argv) {
    mx_handle_t root;
    mx_status_t st = mx_svc_root(&root);
    if(st != MX_OK)
        return report_status("no service registry available to this process", st);

    netd_client_t client = NETD_CLIENT_INITIALIZER;
    st = netd_client_open(&client);
    if(st == MX_ERR_NOT_FOUND)
        return report_status("netd is not registered with init", st);
    if(st != MX_OK)
        return report_status("cannot connect to netd", st);

    int result;
    if(argc == 1)
        result = interactive(&client);
    else
        result = execute(&client, argc - 1, argv + 1);
    if(watch != MX_HANDLE_INVALID)
        mx_handle_close(watch);
    netd_client_close(&client);
    return result;
}
