/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <gtest/gtest.h>

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <sstream>

#include "SysfsDump.h"

using namespace j606l::dumpstate;

class SysfsDumpTest : public ::testing::Test {
  protected:
    void SetUp() override {
        char tmpl[] = "/tmp/sysfsdump_test_XXXXXX";
        ASSERT_NE(mkdtemp(tmpl), nullptr);
        root = tmpl;
        out = root + "/out";
        fd = fileno(fopen(out.c_str(), "w+"));
    }
    void TearDown() override {
        close(fd);
        system(("rm -rf " + root).c_str());
    }
    std::string output() {
        std::ifstream in(out);
        std::stringstream s;
        s << in.rdbuf();
        return s.str();
    }
    void file(const std::string& path, const std::string& content) {
        std::ofstream(root + "/" + path) << content;
    }
    std::string root, out;
    int fd = -1;
};

TEST_F(SysfsDumpTest, DirsAndFiles) {
    mkdir((root + "/rp0").c_str(), 0755);
    mkdir((root + "/rp1").c_str(), 0755);
    file("rp0/name", "adsp\n");
    file("rp0/state", "running\n");
    file("rp1/name", "modem\n");
    file("rp1/uevent", "A=1\nB=2\n");
    dumpDirs(fd, "Remote", root + "/rp*", {"name", "state", "uevent*", "missing"});
    std::string s = output();
    EXPECT_NE(s.find("------ Remote ("), std::string::npos);
    EXPECT_NE(s.find("== " + root + "/rp0\n  name: adsp\n  state: running\n"), std::string::npos);
    EXPECT_NE(s.find("== " + root + "/rp1\n  name: modem\n  A=1\n  B=2\n"), std::string::npos);
    EXPECT_EQ(s.find("missing"), std::string::npos);
}

TEST_F(SysfsDumpTest, NoMatch) {
    dumpDirs(fd, "None", root + "/nothing*", {"x"});
    EXPECT_EQ(output(), "------ None (" + root + "/nothing*) ------\n\n");
}

TEST_F(SysfsDumpTest, File) {
    file("interrupts", "  1: 2 3\n");
    dumpFile(fd, "Interrupts", root + "/interrupts");
    dumpFile(fd, "Gone", root + "/gone");
    std::string s = output();
    EXPECT_NE(s.find("  1: 2 3\n"), std::string::npos);
    EXPECT_NE(s.find("*** cannot read"), std::string::npos);
}
