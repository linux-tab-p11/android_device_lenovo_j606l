/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "SysfsDump.h"

#include <glob.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <sstream>

namespace j606l::dumpstate {

namespace {

void writeAll(int fd, const std::string& s) {
    const char* p = s.data();
    size_t n = s.size();
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w <= 0) return;
        p += w;
        n -= size_t(w);
    }
}

}  // namespace

void dumpDirs(int fd, const std::string& title, const std::string& pattern,
              const std::vector<std::string>& files) {
    std::ostringstream out;
    out << "------ " << title << " (" << pattern << ") ------\n";
    glob_t g{};
    /* bionic has no GLOB_ONLYDIR */
    if (glob(pattern.c_str(), 0, nullptr, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            std::string dir = g.gl_pathv[i];
            struct stat st;
            if (stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
            out << "== " << dir << "\n";
            for (std::string f : files) {
                bool whole = !f.empty() && f.back() == '*';
                if (whole) f.pop_back();
                std::ifstream in(dir + "/" + f);
                if (!in) continue;
                std::string line;
                if (whole) {
                    while (std::getline(in, line)) out << "  " << line << "\n";
                } else if (std::getline(in, line)) {
                    out << "  " << f << ": " << line << "\n";
                }
            }
        }
    }
    globfree(&g);
    out << "\n";
    writeAll(fd, out.str());
}

void dumpFile(int fd, const std::string& title, const std::string& path) {
    std::ostringstream out;
    out << "------ " << title << " (" << path << ") ------\n";
    std::ifstream in(path);
    if (in) {
        out << in.rdbuf();
    } else {
        out << "*** cannot read\n";
    }
    out << "\n";
    writeAll(fd, out.str());
}

}  // namespace j606l::dumpstate
