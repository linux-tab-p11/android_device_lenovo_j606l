#pragma once

#include <libminradio/sim/RadioSim.h>

#include "qmi_client.h"

namespace android::hardware::radio::j606l {

/* The SIM in the slot, through the QMI UIM service */
class RadioSim : public minimal::RadioSim {
  public:
    RadioSim(std::shared_ptr<minimal::SlotContext> context);

  protected:
    ::ndk::ScopedAStatus changeIccPinForApp(int32_t serial, const std::string& oldPin,
                                            const std::string& newPin,
                                            const std::string& aid) override;
    ::ndk::ScopedAStatus getFacilityLockForApp(int32_t serial, const std::string& facility,
                                               const std::string& password, int32_t serviceClass,
                                               const std::string& appId) override;
    ::ndk::ScopedAStatus getIccCardStatus(int32_t serial) override;
    ::ndk::ScopedAStatus getImsiForApp(int32_t serial, const std::string& aid) override;
    ::ndk::ScopedAStatus iccCloseLogicalChannelWithSessionInfo(
            int32_t serial,
            const ::aidl::android::hardware::radio::sim::SessionInfo& sessionInfo) override;
    ::ndk::ScopedAStatus iccIoForApp(
            int32_t serial, const ::aidl::android::hardware::radio::sim::IccIo& iccIo) override;
    ::ndk::ScopedAStatus iccOpenLogicalChannel(int32_t serial, const std::string& aid,
                                               int32_t p2) override;
    ::ndk::ScopedAStatus iccTransmitApduBasicChannel(
            int32_t serial, const ::aidl::android::hardware::radio::sim::SimApdu& message) override;
    ::ndk::ScopedAStatus iccTransmitApduLogicalChannel(
            int32_t serial, const ::aidl::android::hardware::radio::sim::SimApdu& message) override;
    ::ndk::ScopedAStatus setFacilityLockForApp(int32_t serial, const std::string& facility,
                                               bool lockState, const std::string& password,
                                               int32_t serviceClass,
                                               const std::string& appId) override;
    ::ndk::ScopedAStatus supplyIccPinForApp(int32_t serial, const std::string& pin,
                                            const std::string& aid) override;
    ::ndk::ScopedAStatus supplyIccPukForApp(int32_t serial, const std::string& puk,
                                            const std::string& pin,
                                            const std::string& aid) override;

  private:
    /*
     * A PIN operation of the USIM: the error and the attempts left. info is
     * the value of the PIN TLV: the PIN id, then the codes with their u8 length.
     */
    std::pair<::aidl::android::hardware::radio::RadioError, int32_t> pinRequest(
            uint16_t message, const std::vector<uint8_t>& info);
    ::aidl::android::hardware::radio::sim::IccIoResult transmit(
            const ::aidl::android::hardware::radio::sim::SimApdu& message,
            std::optional<uint8_t> channel);

    qmi::Client mUim;
};

}  // namespace android::hardware::radio::j606l
