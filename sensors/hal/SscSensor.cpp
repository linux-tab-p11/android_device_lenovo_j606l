/*
 * Android sensors backed by the ADSP sensor hub (SSC).
 */
#define LOG_TAG "sensors.j606l"

#include "SscSensor.h"

#include <log/log.h>
#include <time.h>

#include <algorithm>
#include <cmath>
#include <thread>

#include "pb.h"

namespace aidl::android::hardware::sensors {

namespace {

constexpr float kGravity = 9.80665f;
constexpr float kDegToRad = float(M_PI / 180.0);
constexpr double kQTimerHz = 19200000.0;

/*
 * The hub reports in the frame of the panel, which is mounted portrait;
 * Android's frame is the landscape natural orientation of the display
 * (primary_display_orientation 270): a 90 degree turn around z. With the
 * tablet upright in landscape the hub reads gravity on +x, Android wants +y.
 */
void toDeviceFrame(float& x, float& y) {
    float hx = x, hy = y;
    x = -hy;
    y = hx;
}

/* SscXxxResponse: 1 repeated float values, 2 accuracy */
bool readFloats(const ssc::Event& e, std::vector<float>& v, int32_t& accuracy) {
    accuracy = 3;
    ssc::pb::Reader r(e.payload);
    ssc::pb::Field f;
    while (r.next(f)) {
        if (f.number == 1) ssc::pb::append_floats(f, v);
        if (f.number == 2 && f.type == ssc::pb::VARINT) accuracy = int32_t(f.u);
    }
    return r.ok();
}

SensorStatus toStatus(int32_t accuracy) {
    switch (accuracy) {
        case 0:
            return SensorStatus::UNRELIABLE;
        case 1:
            return SensorStatus::ACCURACY_LOW;
        case 2:
            return SensorStatus::ACCURACY_MEDIUM;
        default:
            return SensorStatus::ACCURACY_HIGH;
    }
}

bool vec3(const SscSensor&, const ssc::Event& e, Event& out) {
    if (e.msg_id != ssc::MSG_SENSOR_EVENT) return false;
    std::vector<float> v;
    int32_t acc;
    if (!readFloats(e, v, acc) || v.size() < 3) return false;
    Event::EventPayload::Vec3 p;
    p.x = v[0];
    p.y = v[1];
    toDeviceFrame(p.x, p.y);
    p.z = v[2];
    p.status = toStatus(acc);
    out.payload.set<Event::EventPayload::vec3>(p);
    return true;
}

bool quaternion(const SscSensor&, const ssc::Event& e, Event& out) {
    if (e.msg_id != ssc::MSG_SENSOR_EVENT) return false;
    std::vector<float> v;
    int32_t acc;
    if (!readFloats(e, v, acc) || v.size() < 4) return false;
    /*
     * The hub sends x, y, z, w. Device vectors map as v' = R v (see
     * toDeviceFrame), so the orientation becomes q' = q * conj(r), with r the
     * 90 degree turn around z. Android wants w >= 0 for the same rotation.
     */
    constexpr float a = float(M_SQRT1_2);
    float x = a * (v[0] - v[1]), y = a * (v[0] + v[1]);
    float z = a * (v[2] - v[3]), w = a * (v[3] + v[2]);
    float s = w < 0 ? -1.0f : 1.0f;
    Event::EventPayload::Vec4 p;
    p.x = s * x;
    p.y = s * y;
    p.z = s * z;
    p.w = s * w;
    out.payload.set<Event::EventPayload::vec4>(p);
    return true;
}

/*
 * The LTR578 sits behind the dark ink of the bezel, and the factory
 * calibration on persist (ltr578_0_platform.ambient.fac_cal, scale 6.7, which
 * the hub applies) leaves it reading about 7 times less than the light at
 * the screen: 5-12 lux in a dim room (30-100 lux), which kept the automatic
 * brightness at its bottom. Correct it here, for every user of the sensor.
 */
constexpr float kLightGain = 7.0f;

bool light(const SscSensor&, const ssc::Event& e, Event& out) {
    if (e.msg_id != ssc::MSG_SENSOR_EVENT) return false;
    std::vector<float> v;
    int32_t acc;
    if (!readFloats(e, v, acc) || v.empty()) return false;
    out.payload.set<Event::EventPayload::scalar>(std::max(v[0], 0.0f) * kLightGain);
    return true;
}

/*
 * sns_proximity event: 1 near (0 far, 1 near). The TMF8801 is a time of
 * flight sensor with a wide field of view: a hand moving over the screen can
 * read "near" for a single sample (about 190 ms), and during a swipe that is
 * enough for SystemUI's falsing classifier to take the unlock for an
 * accidental touch and show the lock screen again. Report "near" only when the
 * next sample confirms it; "far" goes out at once.
 */
bool proximity(const SscSensor& s, const ssc::Event& e, Event& out) {
    static bool pendingNear = false;
    if (e.msg_id != ssc::MSG_PROX_EVENT) return false;
    ssc::pb::Reader r(e.payload);
    ssc::pb::Field f;
    int64_t near = -1;
    while (r.next(f))
        if (f.number == 1 && f.type == ssc::pb::VARINT) near = f.as_int();
    if (near < 0) return false;
    if (near && !pendingNear) {
        pendingNear = true;
        return false;
    }
    pendingNear = near;
    out.payload.set<Event::EventPayload::scalar>(near ? 0.0f : s.info().maxRange);
    return true;
}

bool oneShot(const SscSensor&, const ssc::Event& e, Event& out) {
    if (e.msg_id != ssc::MSG_SENSOR_EVENT) return false;
    out.payload.set<Event::EventPayload::scalar>(1.0f);
    return true;
}

std::vector<float> floatsOf(const ssc::Attributes& a, int32_t id) {
    std::vector<float> out;
    auto it = a.find(id);
    if (it == a.end()) return out;
    for (auto& v : it->second) {
        if (v.kind == ssc::AttrValue::FLT) out.push_back(v.f);
        if (v.kind == ssc::AttrValue::INT) out.push_back(float(v.i));
        if (v.kind == ssc::AttrValue::ARRAY)
            for (auto& w : v.array)
                if (w.kind == ssc::AttrValue::FLT) out.push_back(w.f);
    }
    return out;
}

std::string strOf(const ssc::Attributes& a, int32_t id, const char* fallback) {
    auto it = a.find(id);
    if (it != a.end() && !it->second.empty() && it->second[0].kind == ssc::AttrValue::STR)
        return it->second[0].s;
    return fallback;
}

}  // namespace

const std::vector<SscSensorDesc>& sscSensorDescs() {
    using T = SensorType;
    static const std::vector<SscSensorDesc> descs = {
            /* BMI220: ranges in g, resolutions in mg per LSB */
            {T::ACCELEROMETER, "accel", ssc::STREAM_CONTINUOUS, false, kGravity, 0, 0, 0, vec3},
            /* ranges in degrees per second */
            {T::GYROSCOPE, "gyro", ssc::STREAM_CONTINUOUS, false, kDegToRad, 0, 0, 0, vec3},
            {T::LIGHT, "ambient_light", ssc::STREAM_ON_CHANGE, false, kLightGain, 0, 0, 0, light},
            /* TMF8801 time of flight, used as a binary near/far sensor */
            {T::PROXIMITY, "proximity", ssc::STREAM_ON_CHANGE, true, 1, 5.0f, 5.0f, 0, proximity},
            {T::GRAVITY, "gravity", -1, false, 1, 4 * kGravity, 0.01f, 0, vec3},
            {T::GAME_ROTATION_VECTOR, "game_rv", -1, false, 1, 1.0f, 0.001f, 0, quaternion},
            {T::SIGNIFICANT_MOTION, "sig_motion", -1, true, 1, 1.0f, 1.0f, 0, oneShot},
    };
    return descs;
}

SscSensor::SscSensor(int32_t handle, const SscSensorDesc& desc, const ssc::Suid& suid,
                     const ssc::Attributes& attrs, ssc::Client& client, PostFn post)
    : mDesc(desc), mSuid(suid), mClient(client), mPost(std::move(post)) {
    auto rates = floatsOf(attrs, ssc::ATTR_RATES);
    auto ranges = floatsOf(attrs, ssc::ATTR_RANGES);
    auto res = floatsOf(attrs, ssc::ATTR_RESOLUTIONS);
    auto current = floatsOf(attrs, ssc::ATTR_ACTIVE_CURRENT);
    auto stream = floatsOf(attrs, ssc::ATTR_STREAM_TYPE);
    int64_t streamType = stream.empty() ? ssc::STREAM_CONTINUOUS : int64_t(stream[0]);
    mContinuous = streamType == ssc::STREAM_CONTINUOUS;
    if (!rates.empty()) {
        mMinRate = *std::min_element(rates.begin(), rates.end());
        mMaxRate = *std::max_element(rates.begin(), rates.end());
    }

    mInfo.sensorHandle = handle;
    mInfo.name = strOf(attrs, ssc::ATTR_NAME, desc.sscType);
    mInfo.vendor = strOf(attrs, ssc::ATTR_VENDOR, "Qualcomm");
    mInfo.version = 1;
    mInfo.type = desc.type;
    mInfo.typeAsString = "";
    /* the widest range, the hub's default for these drivers */
    if (desc.maxRange > 0) {
        mInfo.maxRange = desc.maxRange;
    } else if (!ranges.empty()) {
        mInfo.maxRange = *std::max_element(ranges.begin(), ranges.end()) * desc.unitScale;
    } else {
        mInfo.maxRange = 1;
    }
    if (desc.resolution > 0) {
        mInfo.resolution = desc.resolution;
    } else if (!res.empty()) {
        float r = *std::max_element(res.begin(), res.end());
        /* IMU resolutions come per LSB in milli-units */
        if (desc.type == SensorType::ACCELEROMETER) r *= 1e-3f;
        mInfo.resolution = r * desc.unitScale;
    } else {
        mInfo.resolution = 0.1f;
    }
    /* active current in uA: the last value is the highest power mode */
    mInfo.power = desc.powerMa > 0 ? desc.powerMa
                                   : (current.empty() ? 0.1f : current.back() / 1000.0f);
    mInfo.fifoReservedEventCount = 0;
    mInfo.fifoMaxEventCount = 0;
    mInfo.requiredPermission = "";

    int32_t flags = 0;
    if (desc.wakeUp) flags |= SensorInfo::SENSOR_FLAG_BITS_WAKE_UP;
    if (desc.type == SensorType::SIGNIFICANT_MOTION) {
        flags |= SensorInfo::SENSOR_FLAG_BITS_ONE_SHOT_MODE;
        mInfo.minDelayUs = -1;
        mInfo.maxDelayUs = 0;
    } else if (!mContinuous) {
        flags |= SensorInfo::SENSOR_FLAG_BITS_ON_CHANGE_MODE;
        mInfo.minDelayUs = mMaxRate > 0 ? int32_t(1e6f / mMaxRate) : 0;
        mInfo.maxDelayUs = 0;
    } else {
        mInfo.minDelayUs = mMaxRate > 0 ? int32_t(1e6f / mMaxRate) : 10000;
        mInfo.maxDelayUs = mMinRate > 0 ? int32_t(1e6f / mMinRate) : 1000000;
    }
    mInfo.flags = flags;
    mRate = mMinRate > 0 ? mMinRate : 10;
}

int64_t SscSensor::toBoottime(uint64_t ticks) {
    /* The hub stamps reports with the always-on QTimer, which is also the
     * ARM virtual counter: map it through the current counter/clock pair */
    uint64_t now_ticks;
    asm volatile("isb; mrs %0, cntvct_el0" : "=r"(now_ticks));
    timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    int64_t now_ns = int64_t(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    double delta_ticks = double(int64_t(ticks - now_ticks));
    return now_ns + int64_t(delta_ticks * (1e9 / kQTimerHz));
}

bool SscSensor::configure() {
    if (mContinuous) {
        ssc::pb::Writer w;
        w.flt(1, mRate);
        return mClient.request(mSuid, ssc::MSG_STD_CONFIG, w.view(), mDesc.wakeUp);
    }
    return mClient.request(mSuid, ssc::MSG_ON_CHANGE_CONFIG, {}, mDesc.wakeUp);
}

void SscSensor::activate(bool enable) {
    std::lock_guard<std::mutex> l(mLock);
    if (enable == mEnabled) return;
    if (enable) {
        if (!configure()) {
            ALOGE("%s: enable failed", mInfo.name.c_str());
            return;
        }
    } else {
        mClient.request(mSuid, ssc::MSG_DISABLE, {}, mDesc.wakeUp);
    }
    mEnabled = enable;
}

void SscSensor::batch(int64_t samplingPeriodNs) {
    std::lock_guard<std::mutex> l(mLock);
    if (!mContinuous || samplingPeriodNs <= 0) return;
    float rate = float(1e9 / double(samplingPeriodNs));
    if (mMaxRate > 0) rate = std::clamp(rate, mMinRate, mMaxRate);
    if (std::fabs(rate - mRate) < 1e-3f) return;
    mRate = rate;
    if (mEnabled) configure();
}

ndk::ScopedAStatus SscSensor::flush() {
    {
        std::lock_guard<std::mutex> l(mLock);
        if (!mEnabled || (mInfo.flags & SensorInfo::SENSOR_FLAG_BITS_ONE_SHOT_MODE))
            return ndk::ScopedAStatus::fromServiceSpecificError(
                    static_cast<int32_t>(BnSensors::ERROR_BAD_VALUE));
    }
    /* No batching in the hub FIFO: nothing to flush, just confirm */
    Event ev;
    ev.sensorHandle = mInfo.sensorHandle;
    ev.sensorType = SensorType::META_DATA;
    Event::EventPayload::MetaData meta;
    meta.what = Event::EventPayload::MetaData::MetaDataEventType::META_DATA_FLUSH_COMPLETE;
    ev.payload.set<Event::EventPayload::meta>(meta);
    mPost({ev}, false);
    return ndk::ScopedAStatus::ok();
}

void SscSensor::setOperationMode(ISensors::OperationMode mode) {
    std::lock_guard<std::mutex> l(mLock);
    mDataInjection = mode == ISensors::OperationMode::DATA_INJECTION;
}

void SscSensor::handle(const ssc::Event& e) {
    {
        std::lock_guard<std::mutex> l(mLock);
        if (!mEnabled || mDataInjection) return;
    }
    Event ev;
    ev.sensorHandle = mInfo.sensorHandle;
    ev.sensorType = mInfo.type;
    if (!mDesc.convert(*this, e, ev)) return;
    ev.timestamp = toBoottime(e.timestamp);
    bool oneShot = mInfo.flags & SensorInfo::SENSOR_FLAG_BITS_ONE_SHOT_MODE;
    if (oneShot) {
        std::lock_guard<std::mutex> l(mLock);
        if (!mEnabled) return;
        mEnabled = false;
    }
    mPost({ev}, mDesc.wakeUp);
    /*
     * One-shot sensors disable themselves after firing. Not from here: this
     * is the client's receiving thread, which the request waits on.
     */
    if (oneShot) {
        ssc::Client* c = &mClient;
        ssc::Suid s = mSuid;
        bool w = mDesc.wakeUp;
        std::thread([c, s, w] { c->request(s, ssc::MSG_DISABLE, {}, w); }).detach();
    }
}

}  // namespace aidl::android::hardware::sensors
