#include "qmi_client.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/qrtr.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <log/log.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

namespace qmi {

namespace {

constexpr uint8_t kRequest = 0, kResponse = 2, kIndication = 4;

struct __attribute__((packed)) Header {
    uint8_t type;
    uint16_t txn;
    uint16_t msg_id;
    uint16_t len;
};

}  // namespace

Client::~Client() { close(); }

bool Client::open(uint32_t service, std::chrono::milliseconds timeout) {
    fd_ = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd_ < 0) {
        ALOGE("qrtr socket: %s", strerror(errno));
        return false;
    }
    sockaddr_qrtr self = {};
    socklen_t sl = sizeof(self);
    if (getsockname(fd_, reinterpret_cast<sockaddr*>(&self), &sl) < 0) {
        ALOGE("getsockname: %s", strerror(errno));
        close();
        return false;
    }

    /* Ask the name service: it answers with NEW_SERVER packets, then an empty one */
    qrtr_ctrl_pkt pkt = {};
    pkt.cmd = QRTR_TYPE_NEW_LOOKUP;
    pkt.server.service = service;
    sockaddr_qrtr ctrl = {};
    ctrl.sq_family = AF_QIPCRTR;
    ctrl.sq_node = self.sq_node;
    ctrl.sq_port = QRTR_PORT_CTRL;

    auto deadline = std::chrono::steady_clock::now() + timeout;
    bool found = false;
    while (!found) {
        if (sendto(fd_, &pkt, sizeof(pkt), 0, reinterpret_cast<sockaddr*>(&ctrl), sizeof(ctrl)) <
            0) {
            ALOGE("qrtr lookup: %s", strerror(errno));
            close();
            return false;
        }
        while (!found) {
            auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now());
            if (left.count() <= 0) break;
            pollfd pfd = {fd_, POLLIN, 0};
            if (poll(&pfd, 1, int(left.count())) <= 0) break;
            qrtr_ctrl_pkt r;
            sockaddr_qrtr from = {};
            socklen_t fl = sizeof(from);
            ssize_t n = recvfrom(fd_, &r, sizeof(r), 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if (n < ssize_t(sizeof(r)) || from.sq_port != QRTR_PORT_CTRL) continue;
            if (r.cmd != QRTR_TYPE_NEW_SERVER) continue;
            if (r.server.service == 0 && r.server.node == 0 && r.server.port == 0)
                break; /* end of the current list: not up yet */
            if (r.server.service == service) {
                node_ = r.server.node;
                port_ = r.server.port;
                found = true;
            }
        }
        if (!found) {
            if (std::chrono::steady_clock::now() >= deadline) break;
            usleep(500 * 1000);
        }
    }
    if (!found) {
        ALOGE("QMI service %u not found", service);
        close();
        return false;
    }
    service_ = service;
    ALOGI("QMI service %u at %u:%u", service, node_, port_);

    if (pipe2(wake_, O_CLOEXEC) < 0) {
        close();
        return false;
    }
    rx_ = std::thread(&Client::rx_loop, this);
    return true;
}

void Client::close() {
    if (rx_.joinable()) {
        char c = 0;
        (void)!write(wake_[1], &c, 1);
        rx_.join();
    }
    for (int* f : {&fd_, &wake_[0], &wake_[1]}) {
        if (*f >= 0) ::close(*f);
        *f = -1;
    }
}

void Client::set_indication_handler(IndicationHandler h) {
    std::lock_guard<std::mutex> l(mu_);
    indication_ = std::move(h);
}

void Client::set_lost_handler(std::function<void()> h) {
    std::lock_guard<std::mutex> l(mu_);
    lost_ = std::move(h);
}

bool Client::request(uint16_t msg_id, const Tlvs& req, Tlvs* resp, int* qmi_error,
                     std::chrono::milliseconds timeout) {
    if (fd_ < 0) return false;
    std::unique_lock<std::mutex> l(mu_);
    uint16_t txn = txn_++;
    if (txn_ == 0) txn_ = 1;
    l.unlock();

    const std::vector<uint8_t>& body = req.bytes();
    std::vector<uint8_t> buf(sizeof(Header));
    Header h = {kRequest, txn, msg_id, uint16_t(body.size())};
    memcpy(buf.data(), &h, sizeof(h));
    buf.insert(buf.end(), body.begin(), body.end());
    sockaddr_qrtr to = {};
    to.sq_family = AF_QIPCRTR;
    to.sq_node = node_;
    to.sq_port = port_;
    if (sendto(fd_, buf.data(), buf.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to)) < 0) {
        ALOGE("qmi send 0x%04x: %s", msg_id, strerror(errno));
        return false;
    }

    l.lock();
    if (!cv_.wait_for(l, timeout, [&] { return responses_.count(txn) != 0; })) {
        ALOGE("no response to QMI message 0x%04x", msg_id);
        return false;
    }
    Tlvs r = std::move(responses_[txn]);
    responses_.erase(txn);
    l.unlock();

    int err = -1;
    uint16_t res[2];
    if (r.get(0x02, res)) err = res[0] == 0 ? 0 : (res[1] ? res[1] : -1);
    if (qmi_error) *qmi_error = err;
    if (resp) *resp = std::move(r);
    return true;
}

void Client::rx_loop() {
    std::vector<uint8_t> buf(65536);
    for (;;) {
        pollfd pfd[2] = {{fd_, POLLIN, 0}, {wake_[0], POLLIN, 0}};
        if (poll(pfd, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pfd[1].revents) break;
        if (!(pfd[0].revents & POLLIN)) continue;
        sockaddr_qrtr from = {};
        socklen_t fl = sizeof(from);
        ssize_t n = recvfrom(fd_, buf.data(), buf.size(), 0, reinterpret_cast<sockaddr*>(&from),
                             &fl);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            ALOGE("qrtr recv: %s", strerror(errno));
            break;
        }
        if (from.sq_port == QRTR_PORT_CTRL) {
            if (n >= ssize_t(sizeof(qrtr_ctrl_pkt))) {
                auto* c = reinterpret_cast<const qrtr_ctrl_pkt*>(buf.data());
                if ((c->cmd == QRTR_TYPE_DEL_SERVER && c->server.node == node_ &&
                     c->server.port == port_) ||
                    (c->cmd == QRTR_TYPE_BYE && c->client.node == node_)) {
                    ALOGW("QMI service %u went away", service_);
                    std::function<void()> lost;
                    {
                        std::lock_guard<std::mutex> l(mu_);
                        lost = lost_;
                    }
                    if (lost) lost();
                }
            }
            continue;
        }
        if (from.sq_node != node_ || from.sq_port != port_) continue;
        if (n < ssize_t(sizeof(Header))) continue;
        Header h;
        memcpy(&h, buf.data(), sizeof(h));
        size_t len = std::min<size_t>(h.len, n - sizeof(h));
        Tlvs tlvs = Tlvs::parse(buf.data() + sizeof(h), len);
        if (h.type == kResponse) {
            std::lock_guard<std::mutex> l(mu_);
            responses_[h.txn] = std::move(tlvs);
            cv_.notify_all();
        } else if (h.type == kIndication) {
            IndicationHandler ind;
            {
                std::lock_guard<std::mutex> l(mu_);
                ind = indication_;
            }
            if (ind) ind(h.msg_id, tlvs);
        }
    }
}

}  // namespace qmi
