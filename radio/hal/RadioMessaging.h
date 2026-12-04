#pragma once

#include <aidl/android/hardware/radio/messaging/BnRadioMessaging.h>
#include <libminradio/GuaranteedCallback.h>
#include <libminradio/RadioSlotBase.h>

#include <deque>
#include <mutex>

#include "qmi_client.h"

namespace android::hardware::radio::j606l {

/*
 * SMS and cell broadcast through the QMI WMS service. Incoming messages are
 * transferred to us without being stored (but class 2, which goes to the SIM),
 * and the modem waits for the framework's acknowledgement.
 */
class RadioMessaging : public minimal::RadioSlotBase,
                       public ::aidl::android::hardware::radio::messaging::BnRadioMessaging {
  public:
    RadioMessaging(std::shared_ptr<minimal::SlotContext> context);

  protected:
    ::ndk::ScopedAStatus acknowledgeIncomingGsmSmsWithPdu(int32_t serial, bool success,
                                                          const std::string& ackPdu) override;
    ::ndk::ScopedAStatus acknowledgeLastIncomingCdmaSms(
            int32_t serial,
            const ::aidl::android::hardware::radio::messaging::CdmaSmsAck& smsAck) override;
    ::ndk::ScopedAStatus acknowledgeLastIncomingGsmSms(
            int32_t serial, bool success,
            ::aidl::android::hardware::radio::messaging::SmsAcknowledgeFailCause cause) override;
    ::ndk::ScopedAStatus deleteSmsOnRuim(int32_t serial, int32_t index) override;
    ::ndk::ScopedAStatus deleteSmsOnSim(int32_t serial, int32_t index) override;
    ::ndk::ScopedAStatus getCdmaBroadcastConfig(int32_t serial) override;
    ::ndk::ScopedAStatus getGsmBroadcastConfig(int32_t serial) override;
    ::ndk::ScopedAStatus getSmscAddress(int32_t serial) override;
    ::ndk::ScopedAStatus reportSmsMemoryStatus(int32_t serial, bool available) override;
    ::ndk::ScopedAStatus responseAcknowledgement() override;
    ::ndk::ScopedAStatus sendCdmaSms(
            int32_t serial,
            const ::aidl::android::hardware::radio::messaging::CdmaSmsMessage& sms) override;
    ::ndk::ScopedAStatus sendCdmaSmsExpectMore(
            int32_t serial,
            const ::aidl::android::hardware::radio::messaging::CdmaSmsMessage& sms) override;
    ::ndk::ScopedAStatus sendImsSms(
            int32_t serial,
            const ::aidl::android::hardware::radio::messaging::ImsSmsMessage& message) override;
    ::ndk::ScopedAStatus sendSms(
            int32_t serial,
            const ::aidl::android::hardware::radio::messaging::GsmSmsMessage& message) override;
    ::ndk::ScopedAStatus sendSmsExpectMore(
            int32_t serial,
            const ::aidl::android::hardware::radio::messaging::GsmSmsMessage& message) override;
    ::ndk::ScopedAStatus setCdmaBroadcastActivation(int32_t serial, bool activate) override;
    ::ndk::ScopedAStatus setCdmaBroadcastConfig(
            int32_t serial,
            const std::vector<
                    ::aidl::android::hardware::radio::messaging::CdmaBroadcastSmsConfigInfo>&
                    configInfo) override;
    ::ndk::ScopedAStatus setGsmBroadcastActivation(int32_t serial, bool activate) override;
    ::ndk::ScopedAStatus setGsmBroadcastConfig(
            int32_t serial,
            const std::vector<
                    ::aidl::android::hardware::radio::messaging::GsmBroadcastSmsConfigInfo>&
                    configInfo) override;
    ::ndk::ScopedAStatus setResponseFunctions(
            const std::shared_ptr<
                    ::aidl::android::hardware::radio::messaging::IRadioMessagingResponse>& response,
            const std::shared_ptr<
                    ::aidl::android::hardware::radio::messaging::IRadioMessagingIndication>&
                    indication) override;
    ::ndk::ScopedAStatus setSmscAddress(int32_t serial, const std::string& smsc) override;
    ::ndk::ScopedAStatus writeSmsToRuim(
            int32_t serial,
            const ::aidl::android::hardware::radio::messaging::CdmaSmsWriteArgs& cdmaSms) override;
    ::ndk::ScopedAStatus writeSmsToSim(
            int32_t serial,
            const ::aidl::android::hardware::radio::messaging::SmsWriteArgs& smsWriteArgs) override;

    minimal::GuaranteedCallback<
            ::aidl::android::hardware::radio::messaging::IRadioMessagingIndication,
            ::aidl::android::hardware::radio::messaging::IRadioMessagingIndicationDefault, true>
            indicate;
    minimal::GuaranteedCallback<
            ::aidl::android::hardware::radio::messaging::IRadioMessagingResponse,
            ::aidl::android::hardware::radio::messaging::IRadioMessagingResponseDefault>
            respond;

  private:
    void onEventReport(const qmi::Tlvs& tlvs);
    void send(int32_t serial,
              const ::aidl::android::hardware::radio::messaging::GsmSmsMessage& message);
    /* Acknowledges the oldest message waiting for it; false if there is none */
    bool acknowledge(bool success, uint8_t tpCause);

    qmi::Client mWms;

    std::mutex mGuard;
    std::deque<uint32_t> mUnacknowledged;  // transaction ids, oldest first
};

}  // namespace android::hardware::radio::j606l
