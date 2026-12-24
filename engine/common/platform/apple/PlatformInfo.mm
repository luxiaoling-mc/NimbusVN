// Apple (macOS/iOS) OS identity / host utilities (see platform/PlatformInfo.h).
#include "platform/PlatformInfo.h"

#include <TargetConditionals.h>

#import <Foundation/Foundation.h>
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#endif

#include <sched.h>

#include <cstdio>
#include <string>

namespace nimbus::platform {

std::string package_version() {
#if TARGET_OS_IPHONE
    return "ios";
#else
    return "macos";
#endif
}

std::string os_name() {
    @autoreleasepool {
#if TARGET_OS_IPHONE
        UIDevice* device = [UIDevice currentDevice];
        std::string name = [[device systemName] UTF8String];
        std::string ver = [[device systemVersion] UTF8String];
        return name + " " + ver;
#else
        NSProcessInfo* info = [NSProcessInfo processInfo];
        NSString* name = [info operatingSystemVersionString];
        if (name)
            return std::string([name UTF8String]);

        const NSOperatingSystemVersion ver = [info operatingSystemVersion];
        char buf[128] = {0};
        snprintf(buf, sizeof(buf), "macOS %ld.%ld.%ld", (long)ver.majorVersion,
                 (long)ver.minorVersion, (long)ver.patchVersion);
        return std::string(buf);
#endif
    }
}

void relinquish_cpu() {
    sched_yield();
}

} // namespace nimbus::platform
