/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Power stats HAL for the TB-J606L: one power entity per CPU, with the
 * residency of its cpuidle states (WFI, PSCI cpu-sleep). The device has no
 * energy meters, so there are no energy consumers nor meter channels:
 * batterystats estimates the energy from the power profile.
 */

#define LOG_TAG "powerstats.j606l"

#include <aidl/android/hardware/power/stats/BnPowerStats.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <algorithm>

#include "CpuIdle.h"

namespace aidl::android::hardware::power::stats {

using j606l::powerstats::readCpuIdle;

static constexpr char kCpuRoot[] = "/sys/devices/system/cpu";

class PowerStats : public BnPowerStats {
  public:
    PowerStats() {
        /* The CPUs and their states do not change: describe them once */
        for (const auto& cpu : readCpuIdle(kCpuRoot)) {
            PowerEntity e;
            e.id = cpu.index;
            e.name = "CPU" + std::to_string(cpu.index);
            for (size_t i = 0; i < cpu.states.size(); i++)
                e.states.push_back({.id = int(i), .name = cpu.states[i].name});
            mEntities.push_back(e);
        }
        LOG(INFO) << mEntities.size() << " CPUs with idle states";
    }

    ndk::ScopedAStatus getPowerEntityInfo(std::vector<PowerEntity>* _aidl_return) override {
        *_aidl_return = mEntities;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getStateResidency(const std::vector<int32_t>& ids,
                                         std::vector<StateResidencyResult>* _aidl_return) override {
        _aidl_return->clear();
        for (const auto& cpu : readCpuIdle(kCpuRoot)) {
            if (!ids.empty() && std::find(ids.begin(), ids.end(), cpu.index) == ids.end())
                continue;
            StateResidencyResult r;
            r.id = cpu.index;
            for (size_t i = 0; i < cpu.states.size(); i++) {
                StateResidency s;
                s.id = int(i);
                s.totalTimeInStateMs = int64_t(cpu.states[i].timeUs / 1000);
                s.totalStateEntryCount = int64_t(cpu.states[i].usage);
                s.lastEntryTimestampMs = 0; /* not in cpuidle */
                r.stateResidencyData.push_back(s);
            }
            _aidl_return->push_back(r);
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getEnergyConsumerInfo(std::vector<EnergyConsumer>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getEnergyConsumed(const std::vector<int32_t>&,
                                         std::vector<EnergyConsumerResult>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getEnergyMeterInfo(std::vector<Channel>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus readEnergyMeter(const std::vector<int32_t>&,
                                       std::vector<EnergyMeasurement>* _aidl_return) override {
        _aidl_return->clear();
        return ndk::ScopedAStatus::ok();
    }

  private:
    std::vector<PowerEntity> mEntities;
};

}  // namespace aidl::android::hardware::power::stats

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);
    auto stats = ndk::SharedRefBase::make<aidl::android::hardware::power::stats::PowerStats>();
    const std::string instance =
            std::string(aidl::android::hardware::power::stats::PowerStats::descriptor) + "/default";
    CHECK_EQ(AServiceManager_addService(stats->asBinder().get(), instance.c_str()), STATUS_OK);
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
