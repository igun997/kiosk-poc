#include "flutter_window.h"

#include <optional>
#include <vector>

#include <flutter/encodable_value.h>

#include "flutter/generated_plugin_registrant.h"
#include "screen_detect.h"

// Static member initialization
HHOOK FlutterWindow::keyboard_hook_ = NULL;
UINT_PTR FlutterWindow::focus_timer_id_ = 0;
HWND FlutterWindow::kiosk_hwnd_ = NULL;
UINT_PTR FlutterWindow::detect_timer_id_ = 0;
FlutterWindow* FlutterWindow::instance_ = nullptr;

LRESULT CALLBACK FlutterWindow::LowLevelKeyboardProc(int nCode, WPARAM wParam,
                                                      LPARAM lParam) {
  if (nCode == HC_ACTION) {
    KBDLLHOOKSTRUCT* kbd = reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam);

    // Block Alt+Tab
    if (kbd->vkCode == VK_TAB && (kbd->flags & LLKHF_ALTDOWN)) {
      return 1;
    }
    // Block Alt+F4
    if (kbd->vkCode == VK_F4 && (kbd->flags & LLKHF_ALTDOWN)) {
      return 1;
    }
    // Block Alt+Esc
    if (kbd->vkCode == VK_ESCAPE && (kbd->flags & LLKHF_ALTDOWN)) {
      return 1;
    }
    // Block Left/Right Windows key
    if (kbd->vkCode == VK_LWIN || kbd->vkCode == VK_RWIN) {
      return 1;
    }
    // Block Ctrl+Esc (Start menu)
    if (kbd->vkCode == VK_ESCAPE && (GetAsyncKeyState(VK_CONTROL) & 0x8000)) {
      return 1;
    }
    // Block Ctrl+Shift+Esc (Task Manager on Win10+)
    if (kbd->vkCode == VK_ESCAPE &&
        (GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
        (GetAsyncKeyState(VK_SHIFT) & 0x8000)) {
      return 1;
    }
    // Block Alt+Space (system menu)
    if (kbd->vkCode == VK_SPACE && (kbd->flags & LLKHF_ALTDOWN)) {
      return 1;
    }
    // Block Print Screen
    if (kbd->vkCode == VK_SNAPSHOT) {
      return 1;
    }
  }
  return CallNextHookEx(keyboard_hook_, nCode, wParam, lParam);
}

// Focus guard: if another window gets focus, reclaim it
void CALLBACK FlutterWindow::FocusGuardTimerProc(HWND hwnd, UINT msg,
                                                  UINT_PTR idEvent,
                                                  DWORD dwTime) {
  if (kiosk_hwnd_ == NULL) return;

  HWND foreground = GetForegroundWindow();
  if (foreground != kiosk_hwnd_) {
    SetForegroundWindow(kiosk_hwnd_);
    SetFocus(kiosk_hwnd_);
    SetWindowPos(kiosk_hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE);
  }
}

void FlutterWindow::EnableKiosk() {
  HWND hwnd = GetHandle();
  kiosk_hwnd_ = hwnd;

  // Save current window state for restore
  saved_style_ = GetWindowLongPtr(hwnd, GWL_STYLE);
  GetWindowRect(hwnd, &saved_rect_);

  // Borderless fullscreen — works on Win10 and Win11
  SetWindowLongPtr(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);

  // Use primary monitor dimensions
  int cx = GetSystemMetrics(SM_CXSCREEN);
  int cy = GetSystemMetrics(SM_CYSCREEN);
  SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, cx, cy,
               SWP_FRAMECHANGED | SWP_SHOWWINDOW);

  // Install low-level keyboard hook
  if (keyboard_hook_ == NULL) {
    keyboard_hook_ = SetWindowsHookEx(WH_KEYBOARD_LL,
                                       LowLevelKeyboardProc,
                                       GetModuleHandle(NULL), 0);
  }

  // Start focus guard timer (every 100ms)
  if (focus_timer_id_ == 0) {
    focus_timer_id_ = SetTimer(hwnd, 1, 100, FocusGuardTimerProc);
  }

  // Disable window close button via system menu
  HMENU hMenu = GetSystemMenu(hwnd, FALSE);
  if (hMenu != NULL) {
    EnableMenuItem(hMenu, SC_CLOSE, MF_BYCOMMAND | MF_GRAYED);
  }

  kiosk_active_ = true;
}

void FlutterWindow::DisableKiosk() {
  HWND hwnd = GetHandle();

  // Stop focus guard
  if (focus_timer_id_ != 0) {
    KillTimer(hwnd, focus_timer_id_);
    focus_timer_id_ = 0;
  }

  // Remove keyboard hook
  if (keyboard_hook_ != NULL) {
    UnhookWindowsHookEx(keyboard_hook_);
    keyboard_hook_ = NULL;
  }

  // Restore window style and position
  SetWindowLongPtr(hwnd, GWL_STYLE, saved_style_);
  SetWindowPos(hwnd, HWND_NOTOPMOST,
               saved_rect_.left, saved_rect_.top,
               saved_rect_.right - saved_rect_.left,
               saved_rect_.bottom - saved_rect_.top,
               SWP_FRAMECHANGED | SWP_SHOWWINDOW);

  // Re-enable system menu close
  GetSystemMenu(hwnd, TRUE);

  kiosk_hwnd_ = NULL;
  kiosk_active_ = false;
}

void CALLBACK FlutterWindow::DetectTimerProc(HWND hwnd, UINT msg,
                                              UINT_PTR idEvent, DWORD dwTime) {
  if (!instance_ || !instance_->detection_active_ ||
      !instance_->detect_event_sink_) {
    return;
  }

  auto current = RunAllDetectionsWindows();

  // Find new detections
  std::vector<DetectionResult> events;
  for (const auto& det : current) {
    bool found = false;
    for (const auto& prev : instance_->previous_detections_) {
      if (prev.type == det.type && prev.process == det.process) {
        found = true;
        break;
      }
    }
    if (!found) events.push_back(det);
  }

  // Find cleared detections
  for (const auto& prev : instance_->previous_detections_) {
    bool found = false;
    for (const auto& det : current) {
      if (det.type == prev.type && det.process == prev.process) {
        found = true;
        break;
      }
    }
    if (!found) {
      DetectionResult cleared;
      cleared.type = "cleared";
      cleared.app = prev.app;
      cleared.process = prev.process;
      events.push_back(cleared);
    }
  }

  instance_->previous_detections_ = current;

  if (!events.empty()) {
    flutter::EncodableList list;
    for (const auto& ev : events) {
      list.push_back(DetectionResultToEncodable(ev));
    }
    instance_->detect_event_sink_->Success(flutter::EncodableValue(list));
  }
}

void FlutterWindow::StartDetection() {
  if (detection_active_) return;
  detection_active_ = true;
  previous_detections_.clear();
  instance_ = this;
  if (detect_timer_id_ == 0) {
    detect_timer_id_ = SetTimer(GetHandle(), 2, 2000, DetectTimerProc);
  }
}

void FlutterWindow::StopDetection() {
  if (!detection_active_) return;
  detection_active_ = false;
  if (detect_timer_id_ != 0) {
    KillTimer(GetHandle(), detect_timer_id_);
    detect_timer_id_ = 0;
  }
  previous_detections_.clear();
}

FlutterWindow::FlutterWindow(const flutter::DartProject& project)
    : project_(project) {}

FlutterWindow::~FlutterWindow() {
  // Clean up keyboard hook if still active
  if (keyboard_hook_ != NULL) {
    UnhookWindowsHookEx(keyboard_hook_);
    keyboard_hook_ = NULL;
  }
  if (focus_timer_id_ != 0) {
    KillTimer(GetHandle(), focus_timer_id_);
    focus_timer_id_ = 0;
  }
  kiosk_hwnd_ = NULL;
  StopDetection();
  instance_ = nullptr;
}

bool FlutterWindow::OnCreate() {
  if (!Win32Window::OnCreate()) {
    return false;
  }

  RECT frame = GetClientArea();

  // The size here must match the window dimensions to avoid unnecessary surface
  // creation / destruction in the startup path.
  flutter_controller_ = std::make_unique<flutter::FlutterViewController>(
      frame.right - frame.left, frame.bottom - frame.top, project_);
  // Ensure that basic setup of the controller was successful.
  if (!flutter_controller_->engine() || !flutter_controller_->view()) {
    return false;
  }
  RegisterPlugins(flutter_controller_->engine());
  SetChildContent(flutter_controller_->view()->GetNativeWindow());

  // Register kiosk platform channel
  kiosk_channel_ = std::make_unique<flutter::MethodChannel<>>(
      flutter_controller_->engine()->messenger(),
      "com.sismed.kiosk",
      &flutter::StandardMethodCodec::GetInstance());

  kiosk_channel_->SetMethodCallHandler(
      [this](const flutter::MethodCall<>& call,
             std::unique_ptr<flutter::MethodResult<>> result) {
        if (call.method_name() == "enableKiosk") {
          EnableKiosk();
          result->Success(flutter::EncodableValue(true));
        } else if (call.method_name() == "disableKiosk") {
          DisableKiosk();
          result->Success(flutter::EncodableValue(true));
        } else {
          result->NotImplemented();
        }
      });

  // Register screen detection control channel
  detect_control_channel_ = std::make_unique<flutter::MethodChannel<>>(
      flutter_controller_->engine()->messenger(),
      "com.sismed.screendetect/control",
      &flutter::StandardMethodCodec::GetInstance());

  detect_control_channel_->SetMethodCallHandler(
      [this](const flutter::MethodCall<>& call,
             std::unique_ptr<flutter::MethodResult<>> result) {
        if (call.method_name() == "startDetection") {
          StartDetection();
          result->Success(flutter::EncodableValue(true));
        } else if (call.method_name() == "stopDetection") {
          StopDetection();
          result->Success(flutter::EncodableValue(true));
        } else {
          result->NotImplemented();
        }
      });

  // Register screen detection event channel
  detect_event_channel_ = std::make_unique<flutter::EventChannel<>>(
      flutter_controller_->engine()->messenger(),
      "com.sismed.screendetect/events",
      &flutter::StandardMethodCodec::GetInstance());

  auto event_handler =
      std::make_unique<flutter::StreamHandlerFunctions<>>(
          [this](const flutter::EncodableValue* arguments,
                 std::unique_ptr<flutter::EventSink<>>&& events)
              -> std::unique_ptr<flutter::StreamHandlerError<>> {
            detect_event_sink_ = std::move(events);
            return nullptr;
          },
          [this](const flutter::EncodableValue* arguments)
              -> std::unique_ptr<flutter::StreamHandlerError<>> {
            detect_event_sink_.reset();
            return nullptr;
          });
  detect_event_channel_->SetStreamHandler(std::move(event_handler));

  flutter_controller_->engine()->SetNextFrameCallback([&]() {
    this->Show();
  });

  // Flutter can complete the first frame before the "show window" callback is
  // registered. The following call ensures a frame is pending to ensure the
  // window is shown. It is a no-op if the first frame hasn't completed yet.
  flutter_controller_->ForceRedraw();

  return true;
}

void FlutterWindow::OnDestroy() {
  if (flutter_controller_) {
    flutter_controller_ = nullptr;
  }

  Win32Window::OnDestroy();
}

LRESULT
FlutterWindow::MessageHandler(HWND hwnd, UINT const message,
                              WPARAM const wparam,
                              LPARAM const lparam) noexcept {
  // Give Flutter, including plugins, an opportunity to handle window messages.
  if (flutter_controller_) {
    std::optional<LRESULT> result =
        flutter_controller_->HandleTopLevelWindowProc(hwnd, message, wparam,
                                                      lparam);
    if (result) {
      return *result;
    }
  }

  switch (message) {
    case WM_FONTCHANGE:
      flutter_controller_->engine()->ReloadSystemFonts();
      break;
    // Block WM_CLOSE when in kiosk mode (Alt+F4 fallback)
    case WM_CLOSE:
      if (kiosk_active_) {
        return 0;
      }
      break;
    // Block system commands (Alt+Space menu, etc.)
    case WM_SYSCOMMAND:
      if (kiosk_active_) {
        WPARAM cmd = wparam & 0xFFF0;
        if (cmd == SC_CLOSE || cmd == SC_MINIMIZE ||
            cmd == SC_MOVE || cmd == SC_SIZE || cmd == SC_KEYMENU) {
          return 0;
        }
      }
      break;
    // Reclaim focus when activated by another app
    case WM_ACTIVATEAPP:
      if (kiosk_active_ && wparam == FALSE) {
        SetForegroundWindow(hwnd);
        return 0;
      }
      break;
  }

  return Win32Window::MessageHandler(hwnd, message, wparam, lparam);
}
