/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Dumpstate HAL for the TB-J606L: the board's part of a bug report
 * (dumpstate_board.txt), with the state of the hardware the mainline kernel
 * exposes in sysfs.
 */

#define LOG_TAG "dumpstate.j606l"

#include <aidl/android/hardware/dumpstate/BnDumpstateDevice.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <atomic>

#include "SysfsDump.h"

namespace aidl::android::hardware::dumpstate {

using j606l::dumpstate::dumpDirs;
using j606l::dumpstate::dumpFile;

class Dumpstate : public BnDumpstateDevice {
    ndk::ScopedAStatus dumpstateBoard(const std::vector<ndk::ScopedFileDescriptor>& fds,
                                      IDumpstateDevice::DumpstateMode mode,
                                      int64_t /* timeoutMillis */) override {
        if (fds.empty() || fds[0].get() < 0)
            return ndk::ScopedAStatus::fromExceptionCodeWithMessage(EX_ILLEGAL_ARGUMENT,
                                                                    "No file descriptor");
        if (mode != DumpstateMode::FULL && mode != DumpstateMode::DEFAULT &&
            mode != DumpstateMode::INTERACTIVE)
            return ndk::ScopedAStatus::fromServiceSpecificErrorWithMessage(
                    ERROR_UNSUPPORTED_MODE, "Unsupported mode");
        int fd = fds[0].get();

        dumpDirs(fd, "Remote processors", "/sys/class/remoteproc/remoteproc*",
                 {"name", "state", "firmware"});
        dumpDirs(fd, "Thermal zones", "/sys/class/thermal/thermal_zone*",
                 {"type", "temp", "policy"});
        dumpDirs(fd, "Cooling devices", "/sys/class/thermal/cooling_device*",
                 {"type", "cur_state", "max_state"});
        dumpDirs(fd, "Power supplies", "/sys/class/power_supply/*", {"uevent*"});
        dumpDirs(fd, "Type-C ports", "/sys/class/typec/port*",
                 {"data_role", "power_role", "port_type", "power_operation_mode",
                  "orientation"});
        dumpDirs(fd, "Suspend statistics", "/sys/power/suspend_stats",
                 {"success", "fail", "failed_suspend", "failed_resume", "last_failed_dev",
                  "last_failed_errno", "last_failed_step", "last_hw_sleep",
                  "total_hw_sleep", "max_hw_sleep"});
        dumpDirs(fd, "Last wakeup", "/sys/kernel/wakeup_reasons",
                 {"last_resume_reason*", "last_suspend_time"});
        dumpDirs(fd, "Wakeup sources", "/sys/class/wakeup/wakeup*",
                 {"name", "active_count", "event_count", "wakeup_count", "expire_count",
                  "active_time_ms", "total_time_ms", "max_time_ms", "last_change_ms",
                  "prevent_suspend_time_ms"});
        dumpDirs(fd, "CPU frequencies", "/sys/devices/system/cpu/cpufreq/policy*",
                 {"related_cpus", "scaling_cur_freq", "scaling_min_freq", "scaling_max_freq",
                  "scaling_governor"});
        dumpDirs(fd, "CPU time in state", "/sys/devices/system/cpu/cpufreq/policy*/stats",
                 {"time_in_state*", "total_trans"});
        dumpDirs(fd, "CPU idle states", "/sys/devices/system/cpu/cpu*/cpuidle/state*",
                 {"name", "time", "usage", "rejected"});
        dumpDirs(fd, "GPU frequency", "/sys/class/devfreq/5900000.gpu",
                 {"name", "governor", "cur_freq", "min_freq", "max_freq", "trans_stat*"});
        dumpFile(fd, "Interrupts", "/proc/interrupts");
        if (mVerbose) dumpFile(fd, "Memory", "/proc/meminfo");
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getVerboseLoggingEnabled(bool* _aidl_return) override {
        *_aidl_return = mVerbose;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setVerboseLoggingEnabled(bool enable) override {
        mVerbose = enable;
        return ndk::ScopedAStatus::ok();
    }

    std::atomic<bool> mVerbose = false;
};

}  // namespace aidl::android::hardware::dumpstate

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);
    auto dumpstate = ndk::SharedRefBase::make<aidl::android::hardware::dumpstate::Dumpstate>();
    const std::string instance =
            std::string(aidl::android::hardware::dumpstate::Dumpstate::descriptor) + "/default";
    CHECK_EQ(AServiceManager_addService(dumpstate->asBinder().get(), instance.c_str()), STATUS_OK);
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
