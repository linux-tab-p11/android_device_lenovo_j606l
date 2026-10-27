/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Dumps of groups of sysfs files for the board's part of a bug report.
 */

#pragma once

#include <string>
#include <vector>

namespace j606l::dumpstate {

/*
 * For every directory matching the glob pattern, write "== <dir>" and then
 * "<file>: <first line>" for each of the given files that can be read (an
 * empty list dumps the whole content of "uevent"-like files listed in files
 * with a trailing '*': "uevent*" dumps every line of uevent).
 */
void dumpDirs(int fd, const std::string& title, const std::string& pattern,
              const std::vector<std::string>& files);

/* Write "------ <title> (<path>) ------" and the whole file */
void dumpFile(int fd, const std::string& title, const std::string& path);

}  // namespace j606l::dumpstate
