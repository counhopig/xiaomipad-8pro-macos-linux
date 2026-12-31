// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef GH_NAT_H
#define GH_NAT_H

#include <stddef.h>
#include <stdint.h>

// gh-linux net.h carries Ethernet without FCS on the fixed 10.0.2.0/24 LAN.
enum { NAT_ETH = 14, NAT_MTU = 1500, NAT_MAX = NAT_ETH + NAT_MTU };
enum nat_result { NAT_DROP, NAT_REPLY };

// Only NAT_REPLY modifies the frame and its length, up to capacity bytes.
enum nat_result nat_frame(uint8_t *frame, size_t *len, size_t capacity);

extern const uint8_t guest_ip[4], router_ip[4], broadcast[6];
// BOOTP-compatible reply size. Caller validates the fixed header.
enum { DHCP_SIZE = 300 };
const uint8_t *nat_dhcp(uint8_t *boot, size_t n, size_t capacity);

// Stage 13c. One fixed guest, 64 connected UDP peers, 60 seconds idle.
enum { UDP_PEERS = 64, UDP_SLOTS = UDP_PEERS + 32, UDP_HEADER = NAT_ETH + 28 };
struct mapping {
    uint8_t query[12 + 255 + 4]; // Original header and uncompressed question
    uint16_t end, limit, id;
    int fd;
    uint64_t last;
    uint8_t tuple[8]; // remote address, guest port, remote port in wire order
};
void udp_out(struct mapping *map, uint8_t *frame, size_t len, uint64_t now, int guest);
void udp_in(struct mapping *m, int guest, uint64_t now);
struct sockaddr_in;
int udp_connect(struct sockaddr_in peer);
void udp_reply(struct mapping *m, int guest, const uint8_t *data, size_t size);
void dns_out(struct mapping *slots, int guest, uint8_t *key, size_t n, uint64_t now);
void dns_in(struct mapping *m, int guest, int failed);
int nat_allowed(const uint8_t *addr);
struct sockaddr_in nat_peer(const uint8_t *key);
uint16_t get16(const uint8_t *p);
void put16(uint8_t *p, uint16_t value);
uint16_t checksum(const uint8_t *p, size_t n, uint32_t sum);

enum { TCP_SLOTS = 64, TCP_QUEUE = 16384, TCP_MSS = NAT_MTU - 40 };
struct forward { int fd; uint16_t port; uint8_t generation; };
int nat_listen(struct forward *rule, uint16_t host, uint16_t port);
void nat_close(struct forward *rule);
struct sockaddr_in dns_resolver(void);
void dns_question(struct mapping *req, const uint8_t *q, size_t n);
struct dns_stream {
    struct mapping request;
    uint16_t used, offset, ready;
    uint8_t buf[TCP_QUEUE];
};
struct flow {
    struct dns_stream *dns;
    int fd;
    enum { CLOSED, CONNECTING, SYN_SENT, SYN_RCVD, ESTABLISHED, CLOSE_WAIT,
           FIN_WAIT_1, FIN_WAIT_2, CLOSING, LAST_ACK, TIME_WAIT } state;
    uint8_t tuple[8];
    uint64_t expires, retry; // CLOCK_MONOTONIC nanoseconds
    unsigned attempts, eof;
    uint32_t snd_una, snd_nxt, rcv_nxt;
    uint16_t mss, peer_win, queued;
    uint8_t tx[TCP_QUEUE]; // Guest bytes awaiting host send
    uint8_t flight[TCP_MSS]; // One outstanding segment, starting at snd_una
};
void tcp_accept(struct forward *rule, struct flow *flows, uint64_t now, int guest);
void tcp_out(struct flow *flows, const uint8_t *frame, size_t len, uint64_t now, int guest);
int tcp_timeout(const struct flow *f, uint64_t now, int limit);
int tcp_interest(const struct flow *f);
void tcp_event(struct flow *f, int events, uint64_t now, int guest);
// Caller owns the connected Unix datagram endpoint.
enum { NAT_FORWARDS = 16 };
extern uint32_t dns_server;
// The loop consumes all count listeners and borrows both other descriptors.
int nat_loop(int guest, int (*stop)(void), struct forward *rule, int count, int wake);

#endif
