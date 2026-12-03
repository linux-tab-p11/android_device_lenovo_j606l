#pragma once

#include <libminradio/modem/RadioModem.h>

#include "qmi_client.h"

namespace android::hardware::radio::j606l {

/* The modem itself, through the QMI DMS service: identity and radio power */
class RadioModem : public minimal::RadioModem {
  public:
    RadioModem(std::shared_ptr<minimal::SlotContext> context);

  protected:
    void onUpdatedResponseFunctions() override;

    ::ndk::ScopedAStatus getBasebandVersion(int32_t serial) override;
    ::ndk::ScopedAStatus getImei(int32_t serial) override;
    ::ndk::ScopedAStatus requestShutdown(int32_t serial) override;
    ::ndk::ScopedAStatus setRadioPower(int32_t serial, bool powerOn, bool forEmergencyCall,
                                       bool preferredForEmergencyCall) override;

  private:
    bool setOnline(bool online);

    qmi::Client mDms;
};

}  // namespace android::hardware::radio::j606l
