#include "RadioModem.h"

#include <libminradio/debug.h>
#include <libminradio/response.h>

#include <chrono>

#define RADIO_MODULE "ModemJ606l"

namespace android::hardware::radio::j606l {

using ::aidl::android::hardware::radio::RadioError;
using ::aidl::android::hardware::radio::RadioIndicationType;
using ::aidl::android::hardware::radio::RadioTechnology;
using ::android::hardware::radio::minimal::errorResponse;
using ::android::hardware::radio::minimal::noError;
using ::ndk::ScopedAStatus;
namespace aidl = ::aidl::android::hardware::radio::modem;
constexpr auto ok = &ScopedAStatus::ok;

namespace {

constexpr uint32_t kDms = 2;
constexpr uint16_t kEventReport = 0x01;
constexpr uint16_t kGetRevision = 0x23;
constexpr uint16_t kGetIds = 0x25;
constexpr uint16_t kGetOperatingMode = 0x2D;
constexpr uint16_t kSetOperatingMode = 0x2E;

/* Operating modes: online, or low power (radio off, SIM still readable) */
constexpr uint8_t kOnline = 0;
constexpr uint8_t kLowPower = 1;

aidl::RadioState radioState(uint8_t mode) {
    return mode == kOnline ? aidl::RadioState::ON : aidl::RadioState::OFF;
}

}  // namespace

RadioModem::RadioModem(std::shared_ptr<minimal::SlotContext> context)
    : minimal::RadioModem(context,
                          {RadioTechnology::GSM, RadioTechnology::GPRS, RadioTechnology::EDGE,
                           RadioTechnology::UMTS, RadioTechnology::HSDPA, RadioTechnology::HSUPA,
                           RadioTechnology::HSPA, RadioTechnology::HSPAP, RadioTechnology::LTE}) {
    CHECK(mDms.open(kDms, std::chrono::seconds(10))) << "no DMS service";
    mDms.set_indication_handler([this](uint16_t message, const qmi::Tlvs& tlvs) {
        uint8_t mode;
        if (message == kEventReport && tlvs.get(0x14, mode)) {
            indicate()->radioStateChanged(RadioIndicationType::UNSOLICITED, radioState(mode));
        }
    });
    qmi::Tlvs req;
    req.put<uint8_t>(0x14, 1);  // report the operating mode
    int error;
    CHECK(mDms.request(kEventReport, req, nullptr, &error) && !error);
}

void RadioModem::onUpdatedResponseFunctions() {
    indicate()->rilConnected(RadioIndicationType::UNSOLICITED);
    qmi::Tlvs resp;
    int error;
    uint8_t mode;
    if (mDms.request(kGetOperatingMode, {}, &resp, &error) && !error && resp.get(0x01, mode)) {
        indicate()->radioStateChanged(RadioIndicationType::UNSOLICITED, radioState(mode));
    }
}

bool RadioModem::setOnline(bool online) {
    qmi::Tlvs req;
    req.put<uint8_t>(0x01, online ? kOnline : kLowPower);
    int error;
    return mDms.request(kSetOperatingMode, req, nullptr, &error) && !error;
}

ScopedAStatus RadioModem::getBasebandVersion(int32_t serial) {
    LOG_CALL;
    qmi::Tlvs resp;
    int error;
    std::optional<std::string> revision;
    if (mDms.request(kGetRevision, {}, &resp, &error) && !error) revision = resp.string(0x01);
    respond()->getBasebandVersionResponse(
            revision ? noError(serial) : errorResponse(serial, RadioError::MODEM_ERR),
            revision.value_or(""));
    return ok();
}

ScopedAStatus RadioModem::getImei(int32_t serial) {
    LOG_CALL;
    qmi::Tlvs resp;
    int error;
    std::optional<std::string> imei;
    if (mDms.request(kGetIds, {}, &resp, &error) && !error) imei = resp.string(0x11);
    if (!imei) {
        respond()->getImeiResponse(errorResponse(serial, RadioError::MODEM_ERR), {});
        return ok();
    }
    aidl::ImeiInfo info{
            .type = aidl::ImeiInfo::ImeiType::PRIMARY,
            .imei = *imei,
            .svn = resp.string(0x13).value_or(""),
    };
    respond()->getImeiResponse(noError(serial), info);
    return ok();
}

ScopedAStatus RadioModem::setRadioPower(int32_t serial, bool powerOn, bool forEmergencyCall,
                                        bool preferredForEmergencyCall) {
    LOG_CALL << powerOn << ' ' << forEmergencyCall << ' ' << preferredForEmergencyCall;
    // The new state comes with the operating mode event
    respond()->setRadioPowerResponse(
            setOnline(powerOn) ? noError(serial) : errorResponse(serial, RadioError::MODEM_ERR));
    return ok();
}

ScopedAStatus RadioModem::requestShutdown(int32_t serial) {
    LOG_CALL;
    respond()->requestShutdownResponse(
            setOnline(false) ? noError(serial) : errorResponse(serial, RadioError::MODEM_ERR));
    return ok();
}

}  // namespace android::hardware::radio::j606l
