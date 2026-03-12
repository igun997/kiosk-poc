#ifndef RUNNER_FLUTTER_WINDOW_H_
#define RUNNER_FLUTTER_WINDOW_H_

#include <flutter/dart_project.h>
#include <flutter/flutter_view_controller.h>
#include <flutter/method_channel.h>
#include <flutter/standard_method_codec.h>

#include <memory>

#include "win32_window.h"

// A window that does nothing but host a Flutter view.
class FlutterWindow : public Win32Window {
 public:
  // Creates a new FlutterWindow hosting a Flutter view running |project|.
  explicit FlutterWindow(const flutter::DartProject& project);
  virtual ~FlutterWindow();

 protected:
  // Win32Window:
  bool OnCreate() override;
  void OnDestroy() override;
  LRESULT MessageHandler(HWND window, UINT const message, WPARAM const wparam,
                         LPARAM const lparam) noexcept override;

 private:
  // The project to run.
  flutter::DartProject project_;

  // The Flutter instance hosted by this window.
  std::unique_ptr<flutter::FlutterViewController> flutter_controller_;

  // Kiosk platform channel.
  std::unique_ptr<flutter::MethodChannel<>> kiosk_channel_;

  // Kiosk state.
  bool kiosk_active_ = false;
  LONG_PTR saved_style_ = 0;
  RECT saved_rect_ = {};

  // Low-level keyboard hook for kiosk mode.
  static HHOOK keyboard_hook_;
  static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam,
                                                LPARAM lParam);

  // Focus guard timer
  static UINT_PTR focus_timer_id_;
  static HWND kiosk_hwnd_;
  static void CALLBACK FocusGuardTimerProc(HWND hwnd, UINT msg,
                                            UINT_PTR idEvent, DWORD dwTime);

  void EnableKiosk();
  void DisableKiosk();
};

#endif  // RUNNER_FLUTTER_WINDOW_H_
