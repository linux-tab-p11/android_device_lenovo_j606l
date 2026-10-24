/*
 * ssc-probe: list the sensors of the ADSP sensor hub, or stream one.
 *   ssc-probe                         every data type found, with attributes
 *   ssc-probe stream TYPE [HZ [SEC]]  enable TYPE and print its reports
 */
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "../ssc/pb.h"
#include "../ssc/ssc.h"

using namespace std::chrono_literals;

static const char* kTypes[] = {
        "accel",         "gyro",          "mag",          "ambient_light", "proximity",
        "ambient_temperature", "pressure", "humidity",     "rgb",           "sar",
        "tof",           "hall",          "gravity",      "linear_acceleration", "rotv",
        "game_rv",       "geomag_rv",     "sig_motion",   "step_detect",   "step_count",
        "tilt",          "device_orient", "motion_detect", "stationary_detect", "amd",
        "pedometer",     "wrist_tilt_gesture", "offbody_detect", "persistent_motion",
        "accel_cal",     "gyro_cal",      "mag_cal",      "gyro_temperature", "sensor_temperature",
        "registry",      "resampler",     "flush",        "facing",       "thermopile",
        "ultra_violet",  "fmv",           "basic_gestures", "multishake",  "psmd",
        "pocket",        "rmd",           "cmc",          "dpc",           "dae",
};

static void print_payload(const ssc::Event& e) {
    std::vector<float> floats;
    std::string ints;
    ssc::pb::Reader r(e.payload);
    ssc::pb::Field f;
    while (r.next(f)) {
        if (f.number == 1 && (f.type == ssc::pb::FIXED32 || f.type == ssc::pb::LEN))
            ssc::pb::append_floats(f, floats);
        else
            ints += " f" + std::to_string(f.number) + "=" + std::to_string(f.as_int());
    }
    printf("%llu msg=%u [", (unsigned long long)e.timestamp, e.msg_id);
    for (size_t i = 0; i < floats.size(); i++) printf("%s%.4f", i ? " " : "", floats[i]);
    printf("]%s\n", ints.c_str());
    fflush(stdout);
}

static int list(ssc::Client& c) {
    for (const char* t : kTypes) {
        auto suids = c.lookup(t, 1000ms);
        for (auto& s : suids) {
            ssc::Attributes a;
            c.attributes(s, a);
            auto get = [&](int id) {
                auto it = a.find(id);
                if (it == a.end()) return std::string("-");
                std::string r;
                for (auto& v : it->second) r += (r.empty() ? "" : " ") + v.str();
                return r;
            };
            printf("%-20s %s\n  name=%s vendor=%s type=%s stream=%s phys=%s hw_id=%s\n"
                   "  rates=%s ranges=%s res=%s fifo=%s current=%s\n",
                   t, s.str().c_str(), get(ssc::ATTR_NAME).c_str(), get(ssc::ATTR_VENDOR).c_str(),
                   get(ssc::ATTR_TYPE).c_str(), get(ssc::ATTR_STREAM_TYPE).c_str(),
                   get(ssc::ATTR_PHYSICAL_SENSOR).c_str(), get(ssc::ATTR_HW_ID).c_str(),
                   get(ssc::ATTR_RATES).c_str(), get(ssc::ATTR_RANGES).c_str(),
                   get(ssc::ATTR_RESOLUTIONS).c_str(), get(ssc::ATTR_FIFO_SIZE).c_str(),
                   get(ssc::ATTR_ACTIVE_CURRENT).c_str());
            fflush(stdout);
        }
    }
    return 0;
}

static int stream(ssc::Client& c, const char* type, float hz, int secs) {
    auto suids = c.lookup(type);
    if (suids.empty()) {
        fprintf(stderr, "no %s sensor\n", type);
        return 1;
    }
    auto s = suids[0];
    ssc::Attributes a;
    c.attributes(s, a);
    bool on_change = false;
    auto it = a.find(ssc::ATTR_STREAM_TYPE);
    if (it != a.end() && !it->second.empty()) on_change = it->second[0].i != ssc::STREAM_CONTINUOUS;

    std::atomic<int> n{0};
    c.set_handler([&](const ssc::Event& e) {
        if (!(e.suid == s)) return;
        n++;
        print_payload(e);
    });
    ssc::pb::Writer w;
    bool ok;
    if (on_change) {
        ok = c.request(s, ssc::MSG_ON_CHANGE_CONFIG, {});
    } else {
        w.flt(1, hz);
        ok = c.request(s, ssc::MSG_STD_CONFIG, w.view());
    }
    printf("%s %s enable (%s): %s\n", type, s.str().c_str(), on_change ? "on-change" : "continuous",
           ok ? "ok" : "FAILED");
    fflush(stdout);
    sleep(secs);
    c.request(s, ssc::MSG_DISABLE, {});
    printf("%d reports\n", n.load());
    return 0;
}

int main(int argc, char** argv) {
    ssc::Client c;
    if (!c.open(10s)) {
        fprintf(stderr, "SSC service not found\n");
        return 1;
    }
    if (argc >= 3 && std::string(argv[1]) == "stream")
        return stream(c, argv[2], argc > 3 ? atof(argv[3]) : 10, argc > 4 ? atoi(argv[4]) : 3);
    return list(c);
}
