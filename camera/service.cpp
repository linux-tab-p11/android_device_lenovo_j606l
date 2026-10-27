/*
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "camera.provider.j606l"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include "Camera3Provider.h"

static constexpr char kModulePath[] = "/vendor/lib64/hw/camera.libcamera_j606l.so";

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(6);
    ABinderProcess_startThreadPool();

    auto provider = ndk::SharedRefBase::make<j606l::camera::Camera3Provider>();
    if (!provider->initialize(kModulePath)) LOG(ERROR) << "no cameras";

    const std::string instance =
            std::string(j606l::camera::Camera3Provider::descriptor) + "/internal/0";
    CHECK_EQ(AServiceManager_addService(provider->asBinder().get(), instance.c_str()), STATUS_OK);
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
