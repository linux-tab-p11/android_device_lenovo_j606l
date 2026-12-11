#pragma once

#include <libminradio/data/RadioData.h>
#include <netinet/in.h>

#include <map>
#include <memory>
#include <mutex>
#include <variant>

#include "qmi_client.h"

namespace android::hardware::radio::j606l {

/*
 * Data calls through the QMI WDS service, on rmnet links over the IPA
 * network device (rmnet_ipa0). Each call has a mux id, which is also its cid,
 * and a link rmnet_data<mux id - 1> that lives as long as the call and carries
 * its addresses (the framework adds routes and DNS servers, not addresses).
 * A call holds one WDS client per IP family, because the modem ends a call
 * when the client that started it goes away.
 */
class RadioData : public minimal::RadioData {
  public:
    RadioData(std::shared_ptr<minimal::SlotContext> context);

  protected:
    ::ndk::ScopedAStatus deactivateDataCall(
            int32_t serial, int32_t cid,
            ::aidl::android::hardware::radio::data::DataRequestReason reason) override;
    ::ndk::ScopedAStatus setupDataCall(
            int32_t serial, ::aidl::android::hardware::radio::AccessNetwork accessNetwork,
            const ::aidl::android::hardware::radio::data::DataProfileInfo& dataProfileInfo,
            bool roamingAllowed, ::aidl::android::hardware::radio::data::DataRequestReason reason,
            const std::vector<::aidl::android::hardware::radio::data::LinkAddress>& addresses,
            const std::vector<std::string>& dnses, int32_t pduSessionId,
            const std::optional<::aidl::android::hardware::radio::data::SliceInfo>& sliceInfo,
            bool matchAllRuleAllowed) override;
    ::ndk::ScopedAStatus setInitialAttachApn(
            int32_t serial,
            const std::optional<::aidl::android::hardware::radio::data::DataProfileInfo>& profile)
            override;

  private:
    /* The connection of one IP family of a call */
    struct Connection {
        uint8_t ipFamily;  // 4 or 6
        qmi::Client wds;
        uint32_t handle = 0;
        std::variant<in_addr, in6_addr> address;
        uint8_t prefixLength = 0;
    };
    using Call = std::vector<std::unique_ptr<Connection>>;

    /* Starts the connection of an IP family on a mux id; sets cause on failure */
    std::unique_ptr<Connection> connect(
            uint8_t muxId, uint8_t ipFamily,
            const ::aidl::android::hardware::radio::data::DataProfileInfo& profile,
            ::aidl::android::hardware::radio::data::DataCallFailCause* cause);
    /*
     * Reads the address of a connection, and adds it with the gateways, DNS
     * servers and MTU to the call's result
     */
    bool readSettings(Connection& connection,
                      ::aidl::android::hardware::radio::data::SetupDataCallResult* result);
    /* Stops and forgets a call, which the modem may have ended already; false if unknown */
    bool endCall(uint8_t muxId);

    std::mutex mCallsGuard;
    std::map<uint8_t, Call> mCalls;  // by mux id; empty while being set up
};

}  // namespace android::hardware::radio::j606l
