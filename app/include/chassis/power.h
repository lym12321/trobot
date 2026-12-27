#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <span>

#include "chassis/solver.h"
#include "motor/dji.h"

namespace robot::chassis {
    /// N 个等长计量周期。每周期结束后记录一次母线功率，延迟测量可覆盖对应的预测值。
    template <size_t N>
    class power_window {
        static_assert(N > 0);
    public:
        [[nodiscard]] bool record(float watts) {
            if (!std::isfinite(watts)) return false;
            sum_ += static_cast<double>(watts) - samples_[next_];
            samples_[next_] = watts;
            next_ = (next_ + 1) % N;
            if (count_ < N) ++count_;
            return true;
        }

        /// age = 0 表示刚结束的周期。超出窗口返回 false。
        [[nodiscard]] bool correct(size_t age, float watts) {
            if (age >= count_ || !std::isfinite(watts)) return false;
            auto &sample = samples_[(next_ + N - 1 - age) % N];
            sum_ += static_cast<double>(watts) - sample;
            sample = watts;
            return true;
        }

        /// 返回下一周期的可用功率 (W)，负值表示已透支。未满窗时最多允许额定功率。
        /// 关闭时返回额定功率。仍应逐周期 record，以便重新开启时使用实际历史。
        [[nodiscard]] float available(float limit_w, bool enabled = true) const {
            if (!enabled) return limit_w;
            if (count_ < N) {
                const double remaining = static_cast<double>(limit_w) * (count_ + 1) - sum_;
                return std::min(limit_w, static_cast<float>(remaining));
            }
            return static_cast<float>(static_cast<double>(limit_w) * N - (sum_ - samples_[next_]));
        }

    private:
        std::array<float, N> samples_{};
        size_t next_ = 0;
        size_t count_ = 0;
        double sum_ = 0;
    };

    /// 每轮只列一次。快照须覆盖本次调用，取完所有快照后再读取 now_ms。
    struct wheel_t {
        motor::dji &motor;
        const motor::dji::feedback_t &feedback;
        float drive; // 平移及反馈修正，原始电流码
        float yaw = 0; // 优先保留的旋转分量，原始电流码
    };

    /// 在任务中为最多 DJI_MOTOR_LIMIT 台已使能电机逐个提交目标。失效或预算无解时全组清零。
    [[nodiscard]] inline std::optional<allocation_t> apply_power(std::span<const wheel_t> wheels,
                                                               float budget_w, uint32_t now_ms,
                                                               uint32_t feedback_timeout_ms) {
        auto stop = [&]() -> std::optional<allocation_t> {
            for (const auto &wheel : wheels) wheel.motor.update(0);
            return std::nullopt;
        };
        std::array<request_t, DJI_MOTOR_LIMIT> storage;
        std::array<int16_t, DJI_MOTOR_LIMIT> output;
        if (wheels.empty() || wheels.size() > storage.size()) return stop();

        auto requests = std::span(storage).first(wheels.size());
        for (size_t i = 0; i < wheels.size(); ++i) {
            const auto &wheel = wheels[i];
            if (now_ms - wheel.feedback.timestamp > feedback_timeout_ms) return stop();
            const auto curve = wheel.motor.power_curve(wheel.feedback);
            if (!curve) return stop();
            const float limit = wheel.motor.limit_output(32767.f);
            requests[i] = {{curve->a, curve->b, curve->c}, limit, wheel.drive, wheel.yaw};
        }
        const auto result = solve_power(requests, budget_w, std::span(output).first(wheels.size()));
        if (!result) return stop();
        for (size_t i = 0; i < wheels.size(); ++i) wheels[i].motor.update(output[i]);
        return result;
    }
}
