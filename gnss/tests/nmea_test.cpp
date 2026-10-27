#include <cstdio>
#include <string>

#include <gtest/gtest.h>

#include "loc_report.h"
#include "nmea.h"

using namespace gnss;

namespace {

/* "$<body>*hh" with the right checksum */
std::string S(const std::string& body) {
    uint8_t sum = 0;
    for (char c : body) sum ^= uint8_t(c);
    char cs[4];
    snprintf(cs, sizeof(cs), "%02X", sum);
    return "$" + body + "*" + cs + "\r\n";
}

const Satellite* find(const std::vector<Satellite>& v, Constellation c, int svid) {
    for (const auto& s : v)
        if (s.constellation == c && s.svid == svid) return &s;
    return nullptr;
}

}  // namespace

TEST(Nmea, Checksum) {
    std::vector<std::string_view> f;
    std::string good = S("GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,");
    EXPECT_TRUE(split_sentence(good, f));
    EXPECT_EQ(f[0], "GPGGA");
    EXPECT_EQ(f.size(), 15u);
    std::string bad = good;
    bad[10] = '9';
    EXPECT_FALSE(split_sentence(bad, f));
    EXPECT_FALSE(split_sentence("GPGGA,1,2*00", f));
}

TEST(Nmea, SvidMapping) {
    EXPECT_EQ(map_svid("GP", 5), std::make_pair(Constellation::Gps, 5));
    EXPECT_EQ(map_svid("GP", 46), std::make_pair(Constellation::Sbas, 133));
    EXPECT_EQ(map_svid("GP", 194), std::make_pair(Constellation::Qzss, 194));
    EXPECT_EQ(map_svid("GL", 70), std::make_pair(Constellation::Glonass, 6));
    EXPECT_EQ(map_svid("GA", 11), std::make_pair(Constellation::Galileo, 11));
    EXPECT_EQ(map_svid("GA", 311), std::make_pair(Constellation::Galileo, 11));
    EXPECT_EQ(map_svid("GB", 203), std::make_pair(Constellation::Beidou, 3));
    EXPECT_EQ(map_svid("PQ", 12), std::make_pair(Constellation::Beidou, 12));
    EXPECT_EQ(map_svid("GQ", 2), std::make_pair(Constellation::Qzss, 194));
    EXPECT_EQ(map_svid("GN", 75), std::make_pair(Constellation::Glonass, 11));
    EXPECT_EQ(map_svid("GN", 7, 3), std::make_pair(Constellation::Galileo, 7));
}

TEST(Nmea, SatellitesInViewAndUsed) {
    NmeaParser p;
    EXPECT_TRUE(p.feed(S("GPGSV,2,1,05,02,45,120,38,05,30,200,25,12,10,045,,46,35,180,30,1")));
    /* Incomplete group: nothing yet */
    EXPECT_TRUE(p.satellites().empty());
    EXPECT_TRUE(p.feed(S("GPGSV,2,2,05,25,70,300,41,1")));
    EXPECT_TRUE(p.feed(S("GLGSV,1,1,02,70,50,090,33,71,20,270,,1")));
    EXPECT_TRUE(p.feed(S("GNGSA,A,3,02,05,25,,,,,,,,,,1.8,1.0,1.5,1")));
    EXPECT_TRUE(p.feed(S("GNGSA,A,3,70,,,,,,,,,,,,1.8,1.0,1.5,2")));

    auto sats = p.satellites();
    EXPECT_EQ(sats.size(), 7u);
    const Satellite* g2 = find(sats, Constellation::Gps, 2);
    ASSERT_NE(g2, nullptr);
    EXPECT_FLOAT_EQ(g2->cn0, 38);
    EXPECT_FLOAT_EQ(g2->elevation, 45);
    EXPECT_FLOAT_EQ(g2->azimuth, 120);
    EXPECT_TRUE(g2->used);
    const Satellite* g12 = find(sats, Constellation::Gps, 12);
    ASSERT_NE(g12, nullptr);
    EXPECT_FLOAT_EQ(g12->cn0, 0);
    EXPECT_FALSE(g12->used);
    const Satellite* sbas = find(sats, Constellation::Sbas, 133);
    ASSERT_NE(sbas, nullptr);
    const Satellite* r6 = find(sats, Constellation::Glonass, 6);
    ASSERT_NE(r6, nullptr);
    EXPECT_TRUE(r6->used);
    EXPECT_FALSE(find(sats, Constellation::Glonass, 7)->used);
    EXPECT_FLOAT_EQ(p.fix().hdop, 1.0f);

    /* A new group replaces the old one; nothing in view clears it */
    EXPECT_TRUE(p.feed(S("GLGSV,1,1,00,1")));
    EXPECT_EQ(p.satellites().size(), 5u);
}

TEST(Nmea, LostGsvSentence) {
    NmeaParser p;
    p.feed(S("GPGSV,3,1,09,02,45,120,38,05,30,200,25,12,10,045,,46,35,180,30"));
    p.feed(S("GPGSV,3,3,09,25,70,300,41"));
    EXPECT_TRUE(p.satellites().empty());
}

TEST(Nmea, RmcAndGga) {
    NmeaParser p;
    EXPECT_TRUE(p.feed(S("GPRMC,081836.50,A,4346.6480,N,01115.2140,E,10.0,84.4,271026,,,A")));
    ASSERT_TRUE(p.take_fix_update());
    const Fix& f = p.fix();
    EXPECT_TRUE(f.valid);
    EXPECT_NEAR(f.latitude, 43.77747, 1e-5);
    EXPECT_NEAR(f.longitude, 11.25357, 1e-5);
    EXPECT_NEAR(f.speed, 5.14444, 1e-4);
    EXPECT_NEAR(f.bearing, 84.4, 1e-9);
    /* 2026-10-27 08:18:36.5 UTC */
    EXPECT_EQ(f.utc_ms, 1793089116500LL);

    EXPECT_TRUE(p.feed(S("GPGGA,081836.50,4346.6480,N,01115.2140,E,1,08,0.9,50.0,M,46.9,M,,")));
    EXPECT_TRUE(p.fix().has_altitude);
    EXPECT_NEAR(p.fix().altitude, 96.9, 1e-9);
    EXPECT_EQ(p.fix().satellites_used, 8);

    EXPECT_TRUE(p.feed(S("GPRMC,081837.50,V,,,,,,,271026,,,N")));
    EXPECT_FALSE(p.fix().valid);
}

TEST(Nmea, SouthWest) {
    NmeaParser p;
    p.feed(S("GPRMC,000000,A,3352.0000,S,15112.0000,W,0,0,010126,,,A"));
    EXPECT_NEAR(p.fix().latitude, -33.8666667, 1e-6);
    EXPECT_NEAR(p.fix().longitude, -151.2, 1e-9);
}

TEST(LocReport, PositionReport) {
    qmi::Tlvs t;
    uint32_t status = 0;
    uint8_t session = 1;
    double lat = 43.7774, lon = 11.2536;
    float unc = 12.5f, speed = 1.5f, alt = 96.9f, vunc = 20, heading = 270;
    uint64_t utc = 1793089116500ULL;
    t.put(0x01, status);
    t.put(0x02, session);
    t.put(0x10, lat);
    t.put(0x11, lon);
    t.put(0x12, unc);
    t.put(0x18, speed);
    t.put(0x1A, alt);
    t.put(0x1C, vunc);
    t.put(0x20, heading);
    t.put(0x25, utc);
    LocPosition p;
    ASSERT_TRUE(parse_position_report(t, p));
    EXPECT_EQ(p.status, 0u);
    EXPECT_TRUE(p.has_latlon);
    EXPECT_DOUBLE_EQ(p.latitude, lat);
    EXPECT_DOUBLE_EQ(p.longitude, lon);
    EXPECT_TRUE(p.has_horizontal_accuracy);
    EXPECT_FLOAT_EQ(p.horizontal_accuracy, 12.5f);
    EXPECT_TRUE(p.has_speed);
    EXPECT_TRUE(p.has_altitude);
    EXPECT_TRUE(p.has_vertical_accuracy);
    EXPECT_TRUE(p.has_bearing);
    EXPECT_FALSE(p.has_bearing_accuracy);
    EXPECT_EQ(p.utc_ms, int64_t(utc));

    /* In progress, no position yet */
    qmi::Tlvs t2;
    status = 1;
    t2.put(0x01, status);
    t2.put(0x02, session);
    ASSERT_TRUE(parse_position_report(t2, p));
    EXPECT_FALSE(p.has_latlon);
    EXPECT_EQ(p.status, 1u);
}

TEST(LocReport, NmeaIndication) {
    qmi::Tlvs t;
    std::string s = "$GPGGA,1*00\r\n";
    t.put(0x01, s.c_str(), s.size() + 1);
    EXPECT_EQ(parse_nmea_indication(t), "$GPGGA,1*00");
    qmi::Tlvs t2;
    t2.put(0x01, s.c_str(), s.size());
    EXPECT_EQ(parse_nmea_indication(t2), "$GPGGA,1*00");
}
