/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "CpuIdle.h"

#include <dirent.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace j606l::powerstats {

namespace {

bool readLine(const std::string& path, std::string* out) {
    std::ifstream f(path);
    if (!f) return false;
    std::getline(f, *out);
    return true;
}

uint64_t readNumber(const std::string& path) {
    std::string s;
    return readLine(path, &s) ? strtoull(s.c_str(), nullptr, 10) : 0;
}

/* "cpu12" -> 12, "state3" -> 3, anything else -> -1 */
int indexOf(const char* name, const char* prefix) {
    size_t n = strlen(prefix);
    if (strncmp(name, prefix, n) != 0 || !name[n]) return -1;
    char* end;
    long v = strtol(name + n, &end, 10);
    return *end ? -1 : int(v);
}

std::vector<int> indices(const std::string& dir, const char* prefix) {
    std::vector<int> out;
    if (DIR* d = opendir(dir.c_str())) {
        while (struct dirent* e = readdir(d)) {
            int i = indexOf(e->d_name, prefix);
            if (i >= 0) out.push_back(i);
        }
        closedir(d);
    }
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace

std::vector<Cpu> readCpuIdle(const std::string& root) {
    std::vector<Cpu> cpus;
    for (int c : indices(root, "cpu")) {
        std::string idle = root + "/cpu" + std::to_string(c) + "/cpuidle";
        Cpu cpu{c, {}};
        for (int s : indices(idle, "state")) {
            std::string dir = idle + "/state" + std::to_string(s);
            IdleState st;
            if (!readLine(dir + "/name", &st.name)) continue;
            st.timeUs = readNumber(dir + "/time");
            st.usage = readNumber(dir + "/usage");
            cpu.states.push_back(st);
        }
        if (!cpu.states.empty()) cpus.push_back(cpu);
    }
    return cpus;
}

}  // namespace j606l::powerstats
