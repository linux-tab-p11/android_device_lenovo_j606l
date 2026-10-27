/*
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "camera.provider.j606l"

#include "Camera3Provider.h"

#include <aidl/android/hardware/camera/common/CameraDeviceStatus.h>
#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/common/TorchModeStatus.h>
#include <aidl/android/hardware/camera/device/BufferStatus.h>
#include <aidl/android/hardware/camera/device/CaptureResult.h>
#include <aidl/android/hardware/camera/device/ErrorCode.h>
#include <aidl/android/hardware/camera/device/ErrorMsg.h>
#include <aidl/android/hardware/camera/device/NotifyMsg.h>
#include <aidl/android/hardware/camera/device/ShutterMsg.h>
#include <aidl/android/hardware/camera/device/StreamBuffer.h>
#include <aidl/android/hardware/camera/device/StreamType.h>

#include <aidlcommonsupport/NativeHandle.h>
#include <android-base/logging.h>
#include <cutils/native_handle.h>
#include <system/camera_metadata.h>

#include <dlfcn.h>
#include <unistd.h>

namespace j606l::camera {

using ::aidl::android::hardware::camera::common::CameraDeviceStatus;
using ::aidl::android::hardware::camera::common::Status;
using ::aidl::android::hardware::camera::common::TorchModeStatus;
using ::aidl::android::hardware::camera::device::BufferStatus;
using ::aidl::android::hardware::camera::device::CaptureResult;
using ::aidl::android::hardware::camera::device::ErrorCode;
using ::aidl::android::hardware::camera::device::ErrorMsg;
using ::aidl::android::hardware::camera::device::NotifyMsg;
using ::aidl::android::hardware::camera::device::ShutterMsg;
using ::aidl::android::hardware::camera::device::StreamBuffer;
using ::aidl::android::hardware::camera::device::StreamType;
using ::aidl::android::hardware::common::NativeHandle;
using ::aidl::android::hardware::graphics::common::BufferUsage;
using ::aidl::android::hardware::graphics::common::Dataspace;
using ::aidl::android::hardware::graphics::common::PixelFormat;

namespace {

ndk::ScopedAStatus fromStatus(Status status) {
    return status == Status::OK
                   ? ndk::ScopedAStatus::ok()
                   : ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(status));
}

ndk::ScopedAStatus fromErrno(int err) {
    switch (err) {
        case 0:
            return ndk::ScopedAStatus::ok();
        case -EINVAL:
            return fromStatus(Status::ILLEGAL_ARGUMENT);
        case -EBUSY:
            return fromStatus(Status::CAMERA_IN_USE);
        case -EUSERS:
            return fromStatus(Status::MAX_CAMERAS_IN_USE);
        case -ENODEV:
            return fromStatus(Status::CAMERA_DISCONNECTED);
        case -ENOSYS:
            return fromStatus(Status::OPERATION_NOT_SUPPORTED);
        default:
            return fromStatus(Status::INTERNAL_ERROR);
    }
}

void toAidl(const camera_metadata_t* src, CameraMetadata* dst) {
    dst->metadata.clear();
    if (!src) return;
    size_t size = get_camera_metadata_size(src);
    const uint8_t* p = reinterpret_cast<const uint8_t*>(src);
    dst->metadata.assign(p, p + size);
}

/* A camera_metadata_t view of the AIDL bytes; nullptr if empty or invalid */
const camera_metadata_t* fromAidl(const CameraMetadata& src) {
    if (src.metadata.empty()) return nullptr;
    auto* m = reinterpret_cast<const camera_metadata_t*>(src.metadata.data());
    size_t expected = src.metadata.size();
    if (validate_camera_metadata_structure(m, &expected) != 0) {
        LOG(ERROR) << "invalid camera metadata";
        return nullptr;
    }
    return m;
}

/* A sync fence fd as a NativeHandle with one fd (empty if none) */
NativeHandle fenceToAidl(int fd) {
    NativeHandle h;
    if (fd < 0) return h;
    h.fds.emplace_back(fd);  /* takes ownership */
    return h;
}

}  // namespace

/* ------------------------------------------------------------------------ */
/* Session                                                                  */
/* ------------------------------------------------------------------------ */

Camera3Session::Camera3Session(camera3_device_t* device,
                               std::shared_ptr<ICameraDeviceCallback> callback,
                               std::function<void()> onClose)
    : mDevice(device), mCallback(std::move(callback)), mOnClose(std::move(onClose)) {
    camera3_callback_ops_t::process_capture_result = sProcessCaptureResult;
    camera3_callback_ops_t::notify = sNotify;
}

Camera3Session::~Camera3Session() {
    std::lock_guard<std::mutex> l(mLock);
    closeLocked();
}

bool Camera3Session::initialize() {
    int ret = mDevice->ops->initialize(mDevice, this);
    if (ret) {
        LOG(ERROR) << "camera3 initialize failed: " << ret;
        return false;
    }
    return true;
}

void Camera3Session::closeLocked() {
    if (mClosed) return;
    mClosed = true;
    mDevice->common.close(&mDevice->common);
    for (auto& [key, handle] : mBuffers) mImporter.freeBuffer(handle);
    mBuffers.clear();
    mBufferIds.clear();
    if (mOnClose) mOnClose();
}

ndk::ScopedAStatus Camera3Session::close() {
    /* The HAL may still call back while closing: not under the lock */
    camera3_device_t* device = nullptr;
    {
        std::lock_guard<std::mutex> l(mLock);
        if (mClosed) return ndk::ScopedAStatus::ok();
        device = mDevice;
    }
    device->ops->flush(device);
    std::lock_guard<std::mutex> l(mLock);
    closeLocked();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Session::configureStreams(const StreamConfiguration& config,
                                                    std::vector<HalStream>* halStreams) {
    std::lock_guard<std::mutex> l(mLock);
    if (mClosed) return fromStatus(Status::INTERNAL_ERROR);

    /* Streams no longer configured lose their buffers */
    std::map<int32_t, bool> keep;
    for (const auto& s : config.streams) keep[s.id] = true;
    for (auto it = mStreams.begin(); it != mStreams.end();) {
        if (!keep.count(it->first)) {
            freeBuffersLocked(it->first);
            it = mStreams.erase(it);
        } else {
            ++it;
        }
    }

    std::vector<camera3_stream_t*> streams;
    for (const auto& s : config.streams) {
        camera3_stream_t& st = mStreams[s.id];
        st = {};
        st.stream_type = s.streamType == StreamType::INPUT ? CAMERA3_STREAM_INPUT
                                                           : CAMERA3_STREAM_OUTPUT;
        st.width = s.width;
        st.height = s.height;
        st.format = static_cast<int>(s.format);
        st.usage = static_cast<uint32_t>(s.usage);
        st.data_space = static_cast<android_dataspace_t>(s.dataSpace);
        st.rotation = static_cast<int>(s.rotation);
        st.physical_camera_id = "";
        streams.push_back(&st);
    }

    camera3_stream_configuration_t c = {};
    c.num_streams = streams.size();
    c.streams = streams.data();
    c.operation_mode = static_cast<uint32_t>(config.operationMode);
    c.session_parameters = fromAidl(config.sessionParams);

    int ret = mDevice->ops->configure_streams(mDevice, &c);
    if (ret) {
        LOG(ERROR) << "configure_streams failed: " << ret;
        return fromErrno(ret);
    }

    halStreams->clear();
    for (const auto& s : config.streams) {
        const camera3_stream_t& st = mStreams[s.id];
        HalStream h;
        h.id = s.id;
        h.overrideFormat = static_cast<PixelFormat>(st.format);
        if (st.stream_type == CAMERA3_STREAM_OUTPUT) {
            h.producerUsage = static_cast<BufferUsage>(st.usage);
            h.consumerUsage = static_cast<BufferUsage>(0);
        } else {
            h.producerUsage = static_cast<BufferUsage>(0);
            h.consumerUsage = static_cast<BufferUsage>(st.usage);
        }
        h.maxBuffers = st.max_buffers;
        h.overrideDataSpace = static_cast<Dataspace>(st.data_space);
        h.physicalCameraId = "";
        h.supportOffline = false;
        halStreams->push_back(h);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Session::constructDefaultRequestSettings(RequestTemplate type,
                                                                   CameraMetadata* settings) {
    std::lock_guard<std::mutex> l(mLock);
    if (mClosed) return fromStatus(Status::INTERNAL_ERROR);
    const camera_metadata_t* m =
            mDevice->ops->construct_default_request_settings(mDevice, static_cast<int>(type));
    if (!m) return fromStatus(Status::ILLEGAL_ARGUMENT);
    toAidl(m, settings);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Session::flush() {
    camera3_device_t* device;
    {
        std::lock_guard<std::mutex> l(mLock);
        if (mClosed) return ndk::ScopedAStatus::ok();
        device = mDevice;
    }
    /* Not under the lock: the HAL returns the pending requests meanwhile */
    return fromErrno(device->ops->flush(device));
}

/* No metadata queues: settings and results travel inline */
ndk::ScopedAStatus Camera3Session::getCaptureRequestMetadataQueue(
        MQDescriptor<int8_t, SynchronizedReadWrite>* queue) {
    *queue = {};
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Session::getCaptureResultMetadataQueue(
        MQDescriptor<int8_t, SynchronizedReadWrite>* queue) {
    *queue = {};
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Session::isReconfigurationRequired(const CameraMetadata&,
                                                             const CameraMetadata&,
                                                             bool* required) {
    *required = true;
    return ndk::ScopedAStatus::ok();
}

buffer_handle_t* Camera3Session::importBuffer(int32_t streamId, int64_t bufferId,
                                              const NativeHandle& handle) {
    auto key = std::make_pair(streamId, bufferId);
    auto it = mBuffers.find(key);
    if (it != mBuffers.end()) return &it->second;

    if (handle.fds.empty()) {
        LOG(ERROR) << "buffer " << bufferId << " of stream " << streamId << " not cached";
        return nullptr;
    }
    native_handle_t* raw = ::android::dupFromAidl(handle);
    buffer_handle_t imported = raw;
    bool ok = mImporter.importBuffer(imported);
    native_handle_close(raw);
    native_handle_delete(raw);
    if (!ok || !imported) {
        LOG(ERROR) << "cannot import buffer " << bufferId << " of stream " << streamId;
        return nullptr;
    }
    auto [ins, inserted] = mBuffers.emplace(key, imported);
    mBufferIds[imported] = key;
    return &ins->second;
}

void Camera3Session::freeBuffersLocked(int32_t streamId) {
    for (auto it = mBuffers.begin(); it != mBuffers.end();) {
        if (it->first.first == streamId) {
            mBufferIds.erase(it->second);
            mImporter.freeBuffer(it->second);
            it = mBuffers.erase(it);
        } else {
            ++it;
        }
    }
}

int32_t Camera3Session::streamId(const camera3_stream_t* stream) const {
    for (const auto& [id, st] : mStreams)
        if (&st == stream) return id;
    return -1;
}

ndk::ScopedAStatus Camera3Session::processCaptureRequest(
        const std::vector<CaptureRequest>& requests, const std::vector<BufferCache>& cachesToRemove,
        int32_t* numProcessed) {
    *numProcessed = 0;
    std::unique_lock<std::mutex> l(mLock);
    if (mClosed) return fromStatus(Status::INTERNAL_ERROR);

    for (const auto& c : cachesToRemove) {
        auto it = mBuffers.find({c.streamId, c.bufferId});
        if (it == mBuffers.end()) continue;
        mBufferIds.erase(it->second);
        mImporter.freeBuffer(it->second);
        mBuffers.erase(it);
    }

    for (const auto& req : requests) {
        if (req.fmqSettingsSize > 0) {
            LOG(ERROR) << "settings in an FMQ, but there is none";
            return fromStatus(Status::ILLEGAL_ARGUMENT);
        }

        std::vector<camera3_stream_buffer_t> outputs;
        for (const auto& b : req.outputBuffers) {
            auto st = mStreams.find(b.streamId);
            if (st == mStreams.end()) return fromStatus(Status::ILLEGAL_ARGUMENT);
            buffer_handle_t* h = importBuffer(b.streamId, b.bufferId, b.buffer);
            if (!h) return fromStatus(Status::ILLEGAL_ARGUMENT);
            int acquire = -1;
            if (!b.acquireFence.fds.empty()) acquire = dup(b.acquireFence.fds[0].get());
            outputs.push_back({.stream = &st->second,
                               .buffer = h,
                               .status = CAMERA3_BUFFER_STATUS_OK,
                               .acquire_fence = acquire,
                               .release_fence = -1});
        }

        camera3_stream_buffer_t input = {};
        bool hasInput = req.inputBuffer.streamId != -1 && req.inputBuffer.bufferId != 0;
        if (hasInput) {
            auto st = mStreams.find(req.inputBuffer.streamId);
            if (st == mStreams.end()) return fromStatus(Status::ILLEGAL_ARGUMENT);
            buffer_handle_t* h = importBuffer(req.inputBuffer.streamId,
                                              req.inputBuffer.bufferId, req.inputBuffer.buffer);
            if (!h) return fromStatus(Status::ILLEGAL_ARGUMENT);
            input = {.stream = &st->second,
                     .buffer = h,
                     .status = CAMERA3_BUFFER_STATUS_OK,
                     .acquire_fence = req.inputBuffer.acquireFence.fds.empty()
                                              ? -1
                                              : dup(req.inputBuffer.acquireFence.fds[0].get()),
                     .release_fence = -1};
        }

        camera3_capture_request_t r = {};
        r.frame_number = req.frameNumber;
        r.settings = fromAidl(req.settings); /* nullptr: same as the previous request */
        r.input_buffer = hasInput ? &input : nullptr;
        r.num_output_buffers = outputs.size();
        r.output_buffers = outputs.data();

        /* The HAL may call back from its own threads while queueing */
        l.unlock();
        int ret = mDevice->ops->process_capture_request(mDevice, &r);
        l.lock();
        if (ret) {
            LOG(ERROR) << "process_capture_request(" << req.frameNumber << ") failed: " << ret;
            for (auto& o : outputs)
                if (o.acquire_fence >= 0) ::close(o.acquire_fence);
            return fromErrno(ret);
        }
        (*numProcessed)++;
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Session::signalStreamFlush(const std::vector<int32_t>&, int32_t) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Session::switchToOffline(const std::vector<int32_t>&,
                                                   CameraOfflineSessionInfo*,
                                                   std::shared_ptr<ICameraOfflineSession>*) {
    return fromStatus(Status::OPERATION_NOT_SUPPORTED);
}

ndk::ScopedAStatus Camera3Session::repeatingRequestEnd(int32_t, const std::vector<int32_t>&) {
    return ndk::ScopedAStatus::ok();
}

void Camera3Session::sProcessCaptureResult(const camera3_callback_ops_t* ops,
                                           const camera3_capture_result_t* result) {
    auto* self = const_cast<Camera3Session*>(static_cast<const Camera3Session*>(ops));
    self->processCaptureResult(result);
}

void Camera3Session::sNotify(const camera3_callback_ops_t* ops, const camera3_notify_msg_t* msg) {
    auto* self = const_cast<Camera3Session*>(static_cast<const Camera3Session*>(ops));
    self->notify(msg);
}

void Camera3Session::processCaptureResult(const camera3_capture_result_t* r) {
    CaptureResult res;
    res.frameNumber = r->frame_number;
    res.fmqResultSize = 0;
    res.partialResult = r->partial_result;
    toAidl(r->result, &res.result);
    res.inputBuffer.streamId = -1;
    res.inputBuffer.bufferId = 0;

    {
        std::lock_guard<std::mutex> l(mLock);
        auto convert = [&](const camera3_stream_buffer_t& b) {
            StreamBuffer sb;
            sb.streamId = streamId(b.stream);
            auto id = mBufferIds.find(*b.buffer);
            sb.bufferId = id != mBufferIds.end() ? id->second.second : 0;
            sb.status = b.status == CAMERA3_BUFFER_STATUS_OK ? BufferStatus::OK
                                                             : BufferStatus::ERROR;
            sb.releaseFence = fenceToAidl(b.release_fence);
            return sb;
        };
        for (uint32_t i = 0; i < r->num_output_buffers; i++)
            res.outputBuffers.push_back(convert(r->output_buffers[i]));
        if (r->input_buffer) res.inputBuffer = convert(*r->input_buffer);
    }

    std::vector<CaptureResult> results;
    results.push_back(std::move(res));
    auto status = mCallback->processCaptureResult(results);
    if (!status.isOk()) LOG(ERROR) << "processCaptureResult: " << status.getDescription();
}

void Camera3Session::notify(const camera3_notify_msg_t* msg) {
    NotifyMsg m;
    switch (msg->type) {
        case CAMERA3_MSG_SHUTTER: {
            ShutterMsg s;
            s.frameNumber = msg->message.shutter.frame_number;
            s.timestamp = msg->message.shutter.timestamp;
            s.readoutTimestamp = msg->message.shutter.timestamp;
            m.set<NotifyMsg::shutter>(s);
            break;
        }
        case CAMERA3_MSG_ERROR: {
            ErrorMsg e;
            e.frameNumber = msg->message.error.frame_number;
            {
                std::lock_guard<std::mutex> l(mLock);
                e.errorStreamId = msg->message.error.error_stream
                                          ? streamId(msg->message.error.error_stream)
                                          : -1;
            }
            e.errorCode = static_cast<ErrorCode>(msg->message.error.error_code);
            m.set<NotifyMsg::error>(e);
            break;
        }
        default:
            LOG(WARNING) << "unknown camera3 message " << msg->type;
            return;
    }
    std::vector<NotifyMsg> msgs{m};
    auto status = mCallback->notify(msgs);
    if (!status.isOk()) LOG(ERROR) << "notify: " << status.getDescription();
}

/* ------------------------------------------------------------------------ */
/* Device                                                                   */
/* ------------------------------------------------------------------------ */

Camera3Device::Camera3Device(::android::sp<CameraModule> module, int id, std::string name)
    : mModule(std::move(module)), mId(id), mName(std::move(name)) {}

ndk::ScopedAStatus Camera3Device::getCameraCharacteristics(CameraMetadata* chars) {
    camera_info info = {};
    int ret = mModule->getCameraInfo(mId, &info);
    if (ret) return fromErrno(ret);
    toAidl(info.static_camera_characteristics, chars);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Device::getPhysicalCameraCharacteristics(const std::string&,
                                                                   CameraMetadata*) {
    return fromStatus(Status::ILLEGAL_ARGUMENT);
}

ndk::ScopedAStatus Camera3Device::getResourceCost(CameraResourceCost* cost) {
    camera_info info = {};
    int ret = mModule->getCameraInfo(mId, &info);
    if (ret) return fromErrno(ret);
    cost->resourceCost = info.resource_cost;
    cost->conflictingDevices.clear();
    for (size_t i = 0; i < info.conflicting_devices_length; i++)
        cost->conflictingDevices.push_back(
                Camera3Provider::deviceName(atoi(info.conflicting_devices[i])));
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Device::isStreamCombinationSupported(const StreamConfiguration&,
                                                               bool*) {
    /* libcamera's HAL cannot tell without configuring */
    return fromStatus(Status::OPERATION_NOT_SUPPORTED);
}

ndk::ScopedAStatus Camera3Device::open(const std::shared_ptr<ICameraDeviceCallback>& callback,
                                       std::shared_ptr<ICameraDeviceSession>* session) {
    std::lock_guard<std::mutex> l(mLock);
    if (!callback) return fromStatus(Status::ILLEGAL_ARGUMENT);
    if (auto open = mSession.lock(); open && !open->closed())
        return fromStatus(Status::CAMERA_IN_USE);

    hw_device_t* hw = nullptr;
    int ret = mModule->open(std::to_string(mId).c_str(), &hw);
    if (ret || !hw) {
        LOG(ERROR) << "cannot open camera " << mId << ": " << ret;
        return fromErrno(ret ? ret : -ENODEV);
    }
    auto* device = reinterpret_cast<camera3_device_t*>(hw);
    if (device->common.version < CAMERA_DEVICE_API_VERSION_3_2) {
        LOG(ERROR) << "camera " << mId << " has an old device API";
        device->common.close(hw);
        return fromStatus(Status::OPERATION_NOT_SUPPORTED);
    }

    auto s = ndk::SharedRefBase::make<Camera3Session>(device, callback, nullptr);
    if (!s->initialize()) {
        s->close();
        return fromStatus(Status::INTERNAL_ERROR);
    }
    mSession = s;
    *session = s;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Device::openInjectionSession(const std::shared_ptr<ICameraDeviceCallback>&,
                                                       std::shared_ptr<ICameraInjectionSession>*) {
    return fromStatus(Status::OPERATION_NOT_SUPPORTED);
}

ndk::ScopedAStatus Camera3Device::setTorchMode(bool on) {
    std::string id = std::to_string(mId);
    return fromErrno(mModule->setTorchMode(id.c_str(), on));
}

ndk::ScopedAStatus Camera3Device::turnOnTorchWithStrengthLevel(int32_t) {
    return fromStatus(Status::OPERATION_NOT_SUPPORTED);
}

ndk::ScopedAStatus Camera3Device::getTorchStrengthLevel(int32_t*) {
    return fromStatus(Status::OPERATION_NOT_SUPPORTED);
}

/* ------------------------------------------------------------------------ */
/* Provider                                                                 */
/* ------------------------------------------------------------------------ */

std::string Camera3Provider::deviceName(int id) {
    return "device@1.1/internal/" + std::to_string(id);
}

int Camera3Provider::idFromName(const std::string& name) {
    static const std::string kPrefix = "device@1.1/internal/";
    if (name.rfind(kPrefix, 0) != 0) return -1;
    std::string id = name.substr(kPrefix.size());
    if (id.empty() || id.find_first_not_of("0123456789") != std::string::npos) return -1;
    return atoi(id.c_str());
}

bool Camera3Provider::initialize(const char* path) {
    void* dso = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!dso) {
        LOG(ERROR) << "cannot load " << path << ": " << dlerror();
        return false;
    }
    auto* hmi = static_cast<camera_module_t*>(dlsym(dso, HAL_MODULE_INFO_SYM_AS_STR));
    if (!hmi) {
        LOG(ERROR) << path << " has no " << HAL_MODULE_INFO_SYM_AS_STR;
        return false;
    }
    hmi->common.dso = dso;

    mModule = new CameraModule(hmi);
    if (mModule->init() != 0) {
        LOG(ERROR) << "cannot initialize the camera module";
        return false;
    }

    camera_module_callbacks_t::camera_device_status_change = sCameraDeviceStatusChange;
    camera_module_callbacks_t::torch_mode_status_change = sTorchModeStatusChange;
    if (mModule->setCallbacks(this) != 0) LOG(WARNING) << "cannot set the module callbacks";

    int n = mModule->getNumberOfCameras();
    LOG(INFO) << mModule->getModuleName() << ": " << n << " cameras";
    for (int i = 0; i < n; i++)
        mDevices[i] = ndk::SharedRefBase::make<Camera3Device>(mModule, i, deviceName(i));
    return true;
}

ndk::ScopedAStatus Camera3Provider::setCallback(const std::shared_ptr<ICameraProviderCallback>& cb) {
    std::lock_guard<std::mutex> l(mLock);
    mCallback = cb;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Provider::getVendorTags(std::vector<VendorTagSection>* tags) {
    tags->clear();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Provider::getCameraIdList(std::vector<std::string>* ids) {
    std::lock_guard<std::mutex> l(mLock);
    ids->clear();
    for (const auto& [id, dev] : mDevices) ids->push_back(deviceName(id));
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Provider::getCameraDeviceInterface(
        const std::string& name,
        std::shared_ptr<::aidl::android::hardware::camera::device::ICameraDevice>* device) {
    std::lock_guard<std::mutex> l(mLock);
    auto it = mDevices.find(idFromName(name));
    if (it == mDevices.end()) return fromStatus(Status::ILLEGAL_ARGUMENT);
    *device = it->second;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Provider::notifyDeviceStateChange(int64_t state) {
    mModule->notifyDeviceStateChange(state);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Provider::getConcurrentCameraIds(
        std::vector<ConcurrentCameraIdCombination>* ids) {
    ids->clear();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Camera3Provider::isConcurrentStreamCombinationSupported(
        const std::vector<CameraIdAndStreamCombination>&, bool* supported) {
    *supported = false;
    return ndk::ScopedAStatus::ok();
}

void Camera3Provider::sCameraDeviceStatusChange(const camera_module_callbacks_t* cb, int id,
                                                int status) {
    auto* self = const_cast<Camera3Provider*>(static_cast<const Camera3Provider*>(cb));
    std::shared_ptr<ICameraProviderCallback> callback;
    {
        std::lock_guard<std::mutex> l(self->mLock);
        if (status == CAMERA_DEVICE_STATUS_PRESENT && !self->mDevices.count(id))
            self->mDevices[id] =
                    ndk::SharedRefBase::make<Camera3Device>(self->mModule, id, deviceName(id));
        callback = self->mCallback;
    }
    if (callback)
        callback->cameraDeviceStatusChange(deviceName(id),
                                           static_cast<CameraDeviceStatus>(status));
}

void Camera3Provider::sTorchModeStatusChange(const camera_module_callbacks_t* cb, const char* id,
                                             int status) {
    auto* self = const_cast<Camera3Provider*>(static_cast<const Camera3Provider*>(cb));
    std::shared_ptr<ICameraProviderCallback> callback;
    {
        std::lock_guard<std::mutex> l(self->mLock);
        callback = self->mCallback;
    }
    if (callback)
        callback->torchModeStatusChange(deviceName(atoi(id)),
                                        static_cast<TorchModeStatus>(status));
}

}  // namespace j606l::camera
