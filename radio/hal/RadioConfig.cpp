#include "RadioConfig.h"

#include <libminradio/debug.h>
#include <libminradio/response.h>

#include <chrono>

#include "uim.h"

#define RADIO_MODULE "ConfigJ606l"

namespace android::hardware::radio::j606l {

using ::aidl::android::hardware::radio::RadioError;
using ::aidl::android::hardware::radio::RadioIndicationType;
using ::android::hardware::radio::minimal::errorResponse;
using ::android::hardware::radio::minimal::noError;
using ::ndk::ScopedAStatus;
namespace aidl = ::aidl::android::hardware::radio::config;
constexpr auto ok = &ScopedAStatus::ok;

RadioConfig::RadioConfig() {
    CHECK(mUim.open(uim::kService, std::chrono::seconds(10))) << "no UIM service";
    mUim.set_indication_handler([this](uint16_t message, const qmi::Tlvs&) {
        if (message != uim::kCardStatusIndication) return;
        auto slots = slotsStatus();
        if (!slots.empty())
            indicate()->simSlotsStatusChanged(RadioIndicationType::UNSOLICITED, slots);
    });
    CHECK(uim::registerCardStatusEvents(mUim));
}

std::vector<aidl::SimSlotStatus> RadioConfig::slotsStatus() {
    auto card = uim::cardStatus(mUim);
    if (!card) return {};
    return {{
            .cardState = card->cardState,
            .atr = card->atr,
            .eid = card->eid,
            .portInfo = {{.iccId = card->iccid, .logicalSlotId = 0, .portActive = true}},
    }};
}

ScopedAStatus RadioConfig::getSimSlotsStatus(int32_t serial) {
    LOG_CALL;
    auto slots = slotsStatus();
    respond()->getSimSlotsStatusResponse(
            slots.empty() ? errorResponse(serial, RadioError::MODEM_ERR) : noError(serial), slots);
    return ok();
}

}  // namespace android::hardware::radio::j606l
