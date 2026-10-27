/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <gtest/gtest.h>

#include <stdlib.h>
#include <sys/stat.h>

#include <fstream>
#include <string>

#include "CpuIdle.h"

using namespace j606l::powerstats;

class CpuIdleTest : public ::testing::Test {
  protected:
    void SetUp() override {
        char tmpl[] = "/tmp/cpuidle_test_XXXXXX";
        ASSERT_NE(mkdtemp(tmpl), nullptr);
        root = tmpl;
    }
    void TearDown() override { system(("rm -rf " + root).c_str()); }

    void state(int cpu, int st, const char* name, const char* time, const char* usage) {
        std::string d = root + "/cpu" + std::to_string(cpu);
        mkdir(d.c_str(), 0755);
        d += "/cpuidle";
        mkdir(d.c_str(), 0755);
        d += "/state" + std::to_string(st);
        mkdir(d.c_str(), 0755);
        std::ofstream(d + "/name") << name << "\n";
        std::ofstream(d + "/time") << time << "\n";
        std::ofstream(d + "/usage") << usage << "\n";
    }
    std::string root;
};

TEST_F(CpuIdleTest, ReadsSortedCpusAndStates) {
    state(10, 1, "cpu-sleep-0-0", "2000", "7");
    state(10, 0, "WFI", "1000", "3");
    state(2, 0, "WFI", "48734153", "92864");
    /* Not CPUs */
    mkdir((root + "/cpufreq").c_str(), 0755);
    mkdir((root + "/cpuidle").c_str(), 0755);
    auto cpus = readCpuIdle(root);
    ASSERT_EQ(cpus.size(), 2u);
    EXPECT_EQ(cpus[0].index, 2);
    EXPECT_EQ(cpus[1].index, 10);
    ASSERT_EQ(cpus[1].states.size(), 2u);
    EXPECT_EQ(cpus[1].states[0].name, "WFI");
    EXPECT_EQ(cpus[1].states[0].timeUs, 1000u);
    EXPECT_EQ(cpus[1].states[1].name, "cpu-sleep-0-0");
    EXPECT_EQ(cpus[1].states[1].usage, 7u);
    EXPECT_EQ(cpus[0].states[0].timeUs, 48734153u);
}

TEST_F(CpuIdleTest, SkipsCpusWithoutIdleStates) {
    mkdir((root + "/cpu0").c_str(), 0755);
    state(1, 0, "WFI", "5", "1");
    auto cpus = readCpuIdle(root);
    ASSERT_EQ(cpus.size(), 1u);
    EXPECT_EQ(cpus[0].index, 1);
}

TEST_F(CpuIdleTest, MissingRoot) {
    EXPECT_TRUE(readCpuIdle(root + "/nothing").empty());
}
