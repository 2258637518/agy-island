#pragma once

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <string>

namespace agy {

enum class MotionTier {
  Spring = 0,
  Subtle = 1,
  Off = 2,
};

struct SpringParams {
  float stiffness = 380.0f;
  float damping = 26.0f;
  float mass = 1.0f;
  float settleMs = 340.0f;
};

inline MotionTier ParseMotionTier(const std::string& raw) {
  if (raw == "off") return MotionTier::Off;
  if (raw == "subtle") return MotionTier::Subtle;
  return MotionTier::Spring;
}

inline SpringParams GetSpringPreset(const char* name) {
  if (name && std::string(name) == "snappy") return SpringParams{430.0f, 30.0f, 0.9f, 290.0f};
  if (name && std::string(name) == "bouncy") return SpringParams{390.0f, 22.0f, 1.0f, 360.0f};
  if (name && std::string(name) == "gentle") return SpringParams{280.0f, 27.0f, 1.0f, 340.0f};
  return SpringParams{380.0f, 26.0f, 1.0f, 320.0f};
}

/**
 * Closed-form analytical second-order damped spring solver matching Obsidian Prism's motion rhythm.
 * Evaluates x(t) for transition 0 -> 1 at elapsedMs >= 0.
 * Underdamped (zeta < 1) yields crisp, organic slight overshoot (~2-5%) with smooth settle.
 */
inline float EvalDampedSpring(float elapsedMs, const SpringParams& p, MotionTier tier = MotionTier::Spring) {
  if (tier == MotionTier::Off) return 1.0f;
  if (elapsedMs <= 0.0f) return 0.0f;

  if (tier == MotionTier::Subtle) {
    // Crisp zero-overshoot ease-out quint over 150ms for subtle tier.
    const float t = std::clamp(elapsedMs / 150.0f, 0.0f, 1.0f);
    const float inv = 1.0f - t;
    return 1.0f - inv * inv * inv * inv * inv;
  }

  const float t = elapsedMs * 0.001f;
  const float k = std::clamp(p.stiffness, 40.0f, 2000.0f);
  const float c = std::clamp(p.damping, 4.0f, 300.0f);
  const float m = std::clamp(p.mass, 0.2f, 10.0f);
  const float w0 = std::sqrt(k / m);
  const float zeta = c / (2.0f * std::sqrt(k * m));

  float pos = 1.0f;
  if (zeta < 0.9999f) {
    const float wd = w0 * std::sqrt(1.0f - zeta * zeta);
    const float b = (zeta * w0) / wd;
    pos = 1.0f - std::exp(-zeta * w0 * t) * (std::cos(wd * t) + b * std::sin(wd * t));
  } else if (zeta > 1.0001f) {
    const float g = w0 * std::sqrt(zeta * zeta - 1.0f);
    const float r1 = -zeta * w0 + g;
    const float r2 = -zeta * w0 - g;
    const float c1 = r2 / (2.0f * g);
    const float c2 = -1.0f - c1;
    pos = 1.0f + c1 * std::exp(r1 * t) + c2 * std::exp(r2 * t);
  } else {
    pos = 1.0f - std::exp(-w0 * t) * (1.0f + w0 * t);
  }

  return pos;
}

inline bool IsSpringSettled(float elapsedMs, const SpringParams& p, MotionTier tier = MotionTier::Spring) {
  if (tier == MotionTier::Off) return true;
  if (tier == MotionTier::Subtle) return elapsedMs >= 150.0f;
  if (elapsedMs >= p.settleMs) return true;
  if (elapsedMs < 90.0f) return false;
  const float cur = EvalDampedSpring(elapsedMs, p, tier);
  const float next = EvalDampedSpring(elapsedMs + 8.0f, p, tier);
  return std::fabs(1.0f - cur) < 0.0015f && std::fabs(next - cur) < 0.001f;
}

/**
 * Velocity-preserving 1D damped spring channel using exact analytical state transition.
 * Unconditionally stable for any frame delta dtSec > 0 and preserves C1 velocity continuity on retarget.
 */
struct SpringChannel {
  float pos = 0.0f;
  float vel = 0.0f;     // units / sec (e.g. px / sec)
  float target = 0.0f;
  bool active = false;

  void Snap(float value) {
    pos = target = value;
    vel = 0.0f;
    active = false;
  }

  void Retarget(float nextTarget, MotionTier tier, float posEps = 0.35f, float velEps = 4.0f) {
    if (tier == MotionTier::Off) {
      Snap(nextTarget);
      return;
    }
    if (std::fabs(nextTarget - target) < posEps * 0.5f && active) {
      return;
    }
    target = nextTarget;
    active = (std::fabs(target - pos) >= posEps || std::fabs(vel) >= velEps);
    if (!active) {
      pos = target;
      vel = 0.0f;
    }
  }

  bool Step(float dtSec, const SpringParams& p, MotionTier tier, float posEps = 0.35f, float velEps = 6.0f) {
    if (!active) return false;
    if (tier == MotionTier::Off) {
      Snap(target);
      return false;
    }

    const float dt = std::clamp(dtSec, 0.0001f, 0.05f);
    float w0 = 26.0f;
    float zeta = 1.0f;
    if (tier == MotionTier::Spring) {
      const float k = std::clamp(p.stiffness, 40.0f, 2000.0f);
      const float c = std::clamp(p.damping, 4.0f, 300.0f);
      const float m = std::clamp(p.mass, 0.2f, 10.0f);
      w0 = std::sqrt(k / m);
      zeta = c / (2.0f * std::sqrt(k * m));
    }

    const float x0 = pos - target;
    const float v0 = vel;
    float x1 = 0.0f;
    float v1 = 0.0f;

    if (zeta < 0.9999f) {
      const float wd = w0 * std::sqrt(1.0f - zeta * zeta);
      const float a = zeta * w0;
      const float decay = std::exp(-a * dt);
      const float A = x0;
      const float B = (v0 + a * x0) / wd;
      const float cosW = std::cos(wd * dt);
      const float sinW = std::sin(wd * dt);
      x1 = decay * (A * cosW + B * sinW);
      v1 = decay * ((-a * A + wd * B) * cosW + (-a * B - wd * A) * sinW);
    } else if (zeta > 1.0001f) {
      const float g = w0 * std::sqrt(zeta * zeta - 1.0f);
      const float r1 = -zeta * w0 + g;
      const float r2 = -zeta * w0 - g;
      const float c1 = (v0 - r2 * x0) / (r1 - r2);
      const float c2 = x0 - c1;
      const float e1 = std::exp(r1 * dt);
      const float e2 = std::exp(r2 * dt);
      x1 = c1 * e1 + c2 * e2;
      v1 = c1 * r1 * e1 + c2 * r2 * e2;
    } else {
      const float decay = std::exp(-w0 * dt);
      const float A = x0;
      const float B = v0 + w0 * x0;
      x1 = decay * (A + B * dt);
      v1 = decay * (B - w0 * (A + B * dt));
    }

    pos = target + x1;
    vel = v1;

    if (std::fabs(x1) < posEps && std::fabs(v1) < velEps) {
      Snap(target);
      return false;
    }
    return true;
  }
};

struct SpringRect {
  SpringChannel left;
  SpringChannel top;
  SpringChannel right;
  SpringChannel bottom;

  void Snap(const RECT& rc) {
    left.Snap(static_cast<float>(rc.left));
    top.Snap(static_cast<float>(rc.top));
    right.Snap(static_cast<float>(rc.right));
    bottom.Snap(static_cast<float>(rc.bottom));
  }

  void Retarget(const RECT& rc, MotionTier tier) {
    left.Retarget(static_cast<float>(rc.left), tier);
    top.Retarget(static_cast<float>(rc.top), tier);
    right.Retarget(static_cast<float>(rc.right), tier);
    bottom.Retarget(static_cast<float>(rc.bottom), tier);
  }

  bool Step(float dtSec, const SpringParams& p, MotionTier tier) {
    const bool a = left.Step(dtSec, p, tier);
    const bool b = top.Step(dtSec, p, tier);
    const bool c = right.Step(dtSec, p, tier);
    const bool d = bottom.Step(dtSec, p, tier);
    return a || b || c || d;
  }

  bool IsActive() const {
    return left.active || top.active || right.active || bottom.active;
  }

  RECT CurrentRect() const {
    return RECT{
        static_cast<LONG>(std::lround(left.pos)),
        static_cast<LONG>(std::lround(top.pos)),
        static_cast<LONG>(std::lround(right.pos)),
        static_cast<LONG>(std::lround(bottom.pos)),
    };
  }

  RECT TargetRect() const {
    return RECT{
        static_cast<LONG>(std::lround(left.target)),
        static_cast<LONG>(std::lround(top.target)),
        static_cast<LONG>(std::lround(right.target)),
        static_cast<LONG>(std::lround(bottom.target)),
    };
  }
};

}  // namespace agy
