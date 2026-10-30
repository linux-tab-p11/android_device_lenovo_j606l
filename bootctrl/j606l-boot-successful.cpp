// SPDX-License-Identifier: Apache-2.0
/*
 * j606l-boot-successful: mark the current slot as successfully booted through
 * the boot control HAL, once Android has finished booting.
 *
 * This is the job of update_verifier, which is only built with A/B updates
 * (AB_OTA_UPDATER). Without it the bootloader keeps counting down the retries
 * of slot B after every flash of boot_b and, when they run out, switches to
 * slot A.
 */

#include <aidl/android/hardware/boot/IBootControl.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>

using aidl::android::hardware::boot::IBootControl;

int main() {
    android::base::InitLogging(nullptr, android::base::LogdLogger(android::base::SYSTEM));

    const std::string name = std::string(IBootControl::descriptor) + "/default";
    auto boot = IBootControl::fromBinder(ndk::SpAIBinder(AServiceManager_waitForService(name.c_str())));
    if (!boot) {
        LOG(ERROR) << "no " << name;
        return 1;
    }

    int32_t slot;
    bool marked;
    if (!boot->getCurrentSlot(&slot).isOk() || !boot->isSlotMarkedSuccessful(slot, &marked).isOk()) {
        LOG(ERROR) << "cannot read the state of the current slot";
        return 1;
    }
    if (marked) {
        LOG(INFO) << "slot " << slot << " already marked successful";
        return 0;
    }
    auto status = boot->markBootSuccessful();
    if (!status.isOk()) {
        LOG(ERROR) << "markBootSuccessful failed: " << status.getDescription();
        return 1;
    }
    LOG(INFO) << "slot " << slot << " marked successful";
    return 0;
}
