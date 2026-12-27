#include "chassis/solver.h"

#include <algorithm>
#include <cmath>

namespace robot::chassis {
namespace {
    // 在 [lo, hi] 中找最大的可行比例，允许一次项为负。
    std::optional<float> solve(power_curve_t p, float lo, float hi) {
        if (p.power(hi) <= 0) return hi;
        if (p.a == 0) {
            if (p.b <= 0 || p.power(lo) > 0) return std::nullopt;
            return std::clamp(-p.c / p.b, lo, hi);
        }
        const float disc = p.b * p.b - 4.f * p.a * p.c;
        if (!(disc >= 0)) return std::nullopt;
        const float root = std::sqrt(disc);
        const float scale = p.b > 0 ? -2.f * p.c / (p.b + root) : (root - p.b) / (2.f * p.a);
        if (scale >= lo && scale <= hi) return scale;
        return std::nullopt;
    }

    // 旋转优先时，先沿旋转方向求解，再固定旋转分量、沿平移方向求解。
    std::optional<float> fit(std::span<const request_t> requests, float budget, bool yaw_only, float yaw_scale) {
        float hi = 1.f;
        while (hi > 0) {
            float lo = 0;
            power_curve_t sum{0, 0, -budget};
            for (const auto &r : requests) {
                const float offset = yaw_only ? 0 : yaw_scale * r.yaw;
                const float slope = yaw_only ? r.yaw : r.drive;
                // 从大到小遍历过零点和限幅点，区间内 |电流| 为一次函数。
                float left = 0;
                if (slope != 0) {
                    for (float point : {-r.limit, 0.f, r.limit}) {
                        const float edge = (point - offset) / slope;
                        if (edge > left && edge < hi) left = edge;
                    }
                }
                lo = std::max(lo, left);
                const float mid = offset + slope * ((left + hi) * 0.5f);
                const bool saturated = std::abs(mid) >= r.limit;
                const float sign = mid < 0 ? -1.f : 1.f;
                const float x = (saturated ? r.limit : sign * offset) / 1000.f;
                const float dx = saturated ? 0 : sign * slope / 1000.f;
                sum.a += r.curve.a * dx * dx;
                sum.b += (2.f * r.curve.a * x + r.curve.b) * dx;
                sum.c += r.curve.power(x);
            }
            if (auto scale = solve(sum, lo, hi)) return scale;
            hi = lo;
        }
        return std::nullopt;
    }
}

std::optional<allocation_t> solve_power(std::span<const request_t> requests, float budget_w,
                                        std::span<int16_t> outputs) {
    if (requests.empty() || requests.size() != outputs.size() || !std::isfinite(budget_w) || budget_w < 0)
        return std::nullopt;

    bool yaw_priority = false;
    float rounding_w = 0;
    for (const auto &r : requests) {
        const auto &p = r.curve;
        if (!(r.limit > 0 && r.limit <= INT16_MAX) || !std::isfinite(r.drive) || !std::isfinite(r.yaw) ||
            !std::isfinite(p.a) || !std::isfinite(p.b) || !std::isfinite(p.c)) return std::nullopt;
        yaw_priority |= r.yaw != 0;
        // 向零截断在负斜率区间可能增加功率，预留一个控制码的余量。
        rounding_w += std::max({0.f, -p.b, -2.f * p.a * (r.limit / 1000.f) - p.b}) * 0.001f;
    }

    auto allocate = [&](float yaw, float drive) -> std::optional<allocation_t> {
        float power_w = 0;
        for (size_t i = 0; i < requests.size(); ++i) {
            const auto &r = requests[i];
            const float raw = yaw * r.yaw + drive * r.drive;
            outputs[i] = static_cast<int16_t>(std::clamp(raw, -r.limit, r.limit));
            power_w += r.curve.power(std::abs(outputs[i]) / 1000.f);
        }
        if (!std::isfinite(power_w) || power_w > budget_w) return std::nullopt;
        return allocation_t{yaw, drive, power_w};
    };
    if (const auto full = allocate(1, 1)) return full;

    for (float budget : {budget_w, budget_w - rounding_w}) {
        float yaw_scale = 1;
        if (yaw_priority) {
            const auto scale = fit(requests, budget, true, 0);
            if (!scale) return std::nullopt;
            yaw_scale = *scale;
        }
        const auto drive_scale = fit(requests, budget, false, yaw_scale);
        if (!drive_scale && !yaw_priority) return std::nullopt;
        const float drive = drive_scale.value_or(0.f);
        if (const auto result = allocate(yaw_scale, drive)) return result;
        if (rounding_w == 0) {
            // 旋转占比大时，平移的相对回退会被加法舍入。固定旋转，让最大平移量退半码。
            if (yaw_priority && yaw_scale == 1.f && drive > 0) {
                float peak = 0;
                for (const auto &r : requests) peak = std::max(peak, std::abs(r.drive));
                if (peak > 0) return allocate(1.f, std::max(0.f, drive - 0.5f / peak));
            }
            // 旋转已受限时同步缩小两分量，保留相互抵消的部分。
            constexpr float backoff = 1.f - 1.f / INT16_MAX;
            return allocate(yaw_priority ? yaw_scale * backoff : 1.f, drive * backoff);
        }
    }
    return std::nullopt;
}
}
