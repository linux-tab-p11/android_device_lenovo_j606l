#include "RadioMessaging.h"

#include <libminradio/debug.h>
#include <libminradio/response.h>
#include <libminradio/sim/IccUtils.h>

#include <chrono>

#define RADIO_MODULE "MessagingJ606l"

namespace android::hardware::radio::j606l {

using namespace ::android::hardware::radio::minimal::binder_printing;
using ::aidl::android::hardware::radio::RadioError;
using ::aidl::android::hardware::radio::RadioIndicationType;
using ::android::hardware::radio::minimal::errorResponse;
using ::android::hardware::radio::minimal::noError;
using ::android::hardware::radio::minimal::notSupported;
using ::android::hardware::radio::minimal::sim::hexStringToBytes;
using ::ndk::ScopedAStatus;
namespace aidl = ::aidl::android::hardware::radio::messaging;
constexpr auto ok = &ScopedAStatus::ok;

namespace {

constexpr uint32_t kWms = 5;
constexpr uint16_t kEventReport = 0x01;
constexpr uint16_t kRawSend = 0x20;
constexpr uint16_t kDelete = 0x24;
constexpr uint16_t kSetRoutes = 0x32;
constexpr uint16_t kGetSmscAddress = 0x34;
constexpr uint16_t kSetSmscAddress = 0x35;
constexpr uint16_t kSendAck = 0x37;
constexpr uint16_t kSetBroadcastActivation = 0x3C;
constexpr uint16_t kSetBroadcastConfig = 0x3D;
constexpr uint16_t kGetBroadcastConfig = 0x3E;

constexpr uint8_t kStorageUim = 0;
constexpr uint8_t kStorageNone = 0xFF;
constexpr uint8_t kFormatPointToPoint = 6;  // GSM/WCDMA
constexpr uint8_t kFormatBroadcast = 7;
constexpr uint8_t kModeGsmWcdma = 1;
constexpr uint8_t kProtocolWcdma = 1;

/* WMS errors of a send */
constexpr int kDeliveryFailure = 56;
constexpr int kEncoding = 58;
constexpr int kSmscAddress = 73;
constexpr uint8_t kPermanentFailure = 1;

/* RP cause of a refused message (TS 24.011 8.2.5.4) */
constexpr uint8_t kRpMemoryExceeded = 22;
constexpr uint8_t kRpProtocolError = 111;

/* TP-MTI of a TPDU from the network (TS 23.040 9.2.3.1) */
constexpr uint8_t kMessageTypeMask = 0x03;
constexpr uint8_t kStatusReport = 0x02;

constexpr int32_t kLastCodeScheme = 0xFF;

}  // namespace

RadioMessaging::RadioMessaging(std::shared_ptr<minimal::SlotContext> context)
    : RadioSlotBase(context) {
    CHECK(mWms.open(kWms, std::chrono::seconds(10))) << "no WMS service";
    mWms.set_indication_handler([this](uint16_t message, const qmi::Tlvs& tlvs) {
        if (message == kEventReport) onEventReport(tlvs);
    });

    // Every class of message comes to us, but class 2, which belongs on the SIM
    struct __attribute__((packed)) Route {
        uint8_t type = 0;  // point to point
        uint8_t messageClass;
        uint8_t storage;
        uint8_t action;
    };
    constexpr uint8_t kStoreAndNotify = 1, kTransferOnly = 2;
    struct __attribute__((packed)) {
        uint16_t count = 5;
        Route routes[5] = {
                {.messageClass = 0, .storage = kStorageNone, .action = kTransferOnly},
                {.messageClass = 1, .storage = kStorageNone, .action = kTransferOnly},
                {.messageClass = 2, .storage = kStorageUim, .action = kStoreAndNotify},
                {.messageClass = 3, .storage = kStorageNone, .action = kTransferOnly},
                {.messageClass = 4, .storage = kStorageNone, .action = kTransferOnly},  // none
        };
    } routeList;
    qmi::Tlvs req;
    req.put(0x01, routeList);
    req.put<uint8_t>(0x10, 1);  // status reports too
    int error;
    CHECK(mWms.request(kSetRoutes, req, nullptr, &error) && !error) << "routes: error " << error;

    req = qmi::Tlvs();
    req.put<uint8_t>(0x10, 1);  // new message indications
    CHECK(mWms.request(kEventReport, req, nullptr, &error) && !error);
}

void RadioMessaging::onEventReport(const qmi::Tlvs& tlvs) {
    qmi::Reader transferred(tlvs.get(0x11));
    bool noAck = transferred.get<uint8_t>();
    uint32_t transaction = transferred.get<uint32_t>();
    uint8_t format = transferred.get<uint8_t>();
    std::vector<uint8_t> data = transferred.array<uint16_t>();
    if (transferred.ok() && format == kFormatBroadcast) {
        indicate()->newBroadcastSms(RadioIndicationType::UNSOLICITED, data);
    } else if (transferred.ok() && format == kFormatPointToPoint) {
        if (!noAck) {
            std::lock_guard<std::mutex> lock(mGuard);
            mUnacknowledged.push_back(transaction);
        }
        // The modem gives the TPDU alone; Android wants the SMSC address first
        bool statusReport = !data.empty() && (data[0] & kMessageTypeMask) == kStatusReport;
        data.insert(data.begin(), 0);
        if (statusReport) {
            indicate()->newSmsStatusReport(RadioIndicationType::UNSOLICITED_ACK_EXP, data);
        } else {
            indicate()->newSms(RadioIndicationType::UNSOLICITED_ACK_EXP, data);
        }
    }

    // Class 2: stored on the SIM. QMI counts its records from 0, Android from 1
    qmi::Reader stored(tlvs.get(0x10));
    uint8_t storage = stored.get<uint8_t>();
    uint32_t index = stored.get<uint32_t>();
    if (stored.ok() && storage == kStorageUim) {
        indicate()->newSmsOnSim(RadioIndicationType::UNSOLICITED, int32_t(index + 1));
    }

    // ETWS primary notification (LTE): Android takes it as a broadcast page
    qmi::Reader etws(tlvs.get(0x13));
    etws.get<uint8_t>();  // notification type
    std::vector<uint8_t> notification = etws.array<uint16_t>();
    if (etws.ok()) indicate()->newBroadcastSms(RadioIndicationType::UNSOLICITED, notification);
}

bool RadioMessaging::acknowledge(bool success, uint8_t tpCause) {
    uint32_t transaction;
    {
        std::lock_guard<std::mutex> lock(mGuard);
        if (mUnacknowledged.empty()) return false;
        transaction = mUnacknowledged.front();
        mUnacknowledged.pop_front();
    }
    struct __attribute__((packed)) {
        uint32_t transaction;
        uint8_t protocol;
        uint8_t success;
    } information = {transaction, kProtocolWcdma, success};
    qmi::Tlvs req;
    req.put(0x01, information);
    if (!success) {
        constexpr uint8_t kTpMemoryExceeded =
                uint8_t(aidl::SmsAcknowledgeFailCause::MEMORY_CAPACITY_EXCEEDED);
        const uint8_t causes[2] = {
                tpCause == kTpMemoryExceeded ? kRpMemoryExceeded : kRpProtocolError, tpCause};
        req.put(0x11, causes);
    }
    int error;
    if (!mWms.request(kSendAck, req, nullptr, &error) || error) {
        LOG(WARNING) << "ack of transaction " << transaction << ": error " << error;
    }
    return true;
}

ScopedAStatus RadioMessaging::acknowledgeLastIncomingGsmSms(int32_t serial, bool success,
                                                            aidl::SmsAcknowledgeFailCause cause) {
    LOG_CALL << success << ' ' << cause;
    respond()->acknowledgeLastIncomingGsmSmsResponse(
            acknowledge(success, uint8_t(cause))
                    ? noError(serial)
                    : errorResponse(serial, RadioError::INVALID_STATE));
    return ok();
}

ScopedAStatus RadioMessaging::acknowledgeIncomingGsmSmsWithPdu(int32_t serial, bool success,
                                                               const std::string& ackPdu) {
    // The PDU answers a SIM data download, which the modem handles itself
    LOG_CALL << success << ' ' << ackPdu;
    constexpr uint8_t kUnspecified = uint8_t(aidl::SmsAcknowledgeFailCause::UNSPECIFIED_ERROR);
    respond()->acknowledgeIncomingGsmSmsWithPduResponse(
            acknowledge(success, kUnspecified) ? noError(serial)
                                               : errorResponse(serial, RadioError::INVALID_STATE));
    return ok();
}

void RadioMessaging::send(int32_t serial, const aidl::GsmSmsMessage& message) {
    // The SMSC address (empty: the default one) and the TPDU
    std::vector<uint8_t> data = hexStringToBytes(message.smscPdu);
    if (data.empty()) data.push_back(0);
    std::vector<uint8_t> tpdu = hexStringToBytes(message.pdu);
    data.insert(data.end(), tpdu.begin(), tpdu.end());

    std::vector<uint8_t> value = {kFormatPointToPoint, uint8_t(data.size()),
                                  uint8_t(data.size() >> 8)};
    value.insert(value.end(), data.begin(), data.end());
    qmi::Tlvs req, resp;
    req.put(0x01, value.data(), value.size());
    int error;
    aidl::SendSmsResult result{.messageRef = 0, .ackPDU = "", .errorCode = -1};
    if (!mWms.request(kRawSend, req, &resp, &error, std::chrono::seconds(60))) {
        respond()->sendSmsResponse(errorResponse(serial, RadioError::MODEM_ERR), result);
        return;
    }
    if (!error) {
        uint16_t reference = 0;
        resp.get(0x01, reference);
        result.messageRef = reference;
        respond()->sendSmsResponse(noError(serial), result);
        return;
    }

    qmi::Reader cause(resp.get(0x12));
    uint16_t rpCause = cause.get<uint16_t>();
    uint8_t tpCause = cause.get<uint8_t>();
    uint8_t failure = 0;
    resp.get(0x13, failure);
    LOG(WARNING) << "send: error " << error << ", RP cause " << rpCause << ", TP cause "
                 << int(tpCause) << ", failure type " << int(failure);
    if (cause.ok()) result.errorCode = rpCause;
    RadioError radioError = RadioError::MODEM_ERR;
    if (error == kDeliveryFailure) {
        radioError = failure == kPermanentFailure ? RadioError::NETWORK_REJECT
                                                  : RadioError::SMS_SEND_FAIL_RETRY;
    } else if (error == kEncoding) {
        radioError = RadioError::ENCODING_ERR;
    } else if (error == kSmscAddress) {
        radioError = RadioError::INVALID_SMSC_ADDRESS;
    }
    respond()->sendSmsResponse(errorResponse(serial, radioError), result);
}

ScopedAStatus RadioMessaging::sendSms(int32_t serial, const aidl::GsmSmsMessage& message) {
    LOG_CALL << message.smscPdu.size() / 2 << '+' << message.pdu.size() / 2 << " bytes";
    send(serial, message);
    return ok();
}

ScopedAStatus RadioMessaging::sendSmsExpectMore(int32_t serial,
                                                const aidl::GsmSmsMessage& message) {
    LOG_CALL << message.smscPdu.size() / 2 << '+' << message.pdu.size() / 2 << " bytes";
    send(serial, message);
    return ok();
}

ScopedAStatus RadioMessaging::getSmscAddress(int32_t serial) {
    LOG_CALL;
    qmi::Tlvs resp;
    int error;
    if (!mWms.request(kGetSmscAddress, {}, &resp, &error) || error) {
        respond()->getSmscAddressResponse(errorResponse(serial, RadioError::MODEM_ERR), "");
        return ok();
    }
    // Type of number (3 digits), then the address with its length
    qmi::Reader address(resp.get(0x01));
    address.bytes(3);
    std::vector<uint8_t> digits = address.array<uint8_t>();
    respond()->getSmscAddressResponse(
            address.ok() ? noError(serial) : errorResponse(serial, RadioError::MODEM_ERR),
            std::string(digits.begin(), digits.end()));
    return ok();
}

ScopedAStatus RadioMessaging::setSmscAddress(int32_t serial, const std::string& smsc) {
    LOG_CALL << smsc;
    qmi::Tlvs req;
    req.put(0x01, smsc.data(), smsc.size());
    // Type of number (TS 24.008 10.5.4.7): international or unknown
    const char* type = !smsc.empty() && smsc[0] == '+' ? "145" : "129";
    req.put(0x10, type, 3);
    int error;
    bool set = mWms.request(kSetSmscAddress, req, nullptr, &error) && !error;
    respond()->setSmscAddressResponse(
            set ? noError(serial) : errorResponse(serial, RadioError::INVALID_SMSC_ADDRESS));
    return ok();
}

ScopedAStatus RadioMessaging::deleteSmsOnSim(int32_t serial, int32_t index) {
    LOG_CALL << index;
    if (index < 1) {
        respond()->deleteSmsOnSimResponse(errorResponse(serial, RadioError::INVALID_ARGUMENTS));
        return ok();
    }
    qmi::Tlvs req;
    req.put<uint8_t>(0x01, kStorageUim);
    req.put<uint32_t>(0x10, uint32_t(index - 1));
    req.put<uint8_t>(0x12, kModeGsmWcdma);
    int error;
    bool deleted = mWms.request(kDelete, req, nullptr, &error) && !error;
    respond()->deleteSmsOnSimResponse(deleted ? noError(serial)
                                              : errorResponse(serial, RadioError::NO_SUCH_ENTRY));
    return ok();
}

ScopedAStatus RadioMessaging::getGsmBroadcastConfig(int32_t serial) {
    LOG_CALL;
    qmi::Tlvs req, resp;
    req.put<uint8_t>(0x01, kModeGsmWcdma);
    int error;
    if (!mWms.request(kGetBroadcastConfig, req, &resp, &error) || error) {
        respond()->getGsmBroadcastConfigResponse(errorResponse(serial, RadioError::MODEM_ERR), {});
        return ok();
    }
    // Activated, then the ranges of message identifiers
    qmi::Reader config(resp.get(0x10));
    config.get<uint8_t>();
    uint16_t count = config.get<uint16_t>();
    std::vector<aidl::GsmBroadcastSmsConfigInfo> ranges;
    for (uint16_t i = 0; i < count && config.ok(); i++) {
        uint16_t from = config.get<uint16_t>();
        uint16_t to = config.get<uint16_t>();
        bool selected = config.get<uint8_t>();
        ranges.push_back({from, to, 0, kLastCodeScheme, selected});
    }
    respond()->getGsmBroadcastConfigResponse(
            config.ok() ? noError(serial) : errorResponse(serial, RadioError::MODEM_ERR), ranges);
    return ok();
}

ScopedAStatus RadioMessaging::setGsmBroadcastConfig(
        int32_t serial, const std::vector<aidl::GsmBroadcastSmsConfigInfo>& configInfo) {
    LOG_CALL << configInfo;
    // QMI filters on message identifiers only, not on data coding schemes
    struct __attribute__((packed)) Range {
        uint16_t from, to;
        uint8_t selected;
    };
    std::vector<uint8_t> value = {uint8_t(configInfo.size()), uint8_t(configInfo.size() >> 8)};
    for (const auto& info : configInfo) {
        Range range = {uint16_t(info.fromServiceId), uint16_t(info.toServiceId), info.selected};
        auto* bytes = reinterpret_cast<const uint8_t*>(&range);
        value.insert(value.end(), bytes, bytes + sizeof(range));
    }
    qmi::Tlvs req;
    req.put<uint8_t>(0x01, kModeGsmWcdma);
    req.put(0x10, value.data(), value.size());
    int error;
    bool set = mWms.request(kSetBroadcastConfig, req, nullptr, &error) && !error;
    respond()->setGsmBroadcastConfigResponse(
            set ? noError(serial) : errorResponse(serial, RadioError::INVALID_ARGUMENTS));
    return ok();
}

ScopedAStatus RadioMessaging::setGsmBroadcastActivation(int32_t serial, bool activate) {
    LOG_CALL << activate;
    const uint8_t activation[2] = {kModeGsmWcdma, activate};
    qmi::Tlvs req;
    req.put(0x01, activation);
    int error;
    bool set = mWms.request(kSetBroadcastActivation, req, nullptr, &error) && !error;
    respond()->setGsmBroadcastActivationResponse(
            set ? noError(serial) : errorResponse(serial, RadioError::MODEM_ERR));
    return ok();
}

ScopedAStatus RadioMessaging::reportSmsMemoryStatus(int32_t serial, bool available) {
    // Messages are not stored in the modem: a full phone refuses them in its ack
    LOG_CALL_IGNORED << available;
    respond()->reportSmsMemoryStatusResponse(noError(serial));
    return ok();
}

ScopedAStatus RadioMessaging::writeSmsToSim(int32_t serial, const aidl::SmsWriteArgs& /* args */) {
    LOG_NOT_SUPPORTED;
    respond()->writeSmsToSimResponse(notSupported(serial), -1);
    return ok();
}

ScopedAStatus RadioMessaging::sendImsSms(int32_t serial, const aidl::ImsSmsMessage& message) {
    LOG_NOT_SUPPORTED << message.retry;
    respond()->sendImsSmsResponse(notSupported(serial), {});
    return ok();
}

/* CDMA: not on this modem's networks */

ScopedAStatus RadioMessaging::acknowledgeLastIncomingCdmaSms(int32_t serial,
                                                             const aidl::CdmaSmsAck& /* smsAck */) {
    LOG_NOT_SUPPORTED;
    respond()->acknowledgeLastIncomingCdmaSmsResponse(notSupported(serial));
    return ok();
}

ScopedAStatus RadioMessaging::deleteSmsOnRuim(int32_t serial, int32_t index) {
    LOG_NOT_SUPPORTED << index;
    respond()->deleteSmsOnRuimResponse(notSupported(serial));
    return ok();
}

ScopedAStatus RadioMessaging::getCdmaBroadcastConfig(int32_t serial) {
    LOG_NOT_SUPPORTED;
    respond()->getCdmaBroadcastConfigResponse(notSupported(serial), {});
    return ok();
}

ScopedAStatus RadioMessaging::sendCdmaSms(int32_t serial, const aidl::CdmaSmsMessage& /* sms */) {
    LOG_NOT_SUPPORTED;
    respond()->sendCdmaSmsResponse(notSupported(serial), {});
    return ok();
}

ScopedAStatus RadioMessaging::sendCdmaSmsExpectMore(int32_t serial,
                                                    const aidl::CdmaSmsMessage& /* sms */) {
    LOG_NOT_SUPPORTED;
    respond()->sendCdmaSmsExpectMoreResponse(notSupported(serial), {});
    return ok();
}

ScopedAStatus RadioMessaging::setCdmaBroadcastActivation(int32_t serial, bool activate) {
    LOG_NOT_SUPPORTED << activate;
    respond()->setCdmaBroadcastActivationResponse(notSupported(serial));
    return ok();
}

ScopedAStatus RadioMessaging::setCdmaBroadcastConfig(
        int32_t serial, const std::vector<aidl::CdmaBroadcastSmsConfigInfo>& configInfo) {
    LOG_NOT_SUPPORTED << configInfo.size();
    respond()->setCdmaBroadcastConfigResponse(notSupported(serial));
    return ok();
}

ScopedAStatus RadioMessaging::writeSmsToRuim(int32_t serial,
                                             const aidl::CdmaSmsWriteArgs& /* args */) {
    LOG_NOT_SUPPORTED;
    respond()->writeSmsToRuimResponse(notSupported(serial), -1);
    return ok();
}

ScopedAStatus RadioMessaging::responseAcknowledgement() {
    LOG_CALL_NOSERIAL;
    return ok();
}

ScopedAStatus RadioMessaging::setResponseFunctions(
        const std::shared_ptr<aidl::IRadioMessagingResponse>& response,
        const std::shared_ptr<aidl::IRadioMessagingIndication>& indication) {
    LOG_CALL_NOSERIAL << response << ' ' << indication;
    CHECK(response);
    CHECK(indication);
    respond = response;
    indicate = indication;
    setResponseFunctionsBase();
    return ok();
}

}  // namespace android::hardware::radio::j606l
