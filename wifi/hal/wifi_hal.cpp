/*
 * Legacy Wi-Fi HAL for the Lenovo Tab P11 (TB-J606L): ath10k (WCN3990) on a
 * mainline kernel. The Qualcomm HAL needs the vendor commands of the
 * proprietary driver; this one is built on plain nl80211 instead:
 *
 * - link layer stats from the station info and the channel survey;
 * - RSSI monitoring with connection quality monitor (CQM) events;
 * - country code, valid channels, firmware and driver version;
 * - virtual interfaces, for Wi-Fi and hotspot at the same time (the
 *   combinations are static, WIFI_HIDL_FEATURE_DUAL_INTERFACE in BoardConfig).
 *
 * Loaded by android.hardware.wifi-service from /vendor/etc/wifi/vendor_hals.
 */

#define LOG_TAG "WifiHalJ606l"

#include <dirent.h>
#include <fcntl.h>
#include <linux/ethtool.h>
#include <linux/nl80211.h>
#include <linux/sockios.h>
#include <net/if.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <netlink/genl/ctrl.h>
#include <netlink/genl/genl.h>
#include <netlink/msg.h>
#include <netlink/netlink.h>

#include <log/log.h>

#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <hardware_legacy/wifi_hal.h>

namespace {

struct Hal;

struct Iface {
    Hal* hal;
    std::string name;
};

struct RssiMonitor {
    bool active = false;
    wifi_request_id id = 0;
    int ifindex = 0;
    wifi_rssi_event_handler handler = {};
};

struct Hal {
    nl_sock* cmd = nullptr;  // requests and replies
    nl_sock* evt = nullptr;  // multicast events (CQM)
    int family = -1;
    int pipe[2] = {-1, -1};  // wakes the event loop up for cleanup
    std::mutex cmd_lock;
    std::mutex lock;  // ifaces and rssi
    std::vector<std::unique_ptr<Iface>> ifaces;
    std::vector<wifi_interface_handle> handles;
    RssiMonitor rssi;
};

Hal* gHal;

/* Interfaces created by this HAL: the service asks to delete every station
 * interface it removes, wlan0 included, which must stay. Kept across
 * restarts of the HAL. */
std::mutex gCreatedLock;
std::set<std::string> gCreated;

Hal* asHal(wifi_handle h) { return reinterpret_cast<Hal*>(h); }
Iface* asIface(wifi_interface_handle h) { return reinterpret_cast<Iface*>(h); }

/* ---- nl80211 requests ---- */

using Parser = int (*)(nlattr** tb, void* arg);

struct Request {
    Parser parser;
    void* arg;
    int err;
    bool done;
};

int onValid(nl_msg* msg, void* data) {
    auto* req = static_cast<Request*>(data);
    if (!req->parser) return NL_SKIP;
    nlattr* tb[NL80211_ATTR_MAX + 1];
    genlmsghdr* gh = static_cast<genlmsghdr*>(nlmsg_data(nlmsg_hdr(msg)));
    nla_parse(tb, NL80211_ATTR_MAX, genlmsg_attrdata(gh, 0), genlmsg_attrlen(gh, 0), nullptr);
    return req->parser(tb, req->arg);
}

int onFinish(nl_msg*, void* data) {
    static_cast<Request*>(data)->done = true;
    return NL_SKIP;
}

int onAck(nl_msg*, void* data) {
    static_cast<Request*>(data)->done = true;
    return NL_STOP;
}

int onError(sockaddr_nl*, nlmsgerr* err, void* data) {
    auto* req = static_cast<Request*>(data);
    req->err = err->error;
    req->done = true;
    return NL_STOP;
}

nl_msg* newMsg(Hal* hal, uint8_t cmd, int flags = 0) {
    nl_msg* msg = nlmsg_alloc();
    if (msg) genlmsg_put(msg, NL_AUTO_PORT, NL_AUTO_SEQ, hal->family, 0, flags, cmd, 0);
    return msg;
}

/* Sends msg (and frees it), calls parser for every reply; returns 0 or -errno. */
int request(Hal* hal, nl_msg* msg, Parser parser = nullptr, void* arg = nullptr) {
    if (!msg) return -ENOMEM;
    std::lock_guard<std::mutex> guard(hal->cmd_lock);
    Request req = {parser, arg, 0, false};
    nl_cb* cb = nl_cb_alloc(NL_CB_DEFAULT);
    if (!cb) {
        nlmsg_free(msg);
        return -ENOMEM;
    }
    nl_cb_set(cb, NL_CB_VALID, NL_CB_CUSTOM, onValid, &req);
    nl_cb_set(cb, NL_CB_FINISH, NL_CB_CUSTOM, onFinish, &req);
    nl_cb_set(cb, NL_CB_ACK, NL_CB_CUSTOM, onAck, &req);
    nl_cb_err(cb, NL_CB_CUSTOM, onError, &req);
    int ret = nl_send_auto(hal->cmd, msg);
    nlmsg_free(msg);
    if (ret >= 0) {
        ret = 0;
        while (!req.done && ret >= 0) ret = nl_recvmsgs(hal->cmd, cb);
        if (ret >= 0) ret = req.err;
    }
    nl_cb_put(cb);
    return ret < 0 ? ret : 0;
}

wifi_error toWifiError(int err) {
    switch (err) {
        case 0: return WIFI_SUCCESS;
        case -EOPNOTSUPP: return WIFI_ERROR_NOT_SUPPORTED;
        case -EINVAL: return WIFI_ERROR_INVALID_ARGS;
        case -EBUSY: return WIFI_ERROR_BUSY;
        case -ETIMEDOUT: return WIFI_ERROR_TIMED_OUT;
        default: return WIFI_ERROR_UNKNOWN;
    }
}

int ifindexOf(Iface* iface) { return if_nametoindex(iface->name.c_str()); }

int phyOf(const std::string& ifname) {
    std::string path = "/sys/class/net/" + ifname + "/phy80211/index";
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[16] = {};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    return n > 0 ? atoi(buf) : -1;
}

/* ---- initialization and event loop ---- */

int onEvent(nl_msg* msg, void* data);

nl_sock* openSocket() {
    nl_sock* sock = nl_socket_alloc();
    if (!sock) return nullptr;
    if (genl_connect(sock)) {
        nl_socket_free(sock);
        return nullptr;
    }
    nl_socket_set_buffer_size(sock, 256 * 1024, 256 * 1024);
    return sock;
}

void closeHal(Hal* hal) {
    if (hal->cmd) nl_socket_free(hal->cmd);
    if (hal->evt) nl_socket_free(hal->evt);
    for (int fd : hal->pipe)
        if (fd >= 0) close(fd);
    delete hal;
}

}  // namespace

wifi_error wifi_initialize(wifi_handle* handle) {
    Hal* hal = new Hal();
    hal->cmd = openSocket();
    hal->evt = openSocket();
    if (!hal->cmd || !hal->evt || ::pipe2(hal->pipe, O_CLOEXEC | O_NONBLOCK)) {
        ALOGE("cannot open the netlink sockets");
        closeHal(hal);
        return WIFI_ERROR_UNKNOWN;
    }
    hal->family = genl_ctrl_resolve(hal->cmd, "nl80211");
    int mlme = genl_ctrl_resolve_grp(hal->evt, "nl80211", "mlme");
    if (hal->family < 0 || mlme < 0 || nl_socket_add_membership(hal->evt, mlme)) {
        ALOGE("nl80211 not available");
        closeHal(hal);
        return WIFI_ERROR_UNKNOWN;
    }
    nl_socket_disable_seq_check(hal->evt);
    nl_socket_modify_cb(hal->evt, NL_CB_VALID, NL_CB_CUSTOM, onEvent, hal);
    nl_socket_set_nonblocking(hal->evt);
    gHal = hal;
    *handle = reinterpret_cast<wifi_handle>(hal);
    return WIFI_SUCCESS;
}

void wifi_event_loop(wifi_handle handle) {
    Hal* hal = asHal(handle);
    pollfd fds[2] = {{nl_socket_get_fd(hal->evt), POLLIN, 0}, {hal->pipe[0], POLLIN, 0}};
    for (;;) {
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            ALOGE("poll: %s", strerror(errno));
            break;
        }
        if (fds[1].revents) break;
        if (fds[0].revents & POLLIN) nl_recvmsgs_default(hal->evt);
    }
}

void wifi_cleanup(wifi_handle handle, wifi_cleaned_up_handler handler) {
    Hal* hal = asHal(handle);
    char c = 0;
    if (write(hal->pipe[1], &c, 1) < 0) ALOGW("cannot wake the event loop up");
    // The event loop thread exits on its own; give it time before freeing.
    usleep(100 * 1000);
    if (gHal == hal) gHal = nullptr;
    closeHal(hal);
    handler(handle);
}

/* ---- interfaces ---- */

wifi_error wifi_get_ifaces(wifi_handle handle, int* num, wifi_interface_handle** interfaces) {
    Hal* hal = asHal(handle);
    std::lock_guard<std::mutex> guard(hal->lock);
    // Interfaces come and go (hotspot); keep the old handles valid.
    DIR* dir = opendir("/sys/class/net");
    if (dir) {
        while (dirent* de = readdir(dir)) {
            if (de->d_name[0] == '.' || phyOf(de->d_name) < 0) continue;
            bool known = false;
            for (auto& i : hal->ifaces) known |= i->name == de->d_name;
            if (!known) hal->ifaces.push_back(std::unique_ptr<Iface>(new Iface{hal, de->d_name}));
        }
        closedir(dir);
    }
    hal->handles.clear();
    for (auto& i : hal->ifaces)
        if (if_nametoindex(i->name.c_str()))
            hal->handles.push_back(reinterpret_cast<wifi_interface_handle>(i.get()));
    *num = hal->handles.size();
    *interfaces = hal->handles.data();
    return WIFI_SUCCESS;
}

wifi_error wifi_get_iface_name(wifi_interface_handle handle, char* name, size_t size) {
    Iface* iface = asIface(handle);
    if (!name || iface->name.size() >= size) return WIFI_ERROR_INVALID_ARGS;
    strlcpy(name, iface->name.c_str(), size);
    return WIFI_SUCCESS;
}

static wifi_error virtualIfaceCreate(wifi_handle handle, const char* ifname,
                                     wifi_interface_type type) {
    Hal* hal = asHal(handle);
    if (if_nametoindex(ifname)) return WIFI_SUCCESS;
    int phy = phyOf("wlan0");
    uint32_t nltype;
    switch (type) {
        case WIFI_INTERFACE_TYPE_STA: nltype = NL80211_IFTYPE_STATION; break;
        case WIFI_INTERFACE_TYPE_AP: nltype = NL80211_IFTYPE_AP; break;
        default: return WIFI_ERROR_NOT_SUPPORTED;
    }
    if (phy < 0) return WIFI_ERROR_NOT_AVAILABLE;
    nl_msg* msg = newMsg(hal, NL80211_CMD_NEW_INTERFACE);
    nla_put_u32(msg, NL80211_ATTR_WIPHY, phy);
    nla_put_string(msg, NL80211_ATTR_IFNAME, ifname);
    nla_put_u32(msg, NL80211_ATTR_IFTYPE, nltype);
    int err = request(hal, msg);
    if (err) {
        ALOGE("cannot create %s: %s", ifname, strerror(-err));
    } else {
        std::lock_guard<std::mutex> guard(gCreatedLock);
        gCreated.insert(ifname);
    }
    return toWifiError(err);
}

static wifi_error virtualIfaceDelete(wifi_handle handle, const char* ifname) {
    Hal* hal = asHal(handle);
    {
        std::lock_guard<std::mutex> guard(gCreatedLock);
        if (!gCreated.erase(ifname)) return WIFI_SUCCESS;  // not ours: keep it
    }
    int ifindex = if_nametoindex(ifname);
    if (!ifindex) return WIFI_SUCCESS;
    nl_msg* msg = newMsg(hal, NL80211_CMD_DEL_INTERFACE);
    nla_put_u32(msg, NL80211_ATTR_IFINDEX, ifindex);
    int err = request(hal, msg);
    if (err) ALOGE("cannot delete %s: %s", ifname, strerror(-err));
    // Its handle stays allocated: the framework may still hold it.
    return toWifiError(err);
}

wifi_error wifi_get_supported_feature_set(wifi_interface_handle, feature_set* set) {
    *set = WIFI_FEATURE_INFRA | WIFI_FEATURE_INFRA_5G | WIFI_FEATURE_P2P |
           WIFI_FEATURE_SOFT_AP | WIFI_FEATURE_AP_STA | WIFI_FEATURE_LINK_LAYER_STATS |
           WIFI_FEATURE_RSSI_MONITOR | WIFI_FEATURE_SCAN_RAND;
    return WIFI_SUCCESS;
}

/* ---- link layer stats ---- */

namespace {

struct StationInfo {
    bool found = false;
    uint8_t bssid[6] = {};
    int8_t signal = 0, signal_avg = 0, beacon_signal = 0;
    uint32_t tx_packets = 0, rx_packets = 0, tx_retries = 0, tx_failed = 0;
    uint64_t beacon_rx = 0;
    wifi_rate tx_rate = {};
};

void parseRate(nlattr* attr, wifi_rate* rate) {
    nlattr* rb[NL80211_RATE_INFO_MAX + 1];
    if (nla_parse_nested(rb, NL80211_RATE_INFO_MAX, attr, nullptr)) return;
    if (rb[NL80211_RATE_INFO_BITRATE32])
        rate->bitrate = nla_get_u32(rb[NL80211_RATE_INFO_BITRATE32]);
    else if (rb[NL80211_RATE_INFO_BITRATE])
        rate->bitrate = nla_get_u16(rb[NL80211_RATE_INFO_BITRATE]);
    if (rb[NL80211_RATE_INFO_VHT_MCS]) {
        rate->preamble = 3;
        rate->rateMcsIdx = nla_get_u8(rb[NL80211_RATE_INFO_VHT_MCS]);
        if (rb[NL80211_RATE_INFO_VHT_NSS]) rate->nss = nla_get_u8(rb[NL80211_RATE_INFO_VHT_NSS]) - 1;
    } else if (rb[NL80211_RATE_INFO_MCS]) {
        rate->preamble = 2;
        rate->rateMcsIdx = nla_get_u8(rb[NL80211_RATE_INFO_MCS]) % 8;
        rate->nss = nla_get_u8(rb[NL80211_RATE_INFO_MCS]) / 8;
    } else {
        rate->rateMcsIdx = rate->bitrate / 5;  // 0.5 Mb/s units
    }
    if (rb[NL80211_RATE_INFO_80_MHZ_WIDTH]) rate->bw = 2;
    else if (rb[NL80211_RATE_INFO_40_MHZ_WIDTH]) rate->bw = 1;
}

int parseStation(nlattr** tb, void* arg) {
    auto* sta = static_cast<StationInfo*>(arg);
    nlattr* si[NL80211_STA_INFO_MAX + 1];
    if (!tb[NL80211_ATTR_STA_INFO] ||
        nla_parse_nested(si, NL80211_STA_INFO_MAX, tb[NL80211_ATTR_STA_INFO], nullptr))
        return NL_SKIP;
    sta->found = true;
    if (tb[NL80211_ATTR_MAC]) memcpy(sta->bssid, nla_data(tb[NL80211_ATTR_MAC]), 6);
    if (si[NL80211_STA_INFO_SIGNAL]) sta->signal = nla_get_u8(si[NL80211_STA_INFO_SIGNAL]);
    if (si[NL80211_STA_INFO_SIGNAL_AVG]) sta->signal_avg = nla_get_u8(si[NL80211_STA_INFO_SIGNAL_AVG]);
    if (si[NL80211_STA_INFO_BEACON_SIGNAL_AVG])
        sta->beacon_signal = nla_get_u8(si[NL80211_STA_INFO_BEACON_SIGNAL_AVG]);
    if (si[NL80211_STA_INFO_TX_PACKETS]) sta->tx_packets = nla_get_u32(si[NL80211_STA_INFO_TX_PACKETS]);
    if (si[NL80211_STA_INFO_RX_PACKETS]) sta->rx_packets = nla_get_u32(si[NL80211_STA_INFO_RX_PACKETS]);
    if (si[NL80211_STA_INFO_TX_RETRIES]) sta->tx_retries = nla_get_u32(si[NL80211_STA_INFO_TX_RETRIES]);
    if (si[NL80211_STA_INFO_TX_FAILED]) sta->tx_failed = nla_get_u32(si[NL80211_STA_INFO_TX_FAILED]);
    if (si[NL80211_STA_INFO_BEACON_RX]) sta->beacon_rx = nla_get_u64(si[NL80211_STA_INFO_BEACON_RX]);
    if (si[NL80211_STA_INFO_TX_BITRATE]) parseRate(si[NL80211_STA_INFO_TX_BITRATE], &sta->tx_rate);
    return NL_SKIP;
}

struct Survey {
    uint32_t freq;
    bool in_use;
    uint64_t time, busy, rx, tx, scan;
};

int parseSurvey(nlattr** tb, void* arg) {
    auto* list = static_cast<std::vector<Survey>*>(arg);
    nlattr* sv[NL80211_SURVEY_INFO_MAX + 1];
    if (!tb[NL80211_ATTR_SURVEY_INFO] ||
        nla_parse_nested(sv, NL80211_SURVEY_INFO_MAX, tb[NL80211_ATTR_SURVEY_INFO], nullptr) ||
        !sv[NL80211_SURVEY_INFO_FREQUENCY])
        return NL_SKIP;
    auto get = [&](int a) -> uint64_t { return sv[a] ? nla_get_u64(sv[a]) : 0; };
    list->push_back({nla_get_u32(sv[NL80211_SURVEY_INFO_FREQUENCY]),
                     sv[NL80211_SURVEY_INFO_IN_USE] != nullptr, get(NL80211_SURVEY_INFO_TIME),
                     get(NL80211_SURVEY_INFO_TIME_BUSY), get(NL80211_SURVEY_INFO_TIME_RX),
                     get(NL80211_SURVEY_INFO_TIME_TX), get(NL80211_SURVEY_INFO_TIME_SCAN)});
    return NL_SKIP;
}

struct IfaceInfo {
    std::string ssid;
    uint32_t iftype = NL80211_IFTYPE_STATION;
};

int parseInterface(nlattr** tb, void* arg) {
    auto* info = static_cast<IfaceInfo*>(arg);
    if (tb[NL80211_ATTR_SSID])
        info->ssid.assign(static_cast<char*>(nla_data(tb[NL80211_ATTR_SSID])),
                          nla_len(tb[NL80211_ATTR_SSID]));
    if (tb[NL80211_ATTR_IFTYPE]) info->iftype = nla_get_u32(tb[NL80211_ATTR_IFTYPE]);
    return NL_SKIP;
}

void readMac(const std::string& ifname, uint8_t mac[6]) {
    std::string path = "/sys/class/net/" + ifname + "/address";
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    char buf[32] = {};
    if (read(fd, buf, sizeof(buf) - 1) > 0) {
        unsigned int b[6];
        if (sscanf(buf, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6)
            for (int i = 0; i < 6; i++) mac[i] = b[i];
    }
    close(fd);
}

int getStation(Hal* hal, int ifindex, StationInfo* sta) {
    nl_msg* msg = newMsg(hal, NL80211_CMD_GET_STATION, NLM_F_DUMP);
    nla_put_u32(msg, NL80211_ATTR_IFINDEX, ifindex);
    return request(hal, msg, parseStation, sta);
}

}  // namespace

wifi_error wifi_get_link_stats(wifi_request_id id, wifi_interface_handle handle,
                               wifi_stats_result_handler handler) {
    Iface* iface = asIface(handle);
    Hal* hal = iface->hal;
    int ifindex = ifindexOf(iface);
    if (!ifindex || !handler.on_link_stats_results) return WIFI_ERROR_INVALID_ARGS;

    StationInfo sta;
    getStation(hal, ifindex, &sta);

    std::vector<Survey> surveys;
    nl_msg* msg = newMsg(hal, NL80211_CMD_GET_SURVEY, NLM_F_DUMP);
    nla_put_u32(msg, NL80211_ATTR_IFINDEX, ifindex);
    request(hal, msg, parseSurvey, &surveys);

    IfaceInfo info;
    msg = newMsg(hal, NL80211_CMD_GET_INTERFACE);
    nla_put_u32(msg, NL80211_ATTR_IFINDEX, ifindex);
    request(hal, msg, parseInterface, &info);

    /* Radio: the survey times of every channel, the in-use one being the
     * association and the others the scans. */
    size_t radio_size = sizeof(wifi_radio_stat) + surveys.size() * sizeof(wifi_channel_stat);
    std::vector<uint8_t> radio_buf(radio_size, 0);
    auto* radio = reinterpret_cast<wifi_radio_stat*>(radio_buf.data());
    radio->radio = 0;
    radio->num_channels = surveys.size();
    for (size_t i = 0; i < surveys.size(); i++) {
        const Survey& s = surveys[i];
        radio->on_time += s.time;
        radio->tx_time += s.tx;
        radio->rx_time += s.rx;
        radio->on_time_scan += s.in_use ? s.scan : s.time;
        wifi_channel_stat& c = radio->channels[i];
        c.channel.width = WIFI_CHAN_WIDTH_20;
        c.channel.center_freq = s.freq;
        c.on_time = s.time;
        c.cca_busy_time = s.busy;
    }

    /* Interface: the station info of the access point. */
    size_t iface_size = sizeof(wifi_iface_stat) + (sta.found ? sizeof(wifi_peer_info) : 0);
    std::vector<uint8_t> iface_buf(iface_size, 0);
    auto* st = reinterpret_cast<wifi_iface_stat*>(iface_buf.data());
    st->iface = handle;
    st->info.mode = info.iftype == NL80211_IFTYPE_AP ? WIFI_INTERFACE_SOFTAP : WIFI_INTERFACE_STA;
    readMac(iface->name, st->info.mac_addr);
    st->info.time_slicing_duty_cycle_percent = 100;
    if (sta.found && st->info.mode == WIFI_INTERFACE_STA) {
        st->info.state = WIFI_ASSOCIATED;
        strlcpy(reinterpret_cast<char*>(st->info.ssid), info.ssid.c_str(), sizeof(st->info.ssid));
        memcpy(st->info.bssid, sta.bssid, 6);
        st->beacon_rx = sta.beacon_rx;
        st->mgmt_rx = sta.beacon_rx;
        st->rssi_mgmt = sta.beacon_signal ? sta.beacon_signal : sta.signal_avg;
        st->rssi_data = sta.signal_avg ? sta.signal_avg : sta.signal;
        st->rssi_ack = st->rssi_data;
        for (int ac = 0; ac < WIFI_AC_MAX; ac++) st->ac[ac].ac = static_cast<wifi_traffic_ac>(ac);
        wifi_wmm_ac_stat& be = st->ac[WIFI_AC_BE];
        be.tx_mpdu = sta.tx_packets;
        be.rx_mpdu = sta.rx_packets;
        be.mpdu_lost = sta.tx_failed;
        be.retries = sta.tx_retries;
        st->num_peers = 1;
        wifi_peer_info& peer = st->peer_info[0];
        peer.type = WIFI_PEER_AP;
        memcpy(peer.peer_mac_address, sta.bssid, 6);
        peer.num_rate = 0;
    }

    ALOGV("stats %s: sta %d tx %u rx %u retries %u failed %u signal %d/%d beacons %llu, "
          "%zu channels, radio on %u tx %u rx %u scan %u",
          iface->name.c_str(), sta.found, sta.tx_packets, sta.rx_packets, sta.tx_retries,
          sta.tx_failed, sta.signal, sta.signal_avg, (unsigned long long)sta.beacon_rx,
          surveys.size(), radio->on_time, radio->tx_time, radio->rx_time, radio->on_time_scan);
    handler.on_link_stats_results(id, st, 1, radio);
    return WIFI_SUCCESS;
}

wifi_error wifi_set_link_stats(wifi_interface_handle, wifi_link_layer_params) {
    return WIFI_SUCCESS;
}

wifi_error wifi_clear_link_stats(wifi_interface_handle, u32 req, u32* rsp, u8, u8* stop_rsp) {
    if (rsp) *rsp = req;
    if (stop_rsp) *stop_rsp = 0;
    return WIFI_SUCCESS;
}

/* ---- RSSI monitoring ---- */

namespace {

int onEvent(nl_msg* msg, void* data) {
    Hal* hal = static_cast<Hal*>(data);
    genlmsghdr* gh = static_cast<genlmsghdr*>(nlmsg_data(nlmsg_hdr(msg)));
    if (gh->cmd != NL80211_CMD_NOTIFY_CQM) return NL_SKIP;
    nlattr* tb[NL80211_ATTR_MAX + 1];
    nla_parse(tb, NL80211_ATTR_MAX, genlmsg_attrdata(gh, 0), genlmsg_attrlen(gh, 0), nullptr);
    nlattr* cqm[NL80211_ATTR_CQM_MAX + 1];
    if (!tb[NL80211_ATTR_CQM] || !tb[NL80211_ATTR_IFINDEX] ||
        nla_parse_nested(cqm, NL80211_ATTR_CQM_MAX, tb[NL80211_ATTR_CQM], nullptr) ||
        !cqm[NL80211_ATTR_CQM_RSSI_THRESHOLD_EVENT])
        return NL_SKIP;

    RssiMonitor mon;
    {
        std::lock_guard<std::mutex> guard(hal->lock);
        mon = hal->rssi;
    }
    int ifindex = nla_get_u32(tb[NL80211_ATTR_IFINDEX]);
    if (!mon.active || ifindex != mon.ifindex || !mon.handler.on_rssi_threshold_breached)
        return NL_SKIP;

    StationInfo sta;
    getStation(hal, ifindex, &sta);
    int rssi = cqm[NL80211_ATTR_CQM_RSSI_LEVEL] ? (int32_t)nla_get_u32(cqm[NL80211_ATTR_CQM_RSSI_LEVEL])
                                                : sta.signal;
    ALOGD("RSSI threshold crossed: %d dBm", rssi);
    mon.handler.on_rssi_threshold_breached(mon.id, sta.bssid, rssi);
    return NL_SKIP;
}

int setCqm(Hal* hal, int ifindex, const std::vector<int32_t>& thresholds) {
    nl_msg* msg = newMsg(hal, NL80211_CMD_SET_CQM);
    nla_put_u32(msg, NL80211_ATTR_IFINDEX, ifindex);
    nlattr* cqm = nla_nest_start(msg, NL80211_ATTR_CQM);
    nla_put(msg, NL80211_ATTR_CQM_RSSI_THOLD, thresholds.size() * sizeof(int32_t), thresholds.data());
    nla_put_u32(msg, NL80211_ATTR_CQM_RSSI_HYST, thresholds.size() > 1 ? 0 : 2);
    nla_nest_end(msg, cqm);
    return request(hal, msg);
}

}  // namespace

static wifi_error startRssiMonitoring(wifi_request_id id, wifi_interface_handle handle, s8 max_rssi,
                                      s8 min_rssi, wifi_rssi_event_handler eh) {
    Iface* iface = asIface(handle);
    Hal* hal = iface->hal;
    int ifindex = ifindexOf(iface);
    if (!ifindex) return WIFI_ERROR_INVALID_ARGS;
    {
        std::lock_guard<std::mutex> guard(hal->lock);
        hal->rssi = {true, id, ifindex, eh};
    }
    /* Report when the RSSI leaves [min_rssi, max_rssi]. With a list mac80211
     * notifies every crossing; without, only the lower one is watched. */
    int err = setCqm(hal, ifindex, {min_rssi, max_rssi});
    if (err == -EOPNOTSUPP || err == -EINVAL) err = setCqm(hal, ifindex, {min_rssi});
    if (err) {
        ALOGE("cannot start RSSI monitoring: %s", strerror(-err));
        std::lock_guard<std::mutex> guard(hal->lock);
        hal->rssi.active = false;
    }
    return toWifiError(err);
}

static wifi_error stopRssiMonitoring(wifi_request_id, wifi_interface_handle handle) {
    Iface* iface = asIface(handle);
    Hal* hal = iface->hal;
    int ifindex;
    {
        std::lock_guard<std::mutex> guard(hal->lock);
        ifindex = hal->rssi.ifindex;
        hal->rssi.active = false;
    }
    if (ifindex) setCqm(hal, ifindex, {0});  // threshold 0 disables CQM
    return WIFI_SUCCESS;
}

/* ---- regulatory, channels, versions ---- */

wifi_error wifi_set_country_code(wifi_interface_handle handle, const char* country_code) {
    Hal* hal = asIface(handle)->hal;
    if (!country_code || strlen(country_code) < 2) return WIFI_ERROR_INVALID_ARGS;
    char alpha2[3] = {country_code[0], country_code[1], 0};
    nl_msg* msg = newMsg(hal, NL80211_CMD_REQ_SET_REG);
    nla_put_string(msg, NL80211_ATTR_REG_ALPHA2, alpha2);
    int err = request(hal, msg);
    if (err) ALOGE("cannot set the country to %s: %s", alpha2, strerror(-err));
    return toWifiError(err);
}

namespace {

struct ChannelQuery {
    int band;  // wifi_band mask: 1 = 2.4 GHz, 2 = 5 GHz, 4 = 5 GHz DFS, 8 = 6 GHz
    int max;
    wifi_channel* out;
    int count;
};

int parseWiphy(nlattr** tb, void* arg) {
    auto* q = static_cast<ChannelQuery*>(arg);
    if (!tb[NL80211_ATTR_WIPHY_BANDS]) return NL_SKIP;
    nlattr* band;
    int rem;
    nla_for_each_nested(band, tb[NL80211_ATTR_WIPHY_BANDS], rem) {
        nlattr* bt[NL80211_BAND_ATTR_MAX + 1];
        if (nla_parse_nested(bt, NL80211_BAND_ATTR_MAX, band, nullptr) || !bt[NL80211_BAND_ATTR_FREQS])
            continue;
        nlattr* freq;
        int frem;
        nla_for_each_nested(freq, bt[NL80211_BAND_ATTR_FREQS], frem) {
            nlattr* ft[NL80211_FREQUENCY_ATTR_MAX + 1];
            if (nla_parse_nested(ft, NL80211_FREQUENCY_ATTR_MAX, freq, nullptr) ||
                !ft[NL80211_FREQUENCY_ATTR_FREQ] || ft[NL80211_FREQUENCY_ATTR_DISABLED])
                continue;
            int mhz = nla_get_u32(ft[NL80211_FREQUENCY_ATTR_FREQ]);
            bool dfs = ft[NL80211_FREQUENCY_ATTR_RADAR] != nullptr;
            int bit = mhz < 3000 ? 1 : mhz < 5950 ? (dfs ? 4 : 2) : 8;
            if (!(q->band & bit) || q->count >= q->max) continue;
            bool dup = false;
            for (int i = 0; i < q->count; i++) dup |= q->out[i] == mhz;
            if (!dup) q->out[q->count++] = mhz;
        }
    }
    return NL_SKIP;
}

}  // namespace

wifi_error wifi_get_valid_channels(wifi_interface_handle handle, int band, int max_channels,
                                   wifi_channel* channels, int* num_channels) {
    Iface* iface = asIface(handle);
    int phy = phyOf(iface->name);
    if (phy < 0 || !channels || !num_channels) return WIFI_ERROR_INVALID_ARGS;
    ChannelQuery q = {band, max_channels, channels, 0};
    nl_msg* msg = newMsg(iface->hal, NL80211_CMD_GET_WIPHY, NLM_F_DUMP);
    nla_put_u32(msg, NL80211_ATTR_WIPHY, phy);
    nla_put_flag(msg, NL80211_ATTR_SPLIT_WIPHY_DUMP);
    int err = request(iface->hal, msg, parseWiphy, &q);
    *num_channels = q.count;
    return toWifiError(err);
}

static wifi_error ethtoolInfo(wifi_interface_handle handle, char* buffer, int size, bool fw) {
    ethtool_drvinfo drv = {};
    drv.cmd = ETHTOOL_GDRVINFO;
    ifreq ifr = {};
    strlcpy(ifr.ifr_name, asIface(handle)->name.c_str(), sizeof(ifr.ifr_name));
    ifr.ifr_data = reinterpret_cast<char*>(&drv);
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return WIFI_ERROR_UNKNOWN;
    int ret = ioctl(fd, SIOCETHTOOL, &ifr);
    close(fd);
    if (ret < 0) return WIFI_ERROR_NOT_AVAILABLE;
    if (fw)
        strlcpy(buffer, drv.fw_version, size);
    else
        snprintf(buffer, size, "%s %s", drv.driver, drv.version);
    return WIFI_SUCCESS;
}

wifi_error wifi_get_firmware_version(wifi_interface_handle handle, char* buffer, int size) {
    return ethtoolInfo(handle, buffer, size, true);
}

wifi_error wifi_get_driver_version(wifi_interface_handle handle, char* buffer, int size) {
    return ethtoolInfo(handle, buffer, size, false);
}

/* ---- function table (the rest stays on the stubs of the service) ---- */

extern "C" wifi_error init_wifi_vendor_hal_func_table(wifi_hal_fn* fn) {
    if (!fn) return WIFI_ERROR_INVALID_ARGS;
    fn->wifi_initialize = wifi_initialize;
    fn->wifi_cleanup = wifi_cleanup;
    fn->wifi_event_loop = wifi_event_loop;
    fn->wifi_get_ifaces = wifi_get_ifaces;
    fn->wifi_get_iface_name = wifi_get_iface_name;
    fn->wifi_get_supported_feature_set = wifi_get_supported_feature_set;
    fn->wifi_get_link_stats = wifi_get_link_stats;
    fn->wifi_set_link_stats = wifi_set_link_stats;
    fn->wifi_clear_link_stats = wifi_clear_link_stats;
    fn->wifi_start_rssi_monitoring = startRssiMonitoring;
    fn->wifi_stop_rssi_monitoring = stopRssiMonitoring;
    fn->wifi_set_country_code = wifi_set_country_code;
    fn->wifi_get_valid_channels = wifi_get_valid_channels;
    fn->wifi_get_firmware_version = wifi_get_firmware_version;
    fn->wifi_get_driver_version = wifi_get_driver_version;
    fn->wifi_virtual_interface_create = virtualIfaceCreate;
    fn->wifi_virtual_interface_delete = virtualIfaceDelete;
    return WIFI_SUCCESS;
}
