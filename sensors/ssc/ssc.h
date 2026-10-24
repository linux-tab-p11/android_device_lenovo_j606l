/*
 * Client of the Qualcomm Sensor Core (SSC) on the ADSP: QMI service 400 over
 * QRTR, carrying protobuf requests and reports.
 */
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ssc {

struct Suid {
    uint64_t low = 0, high = 0;
    bool operator==(const Suid& o) const { return low == o.low && high == o.high; }
    bool operator<(const Suid& o) const { return high != o.high ? high < o.high : low < o.low; }
    std::string str() const;
};

/* The SUID lookup service of the sensor hub */
constexpr Suid kSuidLookup = {0xababababababababULL, 0xababababababababULL};

/* Message ids */
enum : uint32_t {
    MSG_DISABLE = 10,
    MSG_ATTR_REQ = 1,
    MSG_ATTR_EVENT = 128,
    MSG_SUID_REQ = 512,
    MSG_STD_CONFIG = 513,     /* continuous stream, with a sample rate */
    MSG_ON_CHANGE_CONFIG = 514,
    MSG_SUID_EVENT = 768,
    MSG_CONFIG_EVENT = 768,   /* same id, from a sensor instead of the lookup */
    MSG_PROX_EVENT = 769,
    MSG_SENSOR_EVENT = 1025,
};

/* Attribute ids */
enum : int32_t {
    ATTR_NAME = 0,
    ATTR_VENDOR = 1,
    ATTR_TYPE = 2,
    ATTR_AVAILABLE = 3,
    ATTR_VERSION = 4,
    ATTR_RATES = 6,
    ATTR_RESOLUTIONS = 7,
    ATTR_FIFO_SIZE = 8,
    ATTR_ACTIVE_CURRENT = 9,
    ATTR_RANGES = 11,
    ATTR_STREAM_TYPE = 16,
    ATTR_DYNAMIC = 17,
    ATTR_HW_ID = 18,
    ATTR_PHYSICAL_SENSOR = 21,
};

enum : int64_t { STREAM_CONTINUOUS = 0, STREAM_ON_CHANGE = 1, STREAM_SINGLE_OUTPUT = 2 };

struct AttrValue {
    enum Kind { NONE, STR, FLT, INT, BOOL, ARRAY } kind = NONE;
    std::string s;
    float f = 0;
    int64_t i = 0;
    bool b = false;
    std::vector<AttrValue> array;
    std::string str() const;
};
using Attributes = std::map<int32_t, std::vector<AttrValue>>;

/* One report of a sensor (an element of the indication) */
struct Event {
    Suid suid;
    uint32_t msg_id = 0;
    uint64_t timestamp = 0; /* QTimer ticks (19.2 MHz) */
    std::string payload;
};

class Client {
  public:
    using Handler = std::function<void(const Event&)>;

    Client() = default;
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    /* Find the SSC service and start receiving; waits up to timeout */
    bool open(std::chrono::milliseconds timeout);
    void close();

    /* Reports are delivered on the receiving thread */
    void set_handler(Handler h);
    /* Called on the receiving thread when the service goes away (ADSP restart) */
    void set_lost_handler(std::function<void()> h);

    /*
     * Send a request and wait for its QMI response. wakeup: the hub may wake
     * the AP to deliver the reports; otherwise they wait for it (or are lost).
     */
    bool request(const Suid& suid, uint32_t msg_id, std::string_view body, bool wakeup = true,
                 std::chrono::milliseconds timeout = std::chrono::milliseconds(2000));

    /* Sensors of a data type ("accel", "proximity", ...) */
    std::vector<Suid> lookup(const std::string& data_type,
                             std::chrono::milliseconds timeout = std::chrono::milliseconds(2000));
    bool attributes(const Suid& suid, Attributes& out,
                    std::chrono::milliseconds timeout = std::chrono::milliseconds(2000));

  private:
    bool send_qmi(uint16_t txn, uint16_t msg_id, const std::vector<uint8_t>& tlvs);
    void rx_loop();
    void dispatch_indication(const uint8_t* p, size_t n);
    /* Wait for a report matching pred, seen by the receiving thread */
    bool wait_event(const std::function<bool(const Event&)>& pred, Event& out,
                    std::chrono::milliseconds timeout);

    int fd_ = -1;
    int wake_[2] = {-1, -1};
    uint32_t node_ = 0, port_ = 0;
    std::thread rx_;
    std::mutex mu_;
    std::condition_variable cv_;
    uint16_t txn_ = 1;
    std::map<uint16_t, int> results_; /* txn -> QMI result (0 = success) */
    Handler handler_;
    std::function<void()> lost_;
    /* Reports kept for wait_event() while someone waits */
    int waiters_ = 0;
    std::vector<Event> pending_;
};

}  // namespace ssc
