#pragma once

#include <windows.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <thread>

namespace agy {

/**
 * High-precision animation pacer for Win32 layered windows.
 * Uses QueryPerformanceCounter + timeBeginPeriod(1) + CreateWaitableTimerW (synced to animFps 30..120)
 * with message coalescing so frames never pile up, and terminates immediately when idle (0% background wakeups).
 */
class AnimPacer {
 public:
  AnimPacer() = default;
  ~AnimPacer() { Stop(); }

  AnimPacer(const AnimPacer&) = delete;
  AnimPacer& operator=(const AnimPacer&) = delete;

  bool isRunning() const { return running_.load(); }

  void Start(HWND targetHwnd, UINT tickMsg, int fps) {
    if (!targetHwnd || !IsWindow(targetHwnd)) return;
    const int clampedFps = std::clamp(fps, 30, 120);
    if (running_.load() && targetHwnd_ == targetHwnd && tickMsg_ == tickMsg && fps_.load() == clampedFps) {
      return;
    }
    Stop();

    targetHwnd_ = targetHwnd;
    tickMsg_ = tickMsg;
    fps_.store(clampedFps);
    stopFlag_.store(false);
    tickPending_.store(false);
    running_.store(true);

    worker_ = std::thread([this]() {
      timeBeginPeriod(1);
      HANDLE hTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
      LARGE_INTEGER freq{}, lastTick{};
      QueryPerformanceFrequency(&freq);
      QueryPerformanceCounter(&lastTick);
      const double qpcFreq = static_cast<double>(std::max<LONGLONG>(1, freq.QuadPart));

      while (!stopFlag_.load()) {
        const int curFps = std::clamp(fps_.load(), 30, 120);
        const double periodMs = 1000.0 / static_cast<double>(curFps);

        if (curFps >= 90) {
          // Prefer DWM VSync on high-refresh pipelines when available, clamped by periodMs.
          const HRESULT hr = DwmFlush();
          if (FAILED(hr)) {
            const DWORD sleepMs = static_cast<DWORD>(std::max(1, static_cast<int>(std::lround(periodMs))));
            if (hTimer) {
              LARGE_INTEGER due{};
              due.QuadPart = -static_cast<LONGLONG>(sleepMs) * 10000LL;
              SetWaitableTimer(hTimer, &due, 0, nullptr, nullptr, FALSE);
              WaitForSingleObject(hTimer, sleepMs + 4);
            } else {
              Sleep(sleepMs);
            }
          }
        } else {
          const DWORD sleepMs = static_cast<DWORD>(std::max(1, static_cast<int>(std::lround(periodMs))));
          if (hTimer) {
            LARGE_INTEGER due{};
            due.QuadPart = -static_cast<LONGLONG>(sleepMs) * 10000LL;
            SetWaitableTimer(hTimer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(hTimer, sleepMs + 4);
          } else {
            Sleep(sleepMs);
          }
        }

        if (stopFlag_.load() || !IsWindow(targetHwnd_)) break;

        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const double elapsedMs = static_cast<double>(now.QuadPart - lastTick.QuadPart) * 1000.0 / qpcFreq;
        // Respect FPS ceiling on 144Hz/240Hz monitors when user chose lower animFps.
        if (elapsedMs + 0.8 < periodMs) {
          continue;
        }
        lastTick = now;

        // Coalesce pending tick messages so UI thread is never flooded.
        bool expected = false;
        if (tickPending_.compare_exchange_strong(expected, true)) {
          PostMessageW(targetHwnd_, tickMsg_, 0, 0);
        }
      }

      if (hTimer) CloseHandle(hTimer);
      timeEndPeriod(1);
    });
  }

  void UpdateFps(int fps) {
    fps_.store(std::clamp(fps, 30, 120));
  }

  void NotifyTickConsumed() {
    tickPending_.store(false);
  }

  void Stop() {
    stopFlag_.store(true);
    if (worker_.joinable()) {
      worker_.join();
    }
    tickPending_.store(false);
    running_.store(false);
  }

  static uint64_t NowQpc() {
    LARGE_INTEGER li{};
    QueryPerformanceCounter(&li);
    return static_cast<uint64_t>(li.QuadPart);
  }

  static double ElapsedMsSince(uint64_t startQpc) {
    static const double kInvFreqMs = []() -> double {
      LARGE_INTEGER f{};
      QueryPerformanceFrequency(&f);
      return 1000.0 / static_cast<double>(std::max<LONGLONG>(1, f.QuadPart));
    }();
    const uint64_t now = NowQpc();
    return (now >= startQpc) ? static_cast<double>(now - startQpc) * kInvFreqMs : 0.0;
  }

 private:
  HWND targetHwnd_ = nullptr;
  UINT tickMsg_ = 0;
  std::atomic<int> fps_{120};
  std::atomic<bool> stopFlag_{false};
  std::atomic<bool> running_{false};
  std::atomic<bool> tickPending_{false};
  std::thread worker_;
};

}  // namespace agy
