// a3-health: minimal android.hardware.health IHealth V3 (instance "default").
//
// The iPhone XS port has no Linux power_supply driver, so this service
// reports a fixed, conservative "on external power, battery full" state.
// That keeps BatteryService from scheduling a low-battery shutdown and does
// not touch any PMIC/charger path (RAM-only, read-nothing policy).
// Links only libbinder_ndk, liblog and libc (static libc++).
#define LOG_TAG "a3-health"
#include <aidl/android/hardware/health/BnHealth.h>
#include <aidl/android/hardware/health/IHealthInfoCallback.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/log.h>

#include <algorithm>
#include <mutex>
#include <vector>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

using namespace aidl::android::hardware::health;

namespace {

constexpr int kLevel = 100;
constexpr int kVoltageMv = 4200;
constexpr int kTempDeci = 250;
constexpr int kFullUah = 2658000; // iPhone XS rated capacity
constexpr int kCounterUah = kFullUah;

HealthInfo makeInfo(BatteryChargingPolicy policy)
{
    HealthInfo h;
    h.chargerAcOnline = true;
    h.chargerUsbOnline = false;
    h.chargerWirelessOnline = false;
    h.chargerDockOnline = false;
    h.maxChargingCurrentMicroamps = 0;
    h.maxChargingVoltageMicrovolts = 0;
    h.batteryStatus = BatteryStatus::FULL;
    h.batteryHealth = BatteryHealth::GOOD;
    h.batteryPresent = true;
    h.batteryLevel = kLevel;
    h.batteryVoltageMillivolts = kVoltageMv;
    h.batteryTemperatureTenthsCelsius = kTempDeci;
    h.batteryCurrentMicroamps = 0;
    h.batteryCycleCount = 0;
    h.batteryFullChargeUah = kFullUah;
    h.batteryChargeCounterUah = kCounterUah;
    h.batteryTechnology = "Li-ion";
    h.batteryCurrentAverageMicroamps = 0;
    h.batteryCapacityLevel = BatteryCapacityLevel::FULL;
    h.batteryChargeTimeToFullNowSeconds = HealthInfo::BATTERY_CHARGE_TIME_TO_FULL_NOW_SECONDS_UNSUPPORTED;
    h.batteryFullChargeDesignCapacityUah = kFullUah;
    h.chargingState = BatteryChargingState::NORMAL;
    h.chargingPolicy = policy;
    return h;
}

class Health : public BnHealth {
public:
    ndk::ScopedAStatus registerCallback(const std::shared_ptr<IHealthInfoCallback> &cb) override
    {
        if (!cb)
            return ndk::ScopedAStatus::fromExceptionCode(EX_NULL_POINTER);
        HealthInfo info;
        {
            std::lock_guard<std::mutex> l(mu_);
            callbacks_.push_back(cb);
            info = makeInfo(policy_);
        }
        // Same contract as the AOSP default implementation: deliver the
        // current state to the new callback immediately.
        auto st = cb->healthInfoChanged(info);
        if (!st.isOk())
            LOGE("initial healthInfoChanged failed: %s", st.getDescription().c_str());
        LOGI("callback registered");
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus unregisterCallback(const std::shared_ptr<IHealthInfoCallback> &cb) override
    {
        std::lock_guard<std::mutex> l(mu_);
        auto it = std::find_if(callbacks_.begin(), callbacks_.end(), [&](const auto &c) {
            return c->asBinder() == cb->asBinder();
        });
        if (it == callbacks_.end())
            return ndk::ScopedAStatus::fromServiceSpecificError(STATUS_UNKNOWN);
        callbacks_.erase(it);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus update() override
    {
        std::vector<std::shared_ptr<IHealthInfoCallback>> cbs;
        HealthInfo info;
        {
            std::lock_guard<std::mutex> l(mu_);
            cbs = callbacks_;
            info = makeInfo(policy_);
        }
        for (const auto &cb : cbs)
            (void)cb->healthInfoChanged(info);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getChargeCounterUah(int32_t *out) override { *out = kCounterUah; return ok(); }
    ndk::ScopedAStatus getCurrentNowMicroamps(int32_t *out) override { *out = 0; return ok(); }
    ndk::ScopedAStatus getCurrentAverageMicroamps(int32_t *out) override { *out = 0; return ok(); }
    ndk::ScopedAStatus getCapacity(int32_t *out) override { *out = kLevel; return ok(); }
    ndk::ScopedAStatus getEnergyCounterNwh(int64_t *) override { return unsupported(); }
    ndk::ScopedAStatus getChargeStatus(BatteryStatus *out) override { *out = BatteryStatus::FULL; return ok(); }
    ndk::ScopedAStatus getStorageInfo(std::vector<StorageInfo> *out) override { out->clear(); return ok(); }
    ndk::ScopedAStatus getDiskStats(std::vector<DiskStats> *out) override { out->clear(); return ok(); }

    ndk::ScopedAStatus getHealthInfo(HealthInfo *out) override
    {
        std::lock_guard<std::mutex> l(mu_);
        *out = makeInfo(policy_);
        return ok();
    }

    ndk::ScopedAStatus setChargingPolicy(BatteryChargingPolicy p) override
    {
        // Recorded only; nothing is written to charger hardware.
        std::lock_guard<std::mutex> l(mu_);
        policy_ = p;
        return ok();
    }

    ndk::ScopedAStatus getChargingPolicy(BatteryChargingPolicy *out) override
    {
        std::lock_guard<std::mutex> l(mu_);
        *out = policy_;
        return ok();
    }

    ndk::ScopedAStatus getBatteryHealthData(BatteryHealthData *) override { return unsupported(); }

private:
    static ndk::ScopedAStatus ok() { return ndk::ScopedAStatus::ok(); }
    static ndk::ScopedAStatus unsupported()
    {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    std::mutex mu_;
    std::vector<std::shared_ptr<IHealthInfoCallback>> callbacks_;
    BatteryChargingPolicy policy_ = BatteryChargingPolicy::DEFAULT;
};

} // namespace

int main()
{
    ABinderProcess_setThreadPoolMaxThreadCount(2);
    ABinderProcess_startThreadPool();
    auto health = ndk::SharedRefBase::make<Health>();
    const std::string instance = std::string(Health::descriptor) + "/default";
    binder_status_t st = AServiceManager_addService(health->asBinder().get(), instance.c_str());
    if (st != STATUS_OK) {
        LOGE("addService %s failed: %d", instance.c_str(), st);
        return 1;
    }
    LOGI("registered %s (fixed AC-online/full report)", instance.c_str());
    ABinderProcess_joinThreadPool();
    return 1;
}
