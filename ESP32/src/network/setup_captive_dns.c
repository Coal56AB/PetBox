#include "setup_captive_dns.h"

#include <stddef.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "lwip/sockets.h"

enum {
    DNS_PORT = 53, DNS_PACKET_BYTES = 512, DNS_HEADER_BYTES = 12,
    DNS_ANSWER_BYTES = 16, DNS_OPTION_BYTES = 11, DNS_NAME_BYTES = 255,
    DNS_TYPE_A = 1, DNS_CLASS_IN = 1, DNS_TYPE_OPT = 41,
    DNS_RX_BATCH = 4 // Число пакетов за проход сетевой задачи
};

static const char *const probe_hosts[] = { // Точные имена HTTP-проверок по позиции
    "captive.apple.com", "connectivitycheck.gstatic.com",
    "connectivitycheck.android.com", "clients3.google.com"
};
static const char portal_host[] = "petbox.local"; // Локальное имя точки по позиции байта
static int listener = -1; // Сокет сетевой задачи либо -1
static uint32_t address_be; // IPv4 точки в сетевом порядке

bool SetupCaptiveDns_IsProbeHost(const char *host)
{
    if (!host)
        return false;
    for (size_t index = 0; index < sizeof(probe_hosts) / sizeof(*probe_hosts); ++index) {
        if (!strcasecmp(host, probe_hosts[index]))
            return true;
    }
    return false;
}

static uint16_t ReadU16(const uint8_t *bytes)
{
    return (uint16_t)((uint16_t)bytes[0] << 8) | bytes[1];
}

/* В вопросе одна цепочка меток. Ссылок на другие участки в ней нет. */
static size_t QuestionEnd(const uint8_t *packet, size_t size)
{
    size_t index = DNS_HEADER_BYTES;
    while (index < size && index - DNS_HEADER_BYTES < DNS_NAME_BYTES) {
        size_t length = packet[index++];
        if (!length)
            return size - index >= 4 ? index + 4 : 0;
        if (length > 63 || length > size - index)
            return 0;
        index += length;
    }
    return 0;
}

/* Границы меток тоже совпадают. Точка внутри метки не служит разделителем. */
static bool MatchesName(const uint8_t *label, const char *host)
{
    while (*label) {
        size_t length = strcspn(host, ".");
        if (*label++ != length || strncasecmp((const char *)label, host, length))
            return false;
        label += length;
        host += length;
        if (*host == '.') {
            ++host;
            if (!*label)
                return false;
        }
    }
    return !*host;
}

static bool PortalName(const uint8_t *label)
{
    if (MatchesName(label, portal_host))
        return true;
    for (size_t index = 0; index < sizeof(probe_hosts) / sizeof(*probe_hosts); ++index) {
        if (MatchesName(label, probe_hosts[index]))
            return true;
    }
    return false;
}

/* EDNS-запрос допускает один OPT. Ответ оставляет только обычный вопрос. */
static bool ValidAdditional(const uint8_t *packet, size_t size, size_t end)
{
    uint16_t extra = ReadU16(packet + 10);
    if (!extra)
        return size == end;
    if (extra != 1 || size - end < DNS_OPTION_BYTES)
        return false;
    const uint8_t *option = packet + end;
    return !option[0] && ReadU16(option + 1) == DNS_TYPE_OPT &&
        ReadU16(option + 9) == size - end - DNS_OPTION_BYTES;
}

/* Ответ занимает входной буфер, исходное имя остается в секции вопроса. */
static size_t MakeReply(uint8_t *packet, size_t size, size_t capacity, uint32_t ip_be)
{
    if (size < DNS_HEADER_BYTES || size > DNS_PACKET_BYTES || size > capacity ||
            (packet[2] & 0xfe) || ReadU16(packet + 4) != 1 ||
            ReadU16(packet + 6) || ReadU16(packet + 8))
        return 0;
    size_t end = QuestionEnd(packet, size);
    if (!end || !ValidAdditional(packet, size, end))
        return 0;
    bool known = PortalName(packet + DNS_HEADER_BYTES);
    bool answer = known && ReadU16(packet + end - 4) == DNS_TYPE_A &&
        ReadU16(packet + end - 2) == DNS_CLASS_IN;
    if (answer && DNS_ANSWER_BYTES > capacity - end)
        return 0;

    packet[2] = 0x84 | (packet[2] & 1); // QR, AA и исходный RD
    packet[3] = known ? 0 : 3; // NOERROR либо NXDOMAIN
    packet[7] = answer;
    packet[10] = packet[11] = 0;
    if (!answer)
        return end;
    static const uint8_t prefix[] = { // Ссылка на имя вопроса, A/IN, TTL 0, RDLENGTH 4
        0xc0, DNS_HEADER_BYTES, 0, DNS_TYPE_A, 0, DNS_CLASS_IN, 0, 0, 0, 0, 0, sizeof(ip_be)
    };
    memcpy(packet + end, prefix, sizeof(prefix));
    memcpy(packet + end + sizeof(prefix), &ip_be, sizeof(ip_be));
    return end + DNS_ANSWER_BYTES;
}

bool SetupCaptiveDns_Start(esp_netif_t *transport, uint32_t ip_be)
{
    if (!transport || !ip_be || listener >= 0)
        return false;
    struct ifreq iface = {0};
    if (esp_netif_get_netif_impl_name(transport, iface.ifr_name) != ESP_OK || !iface.ifr_name[0])
        return false;
    int socket_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_fd < 0)
        return false;
    struct sockaddr_in local = { .sin_family = AF_INET, .sin_port = htons(DNS_PORT), .sin_addr.s_addr = ip_be };
    if (setsockopt(socket_fd, SOL_SOCKET, SO_BINDTODEVICE, &iface, sizeof(iface)) ||
            bind(socket_fd, (const struct sockaddr *)&local, sizeof(local))) {
        close(socket_fd);
        return false;
    }
    address_be = ip_be;
    listener = socket_fd;
    return true;
}

void SetupCaptiveDns_Poll(void)
{
    if (listener < 0)
        return;
    /* Лишний байт выявляет запрос, который сокет обрезал до размера буфера. */
    uint8_t packet[DNS_PACKET_BYTES + 1]; // Запрос и ответ по позиции байта
    for (unsigned index = 0; index < DNS_RX_BATCH; ++index) {
        struct sockaddr_in peer;
        socklen_t address_bytes = sizeof(peer);
        ssize_t size = recvfrom(listener, packet, sizeof(packet), MSG_DONTWAIT,
            (struct sockaddr *)&peer, &address_bytes);
        if (size < 0)
            return;
        size_t reply = MakeReply(packet, size, sizeof(packet), address_be);
        if (reply)
            sendto(listener, packet, reply, MSG_DONTWAIT, (const struct sockaddr *)&peer, address_bytes);
    }
}

void SetupCaptiveDns_Stop(void)
{
    if (listener >= 0)
        close(listener);
    listener = -1;
    address_be = 0;
}
