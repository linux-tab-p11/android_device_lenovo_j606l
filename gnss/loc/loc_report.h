/*
 * QMI LOC (location service, 16) messages used by the HAL, and the parsing
 * of its indications.
 */
#pragma once

#include <cstdint>
#include <string>

#include "tlvs.h"

namespace gnss {

constexpr uint32_t kLocService = 16;

enum LocMsg : uint16_t {
    LOC_REGISTER_EVENTS = 0x0021,  /* TLV 0x01 u64 event mask */
    LOC_START = 0x0022,            /* 0x01 u8 session, 0x10 u32 recurrence, 0x11 u32
                                      accuracy, 0x12 u32 intermediate reports,
                                      0x13 u32 minimum interval (ms) */
    LOC_STOP = 0x0023,             /* 0x01 u8 session */
    LOC_POSITION_REPORT_IND = 0x0024,
    LOC_SV_INFO_IND = 0x0025,
    LOC_NMEA_IND = 0x0026,         /* 0x01 NMEA sentence */
    /* Requests of the engine for assistance: the time, the predicted orbits
       (0x10 list of servers), a position */
    LOC_INJECT_TIME_REQ_IND = 0x0028,
    LOC_INJECT_ORBITS_REQ_IND = 0x0029,
    LOC_INJECT_POSITION_REQ_IND = 0x002A,
    LOC_ENGINE_STATE_IND = 0x002B, /* 0x01 u32: 1 on, 2 off */
    LOC_FIX_SESSION_STATE_IND = 0x002C,
    /* Predicted orbits (XTRA2) in parts: 0x01 u32 total size, 0x02 u16 parts,
       0x03 u16 part (from 1), 0x04 u16 length + data, 0x10 u32 format (0 XTRA).
       Each part is acknowledged by an indication: 0x01 u32 status, 0x10 u16 part */
    LOC_INJECT_PREDICTED_ORBITS = 0x0035,
    LOC_GET_ORBITS_VALIDITY = 0x0037, /* indication: 0x10 u64 start (UTC s), u16 hours */
    LOC_INJECT_UTC_TIME = 0x0038,     /* 0x01 u64 UTC ms, 0x02 u32 uncertainty ms */
    /* 0x10 f64 latitude, 0x11 f64 longitude, 0x12 f32 circular uncertainty (m),
       0x13 u8 confidence (%), 0x1B u64 UTC ms, 0x1C u32 age (ms), 0x1D u32 source */
    LOC_INJECT_POSITION = 0x0039,
    LOC_SET_ENGINE_LOCK = 0x003A,  /* 0x01 u32 lock type; result in an indication */
    LOC_GET_ENGINE_LOCK = 0x003B,  /* result in an indication: 0x01 status, 0x10 lock type */
    LOC_SET_NMEA_TYPES = 0x003E,   /* 0x01 u32 mask */
    LOC_SET_OPERATION_MODE = 0x004A, /* 0x01 u32 mode */
    LOC_INJECT_XTRA_DATA = 0x00A7,   /* XTRA3: as 0x0035 without the format */
};

enum : uint64_t {
    LOC_EVENT_POSITION_REPORT = 1 << 0,
    LOC_EVENT_SV_INFO = 1 << 1,
    LOC_EVENT_NMEA = 1 << 2,
    LOC_EVENT_INJECT_TIME_REQ = 1 << 4,
    LOC_EVENT_INJECT_ORBITS_REQ = 1 << 5,
    LOC_EVENT_INJECT_POSITION_REQ = 1 << 6,
    LOC_EVENT_ENGINE_STATE = 1 << 7,
    LOC_EVENT_FIX_SESSION_STATE = 1 << 8,
};

enum : uint32_t {
    LOC_RECURRENCE_PERIODIC = 1,
    LOC_RECURRENCE_SINGLE = 2,
    LOC_ACCURACY_LOW = 1,
    LOC_ACCURACY_MED = 2,
    LOC_ACCURACY_HIGH = 3,
    LOC_INTERMEDIATE_ON = 1,
    LOC_INTERMEDIATE_OFF = 2,
    LOC_OPERATION_DEFAULT = 1,
    LOC_OPERATION_MSB = 2,
    LOC_OPERATION_MSA = 3,
    LOC_OPERATION_STANDALONE = 4,
    LOC_ENGINE_LOCK_NONE = 1,
    LOC_ENGINE_LOCK_MI = 2,
    LOC_ENGINE_LOCK_MT = 3,
    LOC_ENGINE_LOCK_ALL = 4,
    LOC_POSITION_SOURCE_OTHER = 6,
    /* Session status of the position report */
    LOC_SESSION_SUCCESS = 0,
    LOC_SESSION_IN_PROGRESS = 1,
    LOC_SESSION_ENGINE_LOCKED = 7,
};

/* GGA, RMC, GSV, GSA, VTG: the bits beyond these differ between engines */
/* Largest part of the predicted orbits a message carries */
constexpr size_t kLocOrbitsPartSize = 1024;

constexpr uint32_t kLocNmeaTypesBasic = 0x1f;
/*
 * Plus GLGSV 0x80, GNGSA 0x100, GAGSV 0x800, GAGSA 0x1000, PQGSA 0x8000 and
 * PQGSV 0x10000 (BeiDou): accepted by the engine of the TB-J606L modem.
 */
constexpr uint32_t kLocNmeaTypesAll = 0x1f | 0x80 | 0x100 | 0x800 | 0x1000 | 0x8000 | 0x10000;

struct LocPosition {
    uint32_t status = 0;
    bool has_latlon = false;
    double latitude = 0, longitude = 0;
    bool has_horizontal_accuracy = false;
    float horizontal_accuracy = 0; /* circular, metres */
    bool has_speed = false;
    float speed = 0;
    bool has_speed_accuracy = false;
    float speed_accuracy = 0;
    bool has_altitude = false;
    float altitude = 0; /* above the WGS84 ellipsoid */
    bool has_vertical_accuracy = false;
    float vertical_accuracy = 0;
    bool has_bearing = false;
    float bearing = 0;
    bool has_bearing_accuracy = false;
    float bearing_accuracy = 0;
    int64_t utc_ms = 0;
};

bool parse_position_report(const qmi::Tlvs& t, LocPosition& out);
/* The sentence without the terminating NUL or CR/LF; empty if absent */
std::string parse_nmea_indication(const qmi::Tlvs& t);

}  // namespace gnss
