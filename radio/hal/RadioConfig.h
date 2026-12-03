#pragma once

#include <libminradio/config/RadioConfig.h>

#include "qmi_client.h"

namespace android::hardware::radio::j606l {

/* The single SIM slot, through the QMI UIM service */
class RadioConfig : public minimal::RadioConfig {
  public:
    RadioConfig();

  protected:
    ::ndk::ScopedAStatus getSimSlotsStatus(int32_t serial) override;

  private:
    std::vector<::aidl::android::hardware::radio::config::SimSlotStatus> slotsStatus();

    qmi::Client mUim;
};

}  // namespace android::hardware::radio::j606l
