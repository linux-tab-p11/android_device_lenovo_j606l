#define LOG_TAG "gnss.j606l"

#include "Gnss.h"

#include <android-base/stringprintf.h>
#include <log/log.h>
#include <utils/SystemClock.h>

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <optional>

namespace aidl::android::hardware::gnss::implementation {

using namespace ::gnss;
using ndk::ScopedAStatus;

namespace {

constexpr auto kConnectTimeout = std::chrono::seconds(5);

ScopedAStatus unsupported() {
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ScopedAStatus generic_error() {
    return ScopedAStatus::fromServiceSpecificError(IGnss::ERROR_GENERIC);
}

int64_t now_utc_ms() {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return int64_t(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

ElapsedRealtime elapsed_now() {
    ElapsedRealtime e;
    e.flags = ElapsedRealtime::HAS_TIMESTAMP_NS | ElapsedRealtime::HAS_TIME_UNCERTAINTY_NS;
    e.timestampNs = ::android::elapsedRealtimeNano();
    e.timeUncertaintyNs = 1e6;
    return e;
}

}  // namespace

Gnss::Gnss() { worker_ = std::thread(&Gnss::worker, this); }

Gnss::~Gnss() {
    {
        std::lock_guard<std::mutex> l(worker_mu_);
        quit_ = true;
    }
    worker_cv_.notify_all();
    worker_.join();
}

std::shared_ptr<IGnssCallback> Gnss::callback() {
    std::lock_guard<std::mutex> l(cb_mu_);
    return callback_;
}

ScopedAStatus Gnss::setCallback(const std::shared_ptr<IGnssCallback>& cb) {
    {
        std::lock_guard<std::mutex> l(cb_mu_);
        callback_ = cb;
    }
    if (!cb) return ScopedAStatus::ok();

    cb->gnssSetCapabilitiesCb(IGnssCallback::CAPABILITY_SCHEDULING |
                              IGnssCallback::CAPABILITY_SINGLE_SHOT);
    IGnssCallback::GnssSystemInfo info;
    info.yearOfHw = 2020;
    info.name = "Qualcomm modem GNSS (QMI LOC)";
    cb->gnssSetSystemInfoCb(info);

    /* L1/E1/B1/G1 signals */
    std::vector<GnssSignalType> signals;
    auto add = [&](GnssConstellationType c, double hz, const char* code) {
        GnssSignalType t;
        t.constellation = c;
        t.carrierFrequencyHz = hz;
        t.codeType = code;
        signals.push_back(t);
    };
    add(GnssConstellationType::GPS, 1575.42e6, GnssSignalType::CODE_TYPE_C);
    add(GnssConstellationType::GLONASS, 1602e6, GnssSignalType::CODE_TYPE_C);
    add(GnssConstellationType::GALILEO, 1575.42e6, GnssSignalType::CODE_TYPE_C);
    add(GnssConstellationType::BEIDOU, 1561.098e6, GnssSignalType::CODE_TYPE_I);
    add(GnssConstellationType::QZSS, 1575.42e6, GnssSignalType::CODE_TYPE_C);
    add(GnssConstellationType::SBAS, 1575.42e6, GnssSignalType::CODE_TYPE_C);
    cb->gnssSetSignalTypeCapabilitiesCb(signals);
    return ScopedAStatus::ok();
}

bool Gnss::connectLocked() {
    if (loc_ && loc_->is_open()) return true;
    loc_ = std::make_unique<qmi::Client>();
    if (!loc_->open(kLocService, kConnectTimeout)) {
        loc_.reset();
        return false;
    }
    connects_++;
    loc_->set_indication_handler(
            [this](uint16_t msg, const qmi::Tlvs& t) { onIndication(msg, t); });
    loc_->set_lost_handler([this] {
        {
            std::lock_guard<std::mutex> l(worker_mu_);
            lost_ = true;
        }
        worker_cv_.notify_all();
    });

    qmi::Tlvs r;
    int err = 0;
    qmi::Tlvs reg;
    uint64_t mask = LOC_EVENT_POSITION_REPORT | LOC_EVENT_NMEA | LOC_EVENT_ENGINE_STATE |
                    LOC_EVENT_FIX_SESSION_STATE;
    reg.put(0x01, mask);
    if (!loc_->request(LOC_REGISTER_EVENTS, reg, &r, &err) || err) {
        ALOGE("LOC register events failed (%d)", err);
        loc_.reset();
        return false;
    }

    /*
     * The modem comes with the engine locked for mobile-originated sessions
     * (lock type 2): starting fails and the reports say "engine locked".
     * Location is enabled in Android if we get here: unlock it (the setting
     * stays in the modem).
     */
    qmi::Tlvs lock;
    lock.put(0x01, uint32_t(LOC_ENGINE_LOCK_NONE));
    if (!loc_->request(LOC_SET_ENGINE_LOCK, lock, &r, &err) || err)
        ALOGW("LOC set engine lock failed (%d)", err);

    /* No assistance server: standalone fixes. The result comes in an indication */
    qmi::Tlvs mode;
    mode.put(0x01, uint32_t(LOC_OPERATION_STANDALONE));
    if (!loc_->request(LOC_SET_OPERATION_MODE, mode, &r, &err) || err)
        ALOGW("LOC set operation mode failed (%d)", err);

    qmi::Tlvs nmea;
    nmea.put(0x01, kLocNmeaTypesAll);
    if (!loc_->request(LOC_SET_NMEA_TYPES, nmea, &r, &err) || err) {
        ALOGW("LOC set NMEA types 0x%x failed (%d), basic ones", kLocNmeaTypesAll, err);
        qmi::Tlvs basic;
        basic.put(0x01, kLocNmeaTypesBasic);
        loc_->request(LOC_SET_NMEA_TYPES, basic, &r, &err);
    }
    return true;
}

bool Gnss::startSessionLocked() {
    if (!connectLocked()) return false;
    qmi::Tlvs st;
    st.put(0x01, session_);
    st.put(0x10, uint32_t(single_shot_ ? LOC_RECURRENCE_SINGLE : LOC_RECURRENCE_PERIODIC));
    st.put(0x11, uint32_t(LOC_ACCURACY_HIGH));
    st.put(0x12, uint32_t(LOC_INTERMEDIATE_OFF));
    st.put(0x13, uint32_t(interval_ms_));
    qmi::Tlvs r;
    int err = 0;
    if (!loc_->request(LOC_START, st, &r, &err) || err) {
        ALOGE("LOC start failed (%d)", err);
        return false;
    }
    ALOGI("session started, interval %d ms%s", interval_ms_, single_shot_ ? ", single" : "");
    return true;
}

void Gnss::stopSessionLocked() {
    if (!loc_) return;
    qmi::Tlvs sp;
    sp.put(0x01, session_);
    qmi::Tlvs r;
    int err = 0;
    if (!loc_->request(LOC_STOP, sp, &r, &err) || err) ALOGW("LOC stop failed (%d)", err);
}

ScopedAStatus Gnss::start() {
    std::lock_guard<std::mutex> l(mu_);
    if (started_) return ScopedAStatus::ok();
    if (!startSessionLocked()) return generic_error();
    started_ = true;
    reportStatus(IGnssCallback::GnssStatusValue::SESSION_BEGIN);
    reportStatus(IGnssCallback::GnssStatusValue::ENGINE_ON);
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::stop() {
    std::lock_guard<std::mutex> l(mu_);
    if (!started_) return ScopedAStatus::ok();
    stopSessionLocked();
    started_ = false;
    reportStatus(IGnssCallback::GnssStatusValue::SESSION_END);
    reportStatus(IGnssCallback::GnssStatusValue::ENGINE_OFF);
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::close() {
    stop();
    {
        std::lock_guard<std::mutex> l(mu_);
        loc_.reset();
    }
    std::lock_guard<std::mutex> l(cb_mu_);
    callback_.reset();
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::setPositionMode(const PositionModeOptions& o) {
    std::lock_guard<std::mutex> l(mu_);
    int interval = std::max(o.minIntervalMs, 1000);
    bool single = o.recurrence == GnssPositionRecurrence::RECURRENCE_SINGLE;
    if (interval == interval_ms_ && single == single_shot_) return ScopedAStatus::ok();
    interval_ms_ = interval;
    single_shot_ = single;
    /* Takes effect on a running session by restarting it */
    if (started_) {
        stopSessionLocked();
        if (!startSessionLocked()) {
            started_ = false;
            return generic_error();
        }
    }
    return ScopedAStatus::ok();
}

/* Assistance needs the engine's injection messages, not implemented yet */
ScopedAStatus Gnss::injectTime(int64_t, int64_t, int) { return ScopedAStatus::ok(); }
ScopedAStatus Gnss::injectLocation(const GnssLocation&) { return ScopedAStatus::ok(); }
ScopedAStatus Gnss::injectBestLocation(const GnssLocation&) { return ScopedAStatus::ok(); }
ScopedAStatus Gnss::deleteAidingData(GnssAidingData) { return ScopedAStatus::ok(); }

ScopedAStatus Gnss::startSvStatus() {
    sv_status_ = true;
    return ScopedAStatus::ok();
}
ScopedAStatus Gnss::stopSvStatus() {
    sv_status_ = false;
    return ScopedAStatus::ok();
}
ScopedAStatus Gnss::startNmea() {
    nmea_ = true;
    return ScopedAStatus::ok();
}
ScopedAStatus Gnss::stopNmea() {
    nmea_ = false;
    return ScopedAStatus::ok();
}

/* The framework skips the extensions whose getter fails */
ScopedAStatus Gnss::getExtensionPsds(std::shared_ptr<IGnssPsds>*) { return unsupported(); }
ScopedAStatus Gnss::getExtensionGnssConfiguration(std::shared_ptr<IGnssConfiguration>*) {
    return unsupported();
}
ScopedAStatus Gnss::getExtensionGnssMeasurement(std::shared_ptr<IGnssMeasurementInterface>*) {
    return unsupported();
}
ScopedAStatus Gnss::getExtensionGnssPowerIndication(std::shared_ptr<IGnssPowerIndication>*) {
    return unsupported();
}
ScopedAStatus Gnss::getExtensionGnssBatching(std::shared_ptr<IGnssBatching>*) {
    return unsupported();
}
ScopedAStatus Gnss::getExtensionGnssGeofence(std::shared_ptr<IGnssGeofence>*) {
    return unsupported();
}
ScopedAStatus Gnss::getExtensionGnssNavigationMessage(
        std::shared_ptr<IGnssNavigationMessageInterface>*) {
    return unsupported();
}
ScopedAStatus Gnss::getExtensionAGnss(std::shared_ptr<IAGnss>*) { return unsupported(); }
ScopedAStatus Gnss::getExtensionAGnssRil(std::shared_ptr<IAGnssRil>*) { return unsupported(); }
ScopedAStatus Gnss::getExtensionGnssDebug(std::shared_ptr<IGnssDebug>*) { return unsupported(); }
ScopedAStatus Gnss::getExtensionGnssVisibilityControl(
        std::shared_ptr<visibility_control::IGnssVisibilityControl>*) {
    return unsupported();
}
ScopedAStatus Gnss::getExtensionGnssAntennaInfo(std::shared_ptr<IGnssAntennaInfo>*) {
    return unsupported();
}
ScopedAStatus Gnss::getExtensionMeasurementCorrections(
        std::shared_ptr<measurement_corrections::IMeasurementCorrectionsInterface>*) {
    return unsupported();
}
ScopedAStatus Gnss::getExtensionGnssAssistanceInterface(
        std::shared_ptr<gnss_assistance::IGnssAssistanceInterface>*) {
    return unsupported();
}

void Gnss::reportStatus(IGnssCallback::GnssStatusValue v) {
    if (auto cb = callback()) cb->gnssStatusCb(v);
}

void Gnss::reportLocation(GnssLocation loc) {
    loc.elapsedRealtime = elapsed_now();
    if (auto cb = callback()) cb->gnssLocationCb(loc);
    positions_reported_++;
    if (single_shot_) {
        {
            std::lock_guard<std::mutex> l(worker_mu_);
            stop_single_ = true;
        }
        worker_cv_.notify_all();
    }
}

/* QMI receiving thread: never takes mu_ */
void Gnss::onIndication(uint16_t msg, const qmi::Tlvs& t) {
    switch (msg) {
        case LOC_NMEA_IND: {
            std::string s = parse_nmea_indication(t);
            if (!s.empty()) onNmea(s);
            break;
        }
        case LOC_POSITION_REPORT_IND: {
            LocPosition p;
            if (parse_position_report(t, p)) onPosition(p);
            break;
        }
        default:
            ALOGV("indication 0x%04x [%s]", msg, t.dump().c_str());
            break;
    }
}

void Gnss::onPosition(const LocPosition& p) {
    if (p.status != LOC_SESSION_SUCCESS || !p.has_latlon) return;
    {
        std::lock_guard<std::mutex> l(ind_mu_);
        last_position_report_ns_ = ::android::elapsedRealtimeNano();
    }
    fixes_++;
    GnssLocation loc;
    loc.gnssLocationFlags = GnssLocation::HAS_LAT_LONG;
    loc.latitudeDegrees = p.latitude;
    loc.longitudeDegrees = p.longitude;
    if (p.has_altitude) {
        loc.gnssLocationFlags |= GnssLocation::HAS_ALTITUDE;
        loc.altitudeMeters = p.altitude;
    }
    if (p.has_speed) {
        loc.gnssLocationFlags |= GnssLocation::HAS_SPEED;
        loc.speedMetersPerSec = p.speed;
    }
    if (p.has_bearing) {
        loc.gnssLocationFlags |= GnssLocation::HAS_BEARING;
        loc.bearingDegrees = p.bearing;
    }
    if (p.has_horizontal_accuracy) {
        loc.gnssLocationFlags |= GnssLocation::HAS_HORIZONTAL_ACCURACY;
        loc.horizontalAccuracyMeters = p.horizontal_accuracy;
    }
    if (p.has_vertical_accuracy) {
        loc.gnssLocationFlags |= GnssLocation::HAS_VERTICAL_ACCURACY;
        loc.verticalAccuracyMeters = p.vertical_accuracy;
    }
    if (p.has_speed_accuracy) {
        loc.gnssLocationFlags |= GnssLocation::HAS_SPEED_ACCURACY;
        loc.speedAccuracyMetersPerSecond = p.speed_accuracy;
    }
    if (p.has_bearing_accuracy) {
        loc.gnssLocationFlags |= GnssLocation::HAS_BEARING_ACCURACY;
        loc.bearingAccuracyDegrees = p.bearing_accuracy;
    }
    loc.timestampMillis = p.utc_ms ? p.utc_ms : now_utc_ms();
    reportLocation(loc);
}

void Gnss::onNmea(const std::string& sentence) {
    nmea_count_++;
    if (nmea_) {
        if (auto cb = callback()) cb->gnssNmeaCb(now_utc_ms(), sentence);
    }

    std::vector<Satellite> sats;
    bool report_sats = false;
    std::optional<GnssLocation> fallback;
    {
        std::lock_guard<std::mutex> l(ind_mu_);
        if (!nmea_parser_.feed(sentence)) return;
        /* Once per epoch: the GGA */
        report_sats = sentence.size() > 6 && sentence.compare(3, 3, "GGA") == 0;
        if (report_sats) sats = nmea_parser_.satellites();

        /* The NMEA fix, if the engine sends no position reports */
        if (nmea_parser_.take_fix_update() && nmea_parser_.fix().valid &&
            ::android::elapsedRealtimeNano() - last_position_report_ns_ > 3'000'000'000LL &&
            sentence.compare(3, 3, "RMC") == 0) {
            const Fix& f = nmea_parser_.fix();
            GnssLocation loc;
            loc.gnssLocationFlags =
                    GnssLocation::HAS_LAT_LONG | GnssLocation::HAS_HORIZONTAL_ACCURACY;
            loc.latitudeDegrees = f.latitude;
            loc.longitudeDegrees = f.longitude;
            /* No accuracy in NMEA: HDOP times a typical range error */
            loc.horizontalAccuracyMeters = f.hdop > 0 ? f.hdop * 5.0 : 20.0;
            if (f.has_altitude) {
                loc.gnssLocationFlags |= GnssLocation::HAS_ALTITUDE;
                loc.altitudeMeters = f.altitude;
            }
            if (f.has_speed) {
                loc.gnssLocationFlags |= GnssLocation::HAS_SPEED;
                loc.speedMetersPerSec = f.speed;
            }
            if (f.has_bearing) {
                loc.gnssLocationFlags |= GnssLocation::HAS_BEARING;
                loc.bearingDegrees = f.bearing;
            }
            loc.timestampMillis = f.utc_ms ? f.utc_ms : now_utc_ms();
            fallback = loc;
        }
    }
    if (fallback) {
        fixes_++;
        reportLocation(*fallback);
    }

    if (report_sats && sv_status_) {
        std::vector<IGnssCallback::GnssSvInfo> list;
        for (const Satellite& s : sats) {
            IGnssCallback::GnssSvInfo i;
            i.svid = s.svid;
            i.constellation = static_cast<GnssConstellationType>(s.constellation);
            i.cN0Dbhz = s.cn0;
            i.basebandCN0DbHz = s.cn0 > 0 ? s.cn0 - 3 : 0;
            i.elevationDegrees = s.has_position ? s.elevation : -1;
            i.azimuthDegrees = s.has_position ? s.azimuth : -1;
            i.carrierFrequencyHz = 0;
            i.svFlag = s.used ? int(IGnssCallback::GnssSvFlags::USED_IN_FIX) : 0;
            list.push_back(i);
        }
        if (auto cb = callback()) cb->gnssSvStatusCb(list);
    }
}

void Gnss::worker() {
    std::unique_lock<std::mutex> wl(worker_mu_);
    for (;;) {
        worker_cv_.wait(wl, [this] { return quit_ || lost_ || stop_single_; });
        if (quit_) return;
        bool lost = lost_, stop_single = stop_single_;
        lost_ = stop_single_ = false;
        wl.unlock();

        if (stop_single) {
            std::lock_guard<std::mutex> l(mu_);
            if (started_ && single_shot_) {
                stopSessionLocked();
                started_ = false;
                reportStatus(IGnssCallback::GnssStatusValue::SESSION_END);
                reportStatus(IGnssCallback::GnssStatusValue::ENGINE_OFF);
            }
        }
        if (lost) {
            ALOGW("location service lost (modem restart?)");
            std::unique_lock<std::mutex> l(mu_);
            loc_.reset();
            /* The modem comes back in some seconds: retry for about a minute */
            for (int i = 0; started_ && i < 10; i++) {
                if (startSessionLocked()) break;
                l.unlock();
                std::this_thread::sleep_for(std::chrono::seconds(1));
                l.lock();
            }
        }
        wl.lock();
    }
}

binder_status_t Gnss::dump(int fd, const char**, uint32_t) {
    std::string s;
    {
        std::lock_guard<std::mutex> l(mu_);
        s += ::android::base::StringPrintf(
                "LOC service: %s (connections %d)\nsession: %s, interval %d ms%s\n",
                loc_ && loc_->is_open() ? "connected" : "not connected", connects_.load(),
                started_ ? "started" : "stopped", interval_ms_, single_shot_ ? ", single" : "");
    }
    s += ::android::base::StringPrintf("NMEA sentences %lld, fixes %lld, locations reported %lld\n",
                                       (long long)nmea_count_.load(), (long long)fixes_.load(),
                                       (long long)positions_reported_.load());
    {
        std::lock_guard<std::mutex> l(ind_mu_);
        auto sats = nmea_parser_.satellites();
        int used = 0;
        for (const auto& sat : sats) used += sat.used;
        s += ::android::base::StringPrintf("satellites in view %zu, used %d\n", sats.size(), used);
        for (const auto& sat : sats)
            s += ::android::base::StringPrintf("  c%d sv%d cn0 %.0f el %.0f az %.0f%s\n",
                                               int(sat.constellation), sat.svid, sat.cn0,
                                               sat.elevation, sat.azimuth, sat.used ? " used" : "");
    }
    (void)!write(fd, s.data(), s.size());
    return STATUS_OK;
}

}  // namespace aidl::android::hardware::gnss::implementation
