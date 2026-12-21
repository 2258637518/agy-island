#pragma once

#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace agy {

enum class FrameRateMode {
  HighFps = 0,
  Pulse30Fps = 1,
};

/**
 * Process-wide single-thread frame scheduler for all Win32 animated windows.
 * - Uses CREATE_WAITABLE_TIMER_HIGH_RESOLUTION when available (fallback to timeBeginPeriod(1)).
 * - Sleeps on std::condition_variable when idle (0% CPU, 0 timer wakeups).
 * - Automatically steps down to 30 FPS when all active subscribers only need slow pulse breathing.
 * - Coalesces pending ticks per (HWND, msg) so UI thread message queues never pile up.
 */
class FrameConductor {
 public:
  static FrameConductor& Instance();

  void Subscribe(HWND hwnd, UINT tickMsg, int maxFps, FrameRateMode mode);
  void Unsubscribe(HWND hwnd, UINT tickMsg);
  void NotifyTickConsumed(HWND hwnd, UINT tickMsg);
  void Shutdown();

 private:
  struct Subscription {
    HWND hwnd = nullptr;
    UINT tickMsg = 0;
    int maxFps = 120;
    FrameRateMode mode = FrameRateMode::HighFps;
    bool tickPending = false;
    uint64_t lastPostQpc = 0;
  };

  FrameConductor() = default;
  ~FrameConductor();
  FrameConductor(const FrameConductor&) = delete;
  FrameConductor& operator=(const FrameConductor&) = delete;

  void EnsureWorkerStartedLocked();
  void RunLoop();

  std::mutex mu_;
  std::condition_variable cv_;
  std::vector<Subscription> subs_;
  bool stop_ = false;
  bool started_ = false;
  std::thread worker_;
};

}  // namespace agy
