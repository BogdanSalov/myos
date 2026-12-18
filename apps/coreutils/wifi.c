#include "util.h"
#include <vtscreen.h>
#include <errno.h>
#include <net/netd_client.h>
#include <arpa/inet.h>

static void usage(void) {
    fprintf(stderr,
        "usage:\n"
        "  wifi                         interactive command prompt\n"
        "  wifi scan                    scan all available channels passively\n"
        "  wifi scan active             send probes on 2.4 GHz channels 1-11\n"
        "  wifi list                    list the latest scan results\n"
        "  wifi status                  show connection status\n"
        "  wifi connect <SSID> [--password] <passphrase> [--channel N]\n"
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

static const char *security_name(uint8_t security) {
    if(security == 0)
        return "open";
    if(security & WIFI_SECURITY_UNKNOWN)
        return "protected/unknown";
    if((security & (WIFI_SECURITY_WPA2 | WIFI_SECURITY_WPA3)) ==
       (WIFI_SECURITY_WPA2 | WIFI_SECURITY_WPA3))
        return "WPA2/WPA3";
    if(security & WIFI_SECURITY_WPA3)
        return "WPA3";
    if(security & WIFI_SECURITY_WPA2)
        return "WPA2";
    if(security & WIFI_SECURITY_WPA)
        return "WPA";
    if(security & WIFI_SECURITY_WEP)
        return "WEP";
    return "protected";
}

static int report_status(const char *what, mx_status_t status) {
    if(status == MX_OK)
        return 0;
    fprintf(stderr, "wifi: %s: %s (status %d)\n",
            what, strerror(status < 0 ? -status : status), status);
    return 1;
}

static int print_scan_results(netd_client_t *client) {
    wifi_scan_status_t status;
    mx_status_t st = netd_client_wifi_scan_status(client, &status);
    if(report_status("read scan status", st))
        return 1;
    if(status.state != WIFI_SCAN_COMPLETE) {
        fprintf(stderr, "wifi: no completed scan is available; run 'wifi scan' first\n");
        return 1;
    }

    printf("Found %u network(s):\n", status.result_count);
    for(uint32_t i = 0; i < status.result_count; i++) {
        wifi_scan_result_t result;
        memset(&result, 0, sizeof(result));
        result.index = i;
        st = netd_client_wifi_scan_result(client, &result);
        if(st != MX_OK) {
            if(st == -ENOENT)
                continue;
            return report_status("read scan result", st);
        }
        if(!result.valid)
            continue;
        print_ssid(result.ssid, result.ssid_length);
        printf("  %02x:%02x:%02x:%02x:%02x:%02x  ",
               result.bssid[0], result.bssid[1], result.bssid[2],
               result.bssid[3], result.bssid[4], result.bssid[5]);
        printf("%3d dBm  ", result.rssi_dbm);
        if(result.band == 1)
            printf("2.4 GHz ch %u  ", result.channel);
        else if(result.band == 2)
            printf("5 GHz ch %u  ", result.channel);
        else if(result.band == 3)
            printf("6 GHz ch %u  ", result.channel);
        else
            printf("band/channel ?  ");
        printf("%s\n", security_name(result.security));
    }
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
    for(unsigned elapsed = 0; elapsed < 60U; elapsed++) {
        wifi_scan_status_t status;
        st = netd_client_wifi_scan_status(client, &status);
        if(report_status("read scan status", st))
            return 1;
        if(status.state == WIFI_SCAN_COMPLETE) {
            printf("\n");
            return print_scan_results(client);
        }
        if(status.state == WIFI_SCAN_FAILED) {
            fprintf(stderr, "\nwifi: scan failed or firmware did not finish\n");
            return 1;
        }
        if(status.state != WIFI_SCAN_ACTIVE) {
            fprintf(stderr, "\nwifi: scan stopped unexpectedly (state %u)\n",
                    status.state);
            return 1;
        }
        putchar('.');
            sleep(1);
    }
    fprintf(stderr, "\nwifi: scan timed out after 60 seconds\n");
    return 1;
}

static const char *connection_stage(uint32_t state) {
    switch(state) {
    case WIFI_CONNECT_AUTHENTICATING: return "authentication";
    case WIFI_CONNECT_ASSOCIATING: return "association";
    case WIFI_CONNECT_WPA2: return "WPA2 handshake";
    default: return "unknown stage";
    }
}

static void print_failure(FILE *out, const wifi_connect_status_t *status) {
    if(status->failed_stage == WIFI_CONNECT_AUTHENTICATING &&
       status->error == -ETIMEDOUT) {
        fprintf(out, "wifi: timed out waiting for an authentication response "
                     "from the access point (error %d). WPA2 handshake has not started.\n",
                status->error);
        return;
    }
    if(status->failed_stage == WIFI_CONNECT_ASSOCIATING && status->error == -EINVAL) {
        fprintf(out, "wifi: invalid association response (error %d). "
                     "Check the mt7921e kernel log for details.\n", status->error);
        return;
    }
    if(status->failed_stage == WIFI_CONNECT_WPA2 &&
       (status->error == -ETIMEDOUT || status->error == -ECONNRESET)) {
        fprintf(out, "wifi: WPA2 handshake %s (error %d). Check the password; "
                     "the mt7921e kernel log has the details.\n",
                status->error == -ETIMEDOUT ? "timed out" :
                "was ended by the access point", status->error);
        return;
    }
    fprintf(out, "wifi: connection failed during %s (error %d)\n",
            connection_stage(status->failed_stage), status->error);
}

static int show_status(netd_client_t *client) {
    wifi_connect_status_t status;
    mx_status_t st = netd_client_wifi_connect_status(client, &status);
    if(report_status("read connection status", st))
        return 1;
    switch(status.state) {
    case WIFI_CONNECT_IDLE:           printf("Wi-Fi: disconnected\n"); break;
    case WIFI_CONNECT_AUTHENTICATING: printf("Wi-Fi: authenticating\n"); break;
    case WIFI_CONNECT_ASSOCIATING:    printf("Wi-Fi: associating\n"); break;
    case WIFI_CONNECT_WPA2:           printf("Wi-Fi: negotiating WPA2\n"); break;
    case WIFI_CONNECT_CONNECTED:      printf("Wi-Fi: connected\n"); break;
    case WIFI_CONNECT_FAILED:          print_failure(stdout, &status); break;
    default:                           printf("Wi-Fi: unknown state %u\n", status.state); break;
    }
    if(status.state == WIFI_CONNECT_CONNECTED ||
       status.state == WIFI_CONNECT_FAILED) {
        printf("BSSID: %02x:%02x:%02x:%02x:%02x:%02x\n",
               status.bssid[0], status.bssid[1], status.bssid[2],
               status.bssid[3], status.bssid[4], status.bssid[5]);
    }
    if(status.state == WIFI_CONNECT_CONNECTED) {
        netd_interface_t interface;
        mx_status_t net_status = netd_client_get_interface(client, "wlan0", 0,
                                                            &interface);
        if(net_status == MX_OK && interface.ipv4_address != 0) {
            struct in_addr address = {interface.ipv4_address};
            struct in_addr mask = {interface.ipv4_netmask};
            char address_text[INET_ADDRSTRLEN], mask_text[INET_ADDRSTRLEN];
            if(inet_ntop(AF_INET, &address, address_text, sizeof(address_text)))
                printf("IPv4: %s", address_text);
            if(inet_ntop(AF_INET, &mask, mask_text, sizeof(mask_text)))
                printf("  netmask: %s", mask_text);
            putchar('\n');
        } else {
            printf("IPv4: not configured (DHCP may still be pending)\n");
        }
    }
    return status.state == WIFI_CONNECT_FAILED ? 1 : 0;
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

    wifi_scan_status_t scan;
    mx_status_t st = netd_client_wifi_scan_status(client, &scan);
    if(report_status("read scan status", st))
        return 1;
    if(scan.state != WIFI_SCAN_COMPLETE) {
        fprintf(stderr, "wifi: run 'wifi scan' before connecting\n");
        return 1;
    }

    int selected = -1;
    wifi_scan_result_t chosen;
    for(uint32_t i = 0; i < scan.result_count; i++) {
        wifi_scan_result_t result;
        memset(&result, 0, sizeof(result));
        result.index = i;
        st = netd_client_wifi_scan_result(client, &result);
        if(st != MX_OK)
            return report_status("read scan result", st);
        if(result.valid && (!channel || result.channel == channel) &&
           result.ssid_length == ssid_len &&
           memcmp(result.ssid, ssid, ssid_len) == 0) {
            if(selected < 0 || result.rssi_dbm > chosen.rssi_dbm) {
                selected = (int) i;
                chosen = result;
            }
        }
    }
    if(selected < 0) {
        fprintf(stderr, "wifi: network not found in the latest scan; run 'wifi scan'\n");
        return 1;
    }
    if(!(chosen.security & WIFI_SECURITY_WPA2)) {
        fprintf(stderr, "wifi: connecting currently requires WPA2-PSK\n");
        return 1;
    }
    if(pass_len < 8) {
        fprintf(stderr, "wifi: WPA2 passphrase must contain at least 8 bytes\n");
        return 1;
    }

    wifi_connect_request_t request;
    memset(&request, 0, sizeof(request));
    request.index = (uint32_t) selected;
    request.passphrase_length = (uint8_t) pass_len;
    if(pass_len)
        memcpy(request.passphrase, password, pass_len);
    st = netd_client_wifi_connect(client, &request);
    if(st == -EACCES) {
        fprintf(stderr, "wifi: channel %u does not allow joining in the current regulatory profile\n",
                chosen.channel);
        return 1;
    }
    if(report_status("start connection", st))
        return 1;

    printf("Connecting to ");
    print_ssid(chosen.ssid, chosen.ssid_length);
    printf("...\n");
    for(unsigned elapsed = 0; elapsed < 45U; elapsed++) {
        wifi_connect_status_t status;
        st = netd_client_wifi_connect_status(client, &status);
        if(report_status("read connection status", st))
            return 1;
        if(status.state == WIFI_CONNECT_CONNECTED) {
            printf("Wi-Fi link established. BSSID: %02x:%02x:%02x:%02x:%02x:%02x\n",
                   status.bssid[0], status.bssid[1], status.bssid[2],
                   status.bssid[3], status.bssid[4], status.bssid[5]);
            printf("Waiting for DHCP");
                    for(unsigned dhcp_wait = 0; dhcp_wait < 30U; dhcp_wait++) {
                netd_interface_t interface;
                st = netd_client_get_interface(client, "wlan0", 0, &interface);
                if(st == MX_OK && interface.ipv4_address != 0) {
                    struct in_addr address = {interface.ipv4_address};
                    char address_text[INET_ADDRSTRLEN];
                    printf("\nIPv4 address: %s\n",
                           inet_ntop(AF_INET, &address, address_text,
                                     sizeof(address_text)) ?
                           address_text : "assigned");
                    return 0;
                }
                putchar('.');
                            sleep(1);
            }
            printf("\nWi-Fi is connected, but DHCP did not configure IPv4 within 30 seconds.\n");
            return 0;
        }
        if(status.state == WIFI_CONNECT_FAILED) {
            print_failure(stderr, &status);
            return 1;
        }
        sleep(1);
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
    if(strcmp(argv[0], "disconnect") == 0 && argc == 1) {
        mx_status_t st = netd_client_wifi_disconnect(client);
        if(report_status("disconnect", st))
            return 1;
        printf("Wi-Fi disconnected.\\n");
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
            printf("Commands: scan [active], list, status, connect <SSID> --password <passphrase>, disconnect, quit\n");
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
    netd_client_close(&client);
    return result;
}
