/*
 * Copyright (C) 2021 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * The FMQ and wake lock handling come from AOSP's example sensors HAL
 * (hardware/interfaces/sensors/aidl/default); the sensors come from the
 * ADSP sensor hub.
 */
#pragma once

#include <aidl/android/hardware/common/fmq/SynchronizedReadWrite.h>
#include <aidl/android/hardware/sensors/BnSensors.h>
#include <android-base/thread_annotations.h>
#include <fmq/AidlMessageQueue.h>
#include <hardware_legacy/power.h>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "SscSensor.h"
#include "ssc.h"

namespace aidl::android::hardware::sensors {

using aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using ::android::AidlMessageQueue;
using ::android::OK;
using ::android::status_t;
using ::android::hardware::EventFlag;

class Sensors : public BnSensors {
    static constexpr const char* kWakeLockName = "SensorsHAL_WAKEUP";

  public:
    /* Finds the sensors on the hub; client must be open */
    explicit Sensors(ssc::Client& client);
    ~Sensors() override;

    ::ndk::ScopedAStatus activate(int32_t in_sensorHandle, bool in_enabled) override;
    ::ndk::ScopedAStatus batch(int32_t in_sensorHandle, int64_t in_samplingPeriodNs,
                               int64_t in_maxReportLatencyNs) override;
    ::ndk::ScopedAStatus configDirectReport(int32_t in_sensorHandle, int32_t in_channelHandle,
                                            ISensors::RateLevel in_rate,
                                            int32_t* _aidl_return) override;
    ::ndk::ScopedAStatus flush(int32_t in_sensorHandle) override;
    ::ndk::ScopedAStatus getSensorsList(std::vector<SensorInfo>* _aidl_return) override;
    ::ndk::ScopedAStatus initialize(
            const ::aidl::android::hardware::common::fmq::MQDescriptor<Event, SynchronizedReadWrite>&
                    in_eventQueueDescriptor,
            const ::aidl::android::hardware::common::fmq::MQDescriptor<int32_t,
                                                                       SynchronizedReadWrite>&
                    in_wakeLockDescriptor,
            const std::shared_ptr<ISensorsCallback>& in_sensorsCallback) override;
    ::ndk::ScopedAStatus injectSensorData(const Event& in_event) override;
    ::ndk::ScopedAStatus registerDirectChannel(const ISensors::SharedMemInfo& in_mem,
                                               int32_t* _aidl_return) override;
    ::ndk::ScopedAStatus setOperationMode(ISensors::OperationMode in_mode) override;
    ::ndk::ScopedAStatus unregisterDirectChannel(int32_t in_channelHandle) override;

  private:
    void postEvents(const std::vector<Event>& events, bool wakeup);
    void deleteEventFlagLocked() REQUIRES(mWriteLock);
    void readWakeLockFMQ();
    void updateWakeLock(int32_t eventsWritten, int32_t eventsHandled);

    ssc::Client& mClient;
    std::map<int32_t, std::shared_ptr<SscSensor>> mSensors;
    std::map<ssc::Suid, std::shared_ptr<SscSensor>> mBySuid;

    std::unique_ptr<AidlMessageQueue<Event, SynchronizedReadWrite>> mEventQueue;
    std::unique_ptr<AidlMessageQueue<int32_t, SynchronizedReadWrite>> mWakeLockQueue;
    EventFlag* mEventQueueFlag GUARDED_BY(mWriteLock) = nullptr;
    std::shared_ptr<ISensorsCallback> mCallback;
    std::mutex mWriteLock;
    std::mutex mWakeLockLock;
    uint32_t mOutstandingWakeUpEvents = 0;
    std::thread mWakeLockThread;
    std::atomic_bool mReadWakeLockQueueRun{false};
    int64_t mAutoReleaseWakeLockTime = 0;
    bool mHasWakeLock = false;
};

}  // namespace aidl::android::hardware::sensors
