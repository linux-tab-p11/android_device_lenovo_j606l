#include "RadioSim.h"

#include <libminradio/debug.h>
#include <libminradio/response.h>
#include <libminradio/sim/IccUtils.h>

#include <chrono>

#include "uim.h"

#define RADIO_MODULE "SimJ606l"

namespace android::hardware::radio::j606l {

using namespace ::android::hardware::radio::minimal::binder_printing;
using ::aidl::android::hardware::radio::RadioError;
using ::aidl::android::hardware::radio::RadioIndicationType;
using ::android::hardware::radio::minimal::errorResponse;
using ::android::hardware::radio::minimal::noError;
using ::android::hardware::radio::minimal::sim::bytesToHexString;
using ::android::hardware::radio::minimal::sim::hexStringToBytes;
using ::ndk::ScopedAStatus;
namespace aidl = ::aidl::android::hardware::radio::sim;
constexpr auto ok = &ScopedAStatus::ok;

namespace {

constexpr uint16_t kSetPinProtection = 0x25;
constexpr uint16_t kVerifyPin = 0x26;
constexpr uint16_t kUnblockPin = 0x27;
constexpr uint16_t kChangePin = 0x28;
constexpr uint16_t kSendApdu = 0x3B;
constexpr uint16_t kLogicalChannel = 0x3F;
constexpr uint16_t kOpenLogicalChannel = 0x42;

constexpr uint8_t kPin1 = 1;
constexpr uint8_t kSlot1 = 1;

/* QMI errors of the PIN operations */
constexpr int kIncorrectPin = 12;
constexpr int kPinBlocked = 35;
constexpr int kPinPermanentlyBlocked = 36;
constexpr int kInsufficientResources = 68;

/* The SIM PIN lock among the facilities of TS 27.007 +CLCK */
constexpr char kSimLock[] = "SC";

void appendCode(std::vector<uint8_t>& info, const std::string& code) {
    info.push_back(uint8_t(code.size()));
    info.insert(info.end(), code.begin(), code.end());
}

}  // namespace

RadioSim::RadioSim(std::shared_ptr<minimal::SlotContext> context) : minimal::RadioSim(context) {
    CHECK(mUim.open(uim::kService, std::chrono::seconds(10))) << "no UIM service";
    mUim.set_indication_handler([this](uint16_t message, const qmi::Tlvs&) {
        if (message == uim::kCardStatusIndication) {
            indicate()->simStatusChanged(RadioIndicationType::UNSOLICITED);
        }
    });
    CHECK(uim::registerCardStatusEvents(mUim));
}

ScopedAStatus RadioSim::getIccCardStatus(int32_t serial) {
    LOG_CALL;
    auto status = uim::cardStatus(mUim);
    if (!status) {
        respond()->getIccCardStatusResponse(errorResponse(serial, RadioError::MODEM_ERR), {});
        return ok();
    }
    respond()->getIccCardStatusResponse(noError(serial), *status);
    return ok();
}

ScopedAStatus RadioSim::getImsiForApp(int32_t serial, const std::string& aid) {
    LOG_CALL << aid;
    auto imsi = uim::imsi(mUim);
    respond()->getImsiForAppResponse(
            imsi ? noError(serial) : errorResponse(serial, RadioError::SIM_ERR), imsi.value_or(""));
    return ok();
}

ScopedAStatus RadioSim::iccIoForApp(int32_t serial, const aidl::IccIo& iccIo) {
    LOG_CALL << iccIo;
    auto result = uim::fileCommand(mUim, uim::sessionFor(iccIo.aid), iccIo.command, iccIo.fileId,
                                   iccIo.path, iccIo.p1, iccIo.p2, iccIo.p3, iccIo.data);
    respond()->iccIoForAppResponse(
            result ? noError(serial) : errorResponse(serial, RadioError::SIM_ERR),
            result.value_or(aidl::IccIoResult{}));
    return ok();
}

std::pair<RadioError, int32_t> RadioSim::pinRequest(uint16_t message,
                                                    const std::vector<uint8_t>& info) {
    qmi::Tlvs req, resp;
    const uint8_t session[2] = {uint8_t(uim::Session::kPrimaryGsmUmts), 0};
    req.put(0x01, session);
    req.put(0x02, info.data(), info.size());
    int error;
    if (!mUim.request(message, req, &resp, &error)) return {RadioError::MODEM_ERR, -1};
    qmi::Reader retries(resp.get(0x10));
    uint8_t verifyLeft = retries.get<uint8_t>();
    uint8_t unblockLeft = retries.get<uint8_t>();
    int32_t left = !retries.ok() ? -1 : message == kUnblockPin ? unblockLeft : verifyLeft;
    switch (error) {
        case 0:
            return {RadioError::NONE, left};
        case kIncorrectPin:
        case kPinBlocked:
        case kPinPermanentlyBlocked:
            return {RadioError::PASSWORD_INCORRECT, left};
        default:
            LOG(WARNING) << "PIN operation " << message << ": error " << error;
            return {RadioError::INTERNAL_ERR, left};
    }
}

ScopedAStatus RadioSim::supplyIccPinForApp(int32_t serial, const std::string& pin,
                                           const std::string& aid) {
    LOG_CALL << aid;
    std::vector<uint8_t> info = {kPin1};
    appendCode(info, pin);
    auto [error, left] = pinRequest(kVerifyPin, info);
    respond()->supplyIccPinForAppResponse(errorResponse(serial, error), left);
    return ok();
}

ScopedAStatus RadioSim::supplyIccPukForApp(int32_t serial, const std::string& puk,
                                           const std::string& pin, const std::string& aid) {
    LOG_CALL << aid;
    std::vector<uint8_t> info = {kPin1};
    appendCode(info, puk);
    appendCode(info, pin);
    auto [error, left] = pinRequest(kUnblockPin, info);
    respond()->supplyIccPukForAppResponse(errorResponse(serial, error), left);
    return ok();
}

ScopedAStatus RadioSim::changeIccPinForApp(int32_t serial, const std::string& oldPin,
                                           const std::string& newPin, const std::string& aid) {
    LOG_CALL << aid;
    std::vector<uint8_t> info = {kPin1};
    appendCode(info, oldPin);
    appendCode(info, newPin);
    auto [error, left] = pinRequest(kChangePin, info);
    respond()->changeIccPinForAppResponse(errorResponse(serial, error), left);
    return ok();
}

ScopedAStatus RadioSim::getFacilityLockForApp(int32_t serial, const std::string& facility,
                                              const std::string& password, int32_t serviceClass,
                                              const std::string& appId) {
    if (facility != kSimLock) {
        return minimal::RadioSim::getFacilityLockForApp(serial, facility, password, serviceClass,
                                                        appId);
    }
    LOG_CALL << facility << ' ' << appId;
    auto status = uim::cardStatus(mUim);
    if (!status || status->gsmUmtsSubscriptionAppIndex < 0) {
        respond()->getFacilityLockForAppResponse(errorResponse(serial, RadioError::SIM_ERR), 0);
        return ok();
    }
    aidl::PinState pin1 = status->applications[status->gsmUmtsSubscriptionAppIndex].pin1;
    bool locked = pin1 != aidl::PinState::DISABLED && pin1 != aidl::PinState::UNKNOWN;
    respond()->getFacilityLockForAppResponse(noError(serial), locked ? serviceClass : 0);
    return ok();
}

ScopedAStatus RadioSim::setFacilityLockForApp(int32_t serial, const std::string& facility,
                                              bool lockState, const std::string& password,
                                              int32_t serviceClass, const std::string& appId) {
    if (facility != kSimLock) {
        return minimal::RadioSim::setFacilityLockForApp(serial, facility, lockState, password,
                                                        serviceClass, appId);
    }
    LOG_CALL << facility << ' ' << lockState << ' ' << appId;
    std::vector<uint8_t> info = {kPin1, uint8_t(lockState)};
    appendCode(info, password);
    auto [error, left] = pinRequest(kSetPinProtection, info);
    respond()->setFacilityLockForAppResponse(errorResponse(serial, error), left);
    return ok();
}

ScopedAStatus RadioSim::iccOpenLogicalChannel(int32_t serial, const std::string& aid, int32_t p2) {
    LOG_CALL << aid << ' ' << p2;
    qmi::Tlvs req, resp;
    req.put<uint8_t>(0x01, kSlot1);
    std::vector<uint8_t> aidValue = hexStringToBytes(aid);
    aidValue.insert(aidValue.begin(), uint8_t(aidValue.size()));
    req.put(0x10, aidValue.data(), aidValue.size());
    // What SELECT returns, from its P2 (TS 102.221 11.1.1.2): FCI, FCP, FMD or nothing
    constexpr uint8_t kControlInformation[4] = {2, 1, 4, 0};
    req.put<uint8_t>(0x11, kControlInformation[(p2 >> 2) & 3]);
    int error;
    if (!mUim.request(kOpenLogicalChannel, req, &resp, &error)) {
        respond()->iccOpenLogicalChannelResponse(errorResponse(serial, RadioError::MODEM_ERR), 0,
                                                 {});
        return ok();
    }
    qmi::Reader card(resp.get(0x11));
    uint8_t sw1 = card.get<uint8_t>(), sw2 = card.get<uint8_t>();
    uint8_t channel = 0;
    if (error || !resp.get(0x10, channel)) {
        RadioError radioError = error == kInsufficientResources ? RadioError::MISSING_RESOURCE
                                : card.ok() && sw1 == 0x6A && sw2 == 0x82
                                        ? RadioError::NO_SUCH_ELEMENT
                                        : RadioError::INTERNAL_ERR;
        respond()->iccOpenLogicalChannelResponse(errorResponse(serial, radioError), 0, {});
        return ok();
    }
    qmi::Reader select(resp.get(0x12));
    std::vector<uint8_t> selectResponse = select.array<uint8_t>();
    if (card.ok()) {
        selectResponse.push_back(sw1);
        selectResponse.push_back(sw2);
    }
    respond()->iccOpenLogicalChannelResponse(noError(serial), channel, selectResponse);
    return ok();
}

ScopedAStatus RadioSim::iccCloseLogicalChannelWithSessionInfo(int32_t serial,
                                                              const aidl::SessionInfo& info) {
    LOG_CALL << info;
    qmi::Tlvs req;
    req.put<uint8_t>(0x01, kSlot1);
    req.put<uint8_t>(0x11, uint8_t(info.sessionId));
    req.put<uint8_t>(0x13, 1);  // terminate the application
    int error;
    bool sent = mUim.request(kLogicalChannel, req, nullptr, &error);
    respond()->iccCloseLogicalChannelWithSessionInfoResponse(
            errorResponse(serial, !sent   ? RadioError::MODEM_ERR
                                  : error ? RadioError::INVALID_ARGUMENTS
                                          : RadioError::NONE));
    return ok();
}

aidl::IccIoResult RadioSim::transmit(const aidl::SimApdu& message, std::optional<uint8_t> channel) {
    std::vector<uint8_t> apdu = {uint8_t(message.cla), uint8_t(message.instruction),
                                 uint8_t(message.p1), uint8_t(message.p2)};
    std::vector<uint8_t> data = hexStringToBytes(message.data);
    if (message.p3 >= 0) apdu.push_back(uint8_t(message.p3));
    apdu.insert(apdu.end(), data.begin(), data.end());

    qmi::Tlvs req, resp;
    req.put<uint8_t>(0x01, kSlot1);
    apdu.insert(apdu.begin(), {uint8_t(apdu.size()), uint8_t(apdu.size() >> 8)});
    req.put(0x02, apdu.data(), apdu.size());
    if (channel) req.put<uint8_t>(0x10, *channel);
    int error;
    std::vector<uint8_t> bytes;
    if (mUim.request(kSendApdu, req, &resp, &error) && !error) {
        qmi::Reader response(resp.get(0x10));
        bytes = response.array<uint16_t>();
    }
    if (bytes.size() < 2) return {.sw1 = 0x6F, .sw2 = 0x00, .simResponse = ""};
    aidl::IccIoResult result{.sw1 = bytes[bytes.size() - 2], .sw2 = bytes.back()};
    bytes.resize(bytes.size() - 2);
    result.simResponse = bytesToHexString(bytes);
    return result;
}

ScopedAStatus RadioSim::iccTransmitApduBasicChannel(int32_t serial, const aidl::SimApdu& message) {
    LOG_CALL << message;
    respond()->iccTransmitApduBasicChannelResponse(noError(serial), transmit(message, {}));
    return ok();
}

ScopedAStatus RadioSim::iccTransmitApduLogicalChannel(int32_t serial,
                                                      const aidl::SimApdu& message) {
    LOG_CALL << message;
    respond()->iccTransmitApduLogicalChannelResponse(noError(serial),
                                                     transmit(message, uint8_t(message.sessionId)));
    return ok();
}

}  // namespace android::hardware::radio::j606l
