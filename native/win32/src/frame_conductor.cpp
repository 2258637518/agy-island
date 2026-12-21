#include "frame_conductor.h"

#include <mmsystem.h>
#include <algorithm>
#include <cmath>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace agy {
namespace {

uint64_t QueryQpcNow() {
  LARGE_INTEGER li{};
  QueryPerformanceCounter(&li);
  return static_cast<uint64_t>(li.QuadPart);
}

double QpcFreqDouble() {
  static const double kFreq = []() -> double {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    return static_cast<double>(std::max<LONGLONG>(1, f.QuadPart));
  }();
  return kFreq;
}

}  // namespace

FrameConductor& FrameConductor::Instance() {
  static FrameConductor instance;
  return instance;
}

FrameConductor::~FrameConductor() {
  Shutdown();
}

void FrameConductor::EnsureWorkerStartedLocked() {
  if (started_) return;
  stop_ = false;
  started_ = true;
  worker_ = std::thread([this]() { RunLoop(); });
}

void FrameConductor::Subscribe(HWND hwnd, UINT tickMsg, int maxFps, FrameRateMode mode) {
  if (!hwnd || !IsWindow(hwnd)) return;
  const int clampedFps = std::clamp(maxFps, 30, 120);
  {
    std::lock_guard<std::mutex> lock(mu_);
    EnsureWorkerStartedLocked();
    for (auto& s : subs_) {
      if (s.hwnd == hwnd && s.tickMsg == tickMsg) {
        s.maxFps = clampedFps;
        s.mode = mode;
        cv_.notify_one();
        return;
      }
    }
    subs_.push_back(Subscription{hwnd, tickMsg, clampedFps, mode, false, 0});
  }
  cv_.notify_one();
}

void FrameConductor::Unsubscribe(HWND hwnd, UINT tickMsg) {
  std::lock_guard<std::mutex> lock(mu_);
  subs_.erase(
      std::remove_if(
          subs_.begin(),
          subs_.end(),
          [hwnd, tickMsg](const Subscription& s) {
            return s.hwnd == hwnd && s.tickMsg == tickMsg;
          }),
      subs_.end());
  cv_.notify_one();
}

void FrameConductor::NotifyTickConsumed(HWND hwnd, UINT tickMsg) {
  std::lock_guard<std::mutex> lock(mu_);
  for (auto& s : subs_) {
    if (s.hwnd == hwnd && s.tickMsg == tickMsg) {
      s.tickPending = false;
      break;
    }
  }
}

void FrameConductor::Shutdown() {
  std::thread toJoin;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!started_) return;
    stop_ = true;
    subs_.clear();
    toJoin = std::move(worker_);
    started_ = false;
  }
  cv_.notify_all();
  if (toJoin.joinable()) {
    toJoin.join();
  }
}

void FrameConductor::RunLoop() {
  HANDLE hTimer = CreateWaitableTimerExW(
      nullptr,
      nullptr,
      CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
      TIMER_ALL_ACCESS);
  bool usedTimePeriod = false;
  if (!hTimer) {
    timeBeginPeriod(1);
    usedTimePeriod = true;
    hTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
  }

  const double qpcFreq = QpcFreqDouble();

  while (true) {
    int targetFps = 30;
    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [this]() { return stop_ || !subs_.empty(); });
      if (stop_) break;

      bool anyHigh = false;
      int maxHighFps = 30;
      int maxPulseFps = 30;
      for (const auto& s : subs_) {
        if (s.mode == FrameRateMode::HighFps) {
          anyHigh = true;
          maxHighFps = std::max(maxHighFps, s.maxFps);
        } else {
          maxPulseFps = std::max(maxPulseFps, std::min(s.maxFps, 30));
        }
      }
      targetFps = anyHigh ? std::clamp(maxHighFps, 30, 120) : std::clamp(maxPulseFps, 15, 30);
    }

    const double periodMs = 1000.0 / static_cast<double>(targetFps);
    const LONGLONG wait100ns = std::max<LONGLONG>(10000LL, static_cast<LONGLONG>(std::llround(periodMs * 10000.0)));
    if (hTimer) {
      LARGE_INTEGER due{};
      due.QuadPart = -wait100ns;
      SetWaitableTimer(hTimer, &due, 0, nullptr, nullptr, FALSE);
      WaitForSingleObject(hTimer, static_cast<DWORD>(std::ceil(periodMs)) + 8);
    } else {
      Sleep(static_cast<DWORD>(std::max(1, static_cast<int>(std::lround(periodMs)))));
    }

    const uint64_t nowQpc = QueryQpcNow();
    std::vector<std::pair<HWND, UINT>> toPost;
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (stop_) break;

      for (auto it = subs_.begin(); it != subs_.end();) {
        if (!it->hwnd || !IsWindow(it->hwnd)) {
          it = subs_.erase(it);
          continue;
        }
        const int effFps = (it->mode == FrameRateMode::Pulse30Fps)
            ? std::min(it->maxFps, 30)
            : std::clamp(it->maxFps, 30, 120);
        const double subPeriodMs = 1000.0 / static_cast<double>(effFps);
        const double elapsedMs = (it->lastPostQpc == 0 || nowQpc < it->lastPostQpc)
            ? subPeriodMs
            : (static_cast<double>(nowQpc - it->lastPostQpc) * 1000.0 / qpcFreq);

        if (!it->tickPending && elapsedMs + 0.5 >= subPeriodMs) {
          it->tickPending = true;
          it->lastPostQpc = nowQpc;
          toPost.emplace_back(it->hwnd, it->tickMsg);
        }
        ++it;
      }
    }

    for (const auto& item : toPost) {
      if (!PostMessageW(item.first, item.second, 0, 0)) {
        NotifyTickConsumed(item.first, item.second);
      }
    }
  }

  if (hTimer) CloseHandle(hTimer);
  if (usedTimePeriod) timeEndPeriod(1);
}

}  // namespace agy
