// SPDX-License-Identifier: GPL-3.0-or-later
//
// The real pn_lan.c, with the calls that reach the network answered here: a
// connection is a socket pair whose other end this file holds, and what
// waits moves the tests' clock instead.

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "esp_timer.h"
#include "panasonic_modules.h"

module_t modules[2];
int ssdp_searches;
static module_t *s_at;  // whose connection is open
static int s_peer = -1; // and its end of it
static int s_ssdp_next = 2;

// Whether the module takes another connection now.
static bool takes(module_t *m)
{
    if (!m->copes) {
        return true;
    }
    if (stub_now_us < m->silent_until_us) {
        return false;
    }
    m->load -= (double)(stub_now_us - m->load_us) / RECOVER_US;
    m->load = (m->load < 0 ? 0 : m->load) + 1;
    m->load_us = stub_now_us;
    if (m->load <= m->copes) {
        return true;
    }
    m->silences++;
    m->load = 0;
    m->silent_until_us = stub_now_us + QUIET_US;
    return false;
}

static int net_connect(int s, const struct sockaddr *to, socklen_t len)
{
    (void)len;
    char ip[16];
    inet_ntop(AF_INET, &((const struct sockaddr_in *)to)->sin_addr, ip, sizeof(ip));
    for (int i = 0; i < 2; i++) {
        int pair[2];
        if (modules[i].ip && strcmp(modules[i].ip, ip) == 0 && takes(&modules[i]) &&
            socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0) {
            dup2(pair[0], s);
            close(pair[0]);
            s_at = &modules[i];
            s_peer = pair[1];
            return 0;
        }
    }
    stub_now_us += 2000000; // nobody there
    errno = EHOSTUNREACH;
    return -1;
}

static void answer(const char *status, const char *body)
{
    char out[1600];
    int n = snprintf(out, sizeof(out), "HTTP/1.1 %s\r\nContent-Length: %d\r\n\r\n%s", status, (int)strlen(body), body);
    if (write(s_peer, out, (size_t)n) != n) {
        abort();
    }
}

static ssize_t net_send(int s, const void *buf, size_t len, int flags)
{
    (void)flags;
    const char *req = buf;
    module_t *m = s_at;
    stub_now_us += 50000;
    if (strncmp(req, "GET /device.xml", 15) == 0) {
        m->xmls++;
        char xml[256];
        snprintf(xml, sizeof(xml), "<root><modelName>CZ-T006</modelName><UDN>uuid:0F422ECF-0000-1000-8000-%s</UDN></root>",
                 m->mac ? m->mac : "");
        answer(m->mac ? "200 OK" : "404 Not Found", m->mac ? xml : "<html></html>");
    } else {
        bool read = strstr(req, "060008FFFF0E") || strstr(req, "060008ffff0e");
        *(read ? &m->reads : &m->writes) += 1;
        struct timeval tv = {0};
        socklen_t tl = sizeof(tv);
        getsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, &tl);
        int64_t patience_us = (int64_t)tv.tv_sec * 1000000 + tv.tv_usec;
        int64_t delay_us = m->delay_ms * 1000LL;
        stub_now_us += delay_us < patience_us ? delay_us : patience_us;
        if (delay_us >= patience_us) {
            // given up on before it answers
        } else if (m->way == MOD_MUTE || (read && m->lose > 0 && m->lose--)) {
            stub_now_us += patience_us - delay_us;
        } else if (m->way == MOD_WEB_PAGE) {
            answer("404 Not Found", "<html>Not here</html>");
        } else if (m->way == MOD_REFUSING) {
            answer("200 OK", "<RetSaanetValue>FFFFFFFFFFFF</RetSaanetValue>");
        } else {
            // One register, 0x00 (power), in the frame of a read of them all.
            uint8_t f[7] = {7, 0, 8, 0, 0, m->power, 0};
            for (int i = 0; i < 6; i++) {
                f[6] ^= f[i];
            }
            char xml[80], hex[15];
            for (int i = 0; i < 7; i++) {
                snprintf(hex + 2 * i, 3, "%02X", f[i]);
            }
            snprintf(xml, sizeof(xml), "<RetSaanetValue>%s</RetSaanetValue>", hex);
            answer("200 OK", xml);
        }
    }
    close(s_peer);
    return (ssize_t)len;
}

static ssize_t net_sendto(int s, const void *buf, size_t len, int flags, const struct sockaddr *to, socklen_t tl)
{
    (void)s, (void)buf, (void)flags, (void)to, (void)tl;
    ssdp_searches += s_ssdp_next == 2; // a search asks several times
    s_ssdp_next = 0;
    return (ssize_t)len;
}

static int net_select(int n, fd_set *r, fd_set *w, fd_set *e, struct timeval *tv)
{
    (void)n, (void)r, (void)w, (void)e;
    while (s_ssdp_next < 2 && !(modules[s_ssdp_next].ip && modules[s_ssdp_next].mac)) {
        s_ssdp_next++;
    }
    if (s_ssdp_next < 2) {
        return 1;
    }
    stub_now_us += (int64_t)tv->tv_sec * 1000000 + tv->tv_usec;
    return 0;
}

static ssize_t net_recvfrom(int s, void *buf, size_t cap, int flags, struct sockaddr *from, socklen_t *fl)
{
    (void)s, (void)flags, (void)fl;
    inet_pton(AF_INET, modules[s_ssdp_next++].ip, &((struct sockaddr_in *)from)->sin_addr);
    return snprintf(buf, cap, "HTTP/1.1 200 OK\r\nST: urn:schemas-upnp-org:service:SwitchPower:1\r\n\r\n");
}

#define connect net_connect
#define send net_send
#define sendto net_sendto
#define select net_select
#define recvfrom net_recvfrom
#include "../../components/kb_int_panasonic/src/pn_lan.c"
