// Linux OS identity / host utilities (see platform/PlatformInfo.h).
#include "platform/PlatformInfo.h"

#include <sched.h>
#include <sys/utsname.h>

#include <fstream>
#include <string>

namespace nimbus::platform {

std::string package_version() {
    return "linux";
}

std::string os_name() {
    std::string id;
    std::string version_id;
    std::string pretty_name;
    std::ifstream file("/etc/os-release");
    std::string line;
    while (std::getline(file, line)) {
        if (line.find("ID=") == 0) {
            id = line.substr(3);
            if (!id.empty() && id.front() == '"')
                id = id.substr(1, id.size() - 2);
        } else if (line.find("VERSION_ID=") == 0) {
            version_id = line.substr(11);
            if (!version_id.empty() && version_id.front() == '"')
                version_id = version_id.substr(1, version_id.size() - 2);
        } else if (line.find("PRETTY_NAME=") == 0) {
            pretty_name = line.substr(12);
            if (!pretty_name.empty() && pretty_name.front() == '"')
                pretty_name = pretty_name.substr(1, pretty_name.size() - 2);
        }
    }
    if (!pretty_name.empty())
        return pretty_name;
    if (!id.empty()) {
        if (id == "ubuntu")
            return "Ubuntu " + version_id;
        if (id == "debian")
            return "Debian " + version_id;
        if (id == "fedora")
            return "Fedora " + version_id;
        if (id == "centos")
            return "CentOS " + version_id;
        if (id == "rhel")
            return "Red Hat " + version_id;
        if (id == "arch")
            return "Arch Linux";
        return id + " " + version_id;
    }
    struct utsname buffer;
    if (uname(&buffer) == 0)
        return std::string(buffer.sysname) + " " + buffer.release;
    return "Linux";
}

void relinquish_cpu() {
    sched_yield();
}

} // namespace nimbus::platform
