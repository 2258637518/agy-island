#include "http_client.h"
#include "host_utils.h"

#include <winhttp.h>
#include <algorithm>
#include <sstream>
#include <vector>

namespace agy {
namespace {

HttpResponse ExecuteOnConnection(
    HINTERNET hConnect,
    int port,
    const std::string& token,
    const std::wstring& method,
    const std::wstring& path,
    const std::string& jsonBody) {
  HttpResponse resp;
  HINTERNET hReq = WinHttpOpenRequest(hConnect, method.c_str(), path.c_str(), nullptr, nullptr, nullptr, 0);
  if (!hReq) return resp;

  std::wstring headers = L"Authorization: Bearer " + Utf8ToWide(token) + L"\r\n";
  headers += L"Origin: http://127.0.0.1:" + std::to_wstring(port) + L"\r\n";
  if (!jsonBody.empty()) {
    headers += L"Content-Type: application/json\r\n";
  }

  BOOL sent = WinHttpSendRequest(
      hReq,
      headers.c_str(),
      static_cast<DWORD>(headers.size()),
      jsonBody.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(jsonBody.data()),
      static_cast<DWORD>(jsonBody.size()),
      static_cast<DWORD>(jsonBody.size()),
      0);

  if (sent && WinHttpReceiveResponse(hReq, nullptr)) {
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    WinHttpQueryHeaders(
        hReq,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &status,
        &statusSize,
        WINHTTP_NO_HEADER_INDEX);
    resp.statusCode = static_cast<int>(status);

    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
      std::string chunk(avail, '\0');
      DWORD readBytes = 0;
      if (WinHttpReadData(hReq, chunk.data(), avail, &readBytes) && readBytes > 0) {
        chunk.resize(readBytes);
        resp.body += chunk;
      } else {
        break;
      }
    }
    resp.ok = (resp.statusCode >= 200 && resp.statusCode < 300);
  }

  WinHttpCloseHandle(hReq);
  return resp;
}

}  // namespace

HttpResponse HttpRequestJson(
    int port,
    const std::string& token,
    const std::wstring& method,
    const std::wstring& path,
    const std::string& jsonBody,
    DWORD timeoutMs) {
  HttpResponse resp;
  HINTERNET hSession = WinHttpOpen(L"AgyIslandNative/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
  if (!hSession) return resp;
  const int t = static_cast<int>(std::max<DWORD>(100, timeoutMs));
  WinHttpSetTimeouts(hSession, t, t, t, t);

  HINTERNET hConnect = WinHttpConnect(hSession, L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0);
  if (!hConnect) {
    WinHttpCloseHandle(hSession);
    return resp;
  }

  resp = ExecuteOnConnection(hConnect, port, token, method, path, jsonBody);
  WinHttpCloseHandle(hConnect);
  WinHttpCloseHandle(hSession);
  return resp;
}

AsyncHttpQueue::AsyncHttpQueue(int port, std::string token)
    : port_(port), token_(std::move(token)) {
  worker_ = std::thread([this]() { RunLoop(); });
}

AsyncHttpQueue::~AsyncHttpQueue() {
  Stop();
}

void AsyncHttpQueue::Enqueue(
    std::wstring method,
    std::wstring path,
    std::string jsonBody,
    std::string coalesceKey) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (stop_) return;
    if (!coalesceKey.empty()) {
      for (auto& existing : queue_) {
        if (existing.coalesceKey == coalesceKey) {
          existing.method = std::move(method);
          existing.path = std::move(path);
          existing.jsonBody = std::move(jsonBody);
          cv_.notify_one();
          return;
        }
      }
    }
    queue_.push_back(Task{
        std::move(method),
        std::move(path),
        std::move(jsonBody),
        std::move(coalesceKey),
    });
  }
  cv_.notify_one();
}

void AsyncHttpQueue::Stop() {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (stop_) return;
    stop_ = true;
  }
  cv_.notify_all();
  if (worker_.joinable()) {
    worker_.join();
  }
}

void AsyncHttpQueue::RunLoop() {
  auto ensureConn = [this]() -> HINTERNET {
    if (!hSession_) {
      HINTERNET s = WinHttpOpen(L"AgyIslandNative/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
      if (!s) return nullptr;
      WinHttpSetTimeouts(s, 3000, 3000, 4000, 5000);
      hSession_ = s;
    }
    if (!hConnect_) {
      HINTERNET c = WinHttpConnect(static_cast<HINTERNET>(hSession_), L"127.0.0.1", static_cast<INTERNET_PORT>(port_), 0);
      if (!c) return nullptr;
      hConnect_ = c;
    }
    return static_cast<HINTERNET>(hConnect_);
  };
  auto resetConn = [this]() {
    if (hConnect_) {
      WinHttpCloseHandle(static_cast<HINTERNET>(hConnect_));
      hConnect_ = nullptr;
    }
    if (hSession_) {
      WinHttpCloseHandle(static_cast<HINTERNET>(hSession_));
      hSession_ = nullptr;
    }
  };

  while (true) {
    Task task;
    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [this]() { return stop_ || !queue_.empty(); });
      if (stop_ && queue_.empty()) break;
      task = std::move(queue_.front());
      queue_.pop_front();
    }
    HINTERNET hConn = ensureConn();
    HttpResponse resp = hConn
        ? ExecuteOnConnection(hConn, port_, token_, task.method, task.path, task.jsonBody)
        : HttpResponse{};
    if (resp.statusCode == 0) {
      resetConn();
      hConn = ensureConn();
      if (hConn) {
        ExecuteOnConnection(hConn, port_, token_, task.method, task.path, task.jsonBody);
      }
    }
  }
  resetConn();
}

SseSubscriber::SseSubscriber(int port, std::string token, HWND targetHwnd, UINT eventMsg)
    : port_(port), token_(std::move(token)), targetHwnd_(targetHwnd), eventMsg_(eventMsg) {}

SseSubscriber::~SseSubscriber() {
  Stop();
}

void SseSubscriber::Start() {
  Stop();
  stop_.store(false);
  worker_ = std::thread([this]() { RunLoop(); });
}

void SseSubscriber::CloseActiveHandles() {
  HINTERNET req = nullptr;
  HINTERNET conn = nullptr;
  HINTERNET sess = nullptr;
  {
    std::lock_guard<std::mutex> lock(handleMu_);
    req = static_cast<HINTERNET>(activeReq_);
    conn = static_cast<HINTERNET>(activeConnect_);
    sess = static_cast<HINTERNET>(activeSession_);
    activeReq_ = nullptr;
    activeConnect_ = nullptr;
    activeSession_ = nullptr;
  }
  if (req) WinHttpCloseHandle(req);
  if (conn) WinHttpCloseHandle(conn);
  if (sess) WinHttpCloseHandle(sess);
}

void SseSubscriber::Stop() {
  stop_.store(true);
  CloseActiveHandles();
  if (worker_.joinable()) {
    worker_.join();
  }
}

bool SseSubscriber::ConsumeLatestState(std::string& outJson) {
  std::lock_guard<std::mutex> lock(stateMu_);
  statePending_.store(false);
  if (latestStateJson_.empty()) return false;
  outJson = std::move(latestStateJson_);
  latestStateJson_.clear();
  return true;
}

void SseSubscriber::RunLoop() {
  int backoffMs = 500;
  while (!stop_.load()) {
    HINTERNET hSession = WinHttpOpen(L"AgyIslandSSE/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
    if (!hSession) {
      for (int waited = 0; waited < backoffMs && !stop_.load(); waited += 50) Sleep(50);
      continue;
    }
    // Keep SSE stream read timeout infinite so idle periods do not drop connection.
    WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 0);

    HINTERNET hConnect = WinHttpConnect(hSession, L"127.0.0.1", static_cast<INTERNET_PORT>(port_), 0);
    HINTERNET hReq = hConnect
        ? WinHttpOpenRequest(hConnect, L"GET", L"/events", nullptr, nullptr, nullptr, 0)
        : nullptr;

    {
      std::lock_guard<std::mutex> lock(handleMu_);
      if (stop_.load()) {
        if (hReq) WinHttpCloseHandle(hReq);
        if (hConnect) WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        break;
      }
      activeSession_ = hSession;
      activeConnect_ = hConnect;
      activeReq_ = hReq;
    }

    bool connected = false;
    bool authFailed = false;
    if (hReq) {
      std::wstring headers = L"Authorization: Bearer " + Utf8ToWide(token_) + L"\r\n";
      headers += L"Accept: text/event-stream\r\n";
      DWORD status = 0;
      DWORD statusSize = sizeof(status);
      if (WinHttpSendRequest(hReq, headers.c_str(), static_cast<DWORD>(headers.size()), nullptr, 0, 0, 0) &&
          WinHttpReceiveResponse(hReq, nullptr) &&
          WinHttpQueryHeaders(
              hReq,
              WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
              WINHTTP_HEADER_NAME_BY_INDEX,
              &status,
              &statusSize,
              WINHTTP_NO_HEADER_INDEX)) {
        if (status >= 200 && status < 300) {
          connected = true;
          backoffMs = 500;

          std::string lineBuf;
          size_t cursor = 0;
          std::string curEvent = "message";
          std::string curData;

          DWORD avail = 0;
          while (!stop_.load() && WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
            std::string chunk(avail, '\0');
            DWORD readBytes = 0;
            if (!WinHttpReadData(hReq, chunk.data(), avail, &readBytes) || readBytes == 0) break;
            chunk.resize(readBytes);
            lineBuf += chunk;

            size_t nlPos = 0;
            while ((nlPos = lineBuf.find('\n', cursor)) != std::string::npos) {
              size_t lineLen = nlPos - cursor;
              if (lineLen > 0 && lineBuf[cursor + lineLen - 1] == '\r') --lineLen;
              std::string_view line(lineBuf.data() + cursor, lineLen);
              cursor = nlPos + 1;

              if (line.empty()) {
                if (!curData.empty() && !stop_.load() && IsWindow(targetHwnd_)) {
                  if (curEvent == "state") {
                    {
                      std::lock_guard<std::mutex> lock(stateMu_);
                      latestStateJson_ = std::move(curData);
                    }
                    if (!statePending_.exchange(true)) {
                      if (!PostMessageW(targetHwnd_, eventMsg_, 1, 0)) {
                        statePending_.store(false);
                      }
                    }
                  } else if (curEvent == "native_command") {
                    auto* msg = new SseMessagePayload{curEvent, curData};
                    if (!PostMessageW(targetHwnd_, eventMsg_, 0, reinterpret_cast<LPARAM>(msg))) {
                      delete msg;
                    }
                  }
                }
                curEvent = "message";
                curData.clear();
              } else if (line.rfind("event:", 0) == 0) {
                std::string_view val = line.substr(6);
                while (!val.empty() && val.front() == ' ') val.remove_prefix(1);
                curEvent.assign(val.data(), val.size());
              } else if (line.rfind("data:", 0) == 0) {
                std::string_view part = line.substr(5);
                while (!part.empty() && part.front() == ' ') part.remove_prefix(1);
                if (!curData.empty()) curData += '\n';
                curData.append(part.data(), part.size());
              }
            }
            if (cursor > 0) {
              if (cursor >= lineBuf.size()) {
                lineBuf.clear();
              } else {
                lineBuf.erase(0, cursor);
              }
              cursor = 0;
            }
          }
        } else if (status == 401 || status == 403) {
          authFailed = true;
        }
      }
    }

    CloseActiveHandles();

    if (!stop_.load()) {
      const int delay = authFailed ? 10000 : (connected ? 500 : backoffMs);
      for (int waited = 0; waited < delay && !stop_.load(); waited += 50) Sleep(50);
      if (!authFailed) backoffMs = (std::min)(8000, backoffMs * 2);
    }
  }
}

}  // namespace agy
