#include "RadioData.h"

#include <aidl/android/hardware/radio/RadioConst.h>
#include <android-base/file.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>
#include <arpa/inet.h>
#include <libminradio/debug.h>
#include <libminradio/response.h>
#include <libnetdevice/libnetdevice.h>
#include <libnl++/MessageFactory.h>
#include <libnl++/Socket.h>
#include <linux/if_link.h>
#include <linux/rtnetlink.h>
#include <net/if.h>

#include <chrono>
#include <thread>

#define RADIO_MODULE "DataJ606l"

namespace android::hardware::radio::j606l {

using namespace ::android::hardware::radio::minimal::binder_printing;
using ::aidl::android::hardware::radio::AccessNetwork;
using ::aidl::android::hardware::radio::RadioConst;
using ::aidl::android::hardware::radio::RadioError;
using ::android::hardware::radio::minimal::errorResponse;
using ::android::hardware::radio::minimal::noError;
using ::ndk::ScopedAStatus;
namespace aidl = ::aidl::android::hardware::radio::data;
constexpr auto ok = &ScopedAStatus::ok;

namespace {

constexpr uint32_t kWds = 1;
constexpr uint32_t kWda = 26;
constexpr uint32_t kDpm = 47;

constexpr uint16_t kStartNetwork = 0x20;
constexpr uint16_t kStopNetwork = 0x21;
constexpr uint16_t kPacketServiceStatus = 0x22;
constexpr uint16_t kModifyProfile = 0x28;
constexpr uint16_t kGetProfileSettings = 0x2B;
constexpr uint16_t kGetCurrentSettings = 0x2D;
constexpr uint16_t kGetDefaultProfile = 0x49;
constexpr uint16_t kSetIpFamily = 0x4D;
constexpr uint16_t kBindMuxDataPort = 0xA2;
constexpr uint16_t kSetDataFormat = 0x20;
constexpr uint16_t kOpenPort = 0x20;

constexpr uint8_t kDisconnected = 1;
constexpr uint16_t kVerboseReason3gpp = 6;

constexpr char kIpaDevice[] = "rmnet_ipa0";
constexpr char kIpaModemPort[] = "/sys/class/net/rmnet_ipa0/device/modem/";
constexpr uint8_t kMaxCalls = 8;

/* A profile of the modem: type 0 is 3GPP */
struct __attribute__((packed)) ProfileId {
    uint8_t type = 0;
    uint8_t index;
};

/* The data port of the modem on IPA: an embedded endpoint, interface 1 */
struct __attribute__((packed)) Endpoint {
    uint32_t type = 4;
    uint32_t interface = 1;
};

unsigned readEndpointId(const std::string& name) {
    std::string text;
    unsigned id = 0;
    if (!base::ReadFileToString(kIpaModemPort + name, &text) ||
        !base::ParseUint(base::Trim(text), &id)) {
        LOG(ERROR) << "no IPA endpoint " << name;
    }
    return id;
}

/*
 * Opens the IPA data port in the modem and sets its format: raw IP in QMAP
 * frames with the MAPv4 checksum header, as the IPA driver sends them.
 */
void setUpDataPort() {
    qmi::Client dpm;
    CHECK(dpm.open(kDpm, std::chrono::seconds(10))) << "no DPM service";
    struct __attribute__((packed)) {
        uint8_t count = 1;
        Endpoint endpoint;
        // The modem receives from the AP transmit endpoint, and the other way round
        uint32_t modemRx, modemTx;
    } port;
    port.modemRx = readEndpointId("tx_endpoint_id");
    port.modemTx = readEndpointId("rx_endpoint_id");
    qmi::Tlvs req;
    req.put(0x11, port);
    int error;
    if (!dpm.request(kOpenPort, req, nullptr, &error) || error) {
        LOG(WARNING) << "DPM open port: error " << error;
    }

    qmi::Client wda;
    CHECK(wda.open(kWda, std::chrono::seconds(10))) << "no WDA service";
    constexpr uint32_t kRawIp = 2, kQmapV4 = 8;
    req = qmi::Tlvs();
    req.put(0x11, kRawIp);
    req.put(0x12, kQmapV4);  // uplink
    req.put(0x13, kQmapV4);  // downlink
    req.put(0x17, Endpoint{});
    if (!wda.request(kSetDataFormat, req, nullptr, &error) || error) {
        LOG(ERROR) << "WDA set data format: error " << error;
    }
}

/* The rmnet link of a mux id over IPA, with QMAP aggregation and MAPv4 checksums */
bool addRmnet(const std::string& name, uint8_t muxId) {
    nl::MessageFactory<ifinfomsg> req(RTM_NEWLINK, nl::kCreateFlags);
    req.add(IFLA_IFNAME, name);
    req.add<uint32_t>(IFLA_LINK, if_nametoindex(kIpaDevice));
    {
        auto linkInfo = req.addNested(IFLA_LINKINFO);
        req.add(IFLA_INFO_KIND, std::string("rmnet"));
        {
            auto data = req.addNested(IFLA_INFO_DATA);
            req.add<uint16_t>(IFLA_RMNET_MUX_ID, muxId);
            ifla_rmnet_flags flags = {};
            flags.flags = RMNET_FLAGS_INGRESS_DEAGGREGATION | RMNET_FLAGS_INGRESS_MAP_COMMANDS |
                          RMNET_FLAGS_INGRESS_MAP_CKSUMV4 | RMNET_FLAGS_EGRESS_MAP_CKSUMV4;
            flags.mask = flags.flags;
            req.add(IFLA_RMNET_FLAGS, flags);
        }
    }
    nl::Socket socket(NETLINK_ROUTE);
    return socket.send(req) && socket.receiveAck(req);
}

template <typename Address>  // in_addr or in6_addr
bool addAddress(unsigned ifindex, const Address& address, uint8_t prefixLength) {
    nl::MessageFactory<ifaddrmsg> req(RTM_NEWADDR, nl::kCreateFlags);
    req->ifa_family = std::is_same_v<Address, in_addr> ? AF_INET : AF_INET6;
    req->ifa_prefixlen = prefixLength;
    req->ifa_index = ifindex;
    req.add(IFA_LOCAL, address);
    req.add(IFA_ADDRESS, address);
    nl::Socket socket(NETLINK_ROUTE);
    return socket.send(req) && socket.receiveAck(req);
}

std::string ipv4Address(uint32_t address) {
    in_addr in = {htonl(address)};
    char text[INET_ADDRSTRLEN];
    return inet_ntop(AF_INET, &in, text, sizeof(text));
}

std::string ipv6Address(const std::vector<uint8_t>& address) {
    char text[INET6_ADDRSTRLEN];
    return inet_ntop(AF_INET6, address.data(), text, sizeof(text));
}

/* An address the modem assigned for the whole call */
aidl::LinkAddress linkAddress(const std::string& address, int prefixLength) {
    return {
            .address = address + '/' + std::to_string(prefixLength),
            .addressProperties = aidl::LinkAddress::ADDRESS_PROPERTY_NONE,
            .deprecationTime = RadioConst::VALUE_UNAVAILABLE_LONG,
            .expirationTime = RadioConst::VALUE_UNAVAILABLE_LONG,
    };
}

}  // namespace

RadioData::RadioData(std::shared_ptr<minimal::SlotContext> context) : minimal::RadioData(context) {
    setUpDataPort();
    CHECK(netdevice::up(kIpaDevice)) << "cannot bring " << kIpaDevice << " up";
}

std::unique_ptr<RadioData::Connection> RadioData::connect(uint8_t muxId, uint8_t ipFamily,
                                                          const aidl::DataProfileInfo& profile,
                                                          aidl::DataCallFailCause* cause) {
    *cause = aidl::DataCallFailCause::ERROR_UNSPECIFIED;
    auto connection = std::make_unique<Connection>();
    connection->ipFamily = ipFamily;
    if (!connection->wds.open(kWds, std::chrono::seconds(3))) return nullptr;

    qmi::Tlvs req, resp;
    req.put(0x10, Endpoint{});
    req.put(0x11, muxId);
    int error;
    if (!connection->wds.request(kBindMuxDataPort, req, nullptr, &error) || error) {
        LOG(ERROR) << "WDS bind mux " << int(muxId) << ": error " << error;
        return nullptr;
    }
    req = qmi::Tlvs();
    req.put(0x01, ipFamily);
    if (!connection->wds.request(kSetIpFamily, req, nullptr, &error) || error) {
        LOG(ERROR) << "WDS set IP family " << int(ipFamily) << ": error " << error;
        return nullptr;
    }

    req = qmi::Tlvs();
    if (!profile.apn.empty()) req.put(0x14, profile.apn.data(), profile.apn.size());
    if (profile.authType != aidl::ApnAuthType::NO_PAP_NO_CHAP) {
        // Same bits: PAP 1, CHAP 2
        req.put<uint8_t>(0x16, uint8_t(profile.authType));
        req.put(0x17, profile.user.data(), profile.user.size());
        req.put(0x18, profile.password.data(), profile.password.size());
    }
    req.put(0x19, ipFamily);
    if (!connection->wds.request(kStartNetwork, req, &resp, &error, std::chrono::seconds(60))) {
        return nullptr;
    }
    if (error) {
        qmi::Reader reason(resp.get(0x11));
        uint16_t type = reason.get<uint16_t>();
        int16_t value = reason.get<int16_t>();
        LOG(WARNING) << "IPv" << int(ipFamily) << " call to '" << profile.apn << "' failed: error "
                     << error << ", reason " << type << '/' << value;
        // 3GPP causes (TS 24.301 9.9.4.4) have the same values in DataCallFailCause
        if (reason.ok() && type == kVerboseReason3gpp) *cause = aidl::DataCallFailCause(value);
        return nullptr;
    }
    if (!resp.get(0x01, connection->handle)) return nullptr;

    connection->wds.set_indication_handler([this, muxId](uint16_t message, const qmi::Tlvs& tlvs) {
        uint8_t status;
        if (message == kPacketServiceStatus && tlvs.get(0x01, status) && status == kDisconnected) {
            // Not on this thread: ending the call closes the client that delivers this
            std::thread([this, muxId] { endCall(muxId); }).detach();
        }
    });
    *cause = aidl::DataCallFailCause::NONE;
    return connection;
}

bool RadioData::readSettings(Connection& connection, aidl::SetupDataCallResult* result) {
    qmi::Tlvs req, resp;
    req.put<uint32_t>(0x10, 0xFFFFFFFF);  // every setting
    int error;
    if (!connection.wds.request(kGetCurrentSettings, req, &resp, &error) || error) return false;

    uint32_t mtu = 0;
    resp.get(0x29, mtu);
    if (connection.ipFamily == 4) {
        uint32_t address, mask = 0, gateway, dns;
        if (!resp.get(0x1E, address)) return false;
        resp.get(0x21, mask);
        connection.address = in_addr{htonl(address)};
        connection.prefixLength = __builtin_popcount(mask);
        result->addresses.push_back(linkAddress(ipv4Address(address), connection.prefixLength));
        if (resp.get(0x20, gateway)) result->gateways.push_back(ipv4Address(gateway));
        for (uint8_t type : {0x15, 0x16}) {
            if (resp.get(type, dns)) result->dnses.push_back(ipv4Address(dns));
        }
        result->mtuV4 = mtu;
        return true;
    }

    qmi::Reader address(resp.get(0x25));
    std::vector<uint8_t> bytes = address.bytes(16);
    uint8_t prefix = address.get<uint8_t>();
    if (!address.ok()) return false;
    in6_addr address6;
    std::copy(bytes.begin(), bytes.end(), address6.s6_addr);
    connection.address = address6;
    connection.prefixLength = prefix;
    result->addresses.push_back(linkAddress(ipv6Address(bytes), prefix));
    qmi::Reader gateway(resp.get(0x26));
    bytes = gateway.bytes(16);
    if (gateway.ok()) result->gateways.push_back(ipv6Address(bytes));
    for (uint8_t type : {0x27, 0x28}) {
        const std::vector<uint8_t>* dns = resp.get(type);
        if (dns && dns->size() == 16) result->dnses.push_back(ipv6Address(*dns));
    }
    result->mtuV6 = mtu;
    return true;
}

ScopedAStatus RadioData::setupDataCall(int32_t serial, AccessNetwork accessNetwork,
                                       const aidl::DataProfileInfo& profile, bool roamingAllowed,
                                       aidl::DataRequestReason reason,
                                       const std::vector<aidl::LinkAddress>& addresses,
                                       const std::vector<std::string>& dnses, int32_t pduSessionId,
                                       const std::optional<aidl::SliceInfo>& sliceInfo,
                                       bool matchAllRuleAllowed) {
    LOG_CALL << accessNetwork << " {" << profile.profileId << ' ' << profile.apn << ' '
             << profile.protocol << "} " << roamingAllowed << ' ' << reason << ' '
             << addresses.size() << ' ' << dnses.size() << ' ' << pduSessionId << ' '
             << sliceInfo.has_value() << ' ' << matchAllRuleAllowed;
    aidl::SetupDataCallResult result{
            .cause = aidl::DataCallFailCause::ERROR_UNSPECIFIED,
            .suggestedRetryTime = -1,  // no suggestion
            .handoverFailureMode = aidl::SetupDataCallResult::HANDOVER_FAILURE_MODE_LEGACY,
    };

    std::vector<uint8_t> ipFamilies;
    switch (profile.protocol) {
        case aidl::PdpProtocolType::IP:
            ipFamilies = {4};
            break;
        case aidl::PdpProtocolType::IPV6:
            ipFamilies = {6};
            break;
        case aidl::PdpProtocolType::IPV4V6:
            ipFamilies = {4, 6};
            break;
        default:
            result.cause = aidl::DataCallFailCause::UNKNOWN_PDP_ADDRESS_TYPE;
            respond()->setupDataCallResponse(noError(serial), result);
            return ok();
    }

    uint8_t muxId = 0;
    {
        std::lock_guard<std::mutex> lock(mCallsGuard);
        for (uint8_t id = 1; id <= kMaxCalls && !muxId; id++) {
            if (!mCalls.contains(id)) muxId = id;
        }
        if (muxId) mCalls[muxId];
    }
    if (!muxId) {
        result.cause = aidl::DataCallFailCause::INSUFFICIENT_RESOURCES;
        respond()->setupDataCallResponse(noError(serial), result);
        return ok();
    }

    // A dual stack call stands with either family
    Call call;
    aidl::DataCallFailCause cause = aidl::DataCallFailCause::ERROR_UNSPECIFIED;
    for (uint8_t ipFamily : ipFamilies) {
        aidl::DataCallFailCause familyCause;
        auto connection = connect(muxId, ipFamily, profile, &familyCause);
        if (!connection) {
            if (call.empty() && cause == aidl::DataCallFailCause::ERROR_UNSPECIFIED) {
                cause = familyCause;
            }
            continue;
        }
        if (!readSettings(*connection, &result)) {
            LOG(ERROR) << "no settings for the IPv" << int(ipFamily) << " call";
            continue;
        }
        call.push_back(std::move(connection));
    }

    // A link left by a previous run of the HAL has stale addresses
    std::string ifname = "rmnet_data" + std::to_string(muxId - 1);
    if (!call.empty()) {
        if (netdevice::exists(ifname)) netdevice::del(ifname);
        unsigned ifindex = addRmnet(ifname, muxId) ? if_nametoindex(ifname.c_str()) : 0;
        for (const auto& connection : call) {
            bool added = ifindex &&
                         std::visit(
                                 [&](const auto& address) {
                                     return addAddress(ifindex, address, connection->prefixLength);
                                 },
                                 connection->address);
            if (!added) ifindex = 0;
        }
        if (!ifindex) {
            LOG(ERROR) << "cannot set up " << ifname;
            netdevice::del(ifname);
            call.clear();
        }
    }
    if (call.empty()) {
        {
            std::lock_guard<std::mutex> lock(mCallsGuard);
            mCalls.erase(muxId);
        }
        result.cause = cause;
        result.addresses.clear();
        result.gateways.clear();
        result.dnses.clear();
        respond()->setupDataCallResponse(noError(serial), result);
        return ok();
    }
    netdevice::up(ifname);

    // The MAP header and checksum header of rmnet take room from the IPA MTU
    std::string text;
    int32_t linkMtu;
    if (base::ReadFileToString("/sys/class/net/" + ifname + "/mtu", &text) &&
        base::ParseInt(base::Trim(text), &linkMtu)) {
        if (result.mtuV4 > linkMtu) result.mtuV4 = linkMtu;
        if (result.mtuV6 > linkMtu) result.mtuV6 = linkMtu;
    }

    result.cause = aidl::DataCallFailCause::NONE;
    result.cid = muxId;
    result.active = aidl::SetupDataCallResult::DATA_CONNECTION_STATUS_ACTIVE;
    result.type = call.size() == 2         ? aidl::PdpProtocolType::IPV4V6
                  : call[0]->ipFamily == 4 ? aidl::PdpProtocolType::IP
                                           : aidl::PdpProtocolType::IPV6;
    result.ifname = ifname;
    {
        std::lock_guard<std::mutex> lock(mCallsGuard);
        mCalls[muxId] = std::move(call);
    }
    setupDataCallBase(result);
    respond()->setupDataCallResponse(noError(serial), result);
    return ok();
}

/*
 * The modem attaches to LTE with its default 3GPP profile. Android sends the
 * APN of the SIM at every start, so the profile is written only when it
 * differs: it is kept in the modem's file system. The new settings apply to
 * the next attach.
 */
ScopedAStatus RadioData::setInitialAttachApn(int32_t serial,
                                             const std::optional<aidl::DataProfileInfo>& profile) {
    LOG_CALL << profile;
    qmi::Tlvs settings;
    if (!profile) {
        // The network chooses the APN
        settings.put(0x14, "", 0);
    } else {
        uint8_t pdpType;  // in the modem's numbering
        switch (profile->protocol) {
            case aidl::PdpProtocolType::IP:
                pdpType = 0;
                break;
            case aidl::PdpProtocolType::IPV6:
                pdpType = 2;
                break;
            case aidl::PdpProtocolType::IPV4V6:
                pdpType = 3;
                break;
            default:
                respond()->setInitialAttachApnResponse(
                        errorResponse(serial, RadioError::INVALID_ARGUMENTS));
                return ok();
        }
        settings.put(0x11, pdpType);
        settings.put(0x14, profile->apn.data(), profile->apn.size());
        settings.put(0x1B, profile->user.data(), profile->user.size());
        settings.put(0x1C, profile->password.data(), profile->password.size());
        // Same bits: PAP 1, CHAP 2
        settings.put<uint8_t>(0x1D, uint8_t(profile->authType));
    }

    qmi::Client wds;
    qmi::Tlvs req, resp;
    int error = 0;
    uint8_t index = 0;
    const uint8_t embedded3gpp[] = {0 /* 3GPP */, 0 /* calls of the device, not tethered */};
    req.put(0x01, embedded3gpp, sizeof(embedded3gpp));
    if (!wds.open(kWds, std::chrono::seconds(3)) ||
        !wds.request(kGetDefaultProfile, req, &resp, &error) || error ||
        !resp.get(0x01, index)) {
        LOG(ERROR) << "WDS default profile: error " << error;
        respond()->setInitialAttachApnResponse(errorResponse(serial, RadioError::MODEM_ERR));
        return ok();
    }

    req = qmi::Tlvs();
    req.put(0x01, ProfileId{.index = index});
    bool same = wds.request(kGetProfileSettings, req, &resp, &error) && !error;
    for (uint8_t type : {0x11, 0x14, 0x1B, 0x1C, 0x1D}) {
        const std::vector<uint8_t>* wanted = settings.get(type);
        const std::vector<uint8_t>* current = resp.get(type);
        if (wanted && (!current || *wanted != *current)) same = false;
    }
    if (!same) {
        LOG(INFO) << "attach APN of profile " << int(index) << ": '"
                  << (profile ? profile->apn : "") << "'";
        req = settings;
        req.put(0x01, ProfileId{.index = index});
        if (!wds.request(kModifyProfile, req, nullptr, &error) || error) {
            LOG(ERROR) << "WDS modify profile " << int(index) << ": error " << error;
            respond()->setInitialAttachApnResponse(errorResponse(serial, RadioError::MODEM_ERR));
            return ok();
        }
    }
    respond()->setInitialAttachApnResponse(noError(serial));
    return ok();
}

bool RadioData::endCall(uint8_t muxId) {
    Call call;
    {
        std::lock_guard<std::mutex> lock(mCallsGuard);
        auto it = mCalls.find(muxId);
        if (it == mCalls.end() || it->second.empty()) return false;
        call = std::move(it->second);
        mCalls.erase(it);
    }
    for (auto& connection : call) {
        qmi::Tlvs req;
        req.put(0x01, connection->handle);
        int error;
        connection->wds.request(kStopNetwork, req, nullptr, &error);
    }
    call.clear();
    netdevice::del("rmnet_data" + std::to_string(muxId - 1));
    deactivateDataCallBase(muxId);
    return true;
}

ScopedAStatus RadioData::deactivateDataCall(int32_t serial, int32_t cid,
                                            aidl::DataRequestReason reason) {
    LOG_CALL << cid << ' ' << reason;
    bool ended = cid > 0 && cid <= kMaxCalls && endCall(uint8_t(cid));
    respond()->deactivateDataCallResponse(
            ended ? noError(serial) : errorResponse(serial, RadioError::INVALID_CALL_ID));
    return ok();
}

}  // namespace android::hardware::radio::j606l
