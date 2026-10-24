/*
 * Sensors HAL of the Lenovo Tab P11: the sensors of the ADSP sensor hub.
 */
#define LOG_TAG "sensors.j606l"

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <log/log.h>
#include <unistd.h>

#include "Sensors.h"
#include "ssc.h"

using aidl::android::hardware::sensors::Sensors;
using namespace std::chrono_literals;

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);

    /* The hub comes up with the ADSP, possibly after us */
    ssc::Client client;
    if (!client.open(60s)) {
        ALOGE("sensor hub not found");
        return 1;
    }
    /*
     * After an ADSP restart the hub forgets every client and request: start
     * over. init restarts the service, which waits for the hub again, and
     * sensorservice reconnects and re-enables its sensors.
     */
    client.set_lost_handler([] {
        ALOGE("sensor hub restarted, exiting");
        _exit(1);
    });
    auto sensors = ndk::SharedRefBase::make<Sensors>(client);
    const std::string name = std::string() + Sensors::descriptor + "/default";
    if (AServiceManager_addService(sensors->asBinder().get(), name.c_str()) != STATUS_OK) {
        ALOGE("cannot register %s", name.c_str());
        return 1;
    }
    ABinderProcess_joinThreadPool();
    return 1;
}
