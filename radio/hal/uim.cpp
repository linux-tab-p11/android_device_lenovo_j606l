#include "uim.h"

#include <android-base/logging.h>
#include <libminradio/sim/IccConstants.h>
#include <libminradio/sim/IccUtils.h>

#include <charconv>

namespace android::hardware::radio::j606l::uim {

namespace aidl = ::aidl::android::hardware::radio::sim;
using minimal::sim::bchToHexString;
using minimal::sim::bytesToHexString;
using minimal::sim::hexStringToBytes;

namespace {

/* Commands of TS 51.011 / TS 102.221, as the framework sends them */
constexpr int kReadBinary = 0xB0;
constexpr int kReadRecord = 0xB2;
constexpr int kGetResponse = 0xC0;
constexpr int kUpdateBinary = 0xD6;
constexpr int kUpdateRecord = 0xDC;

constexpr uint16_t kEfImsi = 0x6F07;

constexpr uint16_t kReadTransparent = 0x20;
constexpr uint16_t kReadRecordMessage = 0x21;
constexpr uint16_t kWriteTransparent = 0x22;
constexpr uint16_t kWriteRecord = 0x23;
constexpr uint16_t kGetFileAttributes = 0x24;
constexpr uint16_t kGetCardStatus = 0x2F;
constexpr uint16_t kRegisterEvents = 0x2E;

/* QMI file types, and their codes in a GSM GET RESPONSE */
enum : uint8_t {
    kTransparent = 0,
    kCyclic = 1,
    kLinearFixed = 2,
    kDedicated = 3,
    kMaster = 4,
};

/* Session and file TLVs of a file access; false if the path is not made of 16-bit ids */
bool fileRequest(qmi::Tlvs& req, Session session, uint16_t fileId, const std::string& path) {
    const uint8_t sessionValue[2] = {uint8_t(session), 0 /* AID: the session's application */};
    req.put(0x01, sessionValue);
    if (path.size() % 4) return false;
    std::vector<uint8_t> file = {uint8_t(fileId), uint8_t(fileId >> 8), uint8_t(path.size() / 2)};
    for (size_t i = 0; i < path.size(); i += 4) {
        uint16_t id;
        auto [end, error] = std::from_chars(path.data() + i, path.data() + i + 4, id, 16);
        if (error != std::errc() || end != path.data() + i + 4) return false;
        file.push_back(uint8_t(id));
        file.push_back(uint8_t(id >> 8));
    }
    req.put(0x02, file.data(), file.size());
    return true;
}

/* A file access answered by the card: its status words, and what was read if anything */
std::optional<aidl::IccIoResult> sendFileRequest(qmi::Client& uim, uint16_t message,
                                                 const qmi::Tlvs& req, qmi::Tlvs* resp) {
    int error;
    if (!uim.request(message, req, resp, &error)) return std::nullopt;
    qmi::Reader card(resp->get(0x10));
    aidl::IccIoResult result;
    result.sw1 = card.get<uint8_t>();
    result.sw2 = card.get<uint8_t>();
    if (!card.ok()) {
        if (error) {
            LOG(WARNING) << "UIM message " << message << ": error " << error;
            return std::nullopt;
        }
        result.sw1 = 0x90;
        result.sw2 = 0;
    }
    return result;
}

/* GET RESPONSE of a GSM SIM (TS 51.011 9.2.1) from the attributes the modem reports */
std::vector<uint8_t> gsmGetResponse(const qmi::Tlvs& resp) {
    qmi::Reader attributes(resp.get(0x11));
    uint16_t size = attributes.get<uint16_t>();
    uint16_t fileId = attributes.get<uint16_t>();
    uint8_t type = attributes.get<uint8_t>();
    uint16_t recordSize = attributes.get<uint16_t>();
    if (!attributes.ok()) return {};
    std::vector<uint8_t> response(15);
    response[2] = uint8_t(size >> 8);
    response[3] = uint8_t(size);
    response[4] = uint8_t(fileId >> 8);
    response[5] = uint8_t(fileId);
    switch (type) {
        case kMaster:
            response[6] = 0x01;
            break;
        case kDedicated:
            response[6] = 0x02;
            break;
        default:
            response[6] = 0x04;
            response[13] = type == kLinearFixed ? 0x01 : type == kCyclic ? 0x03 : 0x00;
            response[14] = uint8_t(recordSize);
            break;
    }
    response[12] = 2;  // length of the EF data that follows
    return response;
}

aidl::PinState pinState(uint8_t state) {
    // Same values: not initialized (unknown), enabled not verified, verified, disabled, blocked
    return state <= 5 ? aidl::PinState(state) : aidl::PinState::UNKNOWN;
}

int applicationState(uint8_t state) {
    switch (state) {
        case 1:
            return aidl::AppStatus::APP_STATE_DETECTED;
        case 2:
            return aidl::AppStatus::APP_STATE_PIN;
        case 3:
        case 5:  // PIN1 blocked: the PUK unblocks it
            return aidl::AppStatus::APP_STATE_PUK;
        case 4:
            return aidl::AppStatus::APP_STATE_SUBSCRIPTION_PERSO;
        case 7:
            return aidl::AppStatus::APP_STATE_READY;
        default:
            return aidl::AppStatus::APP_STATE_UNKNOWN;
    }
}

aidl::PersoSubstate personalizationState(uint8_t state) {
    switch (state) {
        case 1:
            return aidl::PersoSubstate::IN_PROGRESS;
        case 2:
            return aidl::PersoSubstate::READY;
        default:
            return aidl::PersoSubstate::UNKNOWN;
    }
}

/* Index of an application in the card status: slot in the high byte, 0xFFFF for none */
int32_t applicationIndex(uint16_t index) {
    return index == 0xFFFF || (index >> 8) != 0 ? -1 : index & 0xFF;
}

std::optional<std::vector<uint8_t>> readFile(qmi::Client& uim, Session session, uint16_t fileId,
                                             const std::string& path) {
    qmi::Tlvs req, resp;
    fileRequest(req, session, fileId, path);
    const uint16_t all[2] = {0, 0};  // offset, length: the whole file
    req.put(0x03, all);
    auto result = sendFileRequest(uim, kReadTransparent, req, &resp);
    if (!result || result->sw1 != 0x90) return std::nullopt;
    qmi::Reader content(resp.get(0x11));
    std::vector<uint8_t> bytes = content.array<uint16_t>();
    if (!content.ok()) return std::nullopt;
    return bytes;
}

}  // namespace

Session sessionFor(const std::string& aid) {
    return aid.empty() ? Session::kCardSlot1 : Session::kPrimaryGsmUmts;
}

bool registerCardStatusEvents(qmi::Client& uim) {
    qmi::Tlvs req;
    req.put<uint32_t>(0x01, 1 /* card status */);
    int error;
    return uim.request(kRegisterEvents, req, nullptr, &error) && error == 0;
}

std::optional<aidl::CardStatus> cardStatus(qmi::Client& uim) {
    qmi::Tlvs resp;
    int error;
    if (!uim.request(kGetCardStatus, {}, &resp, &error) || error) return std::nullopt;

    qmi::Reader reader(resp.get(0x10));
    uint16_t gsmUmtsPrimary = reader.get<uint16_t>();
    reader.get<uint16_t>();  // 1x primary
    reader.get<uint16_t>();  // GSM/UMTS secondary
    reader.get<uint16_t>();  // 1x secondary
    uint8_t cards = reader.get<uint8_t>();

    aidl::CardStatus status{
            .cardState = aidl::CardStatus::STATE_ABSENT,
            .gsmUmtsSubscriptionAppIndex = -1,
            .cdmaSubscriptionAppIndex = -1,
            .imsSubscriptionAppIndex = -1,
            .atr = "",
            .iccid = "",
            .eid = "",
            .slotMap = {.physicalSlotId = 0, .portId = 0},
    };
    if (cards == 0) return reader.ok() ? std::optional(status) : std::nullopt;

    uint8_t cardState = reader.get<uint8_t>();
    status.universalPinState = pinState(reader.get<uint8_t>());
    reader.get<uint8_t>();  // UPIN retries
    reader.get<uint8_t>();  // UPUK retries
    reader.get<uint8_t>();  // error code
    uint8_t applications = reader.get<uint8_t>();
    for (uint8_t i = 0; i < applications && reader.ok(); i++) {
        aidl::AppStatus application;
        uint8_t type = reader.get<uint8_t>();
        application.appType =
                type <= aidl::AppStatus::APP_TYPE_ISIM ? type : aidl::AppStatus::APP_TYPE_UNKNOWN;
        application.appState = applicationState(reader.get<uint8_t>());
        application.persoSubstate = personalizationState(reader.get<uint8_t>());
        reader.get<uint8_t>();  // personalization feature
        reader.get<uint8_t>();  // personalization retries
        reader.get<uint8_t>();  // personalization unblock retries
        application.aidPtr = bytesToHexString(reader.array<uint8_t>());
        application.appLabelPtr = "";
        application.pin1Replaced = reader.get<uint8_t>() != 0;
        application.pin1 = pinState(reader.get<uint8_t>());
        reader.get<uint8_t>();  // PIN1 retries
        reader.get<uint8_t>();  // PUK1 retries
        application.pin2 = pinState(reader.get<uint8_t>());
        reader.get<uint8_t>();  // PIN2 retries
        reader.get<uint8_t>();  // PUK2 retries
        if (type == aidl::AppStatus::APP_TYPE_ISIM) status.imsSubscriptionAppIndex = i;
        status.applications.push_back(std::move(application));
    }
    if (!reader.ok()) return std::nullopt;

    status.cardState = cardState == 1   ? aidl::CardStatus::STATE_PRESENT
                       : cardState == 2 ? aidl::CardStatus::STATE_ERROR
                                        : aidl::CardStatus::STATE_ABSENT;
    status.gsmUmtsSubscriptionAppIndex = applicationIndex(gsmUmtsPrimary);
    if (status.cardState == aidl::CardStatus::STATE_PRESENT) {
        auto iccid = readFile(uim, Session::kCardSlot1, minimal::sim::constants::EF_ICCID, "3F00");
        if (iccid) {
            status.iccid = bchToHexString(*iccid);
            status.iccid.erase(status.iccid.find_last_not_of("fF") + 1);
        }
    }
    return status;
}

std::optional<aidl::IccIoResult> fileCommand(qmi::Client& uim, Session session, int command,
                                             uint16_t fileId, const std::string& path, int p1,
                                             int p2, int p3, const std::string& data) {
    qmi::Tlvs req, resp;
    if (!fileRequest(req, session, fileId, path)) return std::nullopt;
    std::vector<uint8_t> bytes = hexStringToBytes(data);
    uint16_t message;
    switch (command) {
        case kReadBinary: {
            const uint16_t range[2] = {uint16_t(p1 << 8 | p2), uint16_t(p3)};
            req.put(0x03, range);
            message = kReadTransparent;
            break;
        }
        case kReadRecord: {
            const uint16_t record[2] = {uint16_t(p1), uint16_t(p3)};
            req.put(0x03, record);
            message = kReadRecordMessage;
            break;
        }
        case kUpdateBinary:
        case kUpdateRecord: {
            uint16_t where = command == kUpdateBinary ? uint16_t(p1 << 8 | p2) : uint16_t(p1);
            std::vector<uint8_t> value = {uint8_t(where), uint8_t(where >> 8),
                                          uint8_t(bytes.size()), uint8_t(bytes.size() >> 8)};
            value.insert(value.end(), bytes.begin(), bytes.end());
            req.put(0x03, value.data(), value.size());
            message = command == kUpdateBinary ? kWriteTransparent : kWriteRecord;
            break;
        }
        case kGetResponse:
            message = kGetFileAttributes;
            break;
        default:
            LOG(WARNING) << "SIM command " << command << " not supported";
            return std::nullopt;
    }

    auto result = sendFileRequest(uim, message, req, &resp);
    if (!result || result->sw1 != 0x90) return result;
    if (command == kGetResponse) {
        result->simResponse = bytesToHexString(gsmGetResponse(resp));
    } else if (command == kReadBinary || command == kReadRecord) {
        qmi::Reader content(resp.get(0x11));
        result->simResponse = bytesToHexString(content.array<uint16_t>());
    }
    return result;
}

std::optional<std::string> imsi(qmi::Client& uim) {
    auto content = readFile(uim, Session::kPrimaryGsmUmts, kEfImsi, "3F007FFF");
    // TS 31.102 4.2.2: length, then the digits in BCD with the parity in the first nibble
    if (!content || content->size() < 2 || (*content)[0] + 1u > content->size()) {
        return std::nullopt;
    }
    std::string digits = bchToHexString({content->data() + 1, (*content)[0]});
    digits.erase(0, 1);
    digits.erase(digits.find_last_not_of("fF") + 1);
    return digits;
}

}  // namespace android::hardware::radio::j606l::uim
