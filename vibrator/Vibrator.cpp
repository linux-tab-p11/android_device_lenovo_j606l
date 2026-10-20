/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Vibrator HAL for the PMI632 vibrator of the TB-J606L, driven by the
 * mainline pm8xxx-vibrator input device (FF_RUMBLE through ff-memless).
 */

#define LOG_TAG "vibrator.j606l"

#include <aidl/android/hardware/vibrator/BnVibrator.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cmath>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace aidl::android::hardware::vibrator {

static constexpr char kInputName[] = "pm8xxx_vib_ffmemless";

/*
 * The driver maps the rumble speed (magnitude >> 8, 0-255) linearly to
 * 1504-3544 mV. The 4.19 kernel drives the motor at a fixed 3.0 V without
 * overdrive, so keep the amplitude between ~2.0 V (speed 62, the motor
 * barely spins below) and 3.0 V (speed 187).
 */
static constexpr int kSpeedMin = 62;
static constexpr int kSpeedMax = 187;

static int openInput() {
    DIR* dir = opendir("/dev/input");
    if (!dir) return -1;
    int found = -1;
    while (dirent* e = readdir(dir)) {
        if (strncmp(e->d_name, "event", 5)) continue;
        std::string path = std::string("/dev/input/") + e->d_name;
        int fd = TEMP_FAILURE_RETRY(open(path.c_str(), O_RDWR | O_CLOEXEC));
        if (fd < 0) continue;
        char name[64] = {};
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 && !strcmp(name, kInputName)) {
            found = fd;
            break;
        }
        close(fd);
    }
    closedir(dir);
    return found;
}

class Vibrator : public BnVibrator {
  public:
    Vibrator() : mFd(openInput()) {
        if (mFd < 0) LOG(ERROR) << "no " << kInputName << " input device";
    }

    ndk::ScopedAStatus getCapabilities(int32_t* caps) override {
        *caps = IVibrator::CAP_ON_CALLBACK | IVibrator::CAP_PERFORM_CALLBACK |
                IVibrator::CAP_AMPLITUDE_CONTROL;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus off() override {
        std::lock_guard<std::mutex> lock(mMutex);
        mGeneration++;
        return status(play(false));
    }

    ndk::ScopedAStatus on(int32_t timeoutMs,
                          const std::shared_ptr<IVibratorCallback>& callback) override {
        return start({timeoutMs}, -1.0f, callback);
    }

    ndk::ScopedAStatus perform(Effect effect, EffectStrength,
                               const std::shared_ptr<IVibratorCallback>& callback,
                               int32_t* lengthMs) override {
        /*
         * Short pulses are only felt at full voltage and from ~30 ms (the 4.19
         * HAL enforces 50), and the motor needs ~150 ms to stop between two:
         * ignore the strength and play them at full amplitude.
         */
        std::vector<int32_t> pattern;
        switch (effect) {
            case Effect::TICK:
            case Effect::TEXTURE_TICK:
                pattern = {40};
                break;
            case Effect::CLICK:
                pattern = {50};
                break;
            case Effect::HEAVY_CLICK:
                pattern = {70};
                break;
            case Effect::DOUBLE_CLICK:
                pattern = {50, 150, 50};
                break;
            default:
                return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        }
        *lengthMs = 0;
        for (int32_t ms : pattern) *lengthMs += ms;
        return start(pattern, 1.0f, callback);
    }

    ndk::ScopedAStatus getSupportedEffects(std::vector<Effect>* effects) override {
        *effects = {Effect::TICK, Effect::TEXTURE_TICK, Effect::CLICK, Effect::DOUBLE_CLICK,
                    Effect::HEAVY_CLICK};
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setAmplitude(float amplitude) override {
        if (amplitude <= 0.0f || amplitude > 1.0f)
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        std::lock_guard<std::mutex> lock(mMutex);
        mAmplitude = amplitude;
        /*
         * ff-memless restarts a running effect when it is updated, with its
         * full length: upload only what is left of the vibration.
         */
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                            mEnd - std::chrono::steady_clock::now())
                            .count();
        if (mPlaying && left > 0) return status(upload(left));
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setExternalControl(bool) override { return unsupported(); }
    ndk::ScopedAStatus getCompositionDelayMax(int32_t*) override { return unsupported(); }
    ndk::ScopedAStatus getCompositionSizeMax(int32_t*) override { return unsupported(); }
    ndk::ScopedAStatus getSupportedPrimitives(std::vector<CompositePrimitive>*) override {
        return unsupported();
    }
    ndk::ScopedAStatus getPrimitiveDuration(CompositePrimitive, int32_t*) override {
        return unsupported();
    }
    ndk::ScopedAStatus compose(const std::vector<CompositeEffect>&,
                               const std::shared_ptr<IVibratorCallback>&) override {
        return unsupported();
    }
    ndk::ScopedAStatus getSupportedAlwaysOnEffects(std::vector<Effect>*) override {
        return unsupported();
    }
    ndk::ScopedAStatus alwaysOnEnable(int32_t, Effect, EffectStrength) override {
        return unsupported();
    }
    ndk::ScopedAStatus alwaysOnDisable(int32_t) override { return unsupported(); }

  private:
    static ndk::ScopedAStatus unsupported() {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    static ndk::ScopedAStatus status(bool ok) {
        return ok ? ndk::ScopedAStatus::ok()
                  : ndk::ScopedAStatus::fromExceptionCode(EX_SERVICE_SPECIFIC);
    }

    /* (Re)load the rumble effect for timeoutMs at the current amplitude. */
    bool upload(int32_t timeoutMs) {
        ff_effect e = {};
        e.type = FF_RUMBLE;
        e.id = mEffectId;
        e.replay.length = std::min<int32_t>(timeoutMs, 0xffff);
        int speed = kSpeedMin + std::lround(mAmplitude * (kSpeedMax - kSpeedMin));
        e.u.rumble.strong_magnitude = speed << 8;
        if (ioctl(mFd, EVIOCSFF, &e) < 0) {
            PLOG(ERROR) << "EVIOCSFF";
            return false;
        }
        mEffectId = e.id;
        return true;
    }

    bool play(bool on) {
        if (mFd < 0) return false;
        if (!on && !mPlaying) return true;
        if (mEffectId < 0) return false;
        input_event ev = {};
        ev.type = EV_FF;
        ev.code = mEffectId;
        ev.value = on;
        if (TEMP_FAILURE_RETRY(write(mFd, &ev, sizeof(ev))) != sizeof(ev)) {
            PLOG(ERROR) << "play";
            return false;
        }
        mPlaying = on;
        return true;
    }

    /*
     * Vibrate for pattern[0] ms, then alternate pauses and vibrations; a
     * negative amplitude keeps the one set with setAmplitude().
     */
    ndk::ScopedAStatus start(std::vector<int32_t> pattern, float amplitude,
                             const std::shared_ptr<IVibratorCallback>& callback) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mFd < 0) return status(false);
        if (pattern[0] <= 0) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        if (amplitude > 0.0f) mAmplitude = amplitude;
        if (!upload(pattern[0]) || !play(true)) return status(false);
        mEnd = std::chrono::steady_clock::now() + std::chrono::milliseconds(pattern[0]);
        uint64_t gen = ++mGeneration;
        /* ff-memless stops the motor itself after replay.length; we only track it */
        std::thread([this, gen, pattern, callback] {
            for (size_t i = 0; i < pattern.size(); i++) {
                std::this_thread::sleep_for(std::chrono::milliseconds(pattern[i]));
                std::lock_guard<std::mutex> lock(mMutex);
                if (gen != mGeneration) return;
                if (i % 2 == 0) {
                    mPlaying = false;
                } else if (i + 1 < pattern.size()) {
                    if (!upload(pattern[i + 1]) || !play(true)) return;
                    mEnd = std::chrono::steady_clock::now() +
                           std::chrono::milliseconds(pattern[i + 1]);
                }
            }
            if (callback) callback->onComplete();
        }).detach();
        return ndk::ScopedAStatus::ok();
    }

    std::mutex mMutex;
    const int mFd;
    int16_t mEffectId = -1;
    std::chrono::steady_clock::time_point mEnd;
    float mAmplitude = 1.0f;
    bool mPlaying = false;
    uint64_t mGeneration = 0;
};

}  // namespace aidl::android::hardware::vibrator

int main() {
    using aidl::android::hardware::vibrator::Vibrator;

    ABinderProcess_setThreadPoolMaxThreadCount(0);
    auto vib = ndk::SharedRefBase::make<Vibrator>();
    const std::string instance = std::string(Vibrator::descriptor) + "/default";
    CHECK_EQ(AServiceManager_addService(vib->asBinder().get(), instance.c_str()), STATUS_OK);
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
