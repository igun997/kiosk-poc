#include "flutter_window.h"

#include <optional>

#include <flutter/encodable_value.h>

#include "flutter/generated_plugin_registrant.h"

// Static member initialization
HHOOK FlutterWindow::keyboard_hook_ = NULL;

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
    // Block Left/Right Windows key
    if (kbd->vkCode == VK_LWIN || kbd->vkCode == VK_RWIN) {
      return 1;
    }
    // Block Ctrl+Esc (Start menu)
    if (kbd->vkCode == VK_ESCAPE && (GetAsyncKeyState(VK_CONTROL) & 0x8000)) {
      return 1;
    }
  }
  return CallNextHookEx(keyboard_hook_, nCode, wParam, lParam);
}

void FlutterWindow::EnableKiosk() {
  HWND hwnd = GetHandle();

  // Borderless fullscreen
  SetWindowLongPtr(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
  int cx = GetSystemMetrics(SM_CXSCREEN);
  int cy = GetSystemMetrics(SM_CYSCREEN);
  SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, cx, cy, SWP_FRAMECHANGED);

  // Install low-level keyboard hook
  if (keyboard_hook_ == NULL) {
    keyboard_hook_ = SetWindowsHookEx(WH_KEYBOARD_LL,
                                       LowLevelKeyboardProc,
                                       NULL, 0);
  }
}

void FlutterWindow::DisableKiosk() {
  // Remove keyboard hook
  if (keyboard_hook_ != NULL) {
    UnhookWindowsHookEx(keyboard_hook_);
    keyboard_hook_ = NULL;
  }

  // Restore normal window
  HWND hwnd = GetHandle();
  SetWindowLongPtr(hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
  SetWindowPos(hwnd, HWND_NOTOPMOST, 100, 100, 800, 600, SWP_FRAMECHANGED);
}

FlutterWindow::FlutterWindow(const flutter::DartProject& project)
    : project_(project) {}

FlutterWindow::~FlutterWindow() {
  // Clean up keyboard hook if still active
  if (keyboard_hook_ != NULL) {
    UnhookWindowsHookEx(keyboard_hook_);
    keyboard_hook_ = NULL;
  }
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
  }

  return Win32Window::MessageHandler(hwnd, message, wparam, lparam);
}
