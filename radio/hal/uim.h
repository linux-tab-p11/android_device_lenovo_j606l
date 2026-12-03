/*
 * The SIM card through the QMI UIM service: card status and file access.
 */
#pragma once

#include <aidl/android/hardware/radio/sim/CardStatus.h>
#include <aidl/android/hardware/radio/sim/IccIoResult.h>

#include <optional>
#include <string>

#include "qmi_client.h"

namespace android::hardware::radio::j606l::uim {

constexpr uint32_t kService = 11;

/* Indication of a change in the card status, after registerCardStatusEvents() */
constexpr uint16_t kCardStatusIndication = 0x32;

/*
 * Who answers a file access: the provisioning application (the USIM) for the
 * files under its ADF, the card itself for the ones under the MF.
 */
enum class Session : uint8_t {
    kPrimaryGsmUmts = 0,
    kCardSlot1 = 6,
};

/* The session for the application the framework names, by its AID (empty for the card) */
Session sessionFor(const std::string& aid);

bool registerCardStatusEvents(qmi::Client& uim);

/* Status of the card in the only slot, with its ICCID; nullopt if the modem does not answer */
std::optional<::aidl::android::hardware::radio::sim::CardStatus> cardStatus(qmi::Client& uim);

/*
 * The SIM file commands of IRadioSim.iccIoForApp: READ BINARY, READ RECORD,
 * UPDATE BINARY, UPDATE RECORD and GET RESPONSE (answered in the format of a
 * GSM SIM, which is what the framework parses). path is the framework's: the
 * DFs from the MF as hex digits, as in "3F007FFF".
 */
std::optional<::aidl::android::hardware::radio::sim::IccIoResult> fileCommand(
        qmi::Client& uim, Session session, int command, uint16_t fileId, const std::string& path,
        int p1, int p2, int p3, const std::string& data);

/* EF_IMSI of the USIM, as digits */
std::optional<std::string> imsi(qmi::Client& uim);

}  // namespace android::hardware::radio::j606l::uim
