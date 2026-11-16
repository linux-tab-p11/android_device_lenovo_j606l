#define LOG_TAG "gnss.j606l"

#include "Gnss.h"

#include <android-base/stringprintf.h>
#include <log/log.h>
#include <utils/SystemClock.h>

#include <stdio.h>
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

/*
 * The last fix. The modem does not keep its own over a restart, and with the
 * time and the orbits but no position the engine looks for the satellites of
 * some other place and finds none.
 */
constexpr char kSeedFile[] = "/data/vendor/gnss-j606l/last_fix";
constexpr int64_t kSeedSaveIntervalNs = 60'000'000'000LL;
/*
 * How far from the last fix the engine is told it may be. Measured next to a
 * window, signals of 15 to 26 dB-Hz: within 1, 5 or 10 km the first signals
 * come in 20 seconds and the fix in 35 to 60; within 25 km nothing comes in
 * three minutes. A tablet mostly wakes up where it went to sleep, and a
 * honest uncertainty after some hours would be as good as no position: stop
 * at 10 km, and let the engine widen its search by itself when it moved.
 */
constexpr double kSeedMetresPerSecond = 1;
constexpr double kSeedMinUncertainty = 1000, kSeedMaxUncertainty = 10000;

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
                              IGnssCallback::CAPABILITY_SINGLE_SHOT |
                              IGnssCallback::CAPABILITY_ON_DEMAND_TIME);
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
                    LOC_EVENT_FIX_SESSION_STATE | LOC_EVENT_INJECT_TIME_REQ |
                    LOC_EVENT_INJECT_ORBITS_REQ | LOC_EVENT_INJECT_POSITION_REQ;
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
    {
        std::lock_guard<std::mutex> l(mu_);
        if (started_) return ScopedAStatus::ok();
        if (!startSessionLocked()) return generic_error();
        started_ = true;
        reportStatus(IGnssCallback::GnssStatusValue::SESSION_BEGIN);
        reportStatus(IGnssCallback::GnssStatusValue::ENGINE_ON);
    }
    injectSeed();
    requestAssistance();
    return ScopedAStatus::ok();
}

void Gnss::saveSeed(const GnssLocation& loc) {
    const int64_t now = ::android::elapsedRealtimeNano();
    if (seed_saved_ns_ && now - seed_saved_ns_ < kSeedSaveIntervalNs) return;
    if (!(loc.gnssLocationFlags & GnssLocation::HAS_LAT_LONG)) return;

    const std::string tmp = std::string(kSeedFile) + ".tmp";
    FILE* f = fopen(tmp.c_str(), "we");
    if (!f) return;
    const bool ok = fprintf(f, "1 %.7f %.7f %lld\n", loc.latitudeDegrees, loc.longitudeDegrees,
                            (long long)now_utc_ms()) > 0;
    if (fclose(f) || !ok || rename(tmp.c_str(), kSeedFile)) {
        unlink(tmp.c_str());
        return;
    }
    seed_saved_ns_ = now;
}

void Gnss::injectSeed() {
    FILE* f = fopen(kSeedFile, "re");
    if (!f) return;
    int version = 0;
    double lat = 0, lon = 0;
    long long utc_ms = 0;
    const int n = fscanf(f, "%d %lf %lf %lld", &version, &lat, &lon, &utc_ms);
    fclose(f);
    if (n != 4 || version != 1 || !(lat >= -90 && lat <= 90) || !(lon >= -180 && lon <= 180))
        return;

    /* A clock that went back says nothing about the age of the fix */
    const int64_t age_ms = now_utc_ms() - utc_ms;
    double uncertainty = kSeedMaxUncertainty;
    if (age_ms >= 0)
        uncertainty = std::clamp(kSeedMinUncertainty + age_ms / 1000.0 * kSeedMetresPerSecond,
                                 kSeedMinUncertainty, kSeedMaxUncertainty);

    GnssLocation loc;
    loc.gnssLocationFlags = GnssLocation::HAS_LAT_LONG | GnssLocation::HAS_HORIZONTAL_ACCURACY;
    loc.latitudeDegrees = lat;
    loc.longitudeDegrees = lon;
    loc.horizontalAccuracyMeters = uncertainty;
    loc.timestampMillis = age_ms >= 0 ? utc_ms : 0;
    if (injectPosition(loc)) {
        seed_injections_++;
        seed_uncertainty_m_ = int64_t(uncertainty);
    }
}

/*
 * The engine starts with no time and no position (the modem does not keep
 * them over a restart), and then finds only the strongest satellites: ask
 * the framework for what it has. The orbits are asked by the engine itself.
 */
void Gnss::requestAssistance() {
    if (auto cb = callback()) {
        cb->gnssRequestTimeCb();
        cb->gnssRequestLocationCb(false, false);
    }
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

ScopedAStatus Gnss::injectTime(int64_t timeMs, int64_t timeReferenceMs, int uncertaintyMs) {
    bool started;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!injectTimeLocked(timeMs, timeReferenceMs, uncertaintyMs)) return generic_error();
        started = started_;
    }
    /* The position again, now that the engine can date it */
    if (started) injectSeed();
    return ScopedAStatus::ok();
}

bool Gnss::injectTimeLocked(int64_t timeMs, int64_t timeReferenceMs, int uncertaintyMs) {
    if (!connectLocked()) return false;
    /* The time was right at timeReferenceMs of the elapsed real time */
    int64_t age = ::android::elapsedRealtime() - timeReferenceMs;
    if (age < 0) age = 0;
    qmi::Tlvs t;
    t.put(0x01, uint64_t(timeMs + age));
    t.put(0x02, uint32_t(std::max(uncertaintyMs, 1)));
    qmi::Tlvs r;
    int err = 0;
    if (!loc_->request(LOC_INJECT_UTC_TIME, t, &r, &err) || err) {
        ALOGW("LOC inject time failed (%d)", err);
        return false;
    }
    time_injections_++;
    ALOGI("time injected, uncertainty %d ms", uncertaintyMs);
    return true;
}

bool Gnss::injectPosition(const GnssLocation& loc) {
    if (!(loc.gnssLocationFlags & GnssLocation::HAS_LAT_LONG)) return false;
    if (loc.latitudeDegrees == 0 && loc.longitudeDegrees == 0) return false;

    std::lock_guard<std::mutex> l(mu_);
    if (!connectLocked()) return false;
    float accuracy = 10000;
    if (loc.gnssLocationFlags & GnssLocation::HAS_HORIZONTAL_ACCURACY)
        accuracy = std::max(float(loc.horizontalAccuracyMeters), 1.0f);
    qmi::Tlvs t;
    t.put(0x10, double(loc.latitudeDegrees));
    t.put(0x11, double(loc.longitudeDegrees));
    t.put(0x12, accuracy);
    t.put(0x13, uint8_t(68));
    if (loc.timestampMillis > 0) {
        int64_t age = now_utc_ms() - loc.timestampMillis;
        t.put(0x1B, uint64_t(loc.timestampMillis));
        t.put(0x1C, uint32_t(std::clamp<int64_t>(age, 0, UINT32_MAX)));
    }
    t.put(0x1D, uint32_t(LOC_POSITION_SOURCE_OTHER));
    qmi::Tlvs r;
    int err = 0;
    if (!loc_->request(LOC_INJECT_POSITION, t, &r, &err) || err) {
        ALOGW("LOC inject position failed (%d)", err);
        return false;
    }
    position_injections_++;
    ALOGI("position injected, accuracy %.0f m", accuracy);
    return true;
}

ScopedAStatus Gnss::injectLocation(const GnssLocation& location) {
    injectPosition(location);
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::injectBestLocation(const GnssLocation& location) {
    injectPosition(location);
    return ScopedAStatus::ok();
}

bool Gnss::injectOrbitsPartLocked(uint16_t msg, const std::vector<uint8_t>& data, size_t part,
                                  size_t parts, int* qmi_error) {
    const size_t offset = (part - 1) * kLocOrbitsPartSize;
    const size_t n = std::min(kLocOrbitsPartSize, data.size() - offset);
    std::vector<uint8_t> chunk(2 + n);
    chunk[0] = uint8_t(n);
    chunk[1] = uint8_t(n >> 8);
    std::copy_n(data.begin() + offset, n, chunk.begin() + 2);

    qmi::Tlvs t;
    t.put(0x01, uint32_t(data.size()));
    t.put(0x02, uint16_t(parts));
    t.put(0x03, uint16_t(part));
    t.put(0x04, chunk.data(), chunk.size());
    if (msg == LOC_INJECT_PREDICTED_ORBITS) t.put(0x10, uint32_t(0));

    {
        std::lock_guard<std::mutex> l(ack_mu_);
        ack_part_ = -1;
    }
    qmi::Tlvs r;
    if (!loc_->request(msg, t, &r, qmi_error) || *qmi_error) return false;

    std::unique_lock<std::mutex> l(ack_mu_);
    if (!ack_cv_.wait_for(l, std::chrono::seconds(5), [&] { return ack_part_ == int(part); })) {
        ALOGW("orbits: no acknowledgement of part %zu of %zu", part, parts);
        return false;
    }
    if (ack_status_) {
        ALOGW("orbits: part %zu of %zu refused (status %u)", part, parts, ack_status_);
        return false;
    }
    return true;
}

bool Gnss::injectOrbits(const std::vector<uint8_t>& data) {
    if (data.empty()) return false;
    std::lock_guard<std::mutex> l(mu_);
    if (!connectLocked()) return false;

    const size_t parts = (data.size() + kLocOrbitsPartSize - 1) / kLocOrbitsPartSize;
    /* XTRA3 files go with the newer message; older engines have only the other */
    uint16_t msg = LOC_INJECT_XTRA_DATA;
    int err = 0;
    if (!injectOrbitsPartLocked(msg, data, 1, parts, &err)) {
        if (!err) return false;
        ALOGI("orbits: message 0x%04x refused (%d), trying 0x%04x", msg, err,
              LOC_INJECT_PREDICTED_ORBITS);
        msg = LOC_INJECT_PREDICTED_ORBITS;
        if (!injectOrbitsPartLocked(msg, data, 1, parts, &err)) {
            ALOGW("orbits: injection failed (%d)", err);
            return false;
        }
    }
    for (size_t part = 2; part <= parts; part++) {
        if (!injectOrbitsPartLocked(msg, data, part, parts, &err)) {
            ALOGW("orbits: injection failed at part %zu of %zu (%d)", part, parts, err);
            return false;
        }
    }
    orbits_injections_++;
    orbits_bytes_ = data.size();
    orbits_utc_ms_ = now_utc_ms();
    ALOGI("orbits injected: %zu bytes in %zu parts", data.size(), parts);
    return true;
}

void Gnss::setPsdsCallback(const std::shared_ptr<IGnssPsdsCallback>& callback) {
    std::lock_guard<std::mutex> l(cb_mu_);
    psds_callback_ = callback;
}

ScopedAStatus GnssPsds::injectPsdsData(PsdsType, const std::vector<uint8_t>& data) {
    return gnss_->injectOrbits(data) ? ScopedAStatus::ok() : generic_error();
}

ScopedAStatus GnssPsds::setCallback(const std::shared_ptr<IGnssPsdsCallback>& callback) {
    gnss_->setPsdsCallback(callback);
    return ScopedAStatus::ok();
}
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
ScopedAStatus Gnss::getExtensionPsds(std::shared_ptr<IGnssPsds>* iface) {
    std::lock_guard<std::mutex> l(cb_mu_);
    if (!psds_) psds_ = ndk::SharedRefBase::make<GnssPsds>(this);
    *iface = psds_;
    return ScopedAStatus::ok();
}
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
    saveSeed(loc);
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
        case LOC_INJECT_XTRA_DATA:
        case LOC_INJECT_PREDICTED_ORBITS: {
            uint32_t status = 1;
            uint16_t part = 0;
            t.get(0x01, status);
            t.get(0x10, part);
            {
                std::lock_guard<std::mutex> l(ack_mu_);
                ack_status_ = status;
                ack_part_ = part;
            }
            ack_cv_.notify_all();
            break;
        }
        case LOC_INJECT_TIME_REQ_IND:
            if (auto cb = callback()) cb->gnssRequestTimeCb();
            break;
        case LOC_INJECT_POSITION_REQ_IND:
            if (auto cb = callback()) cb->gnssRequestLocationCb(false, false);
            break;
        case LOC_INJECT_ORBITS_REQ_IND: {
            std::shared_ptr<IGnssPsdsCallback> cb;
            {
                std::lock_guard<std::mutex> l(cb_mu_);
                cb = psds_callback_;
            }
            ALOGI("the engine asks for the predicted orbits");
            if (cb) cb->downloadRequestCb(PsdsType::LONG_TERM);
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
            i.elevationDegrees = s.has_position ? s.elevation : 0;
            i.azimuthDegrees = s.has_position ? s.azimuth : 0;
            /* The NMEA sentences of the engine are those of the first band */
            switch (s.constellation) {
                case Constellation::Glonass:
                    i.carrierFrequencyHz = 1602e6;
                    break;
                case Constellation::Beidou:
                    i.carrierFrequencyHz = 1561.098e6;
                    break;
                default:
                    i.carrierFrequencyHz = 1575.42e6;
                    break;
            }
            i.svFlag = int(IGnssCallback::GnssSvFlags::HAS_CARRIER_FREQUENCY);
            if (s.used) i.svFlag |= int(IGnssCallback::GnssSvFlags::USED_IN_FIX);
            /* The engine knows where the satellites it lists by position are */
            if (s.has_position) i.svFlag |= int(IGnssCallback::GnssSvFlags::HAS_ALMANAC_DATA);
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
    s += ::android::base::StringPrintf(
            "injections: time %lld, position %lld (last fix %lld, within %lld m), orbits %lld "
            "(last %lld bytes, %lld s ago)\n",
            (long long)time_injections_.load(), (long long)position_injections_.load(),
            (long long)seed_injections_.load(), (long long)seed_uncertainty_m_.load(),
            (long long)orbits_injections_.load(), (long long)orbits_bytes_.load(),
            orbits_utc_ms_ ? (long long)((now_utc_ms() - orbits_utc_ms_) / 1000) : -1LL);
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
