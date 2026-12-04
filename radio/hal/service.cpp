/*
 * Radio HAL of the TB-J606L: the modem through QMI over QRTR, on libminradio.
 * Config, and on slot1 data, messaging, modem, network and SIM. No calls: the
 * modem firmware of the tablet has voice turned off.
 */
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <chrono>
#include <cstdlib>

#include "RadioConfig.h"
#include "RadioData.h"
#include "RadioMessaging.h"
#include "RadioModem.h"
#include "RadioNetwork.h"
#include "RadioSim.h"
#include "qmi_client.h"

using namespace std::string_literals;
using namespace android::hardware::radio;

namespace {

std::vector<std::shared_ptr<ndk::ICInterface>> gHals;

void publish(std::shared_ptr<ndk::ICInterface> hal, const std::string& instance) {
    gHals.push_back(hal);
    CHECK_EQ(AServiceManager_addService(hal->asBinder().get(), instance.c_str()), STATUS_OK)
            << instance;
}

template <typename T>
void publishSlot(std::shared_ptr<minimal::SlotContext> context) {
    auto hal = ndk::SharedRefBase::make<T>(context);
    context->addHal(hal);
    publish(hal, T::descriptor + "/slot1"s);
}

}  // namespace

int main() {
    android::base::InitLogging(nullptr, android::base::LogdLogger(android::base::RADIO));
    android::base::SetDefaultTag("radio-j606l");

    // The QMI services appear once the modem has booted. When it restarts they
    // go away with the calls and the state of every client: start over.
    constexpr uint32_t kNas = 3;
    qmi::Client modem;
    while (!modem.open(kNas, std::chrono::seconds(30))) LOG(WARNING) << "waiting for the modem";
    modem.set_lost_handler([] {
        LOG(ERROR) << "modem lost, restarting";
        std::_Exit(EXIT_FAILURE);
    });

    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    auto slot1 = std::make_shared<minimal::SlotContext>(1);
    publish(ndk::SharedRefBase::make<j606l::RadioConfig>(),
            j606l::RadioConfig::descriptor + "/default"s);
    publishSlot<j606l::RadioData>(slot1);
    publishSlot<j606l::RadioMessaging>(slot1);
    publishSlot<j606l::RadioModem>(slot1);
    publishSlot<j606l::RadioNetwork>(slot1);
    publishSlot<j606l::RadioSim>(slot1);
    slot1->setConnected();

    LOG(INFO) << "radio HAL ready";
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
