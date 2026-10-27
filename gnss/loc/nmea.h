/*
 * NMEA 0183 parser for the sentences of the Qualcomm GNSS engine: satellites
 * in view (GSV), satellites used (GSA), fix (RMC, GGA).
 */
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gnss {

/* Values of android.hardware.gnss.GnssConstellationType */
enum class Constellation : int {
    Unknown = 0,
    Gps = 1,
    Sbas = 2,
    Glonass = 3,
    Qzss = 4,
    Beidou = 5,
    Galileo = 6,
    Irnss = 7,
};

struct Satellite {
    Constellation constellation = Constellation::Unknown;
    int svid = 0; /* Android numbering (GLONASS: slot 1-24, SBAS: PRN 120-158...) */
    float cn0 = 0; /* dB-Hz, 0 if not tracked */
    float elevation = 0, azimuth = 0;
    bool has_position = false;
    bool used = false;
};

struct Fix {
    bool valid = false;
    double latitude = 0, longitude = 0;
    bool has_altitude = false;
    double altitude = 0; /* above the WGS84 ellipsoid (MSL + geoid separation) */
    bool has_speed = false;
    double speed = 0; /* m/s */
    bool has_bearing = false;
    double bearing = 0;
    float hdop = 0, vdop = 0;
    int satellites_used = 0;
    int64_t utc_ms = 0; /* 0 if the date is unknown */
};

/* Maps an NMEA satellite number to the Android constellation and svid */
std::pair<Constellation, int> map_svid(std::string_view talker, int prn, int system_id = 0);

/* Verifies "$...*hh" and returns the fields (without '$' and checksum) */
bool split_sentence(std::string_view sentence, std::vector<std::string_view>& fields);

class NmeaParser {
  public:
    /* One sentence, with or without the trailing CR/LF; false if invalid */
    bool feed(std::string_view sentence);

    std::vector<Satellite> satellites() const;
    const Fix& fix() const { return fix_; }
    /* Set when an RMC or GGA updated the fix; cleared by take_fix_update() */
    bool take_fix_update() {
        bool u = fix_updated_;
        fix_updated_ = false;
        return u;
    }

  private:
    void on_gsv(std::string_view talker, const std::vector<std::string_view>& f);
    void on_gsa(std::string_view talker, const std::vector<std::string_view>& f);
    void on_rmc(const std::vector<std::string_view>& f);
    void on_gga(const std::vector<std::string_view>& f);

    struct GsvGroup {
        int total = 0, next = 1;
        std::vector<Satellite> sats;
    };
    /* By talker and signal id: the group being received, the last complete one */
    std::map<std::string, GsvGroup> gsv_partial_;
    std::map<std::string, std::vector<Satellite>> in_view_;
    /* By talker and system id: the satellites used */
    std::map<std::string, std::set<std::pair<Constellation, int>>> used_;

    Fix fix_;
    bool fix_updated_ = false;
    int64_t date_ms_ = 0; /* midnight UTC of the last RMC date */
};

}  // namespace gnss
