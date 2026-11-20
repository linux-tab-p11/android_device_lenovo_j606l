// SPDX-License-Identifier: Apache-2.0
/*
 * j606l-lid: keep the keyboard and the touchpad of the cover away from
 * Android while the cover is closed over the screen.
 *
 * Closing the cover presses the touchpad against the screen, and Android
 * wakes up on any touchpad or keyboard input: the screen came back on with
 * the cover closed. Follow the lid switch (SW_LID of gpio-keys, the Hall
 * sensor) and, while the lid is closed, grab the input devices of the cover
 * (EVIOCGRAB: their events reach this process only, which drops them). The
 * devices of the cover are the ones on I2C, its switch (SW_TABLET_MODE)
 * apart. Devices that appear while the lid is closed, as when the cover is
 * attached again, are grabbed as well.
 */

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <android-base/logging.h>
#include <android-base/strings.h>
#include <android-base/unique_fd.h>

using android::base::unique_fd;

namespace {

constexpr char kInputDev[] = "/dev/input";

struct DirCloser {
    void operator()(DIR* d) const { closedir(d); }
};
using DirPtr = std::unique_ptr<DIR, DirCloser>;

constexpr size_t kLongBits = sizeof(unsigned long) * CHAR_BIT;

// The device has switch sw, or any switch with sw < 0
bool hasSwitch(int fd, int sw) {
    unsigned long bits[SW_CNT / kLongBits + 1] = {};
    if (ioctl(fd, EVIOCGBIT(EV_SW, sizeof(bits)), bits) < 0) return false;
    if (sw >= 0) return bits[sw / kLongBits] & (1UL << (sw % kLongBits));
    for (unsigned long b : bits)
        if (b) return true;
    return false;
}

std::vector<std::string> eventNodes() {
    std::vector<std::string> nodes;
    DirPtr dir(opendir(kInputDev));
    if (!dir) return nodes;
    while (struct dirent* e = readdir(dir.get()))
        if (android::base::StartsWith(e->d_name, "event"))
            nodes.push_back(std::string(kInputDev) + "/" + e->d_name);
    return nodes;
}

unique_fd openNode(const std::string& node) {
    return unique_fd(open(node.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
}

// The event device of the lid switch
unique_fd openLid() {
    for (const auto& node : eventNodes()) {
        unique_fd fd = openNode(node);
        if (fd >= 0 && hasSwitch(fd, SW_LID)) {
            LOG(INFO) << "lid switch: " << node;
            return fd;
        }
    }
    return {};
}

bool lidClosed(int fd) {
    unsigned long bits[SW_CNT / kLongBits + 1] = {};
    return ioctl(fd, EVIOCGSW(sizeof(bits)), bits) >= 0 &&
           (bits[SW_LID / kLongBits] & (1UL << (SW_LID % kLongBits)));
}

std::string deviceName(int fd) {
    char name[128] = {};
    ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
    return name;
}

// The grabbed devices of the cover, by node
std::map<std::string, unique_fd> grabbed;

void grabCover() {
    for (const auto& node : eventNodes()) {
        if (grabbed.count(node)) continue;

        unique_fd fd = openNode(node);
        struct input_id id = {};
        if (fd < 0 || ioctl(fd, EVIOCGID, &id) < 0 || id.bustype != BUS_I2C ||
            hasSwitch(fd, -1))
            continue;

        if (ioctl(fd, EVIOCGRAB, 1) < 0) {
            PLOG(ERROR) << "grab " << node;
            continue;
        }
        LOG(INFO) << "grabbed " << deviceName(fd);
        grabbed.emplace(node, std::move(fd));
    }
}

void releaseCover() {
    for (auto& [node, fd] : grabbed) LOG(INFO) << "released " << deviceName(fd);
    grabbed.clear();  // closing the descriptors releases the grabs
}

void drain(int fd) {
    struct input_event ev[64];
    while (read(fd, ev, sizeof(ev)) > 0) {
    }
}

}  // namespace

int main(int /* argc */, char** argv) {
    android::base::InitLogging(argv, android::base::LogdLogger(android::base::SYSTEM));

    unique_fd lid = openLid();
    if (lid < 0) {
        LOG(ERROR) << "no lid switch";
        return 1;
    }

    // New input devices: a cover attached while the lid is closed
    unique_fd watch(inotify_init1(IN_CLOEXEC | IN_NONBLOCK));
    if (watch < 0 || inotify_add_watch(watch, kInputDev, IN_CREATE) < 0)
        PLOG(WARNING) << "inotify " << kInputDev;

    bool closed = lidClosed(lid);
    if (closed) grabCover();

    for (;;) {
        std::vector<struct pollfd> fds = {
                {.fd = lid, .events = POLLIN, .revents = 0},
                {.fd = watch, .events = POLLIN, .revents = 0},
        };
        for (auto& [node, fd] : grabbed)
            fds.push_back({.fd = fd, .events = POLLIN, .revents = 0});

        if (poll(fds.data(), fds.size(), -1) < 0) {
            if (errno == EINTR) continue;
            PLOG(ERROR) << "poll";
            return 1;
        }

        if (fds[0].revents & (POLLERR | POLLHUP)) {
            LOG(ERROR) << "lid switch gone";
            return 1;
        }

        // Drop the events of the grabbed devices; forget the removed ones
        size_t i = 2;
        for (auto it = grabbed.begin(); it != grabbed.end(); i++) {
            if (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                LOG(INFO) << "removed " << it->first;
                it = grabbed.erase(it);
                continue;
            }
            if (fds[i].revents & POLLIN) drain(it->second);
            ++it;
        }

        bool rescan = false;
        if (fds[0].revents & POLLIN) {
            struct input_event ev[16];
            ssize_t n;
            while ((n = read(lid, ev, sizeof(ev))) > 0) {
                for (size_t j = 0; j < static_cast<size_t>(n) / sizeof(ev[0]); j++) {
                    if (ev[j].type == EV_SW && ev[j].code == SW_LID) {
                        closed = ev[j].value;
                        rescan = true;
                    }
                }
            }
        }

        if (watch >= 0 && (fds[1].revents & POLLIN)) {
            char buf[4096];
            while (read(watch, buf, sizeof(buf)) > 0) {
            }
            rescan = true;
        }

        if (rescan) {
            if (closed)
                grabCover();
            else if (!grabbed.empty())
                releaseCover();
        }
    }
}
