#include "RadioNetwork.h"

#include <aidl/android/hardware/radio/RadioAccessFamily.h>
#include <aidl/android/hardware/radio/RadioConst.h>
#include <libminradio/debug.h>
#include <libminradio/network/structs.h>
#include <libminradio/response.h>

#include <algorithm>
#include <charconv>
#include <chrono>

#define RADIO_MODULE "NetworkJ606l"

namespace android::hardware::radio::j606l {

using namespace ::android::hardware::radio::minimal::binder_printing;
using ::aidl::android::hardware::radio::AccessNetwork;
using ::aidl::android::hardware::radio::RadioAccessFamily;
using ::aidl::android::hardware::radio::RadioConst;
using ::aidl::android::hardware::radio::RadioError;
using ::aidl::android::hardware::radio::RadioIndicationType;
using ::aidl::android::hardware::radio::RadioTechnology;
using ::android::hardware::radio::minimal::errorResponse;
using ::android::hardware::radio::minimal::noError;
using ::ndk::ScopedAStatus;
namespace aidl = ::aidl::android::hardware::radio::network;
namespace structs = ::android::hardware::radio::minimal::structs;
constexpr auto ok = &ScopedAStatus::ok;

namespace {

constexpr uint32_t kNas = 3;
constexpr uint16_t kRegisterIndications = 0x03;
constexpr uint16_t kSetSystemSelectionPreference = 0x33;
constexpr uint16_t kGetSystemSelectionPreference = 0x34;
constexpr uint16_t kGetCellLocationInfo = 0x43;
constexpr uint16_t kGetPlmnName = 0x44;
constexpr uint16_t kGetSystemInfo = 0x4D;
constexpr uint16_t kSystemInfoIndication = 0x4E;
constexpr uint16_t kGetSignalInfo = 0x4F;
constexpr uint16_t kSignalInfoIndication = 0x51;
constexpr uint16_t kConfigSignalInfo = 0x6C;

/* Service status and service domain of the system info */
constexpr uint8_t kServiceLimited = 1;
constexpr uint8_t kServiceAvailable = 2;
constexpr uint8_t kCircuitSwitched = 1;
constexpr uint8_t kPacketSwitched = 2;

/* Mode preference bits of the system selection */
constexpr uint16_t kModeGsm = 1 << 2;
constexpr uint16_t kModeUmts = 1 << 3;
constexpr uint16_t kModeLte = 1 << 4;

constexpr int32_t raf(RadioAccessFamily family) {
    return static_cast<int32_t>(family);
}
constexpr int32_t kGsmFamily =
        raf(RadioAccessFamily::GSM) | raf(RadioAccessFamily::GPRS) | raf(RadioAccessFamily::EDGE);
constexpr int32_t kUmtsFamily = raf(RadioAccessFamily::UMTS) | raf(RadioAccessFamily::HSDPA) |
                                raf(RadioAccessFamily::HSUPA) | raf(RadioAccessFamily::HSPA) |
                                raf(RadioAccessFamily::HSPAP);
constexpr int32_t kLteFamily = raf(RadioAccessFamily::LTE);

constexpr int32_t kUnavailable = RadioConst::VALUE_UNAVAILABLE;

/* E-UTRA band of a downlink EARFCN (TS 36.101 table 5.7.3-1), for the bands of this modem */
std::optional<aidl::EutranBands> lteBand(uint16_t earfcn) {
    constexpr struct {
        int band;
        uint16_t first, last;
    } kBands[] = {
            {1, 0, 599},        {2, 600, 1199},   {3, 1200, 1949},    {4, 1950, 2399},
            {5, 2400, 2649},    {7, 2750, 3449},  {8, 3450, 3799},    {19, 6000, 6149},
            {20, 6150, 6449},   {28, 9210, 9659}, {38, 37750, 38249}, {40, 38650, 39649},
            {41, 39650, 41589},
    };
    for (const auto& band : kBands) {
        if (earfcn >= band.first && earfcn <= band.last) return aidl::EutranBands(band.band);
    }
    return std::nullopt;
}

/* Signal info (the response and the indication carry the same TLVs) */
aidl::SignalStrength signalStrength(const qmi::Tlvs& tlvs) {
    aidl::SignalStrength signal = structs::makeSignalStrength();
    int8_t gsmRssi;
    if (tlvs.get(0x12, gsmRssi)) {
        signal.gsm.signalStrength = structs::rssiToSignalStrength(gsmRssi);
        signal.gsm.bitErrorRate = 99;  // unknown
    }
    qmi::Reader wcdma(tlvs.get(0x13));
    int8_t wcdmaRssi = wcdma.get<int8_t>();
    if (wcdma.ok()) {
        signal.wcdma.signalStrength = structs::rssiToSignalStrength(wcdmaRssi);
        signal.wcdma.bitErrorRate = 99;
        int16_t rscp;
        // TS 27.007 8.69: 0 for -120 dBm or less, 96 for -25 dBm or more, 255 unknown
        signal.wcdma.rscp = tlvs.get(0x19, rscp) ? std::clamp(rscp + 120, 0, 96) : 255;
        signal.wcdma.ecno = 255;
    }
    qmi::Reader lte(tlvs.get(0x14));
    int8_t rssi = lte.get<int8_t>();
    int8_t rsrq = lte.get<int8_t>();
    int16_t rsrp = lte.get<int16_t>();
    int16_t snr = lte.get<int16_t>();  // 0.1 dB, like rssnr
    if (lte.ok()) {
        signal.lte.signalStrength = structs::rssiToSignalStrength(rssi);
        signal.lte.rsrp = structs::validateRsrp(rsrp);
        signal.lte.rsrq = structs::validateRsrq(rsrq);
        signal.lte.rssnr = std::clamp<int32_t>(snr, -200, 300);
    }
    return signal;
}

/* Digits of an MCC, MNC or PLMN as a number; nullopt if it is not made of digits */
std::optional<uint32_t> plmnNumber(const std::string& digits) {
    uint32_t value;
    auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (digits.empty() || error != std::errc() || end != digits.data() + digits.size()) {
        return std::nullopt;
    }
    return value;
}

/* MCC or MNC of the system info: three characters, unused ones are 0xFF */
std::string plmnDigits(qmi::Reader& reader) {
    std::string digits = reader.string(3);
    digits.erase(
            std::remove_if(digits.begin(), digits.end(), [](char c) { return c < '0' || c > '9'; }),
            digits.end());
    return digits;
}

}  // namespace

RadioNetwork::RadioNetwork(std::shared_ptr<minimal::SlotContext> context)
    : minimal::RadioNetwork(context) {
    CHECK(mNas.open(kNas, std::chrono::seconds(10))) << "no NAS service";
    mNas.set_indication_handler([this](uint16_t message, const qmi::Tlvs& tlvs) {
        if (message == kSystemInfoIndication) {
            indicate()->networkStateChanged(RadioIndicationType::UNSOLICITED);
        } else if (message == kSignalInfoIndication) {
            indicate()->currentSignalStrength(RadioIndicationType::UNSOLICITED,
                                              signalStrength(tlvs));
        }
    });
    qmi::Tlvs req;
    req.put<uint8_t>(0x13, 0);  // no serving system events: the system info replaces them
    req.put<uint8_t>(0x18, 1);
    req.put<uint8_t>(0x19, 1);
    int error;
    CHECK(mNas.request(kRegisterIndications, req, nullptr, &error) && !error);

    // A signal indication at every 3 dB of change (deltas in 0.1 dB)
    req = qmi::Tlvs();
    req.put<uint16_t>(0x1D, 30);  // GSM RSSI
    req.put<uint16_t>(0x1F, 30);  // WCDMA RSSI
    req.put<uint16_t>(0x23, 30);  // LTE RSSI
    req.put<uint16_t>(0x29, 30);  // LTE RSRP
    if (!mNas.request(kConfigSignalInfo, req, nullptr, &error) || error) {
        LOG(WARNING) << "signal reporting not configured: error " << error;
    }
}

std::optional<RadioNetwork::System> RadioNetwork::servingSystem() {
    qmi::Tlvs resp;
    int error;
    if (!mNas.request(kGetSystemInfo, {}, &resp, &error) || error) return std::nullopt;

    // Service status and system info TLVs, best technology first
    constexpr struct {
        RadioTechnology rat;
        uint8_t serviceTlv, infoTlv;
    } kTechnologies[] = {
            {RadioTechnology::LTE, 0x14, 0x19},
            {RadioTechnology::UMTS, 0x13, 0x18},
            {RadioTechnology::GSM, 0x12, 0x17},
    };
    std::optional<System> limited;
    for (const auto& technology : kTechnologies) {
        uint8_t service;
        if (!resp.get(technology.serviceTlv, service)) continue;
        if (service != kServiceAvailable && service != kServiceLimited) continue;

        qmi::Reader info(resp.get(technology.infoTlv));
        System system{.rat = technology.rat, .service = service};
        bool domainValid = info.get<uint8_t>();
        system.domain = info.get<uint8_t>();
        if (!domainValid) system.domain = 0;
        info.get<uint16_t>();  // service capability
        bool roamingValid = info.get<uint8_t>();
        uint8_t roaming = info.get<uint8_t>();
        system.roaming = roamingValid && roaming != 0;
        info.get<uint16_t>();  // forbidden
        bool lacValid = info.get<uint8_t>();
        system.lac = info.get<uint16_t>();
        if (!lacValid) system.lac = 0;
        bool cidValid = info.get<uint8_t>();
        system.cid = info.get<uint32_t>();
        if (!cidValid) system.cid = 0;
        system.rejected = info.get<uint8_t>();
        info.get<uint8_t>();  // rejected domain
        system.rejectCause = info.get<uint8_t>();
        info.get<uint8_t>();  // network id valid
        system.mcc = plmnDigits(info);
        system.mnc = plmnDigits(info);
        if (technology.rat == RadioTechnology::LTE) {
            bool tacValid = info.get<uint8_t>();
            system.tac = info.get<uint16_t>();
            if (!tacValid) system.tac = 0;
        } else if (technology.rat == RadioTechnology::GSM) {
            bool egprsValid = info.get<uint8_t>();
            bool egprs = info.get<uint8_t>();
            system.rat = egprsValid && egprs ? RadioTechnology::EDGE : RadioTechnology::GPRS;
        } else {
            info.get<uint16_t>();  // HS call status
            bool hsValid = info.get<uint8_t>();
            uint8_t hs = info.get<uint8_t>();  // HSDPA, HSUPA, both, HSPA+ and beyond
            if (hsValid && hs != 0) {
                system.rat = hs == 1   ? RadioTechnology::HSDPA
                             : hs == 2 ? RadioTechnology::HSUPA
                             : hs == 3 ? RadioTechnology::HSPA
                                       : RadioTechnology::HSPAP;
            }
        }
        if (!info.ok()) continue;
        if (service == kServiceAvailable) return system;
        if (!limited) limited = system;
    }
    return limited;
}

aidl::OperatorInfo RadioNetwork::operatorInfo(const std::string& mcc, const std::string& mnc) {
    std::string numeric = mcc + mnc;
    {
        std::lock_guard<std::mutex> lock(mOperatorNamesGuard);
        auto it = mOperatorNames.find(numeric);
        if (it != mOperatorNames.end()) return it->second;
    }
    aidl::OperatorInfo info{
            .alphaLong = numeric,
            .alphaShort = numeric,
            .operatorNumeric = numeric,
            .status = aidl::OperatorInfo::STATUS_CURRENT,
    };
    auto mccNumber = plmnNumber(mcc), mncNumber = plmnNumber(mnc);
    if (!mccNumber || !mncNumber) return info;
    qmi::Tlvs req, resp;
    const uint16_t plmn[2] = {uint16_t(*mccNumber), uint16_t(*mncNumber)};
    req.put(0x01, plmn);
    req.put<uint8_t>(0x11, mnc.size() == 3);
    int error;
    if (!mNas.request(kGetPlmnName, req, &resp, &error) || error) return info;

    // EONS names: encodings 0 (unspecified) and 1 (ASCII) are plain text
    qmi::Reader names(resp.get(0x10));
    names.get<uint8_t>();  // service provider name encoding
    names.array<uint8_t>();
    uint8_t shortEncoding = names.get<uint8_t>();
    names.get<uint16_t>();  // country initials, spare bits
    std::vector<uint8_t> shortName = names.array<uint8_t>();
    uint8_t longEncoding = names.get<uint8_t>();
    names.get<uint16_t>();
    std::vector<uint8_t> longName = names.array<uint8_t>();
    if (!names.ok()) return info;
    if (shortEncoding <= 1 && !shortName.empty())
        info.alphaShort.assign(shortName.begin(), shortName.end());
    if (longEncoding <= 1 && !longName.empty())
        info.alphaLong.assign(longName.begin(), longName.end());

    std::lock_guard<std::mutex> lock(mOperatorNamesGuard);
    mOperatorNames[numeric] = info;
    return info;
}

aidl::CellIdentity RadioNetwork::cellIdentity(const System& system) {
    qmi::Tlvs location;
    int error;
    if (!mNas.request(kGetCellLocationInfo, {}, &location, &error) || error) {
        location = qmi::Tlvs();
    }
    aidl::OperatorInfo names = operatorInfo(system.mcc, system.mnc);

    if (system.rat == RadioTechnology::LTE) {
        aidl::CellIdentityLte lte{
                .mcc = system.mcc,
                .mnc = system.mnc,
                .ci = int32_t(system.cid),
                .pci = kUnavailable,
                .tac = system.tac,
                .earfcn = kUnavailable,
                .operatorNames = names,
                .bandwidth = kUnavailable,
        };
        // Intrafrequency LTE info: idle, PLMN, TAC, cell id, EARFCN, physical cell id
        qmi::Reader cell(location.get(0x13));
        cell.bytes(1 + 3 + 2 + 4);
        uint16_t earfcn = cell.get<uint16_t>();
        uint16_t pci = cell.get<uint16_t>();
        if (cell.ok()) {
            lte.earfcn = earfcn;
            lte.pci = pci;
            if (auto band = lteBand(earfcn)) lte.bands = {*band};
        }
        return aidl::CellIdentity::make<aidl::CellIdentity::lte>(std::move(lte));
    }
    if (system.rat == RadioTechnology::EDGE || system.rat == RadioTechnology::GPRS) {
        aidl::CellIdentityGsm gsm{
                .mcc = system.mcc,
                .mnc = system.mnc,
                .lac = system.lac,
                .cid = int32_t(system.cid),
                .arfcn = kUnavailable,
                .bsic = int8_t(RadioConst::VALUE_UNAVAILABLE_BYTE),
                .operatorNames = names,
        };
        // GERAN info: cell id, PLMN, LAC, ARFCN, BSIC
        qmi::Reader cell(location.get(0x10));
        cell.bytes(4 + 3 + 2);
        uint16_t arfcn = cell.get<uint16_t>();
        uint8_t bsic = cell.get<uint8_t>();
        if (cell.ok()) {
            gsm.arfcn = arfcn;
            gsm.bsic = int8_t(bsic);
        }
        return aidl::CellIdentity::make<aidl::CellIdentity::gsm>(std::move(gsm));
    }
    aidl::CellIdentityWcdma wcdma{
            .mcc = system.mcc,
            .mnc = system.mnc,
            .lac = system.lac,
            .cid = int32_t(system.cid),
            .psc = kUnavailable,
            .uarfcn = kUnavailable,
            .operatorNames = names,
    };
    // UMTS info: cell id (16 bits), PLMN, LAC, UARFCN, primary scrambling code
    qmi::Reader cell(location.get(0x11));
    cell.bytes(2 + 3 + 2);
    uint16_t uarfcn = cell.get<uint16_t>();
    uint16_t psc = cell.get<uint16_t>();
    if (cell.ok()) {
        wcdma.uarfcn = uarfcn;
        wcdma.psc = psc;
    }
    return aidl::CellIdentity::make<aidl::CellIdentity::wcdma>(std::move(wcdma));
}

aidl::RegStateResult RadioNetwork::registration(const std::optional<System>& system,
                                                uint8_t domain) {
    aidl::RegStateResult result{.regState = aidl::RegState::NOT_REG_MT_SEARCHING_OP};
    if (!system) return result;
    if (system->service == kServiceAvailable && (system->domain & domain)) {
        result.regState = system->roaming ? aidl::RegState::REG_ROAMING : aidl::RegState::REG_HOME;
    } else if (system->rejected) {
        result.regState = aidl::RegState::REG_DENIED;
        result.reasonForDenial = aidl::RegistrationFailCause(system->rejectCause);
    } else if (system->service == kServiceLimited) {
        result.regState = aidl::RegState::NOT_REG_MT_SEARCHING_OP_EM;
    }
    result.rat = system->rat;
    result.cellIdentity = cellIdentity(*system);
    result.registeredPlmn = system->mcc + system->mnc;
    if (system->rat == RadioTechnology::LTE) {
        result.accessTechnologySpecificInfo = aidl::AccessTechnologySpecificInfo::make<
                aidl::AccessTechnologySpecificInfo::eutranInfo>();
    }
    return result;
}

ScopedAStatus RadioNetwork::getDataRegistrationState(int32_t serial) {
    LOG_CALL;
    respond()->getDataRegistrationStateResponse(noError(serial),
                                                registration(servingSystem(), kPacketSwitched));
    return ok();
}

ScopedAStatus RadioNetwork::getVoiceRegistrationState(int32_t serial) {
    LOG_CALL;
    respond()->getVoiceRegistrationStateResponse(noError(serial),
                                                 registration(servingSystem(), kCircuitSwitched));
    return ok();
}

ScopedAStatus RadioNetwork::getVoiceRadioTechnology(int32_t serial) {
    LOG_CALL;
    auto system = servingSystem();
    respond()->getVoiceRadioTechnologyResponse(noError(serial),
                                               system ? system->rat : RadioTechnology::UNKNOWN);
    return ok();
}

ScopedAStatus RadioNetwork::getSignalStrength(int32_t serial) {
    LOG_CALL;
    qmi::Tlvs resp;
    int error;
    if (!mNas.request(kGetSignalInfo, {}, &resp, &error) || error) {
        respond()->getSignalStrengthResponse(errorResponse(serial, RadioError::MODEM_ERR),
                                             structs::makeSignalStrength());
        return ok();
    }
    respond()->getSignalStrengthResponse(noError(serial), signalStrength(resp));
    return ok();
}

bool RadioNetwork::setNetworkSelection(uint8_t mode, const std::string& mcc,
                                       const std::string& mnc) {
    qmi::Tlvs req;
    struct __attribute__((packed)) {
        uint8_t mode;
        uint16_t mcc, mnc;
    } selection = {mode, uint16_t(plmnNumber(mcc).value_or(0)),
                   uint16_t(plmnNumber(mnc).value_or(0))};
    req.put(0x16, selection);
    if (mnc.size() == 3) req.put<uint8_t>(0x1A, 1);
    int error;
    return mNas.request(kSetSystemSelectionPreference, req, nullptr, &error) && !error;
}

ScopedAStatus RadioNetwork::getNetworkSelectionMode(int32_t serial) {
    LOG_CALL;
    qmi::Tlvs resp;
    int error;
    uint8_t mode;
    if (!mNas.request(kGetSystemSelectionPreference, {}, &resp, &error) || error ||
        !resp.get(0x16, mode)) {
        respond()->getNetworkSelectionModeResponse(errorResponse(serial, RadioError::MODEM_ERR),
                                                   false);
        return ok();
    }
    respond()->getNetworkSelectionModeResponse(noError(serial), mode == 1 /* manual */);
    return ok();
}

ScopedAStatus RadioNetwork::setNetworkSelectionModeAutomatic(int32_t serial) {
    LOG_CALL;
    respond()->setNetworkSelectionModeAutomaticResponse(
            setNetworkSelection(0, "", "") ? noError(serial)
                                           : errorResponse(serial, RadioError::MODEM_ERR));
    return ok();
}

ScopedAStatus RadioNetwork::setNetworkSelectionModeManual(int32_t serial,
                                                          const std::string& operatorNumeric,
                                                          AccessNetwork ran) {
    LOG_CALL << operatorNumeric << ' ' << ran;
    if (operatorNumeric.size() < 5 || operatorNumeric.size() > 6 || !plmnNumber(operatorNumeric)) {
        respond()->setNetworkSelectionModeManualResponse(
                errorResponse(serial, RadioError::INVALID_ARGUMENTS));
        return ok();
    }
    bool selected = setNetworkSelection(1, operatorNumeric.substr(0, 3), operatorNumeric.substr(3));
    respond()->setNetworkSelectionModeManualResponse(
            selected ? noError(serial) : errorResponse(serial, RadioError::MODEM_ERR));
    return ok();
}

ScopedAStatus RadioNetwork::getAllowedNetworkTypesBitmap(int32_t serial) {
    LOG_CALL;
    qmi::Tlvs resp;
    int error;
    uint16_t modes;
    if (!mNas.request(kGetSystemSelectionPreference, {}, &resp, &error) || error ||
        !resp.get(0x11, modes)) {
        respond()->getAllowedNetworkTypesBitmapResponse(
                errorResponse(serial, RadioError::MODEM_ERR), 0);
        return ok();
    }
    int32_t bitmap = (modes & kModeGsm ? kGsmFamily : 0) | (modes & kModeUmts ? kUmtsFamily : 0) |
                     (modes & kModeLte ? kLteFamily : 0);
    respond()->getAllowedNetworkTypesBitmapResponse(noError(serial), bitmap);
    return ok();
}

ScopedAStatus RadioNetwork::setAllowedNetworkTypesBitmap(int32_t serial, int32_t bitmap) {
    LOG_CALL << bitmap;
    uint16_t modes = (bitmap & kGsmFamily ? kModeGsm : 0) | (bitmap & kUmtsFamily ? kModeUmts : 0) |
                     (bitmap & kLteFamily ? kModeLte : 0);
    if (!modes) {
        respond()->setAllowedNetworkTypesBitmapResponse(
                errorResponse(serial, RadioError::INVALID_ARGUMENTS));
        return ok();
    }
    qmi::Tlvs req;
    req.put(0x11, modes);
    int error;
    if (!mNas.request(kSetSystemSelectionPreference, req, nullptr, &error) || error) {
        respond()->setAllowedNetworkTypesBitmapResponse(
                errorResponse(serial, RadioError::MODEM_ERR));
        return ok();
    }
    respond()->setAllowedNetworkTypesBitmapResponse(noError(serial));
    return ok();
}

}  // namespace android::hardware::radio::j606l
