#include "qmi_client.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/qrtr.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include <android-base/unique_fd.h>
#include <log/log.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

namespace qmi {

namespace {

constexpr uint8_t kRequest = 0, kResponse = 2, kIndication = 4;

struct __attribute__((packed)) Header {
    uint8_t type;
    uint16_t transaction;
    uint16_t message;
    uint16_t length;
};

}  // namespace

Client::~Client() {
    close();
}

bool Client::open(uint32_t service, std::chrono::milliseconds timeout) {
    socket_.reset(socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (socket_ < 0) {
        ALOGE("qrtr socket: %s", strerror(errno));
        return false;
    }
    sockaddr_qrtr self = {};
    socklen_t length = sizeof(self);
    if (getsockname(socket_, reinterpret_cast<sockaddr*>(&self), &length) < 0) {
        ALOGE("getsockname: %s", strerror(errno));
        close();
        return false;
    }

    /* Ask the name service: it answers with NEW_SERVER packets, then an empty one */
    qrtr_ctrl_pkt lookup = {};
    lookup.cmd = QRTR_TYPE_NEW_LOOKUP;
    lookup.server.service = service;
    sockaddr_qrtr control = {};
    control.sq_family = AF_QIPCRTR;
    control.sq_node = self.sq_node;
    control.sq_port = QRTR_PORT_CTRL;

    auto deadline = std::chrono::steady_clock::now() + timeout;
    bool found = false;
    while (!found) {
        if (sendto(socket_, &lookup, sizeof(lookup), 0, reinterpret_cast<sockaddr*>(&control),
                   sizeof(control)) < 0) {
            ALOGE("qrtr lookup: %s", strerror(errno));
            close();
            return false;
        }
        while (!found) {
            auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now());
            if (left.count() <= 0) break;
            pollfd readable = {socket_, POLLIN, 0};
            if (poll(&readable, 1, int(left.count())) <= 0) break;
            qrtr_ctrl_pkt answer;
            sockaddr_qrtr from = {};
            socklen_t fromLength = sizeof(from);
            ssize_t size = recvfrom(socket_, &answer, sizeof(answer), 0,
                                    reinterpret_cast<sockaddr*>(&from), &fromLength);
            if (size < ssize_t(sizeof(answer)) || from.sq_port != QRTR_PORT_CTRL) continue;
            if (answer.cmd != QRTR_TYPE_NEW_SERVER) continue;
            if (answer.server.service == 0 && answer.server.node == 0 && answer.server.port == 0)
                break; /* end of the current list: not up yet */
            if (answer.server.service == service) {
                node_ = answer.server.node;
                port_ = answer.server.port;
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

    if (!android::base::Pipe(&wake_read_, &wake_write_)) {
        close();
        return false;
    }
    receiver_ = std::thread(&Client::receive, this);
    return true;
}

void Client::close() {
    if (receiver_.joinable()) {
        char wake = 0;
        (void)!write(wake_write_, &wake, 1);
        receiver_.join();
    }
    socket_.reset();
    wake_read_.reset();
    wake_write_.reset();
}

void Client::set_indication_handler(IndicationHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    indication_ = std::move(handler);
}

void Client::set_lost_handler(std::function<void()> handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    lost_ = std::move(handler);
}

bool Client::request(uint16_t message, const Tlvs& request, Tlvs* response, int* qmi_error,
                     std::chrono::milliseconds timeout) {
    if (socket_ < 0) return false;
    std::unique_lock<std::mutex> lock(mutex_);
    uint16_t transaction = transaction_++;
    if (transaction_ == 0) transaction_ = 1;
    lock.unlock();

    std::vector<uint8_t> body = request.bytes();
    Header header = {kRequest, transaction, message, uint16_t(body.size())};
    std::vector<uint8_t> packet(sizeof(header));
    memcpy(packet.data(), &header, sizeof(header));
    packet.insert(packet.end(), body.begin(), body.end());
    sockaddr_qrtr to = {};
    to.sq_family = AF_QIPCRTR;
    to.sq_node = node_;
    to.sq_port = port_;
    if (sendto(socket_, packet.data(), packet.size(), 0, reinterpret_cast<sockaddr*>(&to),
               sizeof(to)) < 0) {
        ALOGE("qmi send 0x%04x: %s", message, strerror(errno));
        return false;
    }

    lock.lock();
    if (!response_arrived_.wait_for(lock, timeout,
                                    [&] { return responses_.count(transaction) != 0; })) {
        ALOGE("no response to QMI message 0x%04x", message);
        return false;
    }
    Tlvs answer = std::move(responses_[transaction]);
    responses_.erase(transaction);
    lock.unlock();

    int error = -1;
    uint16_t result[2];  // result, error
    if (answer.get(0x02, result)) error = result[0] == 0 ? 0 : (result[1] ? result[1] : -1);
    if (qmi_error) *qmi_error = error;
    if (response) *response = std::move(answer);
    return true;
}

void Client::receive() {
    std::vector<uint8_t> buffer(65536);
    for (;;) {
        pollfd readable[2] = {{socket_, POLLIN, 0}, {wake_read_, POLLIN, 0}};
        if (poll(readable, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (readable[1].revents) break;
        if (!(readable[0].revents & POLLIN)) continue;
        sockaddr_qrtr from = {};
        socklen_t fromLength = sizeof(from);
        ssize_t size = recvfrom(socket_, buffer.data(), buffer.size(), 0,
                                reinterpret_cast<sockaddr*>(&from), &fromLength);
        if (size < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            ALOGE("qrtr recv: %s", strerror(errno));
            break;
        }
        if (from.sq_port == QRTR_PORT_CTRL) {
            if (size >= ssize_t(sizeof(qrtr_ctrl_pkt))) {
                auto* control = reinterpret_cast<const qrtr_ctrl_pkt*>(buffer.data());
                if ((control->cmd == QRTR_TYPE_DEL_SERVER && control->server.node == node_ &&
                     control->server.port == port_) ||
                    (control->cmd == QRTR_TYPE_BYE && control->client.node == node_)) {
                    ALOGW("QMI service %u went away", service_);
                    std::function<void()> lost;
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        lost = lost_;
                    }
                    if (lost) lost();
                }
            }
            continue;
        }
        if (from.sq_node != node_ || from.sq_port != port_) continue;
        if (size < ssize_t(sizeof(Header))) continue;
        Header header;
        memcpy(&header, buffer.data(), sizeof(header));
        size_t length = std::min<size_t>(header.length, size - sizeof(header));
        Tlvs tlvs = Tlvs::parse(buffer.data() + sizeof(header), length);
        if (header.type == kResponse) {
            std::lock_guard<std::mutex> lock(mutex_);
            responses_[header.transaction] = std::move(tlvs);
            response_arrived_.notify_all();
        } else if (header.type == kIndication) {
            IndicationHandler indication;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                indication = indication_;
            }
            if (indication) indication(header.message, tlvs);
        }
    }
}

}  // namespace qmi
