/*
 * DNS A resolver owned by netd.
 *
 * User programs submit a hostname over netd IPC; only this service reads the
 * resolver configuration and sends DNS packets.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/netd.h>

#define DNS_CONFIG_PATH "/config/net/dns.cfg"
#define DNS_PACKET_MAX 1500
#define DNS_DEFAULT_PORT 53

static int load_servers(uint32_t *servers, int capacity) {
    char buf[1024];
    int fd = open(DNS_CONFIG_PATH, O_RDONLY, 0);
    if(fd < 0)
        return -1;
    long n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if(n < 0)
        return -1;
    buf[n] = 0;
    int count = 0;
    char *line = buf;
    while(line && *line && count < capacity) {
        char *next = strchr(line, '\n');
        if(next)
            *next++ = 0;
        while(*line == ' ' || *line == '\t')
            line++;
        if(strncmp(line, "nameserver", 10) == 0 &&
           (line[10] == ' ' || line[10] == '\t')) {
            char *value = line + 10;
            while(*value == ' ' || *value == '\t')
                value++;
            char *end = value;
            while(*end && *end != ' ' && *end != '\t' &&
                  *end != '\r' && *end != '#')
                end++;
            *end = 0;
            struct in_addr address;
            if(inet_pton(AF_INET, value, &address) == 1)
                servers[count++] = address.s_addr;
        }
        line = next;
    }
    return count;
}

static int encode_name(uint8_t *packet, size_t capacity, const char *name,
                       size_t *offset) {
    const char *label = name;
    size_t p = 12;
    if(name[0] == 0)
        return -1;
    while(*label) {
        const char *dot = strchr(label, '.');
        size_t length = dot ? (size_t) (dot - label) : strlen(label);
        if(length == 0 || length > 63 || p + length + 6 > capacity)
            return -1;
        packet[p++] = (uint8_t) length;
        memcpy(packet + p, label, length);
        p += length;
        if(!dot)
            break;
        label = dot + 1;
        if(*label == 0)
            break;
    }
    packet[p++] = 0;
    packet[p++] = 0; packet[p++] = 1; /* A */
    packet[p++] = 0; packet[p++] = 1; /* IN */
    *offset = p;
    return 0;
}

static int skip_name(const uint8_t *packet, size_t length, size_t *offset) {
    size_t p = *offset;
    unsigned jumps = 0;
    while(p < length) {
        uint8_t size = packet[p];
        if(size == 0) {
            *offset = p + 1;
            return 0;
        }
        if((size & 0xc0) == 0xc0) {
            if(p + 1 >= length || ++jumps > 16)
                return -1;
            *offset = p + 2;
            return 0;
        }
        if(size & 0xc0 || p + 1U + size > length)
            return -1;
        p += 1U + size;
    }
    return -1;
}

static int parse_response(const uint8_t *packet, size_t length, uint16_t id,
                          netd_dns_result_t *result) {
    if(length < 12 || packet[0] != (uint8_t) (id >> 8) ||
       packet[1] != (uint8_t) id || !(packet[2] & 0x80) ||
       (packet[2] & 0x78) != 0 || (packet[3] & 0x0f) != 0)
        return -1;
    uint16_t questions = (uint16_t) ((packet[4] << 8) | packet[5]);
    uint16_t answers = (uint16_t) ((packet[6] << 8) | packet[7]);
    size_t offset = 12;
    for(uint16_t i = 0; i < questions; i++) {
        if(skip_name(packet, length, &offset) < 0 || offset + 4 > length)
            return -1;
        offset += 4;
    }
    memset(result, 0, sizeof(*result));
    for(uint16_t i = 0; i < answers; i++) {
        if(skip_name(packet, length, &offset) < 0 || offset + 10 > length)
            return -1;
        uint16_t type = (uint16_t) ((packet[offset] << 8) | packet[offset + 1]);
        uint16_t klass = (uint16_t) ((packet[offset + 2] << 8) | packet[offset + 3]);
        uint16_t rdlength = (uint16_t) ((packet[offset + 8] << 8) | packet[offset + 9]);
        offset += 10;
        if(offset + rdlength > length)
            return -1;
        if(type == 1 && klass == 1 && rdlength == 4 &&
           result->count < NETD_DNS_MAX_ADDRESSES) {
            memcpy(&result->addresses[result->count++], packet + offset, 4);
        }
        offset += rdlength;
    }
    return 0;
}

static int query_server(uint32_t server, const char *name,
                        netd_dns_result_t *result) {
    uint8_t query[512], response[DNS_PACKET_MAX];
    memset(query, 0, sizeof(query));
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint16_t id = (uint16_t) (ts.tv_nsec ^ (uint64_t) ts.tv_sec ^ (uint32_t) getpid());
    query[0] = (uint8_t) (id >> 8);
    query[1] = (uint8_t) id;
    query[2] = 0x01; /* recursion desired */
    query[5] = 1;    /* one question */
    size_t query_length;
    if(encode_name(query, sizeof(query), name, &query_length) < 0) {
        errno = EINVAL;
        return -1;
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if(fd < 0)
        return -1;
    struct sockaddr_in destination;
    memset(&destination, 0, sizeof(destination));
    destination.sin_family = AF_INET;
    destination.sin_port = htons(DNS_DEFAULT_PORT);
    destination.sin_addr.s_addr = server;
    if(connect(fd, (struct sockaddr *) &destination, sizeof(destination)) < 0) {
        close(fd);
        return -1;
    }

    int success = -1;
    for(int attempt = 0; attempt < 2 && success < 0; attempt++) {
        if(send(fd, query, query_length, 0) < 0)
            break;
        struct pollfd pfd = {fd, POLLIN, 0};
        int ready;
        do {
            ready = poll(&pfd, 1, 2000);
        } while(ready < 0 && errno == EINTR);
        if(ready <= 0)
            continue;
        long received = recv(fd, response, sizeof(response), 0);
        if(received < 0)
            continue;
        if(parse_response(response, (size_t) received, id, result) == 0)
            success = 0;
    }
    close(fd);
    if(success < 0 && errno == 0)
        errno = ETIMEDOUT;
    return success;
}

int netd_dns_resolve_a(const char *name, uint32_t server,
                       netd_dns_result_t *result) {
    if(name == NULL || result == NULL || name[0] == 0) {
        errno = EINVAL;
        return -1;
    }
    size_t length = strlen(name);
    if(length >= NETD_DNS_NAME_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }
    char normalized[NETD_DNS_NAME_MAX];
    memcpy(normalized, name, length + 1);
    if(normalized[length - 1] == '.')
        normalized[length - 1] = 0;
    if(normalized[0] == 0) {
        errno = EINVAL;
        return -1;
    }
    for(size_t i = 0; normalized[i]; i++) {
        unsigned char c = (unsigned char) normalized[i];
        if(c <= 0x20 || c >= 0x7f || c == '/' || c == '\\') {
            errno = EINVAL;
            return -1;
        }
    }

    uint32_t servers[NETD_MAX_DNS_SERVERS];
    int count;
    if(server) {
        servers[0] = server;
        count = 1;
    } else {
        count = load_servers(servers, NETD_MAX_DNS_SERVERS);
        if(count <= 0) {
            if(count == 0)
                errno = ENOENT;
            return -1;
        }
    }
    for(int i = 0; i < count; i++) {
        if(query_server(servers[i], normalized, result) == 0)
            return 0;
    }
    errno = ETIMEDOUT;
    return -1;
}
