#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>
#include <shlobj.h>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "capsule_manager.h"
#include "frame_conductor.h"
#include "host_utils.h"
#include "hotkey.h"
#include "http_client.h"
#include "mini_json.h"
#include "panel_window.h"
#include "region_selector.h"
#include "screen_capture.h"
#include "state_machine.h"
#include "taskbar_utils.h"

namespace agy {
namespace {

constexpr UINT WM_APP_SSE_EVENT = WM_APP + 1;
constexpr UINT WM_APP_PARENT_EXIT = WM_APP + 2;
constexpr UINT WM_APP_CAPTURE_DONE = WM_APP + 3;
constexpr UINT WM_APP_TASKBAR_SLOT_CHANGED = WM_APP + 4;
constexpr int kHotkeyId = 1;
constexpr UINT_PTR kMonitorWatchTimerId = 301;

struct CaptureCompletionPayload {
  std::string slotId;
  std::wstring requestId;
  std::wstring mode;
  CaptureResult result;
};

MicroCardView ParseTopCardObj(const JsonValue* cardVal) {
  MicroCardView card;
  if (!cardVal || !cardVal->isObject()) return card;
  card.cardId = Utf8ToWide(cardVal->GetString("cardId"));
  if (card.cardId.empty()) return card;

  card.active = true;
  card.type = Utf8ToWide(cardVal->GetString("type"));
  card.title = Utf8ToWide(cardVal->GetString("title"));
  card.summary = Utf8ToWide(cardVal->GetString("summary"));

  const JsonValue* acts = cardVal->Get("actions");
  if (acts && acts->isArray()) {
    for (const auto& item : acts->arrVal) {
      if (!item.isObject()) continue;
      CardButtonView btn;
      btn.id = Utf8ToWide(item.GetString("id"));
      btn.label = Utf8ToWide(item.GetString("label"));
      btn.variant = Utf8ToWide(item.GetString("variant"));
      if (!btn.id.empty() && !btn.label.empty()) {
        card.actions.push_back(std::move(btn));
      }
    }
  }
  return card;
}

std::wstring ResolveNativeRuntimeDir() {
  wchar_t dirBuf[MAX_PATH]{};
  GetEnvironmentVariableW(L"AGY_ISLAND_RUNTIME_DIR", dirBuf, MAX_PATH);
  std::wstring rtDir(dirBuf);
  if (rtDir.empty()) {
    wchar_t localApp[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localApp))) {
      rtDir = std::wstring(localApp) + L"\\agy-island";
    }
  }
  return rtDir;
}

std::string ReadEnvOrRuntime(int& outPort, std::string& outToken, DWORD& outParentPid) {
  wchar_t portBuf[32]{};
  wchar_t tokenBuf[256]{};
  wchar_t pidBuf[32]{};
  GetEnvironmentVariableW(L"AGY_ISLAND_PORT", portBuf, 32);
  GetEnvironmentVariableW(L"AGY_ISLAND_TOKEN", tokenBuf, 256);
  GetEnvironmentVariableW(L"AGY_ISLAND_PARENT_PID", pidBuf, 32);

  if (wcslen(portBuf) > 0 && wcslen(tokenBuf) > 0) {
    outPort = _wtoi(portBuf);
    outToken = WideToUtf8(tokenBuf);
    outParentPid = wcslen(pidBuf) > 0 ? static_cast<DWORD>(_wtol(pidBuf)) : 0;
    return "env";
  }

  // Fallback to runtime.json for standalone local testing.
  std::wstring rtDir = ResolveNativeRuntimeDir();
  if (!rtDir.empty()) {
    std::ifstream in(rtDir + L"\\runtime.json");
    if (in) {
      std::ostringstream ss;
      ss << in.rdbuf();
      JsonValue root;
      if (ParseJson(ss.str(), root) && root.isObject()) {
        outPort = root.GetInt("port", 0);
        outToken = root.GetString("token");
        outParentPid = static_cast<DWORD>(root.GetNumber("pid", 0));
        return "runtime.json";
      }
    }
  }
  return "";
}

struct AppController {
  struct PanelSlot {
    std::string slotId;
    IslandStateMachine sm;
    std::unique_ptr<PanelWindow> win;
  };

  HINSTANCE hInst = nullptr;
  int port = 0;
  std::string token;
  IslandStateMachine sm;  // Primary capsule dock/anchor state machine
  std::unique_ptr<CapsuleManager> capsuleManager;
  std::unordered_map<std::string, std::unique_ptr<PanelSlot>> panels;
  std::unique_ptr<SseSubscriber> sse;
  std::unique_ptr<AsyncHttpQueue> httpQueue;

  ParsedHotkey activeHotkey;
  std::wstring expandMode = L"top_drop";
  bool followActiveMonitor = true;
  bool fullscreenAutoHide = true;
  bool capsuleAutoPeek = false;
  bool notifySoundOnComplete = true;
  uint64_t lastSoundTickMs = 0;
  float opacity = 1.0f;
  int panelWidthDip = 560;
  int panelHeightDip = 540;
  std::wstring sidePanelEdge = L"right";
  int sidePanelWidthDip = 560;
  int sidePanelHeightDip = 0;
  int animFps = 120;
  ThemeId theme = ThemeId::Obsidian;
  MotionTier motionTier = MotionTier::Spring;
  bool acrylicBackdrop = true;
  ThemeOverrides themeOverrides{};
  CapsuleDisplayState display;
  std::vector<CapsuleSlotSnapshot> lastSlots;
  HWND controllerHwnd = nullptr;

  PanelSlot* FindPanel(const std::string& slotId) {
    auto it = panels.find(slotId.empty() ? "primary" : slotId);
    return (it != panels.end()) ? it->second.get() : nullptr;
  }

  void ApplyVisualConfigToPanel(PanelWindow& pw) {
    pw.ApplyOpacity(opacity);
    pw.SetConfiguredSize(panelWidthDip, panelHeightDip);
    pw.SetSideDockConfig(sidePanelEdge, sidePanelWidthDip, sidePanelHeightDip);
    pw.SetAnimationFps(animFps);
    pw.SetVisualStyle(theme, motionTier, acrylicBackdrop, themeOverrides);
  }

  PanelSlot* GetOrCreatePanel(const std::string& rawSlotId) {
    const std::string slotId = rawSlotId.empty() ? "primary" : rawSlotId;
    if (PanelSlot* existing = FindPanel(slotId)) {
      return existing;
    }

    auto ps = std::make_unique<PanelSlot>();
    ps->slotId = slotId;
    const std::string slotCopy = slotId;
    ps->win = std::make_unique<PanelWindow>(
        port,
        token,
        slotId,
        ps->sm,
        PanelWindow::Callbacks{
            .onCollapseRequested = [this, slotCopy](CollapseReason reason) {
              if (reason == CollapseReason::FocusLost) {
                CollapseAllUnpinnedPanels();
              } else {
                CollapseSlotPanel(slotCopy, reason);
              }
            },
            .onPinnedChanged = [this, slotCopy](bool pinned) {
              if (PanelSlot* p = FindPanel(slotCopy)) p->sm.SetPinned(pinned);
            },
            .onFocusHost = []() { FocusAntigravityMainWindow(); },
            .onGeometryChanged = [this, slotCopy](int wDip, int hDip, double ratioX, double ratioY) {
              panelWidthDip = wDip;
              panelHeightDip = hDip;
              for (auto& kv : panels) {
                if (kv.second && kv.second->win && kv.first != slotCopy) {
                  kv.second->win->SetConfiguredSize(wDip, hDip);
                }
              }
              if (slotCopy == "primary") {
                sm.SetAnchorXRatio(ratioX);
                sm.SetAnchorYRatio(ratioY);
                capsuleManager->RelayoutQueues();
                std::string body = "{\"panelWidth\":" + std::to_string(wDip) +
                    ",\"panelHeight\":" + std::to_string(hDip) +
                    ",\"anchorXRatio\":" + std::to_string(ratioX) +
                    ",\"anchorYRatio\":" + std::to_string(ratioY) + "}";
                httpQueue->Enqueue(L"PATCH", L"/api/settings", std::move(body), "settings_panel_geo");
              } else {
                std::string body = "{\"panelWidth\":" + std::to_string(wDip) +
                    ",\"panelHeight\":" + std::to_string(hDip) + "}";
                httpQueue->Enqueue(L"PATCH", L"/api/settings", std::move(body), "settings_panel_size");
              }
            },
            .onSideDockToggleRequested = [this, slotCopy](bool requested, bool isToggle) {
              if (isToggle) ToggleSideDock(slotCopy);
              else SetSideDock(slotCopy, requested);
            },
            .onSideDockGeometryChanged = [this](const std::wstring& edge, int wDip, int hDip) {
              sidePanelEdge = edge;
              sidePanelWidthDip = wDip;
              sidePanelHeightDip = hDip;
              std::string body = "{\"sidePanelEdge\":\"" + WideToUtf8(edge) +
                  "\",\"sidePanelWidth\":" + std::to_string(wDip) +
                  ",\"sidePanelHeight\":" + std::to_string(hDip) + "}";
              httpQueue->Enqueue(L"PATCH", L"/api/settings", std::move(body), "settings_side_geo");
            },
            .onCollapseAnimationDone = [this]() {
              SyncExpandedSlotsToCapsules();
            },
            .onCaptureRequested = [this, slotCopy](const std::wstring& mode, const std::wstring& reqId) {
              HandleCaptureRequest(slotCopy, mode, reqId);
            },
        });

    if (!ps->win->Create(hInst)) {
      return nullptr;
    }
    ApplyVisualConfigToPanel(*ps->win);
    PanelSlot* raw = ps.get();
    panels.emplace(slotId, std::move(ps));
    return raw;
  }

  std::unordered_set<std::string> CollectExpandedSlotIds() const {
    std::unordered_set<std::string> out;
    for (const auto& kv : panels) {
      if (kv.second && kv.second->sm.isExpanded()) {
        out.insert(kv.first);
      }
    }
    return out;
  }

  void SyncExpandedSlotsToCapsules() {
    if (capsuleManager) {
      capsuleManager->SetExpandedSlots(CollectExpandedSlotIds());
    }
  }

  bool HasAnyExpandedPanel() const {
    for (const auto& kv : panels) {
      if (kv.second && kv.second->sm.isExpanded()) return true;
    }
    return false;
  }

  void ExpandPanelFromCapsule(
      const std::string& slotId,
      const std::string& convId,
      const RECT& anchorRect,
      DockEdge anchorDockEdge,
      TaskbarDock anchorTbDock,
      bool openSettings = false) {
    const std::string resolvedSlot = slotId.empty() ? "primary" : slotId;
    PanelSlot* ps = GetOrCreatePanel(resolvedSlot);
    if (!ps || !ps->win) return;

    // Clicking the already-open taskbar capsule toggles THAT specific independent window closed.
    if (ps->sm.isExpanded() && !openSettings && anchorTbDock != TaskbarDock::None) {
      CollapseSlotPanel(resolvedSlot, CollapseReason::CloseButton);
      return;
    }

    // Collect rects of other currently open panels so multiple panels place cleanly side-by-side.
    std::vector<RECT> avoidRects;
    for (const auto& kv : panels) {
      if (kv.first != resolvedSlot && kv.second && kv.second->sm.isExpanded() && kv.second->win) {
        RECT r = kv.second->win->GetCurrentRect();
        if (r.right > r.left && r.bottom > r.top) {
          avoidRects.push_back(r);
        }
      }
    }

    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    HWND prev = (fg && fgPid != GetCurrentProcessId() &&
                 IsTrackablePrevWindow(fg, capsuleManager->primaryHwnd(), ps->win->hwnd()))
        ? fg
        : ps->sm.prevFocusHwnd();
    WindowContextInfo ctx = prev ? CaptureWindowContext(prev) : WindowContextInfo{};
    RECT startRect = (anchorRect.right > anchorRect.left) ? anchorRect : capsuleManager->GetSlotRect(resolvedSlot);

    std::string body = "{\"slotId\":\"" + EscapeJsonUtf8(resolvedSlot) +
        "\",\"conversationId\":\"" + EscapeJsonUtf8(convId) + "\"}";
    httpQueue->Enqueue(L"POST", L"/api/capsules/activate", std::move(body), "capsule_activate_" + resolvedSlot);

    if (!ps->sm.isExpanded()) {
      ps->sm.BeginExpand(prev, GetTickCount64());
    }
    SyncExpandedSlotsToCapsules();
    ps->win->ShowAndFocus(
        expandMode, followActiveMonitor, opacity, ctx, startRect, anchorDockEdge, anchorTbDock, avoidRects);
    if (openSettings) ps->win->OpenSettingsView();
  }

  void ExpandPanel(bool openSettings = false) {
    DockEdge edge = sm.dockEdge();
    TaskbarDock tb = sm.taskbarDock();
    capsuleManager->GetSlotDockInfo("primary", edge, tb);
    ExpandPanelFromCapsule("primary", "", capsuleManager->GetPrimaryRect(), edge, tb, openSettings);
  }

  void CollapseSlotPanel(const std::string& slotId, CollapseReason reason) {
    PanelSlot* ps = FindPanel(slotId);
    if (!ps || !ps->win) return;
    CollapseOutcome out = ps->sm.RequestCollapse(reason, GetTickCount64());
    if (out.exitedSideDock) {
      ps->win->ApplySideDock(false);
      return;
    }
    if (!out.shouldCollapse) return;
    capsuleManager->RelayoutQueues();
    RECT targetRect = capsuleManager->GetSlotRect(ps->slotId);
    ps->win->HideAndMaybeScheduleSuspend(targetRect);
    SyncExpandedSlotsToCapsules();
    if (!HasAnyExpandedPanel()) {
      httpQueue->Enqueue(L"POST", L"/api/capsules/panel-collapsed", "{}", "capsule_panel_collapsed");
      if (out.shouldRestorePrevFocus && out.targetRestoreHwnd && IsWindow(out.targetRestoreHwnd)) {
        SetForegroundWindow(out.targetRestoreHwnd);
      }
    } else if (ps->slotId != "primary") {
      std::string body = "{\"slotId\":\"" + EscapeJsonUtf8(ps->slotId) + "\"}";
      httpQueue->Enqueue(
          L"POST", L"/api/capsules/panel-collapsed", std::move(body), "capsule_panel_collapsed_" + ps->slotId);
    }
  }

  void CollapseAllUnpinnedPanels() {
    // If any open panel currently owns an active overlay (e.g., wallpaper file dialog), skip collapse.
    for (const auto& kv : panels) {
      if (kv.second && kv.second->sm.isExpanded() && kv.second->win && kv.second->win->isUiOverlayOpen()) {
        return;
      }
    }
    bool collapsedAny = false;
    std::vector<std::string> collapsedSatSlots;
    for (auto& kv : panels) {
      auto& ps = kv.second;
      if (!ps || !ps->win || !ps->sm.isExpanded() || ps->sm.isPinned()) continue;
      CollapseOutcome out = ps->sm.RequestCollapse(CollapseReason::FocusLost, GetTickCount64());
      if (out.exitedSideDock) {
        ps->win->ApplySideDock(false);
        continue;
      }
      if (out.shouldCollapse) {
        RECT targetRect = capsuleManager->GetSlotRect(ps->slotId);
        ps->win->HideAndMaybeScheduleSuspend(targetRect);
        collapsedAny = true;
        if (ps->slotId != "primary") {
          collapsedSatSlots.push_back(ps->slotId);
        }
      }
    }
    if (collapsedAny) {
      capsuleManager->RelayoutQueues();
      SyncExpandedSlotsToCapsules();
      if (!HasAnyExpandedPanel()) {
        httpQueue->Enqueue(L"POST", L"/api/capsules/panel-collapsed", "{}", "capsule_panel_collapsed");
      } else if (!collapsedSatSlots.empty()) {
        std::string body = "{\"slotIds\":[";
        for (size_t i = 0; i < collapsedSatSlots.size(); ++i) {
          if (i > 0) body += ",";
          body += "\"" + EscapeJsonUtf8(collapsedSatSlots[i]) + "\"";
        }
        body += "]}";
        httpQueue->Enqueue(L"POST", L"/api/capsules/panel-collapsed", std::move(body), "capsule_panel_collapsed_batch");
      }
    }
  }

  void SetSideDock(const std::string& slotId, bool enabled) {
    PanelSlot* ps = FindPanel(slotId);
    if (!ps || !ps->win || !ps->sm.isExpanded()) return;
    ps->sm.SetSideDock(enabled);
    ps->win->ApplySideDock(enabled);
  }

  void ToggleSideDock(const std::string& slotId) {
    PanelSlot* ps = FindPanel(slotId);
    if (!ps) return;
    SetSideDock(slotId, !ps->sm.isSideDock());
  }

  void ToggleExpand() {
    if (HasAnyExpandedPanel()) {
      bool collapsedAny = false;
      for (auto& kv : panels) {
        if (kv.second && kv.second->sm.isExpanded() && !kv.second->sm.isPinned()) {
          CollapseSlotPanel(kv.first, CollapseReason::HotkeyToggle);
          collapsedAny = true;
        }
      }
      if (!collapsedAny) {
        CollapseSlotPanel("primary", CollapseReason::HotkeyToggle);
      }
    } else {
      ExpandPanel(false);
    }
  }

  void ApplyHotkey(const std::wstring& expr) {
    if (expr.empty() || expr == activeHotkey.canonical) return;
    ParsedHotkey candidate;
    std::wstring parseErr;
    if (!ParseHotkey(expr, candidate, parseErr)) {
      if (PanelSlot* p = FindPanel("primary"); p && p->win) {
        p->win->NotifyHotkeyConflict(L"快捷键格式无效: " + parseErr);
      }
      return;
    }

    UnregisterHotKey(controllerHwnd, kHotkeyId);
    if (RegisterHotKey(controllerHwnd, kHotkeyId, candidate.modifiers, candidate.vk)) {
      activeHotkey = candidate;
      return;
    }

    // Conflict detected: restore previous working hotkey and gently warn user.
    if (activeHotkey.vk != 0) {
      RegisterHotKey(controllerHwnd, kHotkeyId, activeHotkey.modifiers, activeHotkey.vk);
    }
    if (PanelSlot* p = FindPanel("primary"); p && p->win) {
      p->win->NotifyHotkeyConflict(L"快捷键 " + candidate.canonical + L" 已被其他软件占用，已自动保留原热键");
    }
  }

  void ApplySettingsObj(const JsonValue& settingsVal) {
    if (!settingsVal.isObject()) return;

    std::string hk = settingsVal.GetString("hotkey");
    if (!hk.empty()) ApplyHotkey(Utf8ToWide(hk));

    std::string em = settingsVal.GetString("expandMode");
    if (!em.empty()) expandMode = Utf8ToWide(em);

    const bool primaryDockLocked = (capsuleManager && capsuleManager->IsPrimaryDockLocked());
    if (!primaryDockLocked) {
      std::string dm = settingsVal.GetString("dockMode");
      if (dm == "taskbar_left") sm.SetTaskbarDock(TaskbarDock::Left);
      else if (dm == "taskbar_right") sm.SetTaskbarDock(TaskbarDock::Right);
      else if (dm == "edge") sm.SetTaskbarDock(TaskbarDock::None);
    }

    std::string mm = settingsVal.GetString("monitorMode");
    if (!mm.empty()) followActiveMonitor = (mm != "primary");

    fullscreenAutoHide = settingsVal.GetBool("fullscreenAutoHide", true);
    capsuleAutoPeek = settingsVal.GetBool("capsuleAutoPeek", false);
    notifySoundOnComplete = settingsVal.GetBool("notifySoundOnComplete", true);
    opacity = static_cast<float>(settingsVal.GetNumber("opacity", 1.0));
    if (!primaryDockLocked) {
      sm.SetAnchorXRatio(settingsVal.GetNumber("anchorXRatio", 0.5));
      sm.SetAnchorYRatio(settingsVal.GetNumber("anchorYRatio", 0.0));
    }
    panelWidthDip = settingsVal.GetInt("panelWidth", 560);
    panelHeightDip = settingsVal.GetInt("panelHeight", 540);
    sidePanelEdge = Utf8ToWide(settingsVal.GetString("sidePanelEdge", "right"));
    sidePanelWidthDip = settingsVal.GetInt("sidePanelWidth", 560);
    sidePanelHeightDip = settingsVal.GetInt("sidePanelHeight", 0);
    animFps = settingsVal.GetInt("animationFps", 120);
    theme = ParseThemeId(settingsVal.GetString("theme", "obsidian"));
    motionTier = ParseMotionTier(settingsVal.GetString("motionTier", "spring"));
    acrylicBackdrop = (settingsVal.GetString("panelBackdrop", "acrylic") != "solid");
    themeOverrides = ThemeOverrides{};
    {
      uint32_t rgb = 0;
      const std::string accentStr = settingsVal.GetString("customAccentColor", "");
      if (!accentStr.empty() && ParseHexRgb(accentStr, rgb)) {
        themeOverrides.hasAccent = true;
        themeOverrides.accentRgb = rgb;
      }
      const std::string surfaceStr = settingsVal.GetString("customSurfaceColor", "");
      if (!surfaceStr.empty() && ParseHexRgb(surfaceStr, rgb)) {
        themeOverrides.hasSurface = true;
        themeOverrides.surfaceRgb = rgb;
      }
    }
    for (auto& kv : panels) {
      if (kv.second && kv.second->win) {
        ApplyVisualConfigToPanel(*kv.second->win);
      }
    }
    capsuleManager->SetVisualStyle(theme, motionTier, animFps, themeOverrides);
  }

  void PreloadSettingsFromDisk() {
    std::wstring rtDir = ResolveNativeRuntimeDir();
    if (rtDir.empty()) return;
    std::ifstream in(rtDir + L"\\settings.json");
    if (!in) return;
    std::ostringstream ss;
    ss << in.rdbuf();
    JsonValue settingsVal;
    if (!ParseJson(ss.str(), settingsVal) || !settingsVal.isObject()) return;
    ApplySettingsObj(settingsVal);
    capsuleManager->UpdatePrimaryOnly(display, followActiveMonitor, fullscreenAutoHide, capsuleAutoPeek);
  }

  void HandleStateJson(const std::string& json) {
    JsonValue root;
    if (!ParseJson(json, root) || !root.isObject()) return;

    const std::wstring prevPhase = display.phase;

    std::string phase = root.GetString("phase");
    std::string phaseLabel = root.GetString("phaseLabel");
    if (!phase.empty()) display.phase = Utf8ToWide(phase);
    if (!phaseLabel.empty()) display.phaseLabel = Utf8ToWide(phaseLabel);

    std::string capsuleText = root.GetString("capsuleText");
    if (!capsuleText.empty()) {
      display.convTitle = Utf8ToWide(capsuleText);
    } else if (const JsonValue* activeConv = root.Get("activeConversation")) {
      std::string title = activeConv->GetString("title");
      if (!title.empty()) display.convTitle = Utf8ToWide(title);
    }

    display.stepDone = root.GetInt("stepDone", 0);
    display.stepTotal = root.GetInt("stepTotal", 0);
    display.card = ParseTopCardObj(root.Get("topCard"));

    if (const JsonValue* settingsVal = root.Get("settings")) {
      ApplySettingsObj(*settingsVal);
    }

    bool anySatelliteJustReplied = false;
    std::vector<CapsuleSlotSnapshot> slots;
    if (const JsonValue* capArr = root.Get("capsules"); capArr && capArr->isArray() && !capArr->arrVal.empty()) {
      for (size_t i = 0; i < capArr->arrVal.size(); ++i) {
        const auto& item = capArr->arrVal[i];
        if (!item.isObject()) continue;
        CapsuleSlotSnapshot s;
        s.slotId = item.GetString("slotId", i == 0 ? "primary" : "");
        s.kind = item.GetString("kind", i == 0 ? "primary" : "auto");
        s.conversationId = item.GetString("conversationId", "");
        s.dockMode = item.GetString("dockMode", "edge");
        s.anchorXRatio = item.GetNumber("anchorXRatio", 0.5);
        s.anchorYRatio = item.GetNumber("anchorYRatio", 0.0);
        s.hasCustomDock = item.GetBool("hasCustomDock", false);
        s.display.phase = Utf8ToWide(item.GetString("phase", "idle"));
        s.display.phaseLabel = Utf8ToWide(item.GetString("phaseLabel", "空闲"));
        s.display.convTitle = Utf8ToWide(item.GetString("capsuleText", item.GetString("title", "Agy Island")));
        s.display.stepDone = item.GetInt("stepDone", 0);
        s.display.stepTotal = item.GetInt("stepTotal", 0);
        s.display.card = ParseTopCardObj(item.Get("topCard"));
        if (i == 0) {
          if (!s.display.card.active) s.display.card = display.card;
        } else if (s.display.phase == L"replied") {
          for (const auto& prevSlot : lastSlots) {
            if (prevSlot.slotId == s.slotId && prevSlot.display.phase != L"replied") {
              anySatelliteJustReplied = true;
              break;
            }
          }
        }
        slots.push_back(std::move(s));
      }
    }

    if (notifySoundOnComplete && ((prevPhase != L"replied" && display.phase == L"replied") || anySatelliteJustReplied)) {
      const uint64_t nowMs = GetTickCount64();
      if (nowMs - lastSoundTickMs >= 1500) {
        lastSoundTickMs = nowMs;
        // Play gentle Windows system notification sound asynchronously (respects OS mute / Focus Assist).
        PlaySoundW(L"SystemNotification", nullptr, SND_ALIAS | SND_ASYNC | SND_NODEFAULT);
      }
    }

    if (!slots.empty()) {
      lastSlots = slots;
      capsuleManager->SyncCapsules(slots, followActiveMonitor, fullscreenAutoHide, capsuleAutoPeek);
      SetTaskbarSlotMonitorActive(capsuleManager->HasAnyTaskbarDocked(), followActiveMonitor);

      // Reclaim independent PanelWindows belonging to satellites that were closed/reclaimed.
      // Never destroy a slot currently inside a modal region-capture loop.
      std::unordered_set<std::string> liveIds;
      for (const auto& s : slots) liveIds.insert(s.slotId);
      bool prunedAny = false;
      for (auto it = panels.begin(); it != panels.end();) {
        const bool busyCapture = it->second && it->second->win && it->second->win->isCaptureInProgress();
        if (it->first != "primary" && liveIds.count(it->first) == 0 && !busyCapture) {
          it = panels.erase(it);
          prunedAny = true;
        } else {
          ++it;
        }
      }
      if (prunedAny) SyncExpandedSlotsToCapsules();
    } else {
      capsuleManager->UpdatePrimaryOnly(display, followActiveMonitor, fullscreenAutoHide, capsuleAutoPeek);
      SetTaskbarSlotMonitorActive(capsuleManager->HasAnyTaskbarDocked(), followActiveMonitor);
    }
  }

  std::vector<HWND> CollectAllExcludeHwnds() const {
    std::vector<HWND> out;
    if (capsuleManager) {
      out = capsuleManager->CollectAllOverlayHwnds();
    }
    for (const auto& kv : panels) {
      if (kv.second && kv.second->win && kv.second->win->hwnd()) {
        out.push_back(kv.second->win->hwnd());
      }
    }
    return out;
  }

  void HandleCaptureRequest(const std::string& slotId, const std::wstring& modeStr, const std::wstring& requestId) {
    PanelSlot* ps = FindPanel(slotId);
    if (!ps || !ps->win) return;
    RawCaptureBuffer rawBuf;
    std::wstring err;
    bool captured = false;

    const std::vector<HWND> excludeHwnds = CollectAllExcludeHwnds();
    HWND primaryHwnd = capsuleManager->primaryHwnd();
    HWND panelHwnd = ps->win->hwnd();
    HWND preferredWin = ps->sm.prevFocusHwnd();

    ps->win->SetCaptureInProgress(true);
    if (modeStr == L"region") {
      const bool panelWasVisible = panelHwnd && IsWindowVisible(panelHwnd);
      if (panelWasVisible) ShowWindow(panelHwnd, SW_HIDE);
      bool cancelled = false;
      captured = RunInteractiveRegionCapture(hInst, primaryHwnd, panelHwnd, rawBuf, cancelled, err, excludeHwnds);
      // Re-lookup slot after modal loop in case SSE updated state while selecting.
      ps = FindPanel(slotId);
      if (!ps || !ps->win) return;
      if (panelWasVisible && ps->sm.isExpanded()) {
        ShowWindow(ps->win->hwnd(), SW_SHOW);
        SetForegroundWindow(ps->win->hwnd());
      }
      ps->win->SetCaptureInProgress(false);
      // Reclaim now if this satellite was removed while modal capture ran.
      if (slotId != "primary" && !lastSlots.empty()) {
        bool stillLive = false;
        for (const auto& s : lastSlots) {
          if (s.slotId == slotId) { stillLive = true; break; }
        }
        if (!stillLive) {
          panels.erase(slotId);
          SyncExpandedSlotsToCapsules();
          return;
        }
      }
      if (!captured) {
        ps->win->SendCaptureResult(
            requestId, false, modeStr, L"", L"", "",
            cancelled ? L"已取消框选截图" : (err.empty() ? L"区域截图失败" : err));
        return;
      }
    } else {
      CaptureMode mode = (modeStr == L"screen") ? CaptureMode::CurrentScreen : CaptureMode::ActiveWindow;
      captured = CaptureRawScreenPixels(mode, preferredWin, primaryHwnd, panelHwnd, rawBuf, err, excludeHwnds);
      ps = FindPanel(slotId);
      if (!ps || !ps->win) return;
      ps->win->SetCaptureInProgress(false);
      if (!captured) {
        ps->win->SendCaptureResult(requestId, false, modeStr, L"", L"", "", err);
        return;
      }
    }

    HWND notifyHwnd = controllerHwnd;
    std::string targetSlot = ps->slotId;
    std::thread([notifyHwnd, targetSlot, requestId, modeStr, buf = std::move(rawBuf)]() mutable {
      auto payload = std::make_unique<CaptureCompletionPayload>();
      payload->slotId = std::move(targetSlot);
      payload->requestId = requestId;
      payload->mode = modeStr;
      payload->result = FinalizeCaptureToPng(buf, 2048);
      if (IsWindow(notifyHwnd) &&
          PostMessageW(notifyHwnd, WM_APP_CAPTURE_DONE, 0, reinterpret_cast<LPARAM>(payload.get()))) {
        payload.release();
      }
    }).detach();
  }
};

LRESULT CALLBACK ControllerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  auto* app = reinterpret_cast<AppController*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
    app = static_cast<AppController*>(cs->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    return TRUE;
  }
  if (!app) return DefWindowProcW(hwnd, msg, wParam, lParam);

  switch (msg) {
    case WM_HOTKEY:
      if (wParam == kHotkeyId) {
        app->ToggleExpand();
      }
      return 0;

    case WM_APP_SSE_EVENT: {
      if (wParam == 1) {
        std::string stateJson;
        if (app->sse && app->sse->ConsumeLatestState(stateJson)) {
          app->HandleStateJson(stateJson);
        }
        return 0;
      }
      std::unique_ptr<SseMessagePayload> payload(reinterpret_cast<SseMessagePayload*>(lParam));
      if (!payload) return 0;
      if (payload->eventName == "state") {
        app->HandleStateJson(payload->jsonData);
      } else if (payload->eventName == "native_command") {
        JsonValue cmdObj;
        if (ParseJson(payload->jsonData, cmdObj) && cmdObj.isObject()) {
          std::string cmd = cmdObj.GetString("command");
          if (cmd == "focus_host") FocusAntigravityMainWindow();
          else if (cmd == "open_panel") app->ExpandPanel(false);
          else if (cmd == "open_slot") {
            std::string targetSlot = cmdObj.GetString("slotId", "primary");
            agy::DockEdge edge = app->sm.dockEdge();
            agy::TaskbarDock tb = app->sm.taskbarDock();
            app->capsuleManager->GetSlotDockInfo(targetSlot, edge, tb);
            app->ExpandPanelFromCapsule(targetSlot, "", app->capsuleManager->GetSlotRect(targetSlot), edge, tb, false);
          }
          else if (cmd == "collapse") app->CollapseAllUnpinnedPanels();
        }
      }
      return 0;
    }

    case WM_APP_TASKBAR_SLOT_CHANGED:
      if (app->capsuleManager) {
        app->capsuleManager->OnTaskbarSlotChanged();
      }
      return 0;

    case WM_TIMER:
      if (wParam == kMonitorWatchTimerId) {
        if (!app->lastSlots.empty()) {
          app->capsuleManager->SyncCapsules(
              app->lastSlots, app->followActiveMonitor, app->fullscreenAutoHide, app->capsuleAutoPeek);
        } else {
          app->capsuleManager->UpdatePrimaryOnly(
              app->display, app->followActiveMonitor, app->fullscreenAutoHide, app->capsuleAutoPeek);
        }
        return 0;
      }
      break;

    case WM_APP_PARENT_EXIT:
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;

    case WM_APP_CAPTURE_DONE: {
      std::unique_ptr<CaptureCompletionPayload> payload(reinterpret_cast<CaptureCompletionPayload*>(lParam));
      if (payload) {
        if (auto* ps = app->FindPanel(payload->slotId); ps && ps->win) {
          const auto& res = payload->result;
          ps->win->SendCaptureResult(
              payload->requestId, res.ok, payload->mode, res.name, res.label, res.base64Png, res.error);
        }
      }
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace
}  // namespace agy

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
  HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\AgyIslandNativeShellSingleton");
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    if (mutex) CloseHandle(mutex);
    return 0;
  }

  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  int port = 0;
  std::string token;
  DWORD parentPid = 0;
  agy::ReadEnvOrRuntime(port, token, parentPid);
  if (port <= 0 || token.empty()) {
    if (mutex) CloseHandle(mutex);
    CoUninitialize();
    return 1;
  }

  {
    agy::AppController app;
    app.hInst = hInst;
    app.port = port;
    app.token = token;
    app.httpQueue = std::make_unique<agy::AsyncHttpQueue>(app.port, app.token);

    WNDCLASSEXW ctrlClass{};
    ctrlClass.cbSize = sizeof(ctrlClass);
    ctrlClass.lpfnWndProc = agy::ControllerWndProc;
    ctrlClass.hInstance = hInst;
    ctrlClass.lpszClassName = L"AgyIslandMessageController";
    RegisterClassExW(&ctrlClass);

    app.controllerHwnd = CreateWindowExW(
        0, ctrlClass.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hInst, &app);

    agy::StartTaskbarSlotMonitor(app.controllerHwnd, agy::WM_APP_TASKBAR_SLOT_CHANGED);

  app.capsuleManager = std::make_unique<agy::CapsuleManager>(app.sm, agy::CapsuleManager::Callbacks{
      .onExpandCapsule = [&app](
          const std::string& slotId,
          const std::string& convId,
          const RECT& anchorRect,
          agy::DockEdge dockEdge,
          agy::TaskbarDock tbDock) {
        app.ExpandPanelFromCapsule(slotId, convId, anchorRect, dockEdge, tbDock, false);
      },
      .onPrimaryAnchorChanged = [&app](double ratioX, double ratioY) {
        std::string body = "{\"dockMode\":\"edge\",\"anchorXRatio\":" + std::to_string(ratioX) +
            ",\"anchorYRatio\":" + std::to_string(ratioY) + "}";
        app.httpQueue->Enqueue(L"PATCH", L"/api/settings", std::move(body), "settings_anchor");
      },
      .onPrimaryDockModeChanged = [&app](const std::wstring& dockMode) {
        std::string body = "{\"dockMode\":\"" + agy::EscapeJsonUtf8(agy::WideToUtf8(dockMode)) + "\"}";
        app.httpQueue->Enqueue(L"PATCH", L"/api/settings", std::move(body), "settings_dock_mode");
      },
      .onCardAction = [&app](const std::wstring& cardId, const std::wstring& actionId) {
        std::string body = "{\"actionId\":\"" + agy::EscapeJsonUtf8(agy::WideToUtf8(actionId)) + "\"}";
        std::wstring path = L"/api/cards/" + agy::Utf8ToWide(agy::UrlEncodePathSegment(agy::WideToUtf8(cardId))) + L"/action";
        app.httpQueue->Enqueue(L"POST", std::move(path), std::move(body));
      },
      .onFocusHost = []() { agy::FocusAntigravityMainWindow(); },
      .onOpenSettings = [&app]() { app.ExpandPanel(true); },
      .onToggleAutoPeek = [&app](bool enabled) {
        app.capsuleAutoPeek = enabled;
        app.httpQueue->Enqueue(
            L"PATCH", L"/api/settings",
            std::string("{\"capsuleAutoPeek\":") + (enabled ? "true}" : "false}"),
            "settings_peek");
      },
      .onQuit = [&app]() {
        // Hide all desktop windows immediately for zero-latency visual exit, then notify sidecar.
        for (HWND h : app.CollectAllExcludeHwnds()) {
          if (h && IsWindow(h)) ShowWindow(h, SW_HIDE);
        }
        agy::HttpRequestJson(app.port, app.token, L"POST", L"/api/native/quit", "{}", 250);
        PostQuitMessage(0);
      },
      .onTogglePinSatellite = [&app](const std::string& slotId, bool nextPinned) {
        std::string body = "{\"slotId\":\"" + agy::EscapeJsonUtf8(slotId) + "\"}";
        app.httpQueue->Enqueue(
            L"POST",
            nextPinned ? L"/api/capsules/pin" : L"/api/capsules/unpin",
            std::move(body),
            "capsule_pin_" + slotId);
      },
      .onCloseSatellite = [&app](const std::string& slotId) {
        std::wstring path = L"/api/capsules/" + agy::Utf8ToWide(agy::UrlEncodePathSegment(slotId));
        app.httpQueue->Enqueue(L"DELETE", std::move(path), "", "capsule_close_" + slotId);
      },
      .onCreateDraftCapsule = [&app]() {
        app.httpQueue->Enqueue(L"POST", L"/api/capsules/new-draft", "{\"openPanel\":true}", "capsule_new_draft");
      },
      .onSatelliteDockChanged = [&app](const std::string& slotId, const std::wstring& dockMode, double rx, double ry, bool resetToQueue) {
        std::wstring path = L"/api/capsules/" + agy::Utf8ToWide(agy::UrlEncodePathSegment(slotId)) + L"/dock";
        std::string body = resetToQueue
            ? "{\"resetToQueue\":true}"
            : ("{\"dockMode\":\"" + agy::EscapeJsonUtf8(agy::WideToUtf8(dockMode)) +
               "\",\"anchorXRatio\":" + std::to_string(rx) +
               ",\"anchorYRatio\":" + std::to_string(ry) + "}");
        app.httpQueue->Enqueue(L"PATCH", std::move(path), std::move(body), "capsule_dock_" + slotId);
      },
  });

  if (!app.capsuleManager->Create(hInst)) {
    app.httpQueue->Stop();
    if (mutex) CloseHandle(mutex);
    CoUninitialize();
    return 1;
  }
  auto* primaryPanel = app.GetOrCreatePanel("primary");
  if (!primaryPanel || !primaryPanel->win) {
    app.httpQueue->Stop();
    if (mutex) CloseHandle(mutex);
    CoUninitialize();
    return 1;
  }
  app.capsuleManager->SetPeerPanelHwnd(primaryPanel->win->hwnd());

  // Register default Alt+Q immediately (never Esc), then preload persisted size/dock/hotkey.
  std::wstring err;
  if (agy::ParseHotkey(L"Alt+Q", app.activeHotkey, err)) {
    RegisterHotKey(app.controllerHwnd, agy::kHotkeyId, app.activeHotkey.modifiers, app.activeHotkey.vk);
  }
  app.PreloadSettingsFromDisk();
  agy::SetTaskbarSlotMonitorActive(app.capsuleManager->HasAnyTaskbarDocked(), app.followActiveMonitor);

  app.sse = std::make_unique<agy::SseSubscriber>(app.port, app.token, app.controllerHwnd, agy::WM_APP_SSE_EVENT);
  app.sse->Start();

  SetTimer(app.controllerHwnd, agy::kMonitorWatchTimerId, 2000, nullptr);
  agy::StartParentProcessWatcher(parentPid, app.controllerHwnd, agy::WM_APP_PARENT_EXIT);

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  UnregisterHotKey(app.controllerHwnd, agy::kHotkeyId);
  app.sse->Stop();
  app.httpQueue->Stop();
  }  // Destroy AppController (all PanelWindows & CapsuleManager) before COM teardown.

  agy::ShutdownSharedWebViewEnvironment();
  agy::ShutdownTaskbarSlotMonitor();
  agy::FrameConductor::Instance().Shutdown();
  if (mutex) CloseHandle(mutex);
  CoUninitialize();
  return 0;
}
