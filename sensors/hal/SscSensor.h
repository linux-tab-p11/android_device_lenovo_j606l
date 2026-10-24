/*
 * An Android sensor backed by one sensor of the ADSP sensor hub (SSC).
 */
#pragma once

#include <aidl/android/hardware/sensors/BnSensors.h>

#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "ssc.h"

namespace aidl::android::hardware::sensors {

class SscSensor;

/* How an Android sensor maps onto the hub */
struct SscSensorDesc {
    SensorType type;
    const char* sscType;  /* SSC data type ("accel", ...) */
    int64_t streamType;   /* wanted ssc::STREAM_* of the SSC sensor, -1 = any */
    bool wakeUp;
    /* scale of the SSC range/resolution attributes to Android units */
    float unitScale;
    /* fixed values when the attributes are missing or meaningless */
    float maxRange;
    float resolution;
    float powerMa;
    /* converts one report; false to drop it */
    std::function<bool(const SscSensor&, const ssc::Event&, Event&)> convert;
};

class SscSensor {
  public:
    using PostFn = std::function<void(const std::vector<Event>&, bool wakeUp)>;

    SscSensor(int32_t handle, const SscSensorDesc& desc, const ssc::Suid& suid,
              const ssc::Attributes& attrs, ssc::Client& client, PostFn post);

    const SensorInfo& info() const { return mInfo; }
    const ssc::Suid& suid() const { return mSuid; }
    const SscSensorDesc& desc() const { return mDesc; }

    void activate(bool enable);
    void batch(int64_t samplingPeriodNs);
    ndk::ScopedAStatus flush();
    void setOperationMode(ISensors::OperationMode mode);
    void handle(const ssc::Event& e);

    /* Hub QTimer ticks to CLOCK_BOOTTIME nanoseconds */
    static int64_t toBoottime(uint64_t ticks);

  private:
    bool configure(); /* (re)send the stream request; mLock held */

    SensorInfo mInfo;
    SscSensorDesc mDesc;
    ssc::Suid mSuid;
    ssc::Client& mClient;
    PostFn mPost;
    bool mContinuous;
    float mMinRate = 0, mMaxRate = 0;

    std::mutex mLock;
    bool mEnabled = false;
    float mRate = 0;
    bool mDataInjection = false;
};

/* The sensors this device exposes */
const std::vector<SscSensorDesc>& sscSensorDescs();

}  // namespace aidl::android::hardware::sensors
