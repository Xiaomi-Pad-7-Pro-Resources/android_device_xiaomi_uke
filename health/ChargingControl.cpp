/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "vendor.lineage.health-service.uke"

#include "ChargingControl.h"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>
#include <unistd.h>

using android::base::ParseInt;
using android::base::ReadFileToString;
using android::base::Trim;
using android::base::WriteStringToFile;

namespace aidl {
namespace vendor {
namespace lineage {
namespace health {

static constexpr char kNightCharging[] = "/sys/class/qcom-battery/night_charging";

ndk::ScopedAStatus ChargingControl::getChargingEnabled(bool* enabled) {
    std::lock_guard<std::mutex> lock(mLock);
    std::string buf;
    int disabled;
    if (!ReadFileToString(kNightCharging, &buf) || !ParseInt(Trim(buf), &disabled, 0, 1)) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    *enabled = disabled == 0;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus ChargingControl::setChargingEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mLock);
    if (!WriteStringToFile(enabled ? "0" : "1", kNightCharging)) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus ChargingControl::getChargingDeadline(int64_t* /* _aidl_return */) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus ChargingControl::setChargingDeadline(int64_t /* deadline */) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

namespace {

// Match qti_battery_charger's limits. A disabled controller is exposed to
// the framework as 0/100, irrespective of the last stored thresholds.
constexpr char kControl[] = "/sys/class/qcom-battery/charge_control_en";
constexpr char kStart[] = "/sys/class/power_supply/battery/charge_control_start_threshold";
constexpr char kEnd[] = "/sys/class/power_supply/battery/charge_control_end_threshold";

bool validPair(const ChargingLimitInfo& limit) {
    return limit.min >= 50 && limit.min <= 95 && limit.max >= 55 && limit.max <= 100 &&
           limit.min < limit.max;
}

bool readValue(const char* path, int* value, int max) {
    std::string buf;
    return ReadFileToString(path, &buf) && ParseInt(Trim(buf), value, 0, max);
}

bool readLimit(ChargingLimitInfo* limit) {
    int enabled;
    if (!readValue(kControl, &enabled, 1)) return false;

    if (!enabled) {
        limit->min = 0;
        limit->max = 100;
        return true;
    }

    return readValue(kStart, &limit->min, 100) && readValue(kEnd, &limit->max, 100) &&
           validPair(*limit);
}

bool hasLimitNodes() {
    return access(kControl, R_OK | W_OK) == 0 && access(kStart, R_OK | W_OK) == 0 &&
           access(kEnd, R_OK | W_OK) == 0;
}

bool applyLimit(const ChargingLimitInfo& limit) {
    if (limit.min == 0) {
        if (!WriteStringToFile("0", kControl)) return false;
    } else {
        // The driver accepts writes without programming the pair while
        // disabled. Verify the enable bit first and program the end first.
        int enabled;
        if (!readValue(kControl, &enabled, 1)) return false;
        if (!enabled && (!WriteStringToFile("1", kControl) ||
                         !readValue(kControl, &enabled, 1) || !enabled)) {
            return false;
        }
        if (!WriteStringToFile(std::to_string(limit.max), kEnd) ||
            !WriteStringToFile(std::to_string(limit.min), kStart)) {
            return false;
        }
    }

    ChargingLimitInfo actual;
    return readLimit(&actual) && actual.min == limit.min && actual.max == limit.max;
}

}  // namespace

ndk::ScopedAStatus ChargingControl::getChargingLimit(ChargingLimitInfo* limit) {
    std::lock_guard<std::mutex> lock(mLock);
    if (!hasLimitNodes()) return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    if (!readLimit(limit)) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus ChargingControl::setChargingLimit(const ChargingLimitInfo& limit) {
    std::lock_guard<std::mutex> lock(mLock);
    if (!hasLimitNodes()) return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    if (!(limit.min == 0 && limit.max == 100) && !validPair(limit)) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    ChargingLimitInfo previous;
    if (!readLimit(&previous)) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    if (limit.min == previous.min && limit.max == previous.max) return ndk::ScopedAStatus::ok();

    if (!applyLimit(limit)) {
        LOG(ERROR) << "Charging limit update failed, restoring previous settings";
        if (!applyLimit(previous)) {
            LOG(ERROR) << "Could not restore charging limit";
        }
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus ChargingControl::getSupportedMode(int* _aidl_return) {
    std::lock_guard<std::mutex> lock(mLock);
    *_aidl_return = static_cast<int>(ChargingControlSupportedMode::TOGGLE);
    ChargingLimitInfo current;
    if (hasLimitNodes() && readLimit(&current)) {
        *_aidl_return |= static_cast<int>(ChargingControlSupportedMode::LIMIT);
    }
    return ndk::ScopedAStatus::ok();
}

}
}
}
}
