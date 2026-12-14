#include "util.h"
#include <sys/socket.h>
#include <net/wireless.h>

static void usage(void) {
    fprintf(stderr, "usage: wifiscan [-p] [-s SSID]\n");
    exit(1);
}

static void print_ssid(const uint8_t *ssid, uint8_t length) {
    putchar('"');
    for(uint8_t i = 0; i < length; i++) {
        uint8_t c = ssid[i];
        if(c >= 32U && c < 127U && c != '"' && c != '\\\\')
            putchar(c);
        else
            printf("\\\\x%02x", c);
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

int main(int argc, char **argv) {
    wifi_scan_request_t request;
    memset(&request, 0, sizeof(request));
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-p") == 0) {
            request.passive = 1;
        } else if(strcmp(argv[i], "-s") == 0) {
            if(++i >= argc || request.ssid_count != 0)
                usage();
            size_t length = strlen(argv[i]);
            if(length == 0 || length > WIFI_SCAN_MAX_SSID_LEN)
                usage();
            request.ssid_count = 1;
            request.ssids[0].length = (uint8_t) length;
            memcpy(request.ssids[0].data, argv[i], length);
        } else {
            usage();
        }
    }
    if(request.passive && request.ssid_count)
        usage();

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if(fd < 0) {
        fail(argv[0], "socket");
        return 1;
    }
    if(ioctl(fd, SIOCWIFISCAN, &request) < 0) {
        fail(argv[0], "start scan");
        close(fd);
        return 1;
    }

    wifi_scan_status_t status;
    int finished = 0;
    for(unsigned elapsed = 0; elapsed < 60U; elapsed++) {
        if(ioctl(fd, SIOCGWIFISTATUS, &status) < 0) {
            fail(argv[0], "read scan status");
            close(fd);
            return 1;
        }
        if(status.state == WIFI_SCAN_COMPLETE) {
            finished = 1;
            break;
        }
        if(status.state == WIFI_SCAN_FAILED) {
            fprintf(stderr, "wifiscan: firmware reported scan failure\n");
            close(fd);
            return 1;
        }
        if(status.state != WIFI_SCAN_ACTIVE) {
            fprintf(stderr, "wifiscan: scan stopped unexpectedly (state %u)\n",
                    status.state);
            close(fd);
            return 1;
        }
        sleep(1);
    }
    if(!finished) {
        fprintf(stderr, "wifiscan: scan timed out waiting for completion\n");
        close(fd);
        return 1;
    }

    printf("Found %u network(s):\n", status.result_count);
    for(uint32_t i = 0; i < status.result_count; i++) {
        wifi_scan_result_t result;
        memset(&result, 0, sizeof(result));
        result.index = i;
        if(ioctl(fd, SIOCGWIFISCANRESULT, &result) < 0) {
            if(errno == ENOENT)
                continue;
            fail(argv[0], "read scan result");
            close(fd);
            return 1;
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
            printf("channel ?  ");
        printf("%s\n", security_name(result.security));
    }
    close(fd);
    return 0;
}
