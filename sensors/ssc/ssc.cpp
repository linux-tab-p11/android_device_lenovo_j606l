/*
 * Client of the Qualcomm Sensor Core (SSC): QMI over QRTR, protobuf payloads.
 *
 * QMI framing over QRTR (no QMUX header): type (0 request, 2 response,
 * 4 indication), transaction, message id, length, then TLVs (type, le16
 * length, value). SSC service 400:
 *   0x20 Control: TLV 0x01 protobuf request (le16 length first), TLV 0x10
 *        report type (1 = large)
 *        response: TLV 0x02 result, TLV 0x10 client id
 *   0x21 / 0x22 Report small / large: TLV 0x01 client id, TLV 0x02 protobuf
 *        (le16 length first)
 */
#include "ssc.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/qrtr.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cinttypes>
#include <cstdio>

#include <log/log.h>

#include "pb.h"

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

namespace ssc {

namespace {

constexpr uint32_t kSscService = 400;
constexpr uint16_t kMsgControl = 0x20;
constexpr uint16_t kMsgReportSmall = 0x21;
constexpr uint16_t kMsgReportLarge = 0x22;
constexpr uint8_t kQmiRequest = 0, kQmiResponse = 2, kQmiIndication = 4;

struct __attribute__((packed)) QmiHeader {
    uint8_t type;
    uint16_t txn;
    uint16_t msg_id;
    uint16_t len;
};

void put_tlv(std::vector<uint8_t>& out, uint8_t type, const void* data, size_t n) {
    out.push_back(type);
    out.push_back(uint8_t(n));
    out.push_back(uint8_t(n >> 8));
    auto p = static_cast<const uint8_t*>(data);
    out.insert(out.end(), p, p + n);
}

/* Calls f(type, value, length) for each TLV */
template <typename F>
void for_each_tlv(const uint8_t* p, size_t n, F f) {
    while (n >= 3) {
        uint8_t t = p[0];
        size_t l = p[1] | (p[2] << 8);
        if (l > n - 3) return;
        f(t, p + 3, l);
        p += 3 + l;
        n -= 3 + l;
    }
}

pb::Writer suid_msg(const Suid& s) {
    pb::Writer w;
    w.fixed64(1, s.low);
    w.fixed64(2, s.high);
    return w;
}

Suid parse_suid(std::string_view b) {
    Suid s;
    pb::Reader r(b);
    pb::Field f;
    while (r.next(f)) {
        if (f.number == 1) s.low = f.u;
        if (f.number == 2) s.high = f.u;
    }
    return s;
}

AttrValue parse_value(std::string_view b);

std::vector<AttrValue> parse_array(std::string_view b) {
    std::vector<AttrValue> out;
    pb::Reader r(b);
    pb::Field f;
    while (r.next(f))
        if (f.number == 1 && f.type == pb::LEN) out.push_back(parse_value(f.bytes));
    return out;
}

AttrValue parse_value(std::string_view b) {
    AttrValue v;
    pb::Reader r(b);
    pb::Field f;
    while (r.next(f)) {
        switch (f.number) {
            case 1:
                v.kind = AttrValue::ARRAY;
                v.array = parse_array(f.bytes);
                break;
            case 2:
                v.kind = AttrValue::STR;
                v.s = std::string(f.bytes);
                /* strings come NUL-terminated */
                while (!v.s.empty() && v.s.back() == '\0') v.s.pop_back();
                break;
            case 3:
                v.kind = AttrValue::FLT;
                v.f = f.as_float();
                break;
            case 4:
                v.kind = AttrValue::INT;
                v.i = f.as_int();
                break;
            case 5:
                v.kind = AttrValue::BOOL;
                v.b = f.u != 0;
                break;
        }
    }
    return v;
}

}  // namespace

std::string Suid::str() const {
    char b[40];
    snprintf(b, sizeof(b), "%016" PRIx64 "%016" PRIx64, high, low);
    return b;
}

std::string AttrValue::str() const {
    switch (kind) {
        case STR:
            return "\"" + s + "\"";
        case FLT:
            return std::to_string(f);
        case INT:
            return std::to_string(i);
        case BOOL:
            return b ? "true" : "false";
        case ARRAY: {
            std::string r = "[";
            for (size_t k = 0; k < array.size(); k++) r += (k ? ", " : "") + array[k].str();
            return r + "]";
        }
        default:
            return "?";
    }
}

Client::~Client() { close(); }

bool Client::open(std::chrono::milliseconds timeout) {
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

    /* Ask the name service for the SSC: it answers with NEW_SERVER packets */
    qrtr_ctrl_pkt pkt = {};
    pkt.cmd = QRTR_TYPE_NEW_LOOKUP;
    pkt.server.service = kSscService;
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
                break; /* end of the current list: the SSC is not up yet */
            if (r.server.service == kSscService) {
                node_ = r.server.node;
                port_ = r.server.port;
                found = true;
            }
        }
        if (!found) {
            if (std::chrono::steady_clock::now() >= deadline) break;
            usleep(200 * 1000);
        }
    }
    if (!found) {
        ALOGE("SSC service not found");
        close();
        return false;
    }
    ALOGI("SSC service at %u:%u", node_, port_);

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

void Client::set_lost_handler(std::function<void()> h) {
    std::lock_guard<std::mutex> l(mu_);
    lost_ = std::move(h);
}

void Client::set_handler(Handler h) {
    std::lock_guard<std::mutex> l(mu_);
    handler_ = std::move(h);
}

bool Client::send_qmi(uint16_t txn, uint16_t msg_id, const std::vector<uint8_t>& tlvs) {
    std::vector<uint8_t> buf(sizeof(QmiHeader));
    QmiHeader h = {kQmiRequest, txn, msg_id, uint16_t(tlvs.size())};
    memcpy(buf.data(), &h, sizeof(h));
    buf.insert(buf.end(), tlvs.begin(), tlvs.end());
    sockaddr_qrtr to = {};
    to.sq_family = AF_QIPCRTR;
    to.sq_node = node_;
    to.sq_port = port_;
    if (sendto(fd_, buf.data(), buf.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to)) < 0) {
        ALOGE("qmi send: %s", strerror(errno));
        return false;
    }
    return true;
}

bool Client::request(const Suid& suid, uint32_t msg_id, std::string_view body, bool wakeup,
                     std::chrono::milliseconds timeout) {
    pb::Writer config;
    config.varint(1, 1);              /* processor: APSS */
    config.varint(2, wakeup ? 0 : 1); /* suspend mode: wake up the AP, or not */
    pb::Writer req_body;
    req_body.bytes(2, body);
    pb::Writer req;
    req.message(1, suid_msg(suid));
    req.fixed32(2, msg_id);
    req.message(3, config);
    req.message(4, req_body);

    /* The protobuf TLV is an array with a le16 element count in front */
    std::vector<uint8_t> data = {uint8_t(req.data().size()), uint8_t(req.data().size() >> 8)};
    data.insert(data.end(), req.data().begin(), req.data().end());
    std::vector<uint8_t> tlvs;
    put_tlv(tlvs, 0x01, data.data(), data.size());
    uint8_t large = 1;
    put_tlv(tlvs, 0x10, &large, 1);

    std::unique_lock<std::mutex> l(mu_);
    uint16_t txn = txn_++;
    if (txn_ == 0) txn_ = 1;
    l.unlock();
    if (!send_qmi(txn, kMsgControl, tlvs)) return false;
    l.lock();
    if (!cv_.wait_for(l, timeout, [&] { return results_.count(txn) != 0; })) {
        ALOGE("no response to message %u for %s", msg_id, suid.str().c_str());
        return false;
    }
    int res = results_[txn];
    results_.erase(txn);
    if (res != 0) ALOGE("message %u for %s failed: QMI error %d", msg_id, suid.str().c_str(), res);
    return res == 0;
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
            /* The SSC going away (ADSP restart) shows up here */
            if (n >= ssize_t(sizeof(qrtr_ctrl_pkt))) {
                auto* c = reinterpret_cast<const qrtr_ctrl_pkt*>(buf.data());
                if ((c->cmd == QRTR_TYPE_DEL_SERVER && c->server.node == node_ &&
                     c->server.port == port_) ||
                    (c->cmd == QRTR_TYPE_BYE && c->client.node == node_)) {
                    ALOGW("SSC service went away");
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
        if (n < ssize_t(sizeof(QmiHeader))) continue;
        QmiHeader h;
        memcpy(&h, buf.data(), sizeof(h));
        const uint8_t* p = buf.data() + sizeof(h);
        size_t len = std::min<size_t>(h.len, n - sizeof(h));
        if (h.type == kQmiResponse) {
            int result = -1;
            for_each_tlv(p, len, [&](uint8_t t, const uint8_t* v, size_t l) {
                if (t != 0x02 || l < 4) return;
                int res = v[0] | (v[1] << 8), err = v[2] | (v[3] << 8);
                result = res == 0 ? 0 : (err ? err : -1);
            });
            std::lock_guard<std::mutex> l(mu_);
            results_[h.txn] = result;
            cv_.notify_all();
        } else if (h.type == kQmiIndication &&
                   (h.msg_id == kMsgReportSmall || h.msg_id == kMsgReportLarge)) {
            dispatch_indication(p, len);
        }
    }
}

void Client::dispatch_indication(const uint8_t* p, size_t n) {
    std::string_view proto;
    for_each_tlv(p, n, [&](uint8_t t, const uint8_t* v, size_t l) {
        /* le16 element count, then the protobuf */
        if (t != 0x02 || l < 2) return;
        size_t m = std::min<size_t>(v[0] | (v[1] << 8), l - 2);
        proto = std::string_view(reinterpret_cast<const char*>(v + 2), m);
    });
    if (proto.empty()) return;

    /* SscClientResponse: 1 suid, 2 repeated { 1 msg_id, 2 timestamp, 3 payload } */
    Suid suid;
    std::vector<Event> events;
    pb::Reader r(proto);
    pb::Field f;
    while (r.next(f)) {
        if (f.number == 1 && f.type == pb::LEN) {
            suid = parse_suid(f.bytes);
        } else if (f.number == 2 && f.type == pb::LEN) {
            Event e;
            pb::Reader rb(f.bytes);
            pb::Field g;
            while (rb.next(g)) {
                if (g.number == 1) e.msg_id = uint32_t(g.u);
                if (g.number == 2) e.timestamp = g.u;
                if (g.number == 3) e.payload = std::string(g.bytes);
            }
            events.push_back(std::move(e));
        }
    }
    Handler h;
    {
        std::lock_guard<std::mutex> l(mu_);
        h = handler_;
        for (auto& e : events) {
            e.suid = suid;
            if (waiters_) pending_.push_back(e);
        }
        if (waiters_) cv_.notify_all();
    }
    if (h)
        for (auto& e : events) h(e);
}

bool Client::wait_event(const std::function<bool(const Event&)>& pred, Event& out,
                        std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> l(mu_);
    auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            if (pred(*it)) {
                out = std::move(*it);
                pending_.erase(it);
                return true;
            }
        }
        if (cv_.wait_until(l, deadline) == std::cv_status::timeout) return false;
    }
}

std::vector<Suid> Client::lookup(const std::string& data_type, std::chrono::milliseconds timeout) {
    {
        std::lock_guard<std::mutex> l(mu_);
        waiters_++;
    }
    pb::Writer w;
    w.bytes(1, data_type);
    w.boolean(2, false); /* no updates */
    w.boolean(3, false); /* all sensors, not only the default one */
    std::vector<Suid> out;
    if (request(kSuidLookup, MSG_SUID_REQ, w.view(), true, timeout)) {
        Event e;
        if (wait_event(
                    [&](const Event& ev) {
                        if (!(ev.suid == kSuidLookup) || ev.msg_id != MSG_SUID_EVENT) return false;
                        pb::Reader r(ev.payload);
                        pb::Field f;
                        while (r.next(f))
                            if (f.number == 1) return f.bytes.substr(0, data_type.size()) ==
                                                      data_type &&
                                                      (f.bytes.size() == data_type.size() ||
                                                       f.bytes[data_type.size()] == '\0');
                        return false;
                    },
                    e, timeout)) {
            pb::Reader r(e.payload);
            pb::Field f;
            while (r.next(f))
                if (f.number == 2 && f.type == pb::LEN) out.push_back(parse_suid(f.bytes));
        }
    }
    std::lock_guard<std::mutex> l(mu_);
    if (--waiters_ == 0) pending_.clear();
    return out;
}

bool Client::attributes(const Suid& suid, Attributes& out, std::chrono::milliseconds timeout) {
    {
        std::lock_guard<std::mutex> l(mu_);
        waiters_++;
    }
    bool ok = false;
    if (request(suid, MSG_ATTR_REQ, {}, true, timeout)) {
        Event e;
        if (wait_event([&](const Event& ev) { return ev.suid == suid && ev.msg_id == MSG_ATTR_EVENT; },
                       e, timeout)) {
            /* SscAttrResponse: repeated 1 { 1 id, 2 { repeated 1 value } } */
            pb::Reader r(e.payload);
            pb::Field f;
            while (r.next(f)) {
                if (f.number != 1 || f.type != pb::LEN) continue;
                int32_t id = -1;
                std::vector<AttrValue> values;
                pb::Reader ra(f.bytes);
                pb::Field g;
                while (ra.next(g)) {
                    if (g.number == 1) id = int32_t(g.u);
                    if (g.number == 2 && g.type == pb::LEN) values = parse_array(g.bytes);
                }
                if (id >= 0) out[id] = std::move(values);
            }
            ok = true;
        }
    }
    std::lock_guard<std::mutex> l(mu_);
    if (--waiters_ == 0) pending_.clear();
    return ok;
}

}  // namespace ssc
