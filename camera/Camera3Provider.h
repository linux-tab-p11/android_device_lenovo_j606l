/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * AIDL camera provider for camera3 HAL modules (camera_module_t), such as
 * libcamera's Android HAL: AOSP only keeps HIDL wrappers for those, and the
 * framework compatibility matrix wants the AIDL provider.
 */

#pragma once

#include <aidl/android/hardware/camera/device/BnCameraDevice.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceSession.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceCallback.h>
#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>
#include <aidl/android/hardware/camera/provider/ICameraProviderCallback.h>

#include <CameraModule.h>
#include <HandleImporter.h>
#include <hardware/camera3.h>

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace j606l::camera {

using ::aidl::android::hardware::camera::common::CameraResourceCost;
using ::aidl::android::hardware::camera::common::VendorTagSection;
using ::aidl::android::hardware::camera::device::BufferCache;
using ::aidl::android::hardware::camera::device::CameraMetadata;
using ::aidl::android::hardware::camera::device::CameraOfflineSessionInfo;
using ::aidl::android::hardware::camera::device::CaptureRequest;
using ::aidl::android::hardware::camera::device::HalStream;
using ::aidl::android::hardware::camera::device::ICameraDeviceCallback;
using ::aidl::android::hardware::camera::device::ICameraDeviceSession;
using ::aidl::android::hardware::camera::device::ICameraInjectionSession;
using ::aidl::android::hardware::camera::device::ICameraOfflineSession;
using ::aidl::android::hardware::camera::device::RequestTemplate;
using ::aidl::android::hardware::camera::device::StreamConfiguration;
using ::aidl::android::hardware::camera::provider::CameraIdAndStreamCombination;
using ::aidl::android::hardware::camera::provider::ConcurrentCameraIdCombination;
using ::aidl::android::hardware::camera::provider::ICameraProviderCallback;
using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using ::android::hardware::camera::common::helper::CameraModule;
using ::android::hardware::camera::common::helper::HandleImporter;

/* An open camera3 device: AIDL session calls to camera3_device_ops */
class Camera3Session : public ::aidl::android::hardware::camera::device::BnCameraDeviceSession,
                       private camera3_callback_ops_t {
  public:
    Camera3Session(camera3_device_t* device, std::shared_ptr<ICameraDeviceCallback> callback,
                   std::function<void()> onClose);
    ~Camera3Session() override;

    bool initialize();
    bool closed() {
        std::lock_guard<std::mutex> l(mLock);
        return mClosed;
    }

    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus configureStreams(const StreamConfiguration& config,
                                        std::vector<HalStream>* halStreams) override;
    ndk::ScopedAStatus constructDefaultRequestSettings(RequestTemplate type,
                                                       CameraMetadata* settings) override;
    ndk::ScopedAStatus flush() override;
    ndk::ScopedAStatus getCaptureRequestMetadataQueue(
            MQDescriptor<int8_t, SynchronizedReadWrite>* queue) override;
    ndk::ScopedAStatus getCaptureResultMetadataQueue(
            MQDescriptor<int8_t, SynchronizedReadWrite>* queue) override;
    ndk::ScopedAStatus isReconfigurationRequired(const CameraMetadata& oldParams,
                                                 const CameraMetadata& newParams,
                                                 bool* required) override;
    ndk::ScopedAStatus processCaptureRequest(const std::vector<CaptureRequest>& requests,
                                             const std::vector<BufferCache>& cachesToRemove,
                                             int32_t* numProcessed) override;
    ndk::ScopedAStatus signalStreamFlush(const std::vector<int32_t>& streamIds,
                                         int32_t streamConfigCounter) override;
    ndk::ScopedAStatus switchToOffline(const std::vector<int32_t>& streamsToKeep,
                                       CameraOfflineSessionInfo* info,
                                       std::shared_ptr<ICameraOfflineSession>* session) override;
    ndk::ScopedAStatus repeatingRequestEnd(int32_t frameNumber,
                                           const std::vector<int32_t>& streamIds) override;

  private:
    static void sProcessCaptureResult(const camera3_callback_ops_t* ops,
                                      const camera3_capture_result_t* result);
    static void sNotify(const camera3_callback_ops_t* ops, const camera3_notify_msg_t* msg);
    void processCaptureResult(const camera3_capture_result_t* result);
    void notify(const camera3_notify_msg_t* msg);

    /* The imported buffer of (stream, bufferId), importing the handle if new */
    buffer_handle_t* importBuffer(int32_t streamId, int64_t bufferId,
                                  const ::aidl::android::hardware::common::NativeHandle& handle);
    void freeBuffersLocked(int32_t streamId);
    int32_t streamId(const camera3_stream_t* stream) const;
    void closeLocked();

    camera3_device_t* mDevice;
    std::shared_ptr<ICameraDeviceCallback> mCallback;
    std::function<void()> mOnClose;
    HandleImporter mImporter;

    std::mutex mLock;
    bool mClosed = false;
    /* std::map: the HAL keeps pointers to the streams and to the handles */
    std::map<int32_t, camera3_stream_t> mStreams;
    std::map<std::pair<int32_t, int64_t>, buffer_handle_t> mBuffers;
    std::map<const native_handle_t*, std::pair<int32_t, int64_t>> mBufferIds;
};

class Camera3Device : public ::aidl::android::hardware::camera::device::BnCameraDevice {
  public:
    Camera3Device(::android::sp<CameraModule> module, int id, std::string name);

    ndk::ScopedAStatus getCameraCharacteristics(CameraMetadata* chars) override;
    ndk::ScopedAStatus getPhysicalCameraCharacteristics(const std::string& id,
                                                        CameraMetadata* chars) override;
    ndk::ScopedAStatus getResourceCost(CameraResourceCost* cost) override;
    ndk::ScopedAStatus isStreamCombinationSupported(const StreamConfiguration& streams,
                                                    bool* supported) override;
    ndk::ScopedAStatus open(const std::shared_ptr<ICameraDeviceCallback>& callback,
                            std::shared_ptr<ICameraDeviceSession>* session) override;
    ndk::ScopedAStatus openInjectionSession(
            const std::shared_ptr<ICameraDeviceCallback>& callback,
            std::shared_ptr<ICameraInjectionSession>* session) override;
    ndk::ScopedAStatus setTorchMode(bool on) override;
    ndk::ScopedAStatus turnOnTorchWithStrengthLevel(int32_t strength) override;
    ndk::ScopedAStatus getTorchStrengthLevel(int32_t* strength) override;

  private:
    ::android::sp<CameraModule> mModule;
    int mId;
    std::string mName;
    std::mutex mLock;
    std::weak_ptr<Camera3Session> mSession;
};

class Camera3Provider : public ::aidl::android::hardware::camera::provider::BnCameraProvider,
                        private camera_module_callbacks_t {
  public:
    /* Load the camera3 module at path; false if it cannot be used */
    bool initialize(const char* path);

    ndk::ScopedAStatus setCallback(const std::shared_ptr<ICameraProviderCallback>& cb) override;
    ndk::ScopedAStatus getVendorTags(std::vector<VendorTagSection>* tags) override;
    ndk::ScopedAStatus getCameraIdList(std::vector<std::string>* ids) override;
    ndk::ScopedAStatus getCameraDeviceInterface(
            const std::string& name,
            std::shared_ptr<::aidl::android::hardware::camera::device::ICameraDevice>* device)
            override;
    ndk::ScopedAStatus notifyDeviceStateChange(int64_t state) override;
    ndk::ScopedAStatus getConcurrentCameraIds(
            std::vector<ConcurrentCameraIdCombination>* ids) override;
    ndk::ScopedAStatus isConcurrentStreamCombinationSupported(
            const std::vector<CameraIdAndStreamCombination>& configs, bool* supported) override;

    /* "device@1.1/internal/<id>" */
    static std::string deviceName(int id);
    static int idFromName(const std::string& name);

  private:
    static void sCameraDeviceStatusChange(const camera_module_callbacks_t* cb, int id, int status);
    static void sTorchModeStatusChange(const camera_module_callbacks_t* cb, const char* id,
                                       int status);

    ::android::sp<CameraModule> mModule;
    std::mutex mLock;
    std::shared_ptr<ICameraProviderCallback> mCallback;
    std::map<int, std::shared_ptr<Camera3Device>> mDevices;
};

}  // namespace j606l::camera
