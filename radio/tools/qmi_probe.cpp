/*
 * qmi-probe: lists the QMI services on QRTR, or sends one request.
 *   qmi-probe list
 *   qmi-probe [-w <seconds>] <service> <msg hex> [<tlv hex>:<value hex> ...] [+ <msg hex> ...]
 * Sends the requests in order from one client, since some settings (a bound
 * subscription, registered indications) hold for the client that made them.
 * Prints the response TLVs and the indications of the next 2 seconds, or of
 * the given time (to watch the indications that a request registers for).
 */
#include <linux/qrtr.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include "qmi_client.h"

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

static int list_services() {
    int fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (fd < 0) {
        perror("socket");
        return 1;
    }
    sockaddr_qrtr self = {};
    socklen_t sl = sizeof(self);
    getsockname(fd, reinterpret_cast<sockaddr*>(&self), &sl);
    qrtr_ctrl_pkt pkt = {};
    pkt.cmd = QRTR_TYPE_NEW_LOOKUP;
    sockaddr_qrtr ctrl = {};
    ctrl.sq_family = AF_QIPCRTR;
    ctrl.sq_node = self.sq_node;
    ctrl.sq_port = QRTR_PORT_CTRL;
    sendto(fd, &pkt, sizeof(pkt), 0, reinterpret_cast<sockaddr*>(&ctrl), sizeof(ctrl));
    for (;;) {
        pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, 2000) <= 0) break;
        qrtr_ctrl_pkt r;
        if (recv(fd, &r, sizeof(r), 0) < ssize_t(sizeof(r))) continue;
        if (r.cmd != QRTR_TYPE_NEW_SERVER) continue;
        if (!r.server.service && !r.server.node && !r.server.port) break;
        printf("service %4u version %u instance %u node %u port %u\n", r.server.service,
               r.server.instance & 0xff, r.server.instance >> 8, r.server.node, r.server.port);
    }
    close(fd);
    return 0;
}

static std::vector<uint8_t> unhex(const char* s) {
    std::vector<uint8_t> v;
    for (; s[0] && s[1]; s += 2) {
        char b[3] = {s[0], s[1], 0};
        v.push_back(uint8_t(strtoul(b, nullptr, 16)));
    }
    return v;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc > 1 && !strcmp(argv[1], "list")) return list_services();
    int wait = 2;
    if (argc > 2 && !strcmp(argv[1], "-w")) {
        wait = atoi(argv[2]);
        argc -= 2;
        argv += 2;
    }
    if (argc < 3) {
        fprintf(stderr,
                "usage: qmi-probe list | [-w <seconds>] <service> <msg hex> [tlv:hex ...] "
                "[+ <msg hex> ...]\n");
        return 2;
    }
    uint32_t service = strtoul(argv[1], nullptr, 0);
    qmi::Client c;
    if (!c.open(service, std::chrono::seconds(3))) {
        printf("service %u not found\n", service);
        return 1;
    }
    c.set_indication_handler([](uint16_t m, const qmi::Tlvs& t) {
        printf("IND 0x%04x [%s]\n", m, t.dump().c_str());
    });
    for (int i = 2; i < argc; i++) {
        uint16_t msg = uint16_t(strtoul(argv[i], nullptr, 16));
        qmi::Tlvs req;
        for (i++; i < argc && strcmp(argv[i], "+"); i++) {
            const char* colon = strchr(argv[i], ':');
            if (!colon) return 2;
            std::vector<uint8_t> v = unhex(colon + 1);
            req.put(uint8_t(strtoul(argv[i], nullptr, 16)), v.data(), v.size());
        }
        qmi::Tlvs r;
        int err = 0;
        bool ok = c.request(msg, req, &r, &err);
        printf("RESP 0x%04x %s err=%d [%s]\n", msg, ok ? "ok" : "timeout", err, r.dump().c_str());
    }
    std::this_thread::sleep_for(std::chrono::seconds(wait));
    return 0;
}
