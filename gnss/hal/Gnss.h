/*
 * GNSS HAL on the location engine of the modem (QMI LOC over QRTR).
 */
#pragma once

#include <aidl/android/hardware/gnss/BnGnss.h>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

#include "loc_report.h"
#include "nmea.h"
#include "qmi_client.h"

namespace aidl::android::hardware::gnss::implementation {

class Gnss : public BnGnss {
  public:
    Gnss();
    ~Gnss() override;

    ndk::ScopedAStatus setCallback(const std::shared_ptr<IGnssCallback>& callback) override;
    ndk::ScopedAStatus start() override;
    ndk::ScopedAStatus stop() override;
    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus injectTime(int64_t timeMs, int64_t timeReferenceMs,
                                  int uncertaintyMs) override;
    ndk::ScopedAStatus injectLocation(const GnssLocation& location) override;
    ndk::ScopedAStatus injectBestLocation(const GnssLocation& location) override;
    ndk::ScopedAStatus deleteAidingData(GnssAidingData aidingDataFlags) override;
    ndk::ScopedAStatus setPositionMode(const PositionModeOptions& options) override;
    ndk::ScopedAStatus startSvStatus() override;
    ndk::ScopedAStatus stopSvStatus() override;
    ndk::ScopedAStatus startNmea() override;
    ndk::ScopedAStatus stopNmea() override;

    ndk::ScopedAStatus getExtensionPsds(std::shared_ptr<IGnssPsds>* iface) override;
    ndk::ScopedAStatus getExtensionGnssConfiguration(
            std::shared_ptr<IGnssConfiguration>* iface) override;
    ndk::ScopedAStatus getExtensionGnssMeasurement(
            std::shared_ptr<IGnssMeasurementInterface>* iface) override;
    ndk::ScopedAStatus getExtensionGnssPowerIndication(
            std::shared_ptr<IGnssPowerIndication>* iface) override;
    ndk::ScopedAStatus getExtensionGnssBatching(std::shared_ptr<IGnssBatching>* iface) override;
    ndk::ScopedAStatus getExtensionGnssGeofence(std::shared_ptr<IGnssGeofence>* iface) override;
    ndk::ScopedAStatus getExtensionGnssNavigationMessage(
            std::shared_ptr<IGnssNavigationMessageInterface>* iface) override;
    ndk::ScopedAStatus getExtensionAGnss(std::shared_ptr<IAGnss>* iface) override;
    ndk::ScopedAStatus getExtensionAGnssRil(std::shared_ptr<IAGnssRil>* iface) override;
    ndk::ScopedAStatus getExtensionGnssDebug(std::shared_ptr<IGnssDebug>* iface) override;
    ndk::ScopedAStatus getExtensionGnssVisibilityControl(
            std::shared_ptr<visibility_control::IGnssVisibilityControl>* iface) override;
    ndk::ScopedAStatus getExtensionGnssAntennaInfo(
            std::shared_ptr<IGnssAntennaInfo>* iface) override;
    ndk::ScopedAStatus getExtensionMeasurementCorrections(
            std::shared_ptr<measurement_corrections::IMeasurementCorrectionsInterface>* iface)
            override;
    ndk::ScopedAStatus getExtensionGnssAssistanceInterface(
            std::shared_ptr<gnss_assistance::IGnssAssistanceInterface>* iface) override;

    binder_status_t dump(int fd, const char** args, uint32_t numArgs) override;

  private:
    /* With mu_ held */
    bool connectLocked();
    bool startSessionLocked();
    void stopSessionLocked();

    void onIndication(uint16_t msg, const qmi::Tlvs& tlvs);
    void onNmea(const std::string& sentence);
    void onPosition(const ::gnss::LocPosition& p);
    void reportLocation(GnssLocation loc);
    void reportStatus(IGnssCallback::GnssStatusValue v);
    void worker();
    std::shared_ptr<IGnssCallback> callback();

    /*
     * mu_: session state and the QMI client. The QMI receiving thread never
     * takes it: requests made with it held wait for that thread.
     */
    std::mutex mu_;
    std::unique_ptr<qmi::Client> loc_;
    bool started_ = false;
    std::atomic<bool> single_shot_{false};

    std::mutex cb_mu_;
    std::shared_ptr<IGnssCallback> callback_;
    int interval_ms_ = 1000;
    uint8_t session_ = 1;

    std::atomic<bool> sv_status_{true};
    std::atomic<bool> nmea_{true};

    /* Indication side (QMI receiving thread) */
    std::mutex ind_mu_;
    ::gnss::NmeaParser nmea_parser_;
    int64_t last_position_report_ns_ = 0;

    /* Reconnection after the modem restarts, end of single-shot sessions */
    std::thread worker_;
    std::mutex worker_mu_;
    std::condition_variable worker_cv_;
    bool lost_ = false;
    bool stop_single_ = false;
    bool quit_ = false;

    /* For dump */
    std::atomic<int64_t> fixes_{0}, nmea_count_{0}, positions_reported_{0};
    std::atomic<int> connects_{0};
};

}  // namespace aidl::android::hardware::gnss::implementation
