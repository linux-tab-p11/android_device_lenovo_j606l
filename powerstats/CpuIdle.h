/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Idle state residency of each CPU from cpuidle in sysfs.
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace j606l::powerstats {

struct IdleState {
    std::string name;     /* stateN/name: WFI, cpu-sleep-0-0, ... */
    uint64_t timeUs = 0;  /* stateN/time */
    uint64_t usage = 0;   /* stateN/usage */
};

struct Cpu {
    int index;
    std::vector<IdleState> states;
};

/* CPUs and their idle states under root (normally /sys/devices/system/cpu) */
std::vector<Cpu> readCpuIdle(const std::string& root);

}  // namespace j606l::powerstats
