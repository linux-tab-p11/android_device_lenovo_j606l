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
#define LOG_TAG "sensors.j606l"

#include "Sensors.h"

#include <log/log.h>
#include <algorithm>
#include <optional>
#include <thread>
#include <utils/SystemClock.h>

using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::ndk::ScopedAStatus;

namespace aidl::android::hardware::sensors {

namespace {

struct Found {
    ssc::Suid suid;
    ssc::Attributes attrs;
};

/* The hub sensor for a description, if the hub has one */
bool findSensor(ssc::Client& client, const SscSensorDesc& desc, Found& out) {
    for (const auto& suid : client.lookup(desc.sscType)) {
        ssc::Attributes attrs;
        if (!client.attributes(suid, attrs)) continue;
        int64_t stream = ssc::STREAM_CONTINUOUS;
        auto it = attrs.find(ssc::ATTR_STREAM_TYPE);
        if (it != attrs.end() && !it->second.empty()) stream = it->second[0].i;
        if (desc.streamType >= 0 && stream != desc.streamType) continue;
        out = {suid, attrs};
        return true;
    }
    return false;
}

}  // namespace

/*
 * sensorservice requires the same sensors with the same handles when it
 * reconnects to a restarted HAL, and aborts otherwise. Each sensor takes the
 * handle of its place in the description table, and the hub is asked until
 * it reports sensors and the set stays the same for 3 seconds: after an ADSP
 * restart the hub starts empty and its sensors come back one by one.
 */
Sensors::Sensors(ssc::Client& client) : mClient(client) {
    const auto& descs = sscSensorDescs();
    std::vector<std::optional<Found>> found;
    std::vector<bool> present, previous;
    int stable = 0;
    for (int attempt = 0; attempt < 30; attempt++) {
        if (attempt > 0) std::this_thread::sleep_for(std::chrono::seconds(1));
        found.assign(descs.size(), std::nullopt);
        present.assign(descs.size(), false);
        for (size_t i = 0; i < descs.size(); i++) {
            Found f;
            if (findSensor(mClient, descs[i], f)) {
                found[i] = f;
                present[i] = true;
            }
        }
        bool any = std::find(present.begin(), present.end(), true) != present.end();
        stable = (any && present == previous) ? stable + 1 : 0;
        if (stable >= 3) break;
        previous = present;
    }

    for (size_t i = 0; i < descs.size(); i++) {
        const auto& desc = descs[i];
        if (!found[i]) {
            ALOGW("no hub sensor for %s", desc.sscType);
            continue;
        }
        const int32_t handle = static_cast<int32_t>(i) + 1;
        auto chosen = std::make_shared<SscSensor>(
                handle, desc, found[i]->suid, found[i]->attrs, mClient,
                [this](const std::vector<Event>& ev, bool wakeup) { postEvents(ev, wakeup); });
        ALOGI("handle %d: %s (%s) %s", handle, chosen->info().name.c_str(), desc.sscType,
              chosen->suid().str().c_str());
        mSensors[handle] = chosen;
        mBySuid[chosen->suid()] = chosen;
    }
    /* mBySuid does not change from here on */
    mClient.set_handler([this](const ssc::Event& e) {
        auto it = mBySuid.find(e.suid);
        if (it != mBySuid.end()) it->second->handle(e);
    });
}

Sensors::~Sensors() {
    mClient.set_handler(nullptr);
    {
        std::lock_guard<std::mutex> lock(mWriteLock);
        deleteEventFlagLocked();
    }
    mReadWakeLockQueueRun = false;
    if (mWakeLockThread.joinable()) mWakeLockThread.join();
}

ScopedAStatus Sensors::activate(int32_t in_sensorHandle, bool in_enabled) {
    auto sensor = mSensors.find(in_sensorHandle);
    if (sensor == mSensors.end()) return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    sensor->second->activate(in_enabled);
    return ScopedAStatus::ok();
}

ScopedAStatus Sensors::batch(int32_t in_sensorHandle, int64_t in_samplingPeriodNs,
                             int64_t /* in_maxReportLatencyNs */) {
    auto sensor = mSensors.find(in_sensorHandle);
    if (sensor == mSensors.end()) return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    sensor->second->batch(in_samplingPeriodNs);
    return ScopedAStatus::ok();
}

ScopedAStatus Sensors::configDirectReport(int32_t, int32_t, ISensors::RateLevel,
                                          int32_t* _aidl_return) {
    *_aidl_return = EX_UNSUPPORTED_OPERATION;
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ScopedAStatus Sensors::flush(int32_t in_sensorHandle) {
    auto sensor = mSensors.find(in_sensorHandle);
    if (sensor == mSensors.end()) return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    return sensor->second->flush();
}

ScopedAStatus Sensors::getSensorsList(std::vector<SensorInfo>* _aidl_return) {
    for (const auto& sensor : mSensors) _aidl_return->push_back(sensor.second->info());
    return ScopedAStatus::ok();
}

ScopedAStatus Sensors::initialize(
        const MQDescriptor<Event, SynchronizedReadWrite>& in_eventQueueDescriptor,
        const MQDescriptor<int32_t, SynchronizedReadWrite>& in_wakeLockDescriptor,
        const std::shared_ptr<ISensorsCallback>& in_sensorsCallback) {
    ALOGI("Sensors initializing");
    ScopedAStatus result = ScopedAStatus::ok();

    for (auto& sensor : mSensors) sensor.second->activate(false);

    if (mReadWakeLockQueueRun.load()) {
        mReadWakeLockQueueRun = false;
        mWakeLockThread.join();
    }

    mCallback = in_sensorsCallback;
    {
        std::lock_guard<std::mutex> lock(mWriteLock);
        mEventQueue = std::make_unique<AidlMessageQueue<Event, SynchronizedReadWrite>>(
                in_eventQueueDescriptor, true /* resetPointers */);
        deleteEventFlagLocked();
        if (EventFlag::createEventFlag(mEventQueue->getEventFlagWord(), &mEventQueueFlag) != OK)
            result = ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        mWakeLockQueue = std::make_unique<AidlMessageQueue<int32_t, SynchronizedReadWrite>>(
                in_wakeLockDescriptor, true /* resetPointers */);
        if (!mCallback || !mEventQueue || !mWakeLockQueue || mEventQueueFlag == nullptr)
            result = ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    mReadWakeLockQueueRun = true;
    mWakeLockThread = std::thread([this] { readWakeLockFMQ(); });
    return result;
}

ScopedAStatus Sensors::injectSensorData(const Event& /* in_event */) {
    return ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(ERROR_BAD_VALUE));
}

ScopedAStatus Sensors::registerDirectChannel(const ISensors::SharedMemInfo&, int32_t* _aidl_return) {
    *_aidl_return = EX_UNSUPPORTED_OPERATION;
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ScopedAStatus Sensors::setOperationMode(OperationMode in_mode) {
    /* No sensor supports data injection */
    if (in_mode != OperationMode::NORMAL)
        return ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(ERROR_BAD_VALUE));
    for (auto& sensor : mSensors) sensor.second->setOperationMode(in_mode);
    return ScopedAStatus::ok();
}

ScopedAStatus Sensors::unregisterDirectChannel(int32_t) {
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

void Sensors::postEvents(const std::vector<Event>& events, bool wakeup) {
    std::lock_guard<std::mutex> lock(mWriteLock);
    if (mEventQueue == nullptr || events.empty()) return;
    if (!mEventQueue->write(&events.front(), events.size())) {
        ALOGW("event queue full, %zu events dropped", events.size());
        return;
    }
    /* Don't take the wake lock if the receiver can't be woken */
    if (mEventQueueFlag == nullptr) return;
    mEventQueueFlag->wake(static_cast<uint32_t>(BnSensors::EVENT_QUEUE_FLAG_BITS_READ_AND_PROCESS));
    if (wakeup) updateWakeLock(events.size(), 0);
}

void Sensors::deleteEventFlagLocked() {
    if (mEventQueueFlag != nullptr) {
        status_t status = EventFlag::deleteEventFlag(&mEventQueueFlag);
        if (status != OK) ALOGI("Failed to delete event flag: %d", status);
    }
}

void Sensors::readWakeLockFMQ() {
    while (mReadWakeLockQueueRun.load()) {
        constexpr int64_t kReadTimeoutNs = 500 * 1000 * 1000;
        int32_t eventsHandled = 0;
        /* time out to release a wake lock held for too long */
        mWakeLockQueue->readBlocking(&eventsHandled, 1, 0,
                                     static_cast<uint32_t>(WAKE_LOCK_QUEUE_FLAG_BITS_DATA_WRITTEN),
                                     kReadTimeoutNs);
        updateWakeLock(0, eventsHandled);
    }
}

/* Hold a wake lock while WAKE_UP events are not handled by the framework */
void Sensors::updateWakeLock(int32_t eventsWritten, int32_t eventsHandled) {
    std::lock_guard<std::mutex> lock(mWakeLockLock);
    int32_t newVal = int32_t(mOutstandingWakeUpEvents) + eventsWritten - eventsHandled;
    mOutstandingWakeUpEvents = newVal < 0 ? 0 : newVal;

    if (eventsWritten > 0)
        mAutoReleaseWakeLockTime = ::android::uptimeMillis() +
                                   static_cast<uint32_t>(WAKE_LOCK_TIMEOUT_SECONDS) * 1000;

    if (!mHasWakeLock && mOutstandingWakeUpEvents > 0 &&
        acquire_wake_lock(PARTIAL_WAKE_LOCK, kWakeLockName) == 0) {
        mHasWakeLock = true;
    } else if (mHasWakeLock) {
        if (::android::uptimeMillis() > mAutoReleaseWakeLockTime) {
            ALOGD("No events read from wake lock FMQ for %d seconds, auto releasing wake lock",
                  WAKE_LOCK_TIMEOUT_SECONDS);
            mOutstandingWakeUpEvents = 0;
        }
        if (mOutstandingWakeUpEvents == 0 && release_wake_lock(kWakeLockName) == 0)
            mHasWakeLock = false;
    }
}

}  // namespace aidl::android::hardware::sensors
