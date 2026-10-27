/*
 * loc-probe [seconds] [mode]: talks to the QMI location service of the modem,
 * starts a fix session and prints its indications.
 * mode: 1 default, 4 standalone (default), 0 do not set it.
 * loc-probe raw <msg hex> [<tlv hex>:<value hex> ...]: one request, prints the
 * response and the indications of the next 2 seconds.
 * loc-probe unlock [seconds]: engine lock NONE, then as above.
 */
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <mutex>
#include <thread>

#include "loc_report.h"
#include "qmi_client.h"

using namespace gnss;

namespace {

std::mutex out_mu;

void print_result(const char* what, bool ok, int err, const qmi::Tlvs& r) {
    std::lock_guard<std::mutex> l(out_mu);
    printf("%s: %s err=%d resp=[%s]\n", what, ok ? "sent" : "NO RESPONSE", err, r.dump().c_str());
}

}  // namespace

std::vector<uint8_t> unhex(const char* s) {
    std::vector<uint8_t> v;
    for (; s[0] && s[1]; s += 2) {
        char b[3] = {s[0], s[1], 0};
        v.push_back(uint8_t(strtoul(b, nullptr, 16)));
    }
    return v;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    bool raw = argc > 1 && !strcmp(argv[1], "raw");
    bool unlock = argc > 1 && !strcmp(argv[1], "unlock");
    if (unlock) {
        argv++;
        argc--;
    }
    int seconds = argc > 1 && !raw ? atoi(argv[1]) : 30;
    uint32_t mode = argc > 2 && !raw ? uint32_t(atoi(argv[2])) : LOC_OPERATION_STANDALONE;
    uint32_t nmea_types = argc > 3 && !raw ? uint32_t(strtoul(argv[3], nullptr, 16))
                                           : kLocNmeaTypesBasic;

    qmi::Client c;
    if (!c.open(kLocService, std::chrono::seconds(5))) {
        printf("LOC service (16) not found\n");
        return 1;
    }
    printf("LOC service at %u:%u\n", c.node(), c.port());

    c.set_indication_handler([](uint16_t msg, const qmi::Tlvs& t) {
        std::lock_guard<std::mutex> l(out_mu);
        if (msg == LOC_NMEA_IND) {
            printf("NMEA %s\n", parse_nmea_indication(t).c_str());
        } else if (msg == LOC_POSITION_REPORT_IND) {
            LocPosition p;
            parse_position_report(t, p);
            printf("POS status=%u latlon=%d %.6f %.6f acc=%d %.1f alt=%d %.1f speed=%d %.1f "
                   "utc=%lld raw=[%s]\n",
                   p.status, p.has_latlon, p.latitude, p.longitude, p.has_horizontal_accuracy,
                   p.horizontal_accuracy, p.has_altitude, p.altitude, p.has_speed, p.speed,
                   (long long)p.utc_ms, t.dump().c_str());
        } else {
            printf("IND 0x%04x [%s]\n", msg, t.dump().c_str());
        }
    });

    qmi::Tlvs r;
    int err = 0;
    bool ok;

    if (raw) {
        if (argc < 3) return 2;
        uint16_t msg = uint16_t(strtoul(argv[2], nullptr, 16));
        qmi::Tlvs req;
        for (int i = 3; i < argc; i++) {
            const char* colon = strchr(argv[i], ':');
            if (!colon) return 2;
            uint8_t type = uint8_t(strtoul(argv[i], nullptr, 16));
            std::vector<uint8_t> v = unhex(colon + 1);
            req.put(type, v.data(), v.size());
        }
        ok = c.request(msg, req, &r, &err);
        print_result("raw", ok, err, r);
        std::this_thread::sleep_for(std::chrono::seconds(2));
        c.close();
        return 0;
    }

    if (unlock) {
        qmi::Tlvs g;
        ok = c.request(LOC_GET_ENGINE_LOCK, g, &r, &err);
        print_result("get engine lock", ok, err, r);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        qmi::Tlvs u;
        u.put(0x01, uint32_t(LOC_ENGINE_LOCK_NONE));
        ok = c.request(LOC_SET_ENGINE_LOCK, u, &r, &err);
        print_result("set engine lock none", ok, err, r);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    qmi::Tlvs reg;
    uint64_t mask = LOC_EVENT_POSITION_REPORT | LOC_EVENT_SV_INFO | LOC_EVENT_NMEA |
                    LOC_EVENT_ENGINE_STATE | LOC_EVENT_FIX_SESSION_STATE;
    reg.put(0x01, mask);
    ok = c.request(LOC_REGISTER_EVENTS, reg, &r, &err);
    print_result("register events", ok, err, r);

    if (mode) {
        qmi::Tlvs m;
        m.put(0x01, mode);
        ok = c.request(LOC_SET_OPERATION_MODE, m, &r, &err);
        print_result("set operation mode", ok, err, r);
    }

    qmi::Tlvs nt;
    nt.put(0x01, nmea_types);
    ok = c.request(LOC_SET_NMEA_TYPES, nt, &r, &err);
    print_result("set NMEA types", ok, err, r);

    qmi::Tlvs st;
    uint8_t session = 1;
    st.put(0x01, session);
    st.put(0x10, uint32_t(LOC_RECURRENCE_PERIODIC));
    st.put(0x11, uint32_t(LOC_ACCURACY_HIGH));
    st.put(0x12, uint32_t(LOC_INTERMEDIATE_ON));
    st.put(0x13, uint32_t(1000));
    ok = c.request(LOC_START, st, &r, &err);
    print_result("start", ok, err, r);

    std::this_thread::sleep_for(std::chrono::seconds(seconds));

    qmi::Tlvs sp;
    sp.put(0x01, session);
    ok = c.request(LOC_STOP, sp, &r, &err);
    print_result("stop", ok, err, r);
    std::this_thread::sleep_for(std::chrono::seconds(1));
    c.close();
    return 0;
}
