/*
 * Minimal QMI client over QRTR: finds a service through the QRTR name
 * service, sends requests and waits for their responses, and passes the
 * indications to a handler.
 *
 * QMI framing over QRTR (no QMUX header): type (0 request, 2 response,
 * 4 indication), le16 transaction, le16 message id, le16 length, then TLVs
 * (u8 type, le16 length, value). Responses carry the result in TLV 0x02
 * (le16 result, le16 error).
 */
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "tlvs.h"

namespace qmi {

class Client {
  public:
    using IndicationHandler = std::function<void(uint16_t msg_id, const Tlvs& tlvs)>;

    Client() = default;
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    /* Find the service (any instance) and start receiving; waits up to timeout */
    bool open(uint32_t service, std::chrono::milliseconds timeout);
    void close();
    bool is_open() const { return fd_ >= 0; }

    /* Indications are delivered on the receiving thread */
    void set_indication_handler(IndicationHandler h);
    /* Called on the receiving thread when the service goes away */
    void set_lost_handler(std::function<void()> h);

    /*
     * Send a request and wait for its response. Returns false on transport
     * errors or timeout; qmi_error is 0 on success, else the QMI error.
     */
    bool request(uint16_t msg_id, const Tlvs& req, Tlvs* resp, int* qmi_error,
                 std::chrono::milliseconds timeout = std::chrono::milliseconds(3000));

    uint32_t node() const { return node_; }
    uint32_t port() const { return port_; }

  private:
    void rx_loop();

    int fd_ = -1;
    int wake_[2] = {-1, -1};
    uint32_t service_ = 0, node_ = 0, port_ = 0;
    std::thread rx_;
    std::mutex mu_;
    std::condition_variable cv_;
    uint16_t txn_ = 1;
    std::map<uint16_t, Tlvs> responses_;
    IndicationHandler indication_;
    std::function<void()> lost_;
};

}  // namespace qmi
