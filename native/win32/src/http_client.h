#pragma once

#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace agy {

struct HttpResponse {
  int statusCode = 0;
  std::string body;
  bool ok = false;
};

HttpResponse HttpRequestJson(
    int port,
    const std::string& token,
    const std::wstring& method,
    const std::wstring& path,
    const std::string& jsonBody = "",
    DWORD timeoutMs = 5000);

/**
 * Single background worker queue that delivers sidecar HTTP mutations in strict FIFO order
 * (with optional key-based coalescing so rapid geometry drags never overwrite newer values).
 */
class AsyncHttpQueue {
 public:
  AsyncHttpQueue(int port, std::string token);
  ~AsyncHttpQueue();

  void Enqueue(
      std::wstring method,
      std::wstring path,
      std::string jsonBody,
      std::string coalesceKey = "");
  void Stop();

 private:
  struct Task {
    std::wstring method;
    std::wstring path;
    std::string jsonBody;
    std::string coalesceKey;
  };

  void RunLoop();

  int port_;
  std::string token_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Task> queue_;
  bool stop_ = false;
  void* hSession_ = nullptr;
  void* hConnect_ = nullptr;
  std::thread worker_;
};

class SseSubscriber {
 public:
  SseSubscriber(int port, std::string token, HWND targetHwnd, UINT eventMsg);
  ~SseSubscriber();

  void Start();
  void Stop();
  bool ConsumeLatestState(std::string& outJson);

 private:
  void RunLoop();
  void CloseActiveHandles();

  int port_;
  std::string token_;
  HWND targetHwnd_;
  UINT eventMsg_;
  std::atomic<bool> stop_{false};
  std::mutex handleMu_;
  void* activeReq_ = nullptr;
  void* activeConnect_ = nullptr;
  void* activeSession_ = nullptr;
  std::mutex stateMu_;
  std::string latestStateJson_;
  std::atomic<bool> statePending_{false};
  std::thread worker_;
};

struct SseMessagePayload {
  std::string eventName;
  std::string jsonData;
};

}  // namespace agy
