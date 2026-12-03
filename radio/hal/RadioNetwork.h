#pragma once

#include <libminradio/network/RadioNetwork.h>

#include <map>
#include <mutex>

#include "qmi_client.h"

namespace android::hardware::radio::j606l {

/* Registration, signal and network selection, through the QMI NAS service */
class RadioNetwork : public minimal::RadioNetwork {
  public:
    RadioNetwork(std::shared_ptr<minimal::SlotContext> context);

  protected:
    ::ndk::ScopedAStatus getAllowedNetworkTypesBitmap(int32_t serial) override;
    ::ndk::ScopedAStatus getDataRegistrationState(int32_t serial) override;
    ::ndk::ScopedAStatus getNetworkSelectionMode(int32_t serial) override;
    ::ndk::ScopedAStatus getSignalStrength(int32_t serial) override;
    ::ndk::ScopedAStatus getVoiceRadioTechnology(int32_t serial) override;
    ::ndk::ScopedAStatus getVoiceRegistrationState(int32_t serial) override;
    ::ndk::ScopedAStatus setAllowedNetworkTypesBitmap(int32_t serial,
                                                      int32_t networkTypeBitmap) override;
    ::ndk::ScopedAStatus setNetworkSelectionModeAutomatic(int32_t serial) override;
    ::ndk::ScopedAStatus setNetworkSelectionModeManual(
            int32_t serial, const std::string& operatorNumeric,
            ::aidl::android::hardware::radio::AccessNetwork ran) override;

  private:
    /* The radio access technology the modem is on, from its system info */
    struct System {
        ::aidl::android::hardware::radio::RadioTechnology rat;
        uint8_t service;  // none, limited, available...
        uint8_t domain;   // circuit or packet switched
        bool roaming;
        bool rejected;
        uint8_t rejectCause;
        std::string mcc, mnc;
        uint16_t lac;
        uint32_t cid;
        uint16_t tac;
    };

    std::optional<System> servingSystem();
    ::aidl::android::hardware::radio::network::RegStateResult registration(
            const std::optional<System>& system, uint8_t domain);
    ::aidl::android::hardware::radio::network::CellIdentity cellIdentity(const System& system);
    ::aidl::android::hardware::radio::network::OperatorInfo operatorInfo(const std::string& mcc,
                                                                         const std::string& mnc);
    bool setNetworkSelection(uint8_t mode, const std::string& mcc, const std::string& mnc);

    qmi::Client mNas;

    std::mutex mOperatorNamesGuard;
    std::map<std::string, ::aidl::android::hardware::radio::network::OperatorInfo> mOperatorNames;
};

}  // namespace android::hardware::radio::j606l
