#define LOG_TAG "gnss.j606l"

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <log/log.h>

#include "Gnss.h"

using aidl::android::hardware::gnss::implementation::Gnss;

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(2);
    ABinderProcess_startThreadPool();

    auto gnss = ndk::SharedRefBase::make<Gnss>();
    const std::string instance = std::string(Gnss::descriptor) + "/default";
    binder_status_t status = AServiceManager_addService(gnss->asBinder().get(), instance.c_str());
    if (status != STATUS_OK) {
        ALOGE("cannot register %s: %d", instance.c_str(), status);
        return 1;
    }
    ABinderProcess_joinThreadPool();
    return 1;
}
