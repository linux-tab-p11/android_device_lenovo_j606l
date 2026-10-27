#include "nmea.h"

#include <cmath>
#include <cstdlib>
#include <ctime>

namespace gnss {

namespace {

bool to_int(std::string_view s, int& out) {
    if (s.empty()) return false;
    std::string t(s);
    char* end;
    long v = strtol(t.c_str(), &end, 10);
    if (*end) return false;
    out = int(v);
    return true;
}

bool to_double(std::string_view s, double& out) {
    if (s.empty()) return false;
    std::string t(s);
    char* end;
    out = strtod(t.c_str(), &end);
    return !*end;
}

/* ddmm.mmmm / dddmm.mmmm and the hemisphere */
bool to_degrees(std::string_view v, std::string_view hemi, double& out) {
    double raw;
    if (!to_double(v, raw) || hemi.empty()) return false;
    double deg = std::floor(raw / 100);
    out = deg + (raw - deg * 100) / 60;
    if (hemi == "S" || hemi == "W") out = -out;
    else if (hemi != "N" && hemi != "E") return false;
    return true;
}

/* hhmmss.sss -> milliseconds since midnight */
bool to_time_ms(std::string_view s, int64_t& out) {
    double t;
    if (s.size() < 6 || !to_double(s, t)) return false;
    int hh = int(t / 10000), mm = int(t / 100) % 100;
    double ss = t - hh * 10000 - mm * 100;
    if (hh > 23 || mm > 59 || ss >= 61) return false;
    out = (int64_t(hh) * 3600 + mm * 60) * 1000 + int64_t(std::llround(ss * 1000));
    return true;
}

/* ddmmyy -> milliseconds since the epoch at midnight UTC */
bool to_date_ms(std::string_view s, int64_t& out) {
    int v;
    if (s.size() != 6 || !to_int(s, v)) return false;
    struct tm tm = {};
    tm.tm_mday = v / 10000;
    tm.tm_mon = (v / 100) % 100 - 1;
    tm.tm_year = v % 100 + 100; /* 20yy */
    if (tm.tm_mday < 1 || tm.tm_mday > 31 || tm.tm_mon < 0 || tm.tm_mon > 11) return false;
    out = int64_t(timegm(&tm)) * 1000;
    return true;
}

Constellation from_talker(std::string_view talker) {
    if (talker == "GP") return Constellation::Gps;
    if (talker == "GL") return Constellation::Glonass;
    if (talker == "GA") return Constellation::Galileo;
    if (talker == "GB" || talker == "BD" || talker == "PQ") return Constellation::Beidou;
    if (talker == "GQ" || talker == "QZ") return Constellation::Qzss;
    if (talker == "GI") return Constellation::Irnss;
    return Constellation::Unknown;
}

/* NMEA 4.10 system id of GSA/GSV */
Constellation from_system_id(int id) {
    switch (id) {
        case 1: return Constellation::Gps;
        case 2: return Constellation::Glonass;
        case 3: return Constellation::Galileo;
        case 4: return Constellation::Beidou;
        case 5: return Constellation::Qzss;
        case 6: return Constellation::Irnss;
        default: return Constellation::Unknown;
    }
}

/* Constellation from the extended NMEA numbering, when the talker says nothing */
std::pair<Constellation, int> from_range(int prn) {
    if (prn >= 1 && prn <= 32) return {Constellation::Gps, prn};
    if (prn >= 33 && prn <= 64) return {Constellation::Sbas, prn + 87};
    if (prn >= 65 && prn <= 96) return {Constellation::Glonass, prn - 64};
    if (prn >= 193 && prn <= 202) return {Constellation::Qzss, prn};
    if (prn >= 201 && prn <= 263) return {Constellation::Beidou, prn - 200};
    if (prn >= 301 && prn <= 336) return {Constellation::Galileo, prn - 300};
    if (prn >= 401 && prn <= 463) return {Constellation::Beidou, prn - 400};
    return {Constellation::Unknown, prn};
}

}  // namespace

std::pair<Constellation, int> map_svid(std::string_view talker, int prn, int system_id) {
    Constellation c = from_talker(talker);
    if (c == Constellation::Unknown) c = from_system_id(system_id);
    switch (c) {
        case Constellation::Gps:
            /* GP carries SBAS (33-64) and, from some engines, QZSS (193-202) */
            if (prn > 32) return from_range(prn);
            return {c, prn};
        case Constellation::Glonass:
            if (prn >= 65 && prn <= 96) return {c, prn - 64};
            return {c, prn};
        case Constellation::Galileo:
            if (prn >= 301 && prn <= 336) return {c, prn - 300};
            return {c, prn};
        case Constellation::Beidou:
            if (prn >= 401 && prn <= 463) return {c, prn - 400};
            if (prn >= 201 && prn <= 263) return {c, prn - 200};
            return {c, prn};
        case Constellation::Qzss:
            if (prn >= 1 && prn <= 10) return {c, prn + 192};
            return {c, prn};
        case Constellation::Irnss:
            return {c, prn};
        default:
            return from_range(prn);
    }
}

bool split_sentence(std::string_view s, std::vector<std::string_view>& fields) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == '\0'))
        s.remove_suffix(1);
    if (s.size() < 4 || s[0] != '$') return false;
    size_t star = s.rfind('*');
    if (star == std::string_view::npos || star + 3 != s.size()) return false;
    uint8_t sum = 0;
    for (size_t i = 1; i < star; i++) sum ^= uint8_t(s[i]);
    unsigned expected = strtoul(std::string(s.substr(star + 1)).c_str(), nullptr, 16);
    if (sum != expected) return false;

    fields.clear();
    std::string_view body = s.substr(1, star - 1);
    size_t start = 0;
    for (;;) {
        size_t comma = body.find(',', start);
        if (comma == std::string_view::npos) {
            fields.push_back(body.substr(start));
            break;
        }
        fields.push_back(body.substr(start, comma - start));
        start = comma + 1;
    }
    return !fields.empty() && fields[0].size() >= 5;
}

bool NmeaParser::feed(std::string_view sentence) {
    std::vector<std::string_view> f;
    if (!split_sentence(sentence, f)) return false;
    std::string_view talker = f[0].substr(0, 2);
    std::string_view type = f[0].substr(f[0].size() - 3);
    if (type == "GSV") on_gsv(talker, f);
    else if (type == "GSA") on_gsa(talker, f);
    else if (type == "RMC") on_rmc(f);
    else if (type == "GGA") on_gga(f);
    return true;
}

void NmeaParser::on_gsv(std::string_view talker, const std::vector<std::string_view>& f) {
    int total, num, in_view;
    if (f.size() < 4 || !to_int(f[1], total) || !to_int(f[2], num) || !to_int(f[3], in_view))
        return;
    /* Four fields per satellite; NMEA 4.10 adds a signal id at the end */
    size_t n = f.size() - 4;
    std::string signal = n % 4 == 1 ? std::string(f.back()) : "";
    std::string key = std::string(talker) + "/" + signal;
    GsvGroup& g = gsv_partial_[key];
    if (num == 1) g = GsvGroup{total, 1, {}};
    if (num != g.next || total != g.total) {
        gsv_partial_.erase(key); /* lost a sentence: wait for the next group */
        return;
    }
    for (size_t i = 4; i + 3 < f.size(); i += 4) {
        int prn;
        if (!to_int(f[i], prn)) continue;
        Satellite s;
        std::tie(s.constellation, s.svid) = map_svid(talker, prn);
        double v;
        if (to_double(f[i + 1], v)) {
            s.elevation = float(v);
            if (to_double(f[i + 2], v)) {
                s.azimuth = float(v);
                s.has_position = true;
            }
        }
        if (to_double(f[i + 3], v)) s.cn0 = float(v);
        g.sats.push_back(s);
    }
    g.next++;
    if (num == total) {
        in_view_[key] = std::move(g.sats);
        gsv_partial_.erase(key);
    }
    if (in_view == 0) in_view_[key].clear();
}

void NmeaParser::on_gsa(std::string_view talker, const std::vector<std::string_view>& f) {
    /* mode, fix type, 12 satellites, PDOP, HDOP, VDOP[, system id] */
    if (f.size() < 18) return;
    int system_id = 0;
    if (f.size() >= 19) to_int(f[18], system_id);
    std::string key = std::string(talker) + "/" + std::to_string(system_id);
    auto& used = used_[key];
    used.clear();
    for (size_t i = 3; i < 15; i++) {
        int prn;
        if (to_int(f[i], prn)) used.insert(map_svid(talker, prn, system_id));
    }
    double v;
    if (to_double(f[16], v)) fix_.hdop = float(v);
    if (to_double(f[17], v)) fix_.vdop = float(v);
}

void NmeaParser::on_rmc(const std::vector<std::string_view>& f) {
    /* time, status, lat, N/S, lon, E/W, speed (knots), course, date, ... */
    if (f.size() < 10) return;
    int64_t date;
    if (to_date_ms(f[9], date)) date_ms_ = date;
    if (f[2] != "A") {
        fix_.valid = false;
        fix_updated_ = true;
        return;
    }
    double lat, lon;
    if (!to_degrees(f[3], f[4], lat) || !to_degrees(f[5], f[6], lon)) return;
    fix_.valid = true;
    fix_.latitude = lat;
    fix_.longitude = lon;
    double v;
    fix_.has_speed = to_double(f[7], v);
    if (fix_.has_speed) fix_.speed = v * 0.514444;
    fix_.has_bearing = to_double(f[8], v);
    if (fix_.has_bearing) fix_.bearing = v;
    int64_t t;
    fix_.utc_ms = date_ms_ && to_time_ms(f[1], t) ? date_ms_ + t : 0;
    fix_updated_ = true;
}

void NmeaParser::on_gga(const std::vector<std::string_view>& f) {
    /* time, lat, N/S, lon, E/W, quality, satellites, HDOP, altitude, M, geoid, M */
    if (f.size() < 12) return;
    int quality;
    if (!to_int(f[6], quality) || quality == 0) return;
    double lat, lon;
    if (!to_degrees(f[2], f[3], lat) || !to_degrees(f[4], f[5], lon)) return;
    fix_.valid = true;
    fix_.latitude = lat;
    fix_.longitude = lon;
    int n;
    if (to_int(f[7], n)) fix_.satellites_used = n;
    double v, alt, geoid = 0;
    if (to_double(f[8], v)) fix_.hdop = float(v);
    fix_.has_altitude = to_double(f[9], alt);
    if (fix_.has_altitude) {
        to_double(f[11], geoid);
        fix_.altitude = alt + geoid;
    }
    int64_t t;
    if (date_ms_ && to_time_ms(f[1], t)) fix_.utc_ms = date_ms_ + t;
    fix_updated_ = true;
}

std::vector<Satellite> NmeaParser::satellites() const {
    std::set<std::pair<Constellation, int>> used;
    for (const auto& [key, u] : used_) used.insert(u.begin(), u.end());
    std::vector<Satellite> out;
    std::set<std::pair<Constellation, int>> seen;
    for (const auto& [key, sats] : in_view_) {
        for (Satellite s : sats) {
            /* The same satellite on several signals: keep the first */
            if (!seen.insert({s.constellation, s.svid}).second) continue;
            s.used = used.count({s.constellation, s.svid}) != 0;
            out.push_back(s);
        }
    }
    return out;
}

}  // namespace gnss
