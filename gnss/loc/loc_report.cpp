#include "loc_report.h"

namespace gnss {

/*
 * Position report indication (QMI LOC v02): 0x01 session status, 0x02
 * session id, 0x10 latitude (double), 0x11 longitude (double), 0x12
 * horizontal uncertainty circular (float), 0x18 horizontal speed, 0x19 speed
 * uncertainty, 0x1A altitude from the ellipsoid, 0x1C vertical uncertainty,
 * 0x20 heading, 0x21 heading uncertainty, 0x25 UTC timestamp (u64 ms).
 */
bool parse_position_report(const qmi::Tlvs& t, LocPosition& out) {
    out = LocPosition();
    if (!t.get(0x01, out.status)) return false;
    out.has_latlon = t.get(0x10, out.latitude) && t.get(0x11, out.longitude);
    out.has_horizontal_accuracy = t.get(0x12, out.horizontal_accuracy);
    out.has_speed = t.get(0x18, out.speed);
    out.has_speed_accuracy = t.get(0x19, out.speed_accuracy);
    out.has_altitude = t.get(0x1A, out.altitude);
    out.has_vertical_accuracy = t.get(0x1C, out.vertical_accuracy);
    out.has_bearing = t.get(0x20, out.bearing);
    out.has_bearing_accuracy = t.get(0x21, out.bearing_accuracy);
    uint64_t utc;
    if (t.get(0x25, utc)) out.utc_ms = int64_t(utc);
    return true;
}

std::string parse_nmea_indication(const qmi::Tlvs& t) {
    const std::vector<uint8_t>* v = t.get(0x01);
    if (!v) return "";
    std::string s(v->begin(), v->end());
    while (!s.empty() && (s.back() == '\0' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    return s;
}

}  // namespace gnss
