# Screen Share Detection Implementation Plan

> **For agentic workers:** REQUIRED: Use superpowers:subagent-driven-development (if subagents available) or superpowers:executing-plans to implement this plan. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add hybrid screen share/capture detection (process scanning + OS API checks) with on-screen logging to the existing Flutter kiosk POC.

**Architecture:** New `screen_detect` native modules for Windows (C++) and Linux (C++), communicating to Dart via EventChannel for streaming detection events and MethodChannel for start/stop control. A new `ScreenDetectLog` widget displays results below the existing key event log.

**Tech Stack:** Flutter (Dart), C++ (Windows/Win32), C++ (Linux/GTK/X11/D-Bus), CMake

**Spec:** `docs/superpowers/specs/2026-03-17-screen-share-detection-design.md`

**Known Limitations:**
- PipeWire ScreenCast detection is a stub — the D-Bus portal does not expose other processes' active sessions, so `capture_api` events will not fire on Linux in this iteration. Process scanning and window title heuristics are the primary detection methods. TODO: explore PipeWire node enumeration for future enhancement.
- Browser deduplication upgrades the first "potential" browser to "likely" when a sharing window title is found, regardless of which browser owns the window. Acceptable for POC.
- Requires Flutter SDK with `FlEventChannel` API support (Flutter 3.x+).

---

## File Structure

| File | Responsibility |
|------|---------------|
| `lib/screen_detect_log.dart` | **New** — Dart widget for screen detection log display + EventChannel/MethodChannel listener |
| `lib/main.dart` | **Modified** — Import and integrate `ScreenDetectLog` widget into `KioskScreen` |
| `linux/runner/screen_detect.h` | **New** — Linux detection API declarations |
| `linux/runner/screen_detect.cc` | **New** — Linux process scanning (`/proc`), PipeWire D-Bus check, window title scan |
| `linux/runner/my_application.cc` | **Modified** — Register EventChannel + MethodChannel, wire up detection timer |
| `linux/runner/CMakeLists.txt` | **Modified** — Add `screen_detect.cc` to sources, add `gio-2.0` pkg-config for D-Bus |
| `linux/CMakeLists.txt` | **Modified** — Add `gio-2.0` pkg-config module |
| `windows/runner/screen_detect.h` | **New** — Windows detection API declarations |
| `windows/runner/screen_detect.cpp` | **New** — Windows process scanning, window title scan via `EnumWindows` |
| `windows/runner/flutter_window.h` | **Modified** — Add detection channel members |
| `windows/runner/flutter_window.cpp` | **Modified** — Register EventChannel + MethodChannel, wire up detection timer |
| `windows/runner/CMakeLists.txt` | **Modified** — Add `screen_detect.cpp` to sources |

---

## Task 1: Linux Process Scanner

**Files:**
- Create: `linux/runner/screen_detect.h`
- Create: `linux/runner/screen_detect.cc`
- Modify: `linux/runner/CMakeLists.txt:9-13`

- [ ] **Step 1: Create the header file**

Create `linux/runner/screen_detect.h`:

```cpp
#ifndef SCREEN_DETECT_H_
#define SCREEN_DETECT_H_

#include <flutter_linux/flutter_linux.h>
#include <string>
#include <vector>

// A single detection result
struct DetectionResult {
  std::string type;       // "process", "browser", "capture_api", "cleared"
  std::string app;        // Human-readable name
  std::string process;    // Process name
  std::string confidence; // "confirmed", "likely", "potential" (browsers only)
  std::string hint;       // Extra info (e.g., window title match)
  std::string status;     // "running", "active"
};

// Scan /proc for known screen sharing/recording processes.
// Returns list of detected apps.
std::vector<DetectionResult> scan_processes_linux();

// Scan X11 window titles for screen-sharing keywords.
// Returns browser detections with confidence upgraded to "likely" if matched.
std::vector<DetectionResult> scan_window_titles_linux();

// Check PipeWire ScreenCast D-Bus for active sessions.
// Returns capture_api detections if active sessions found.
std::vector<DetectionResult> check_pipewire_screencast();

// Run all detection checks and return combined, deduplicated results.
std::vector<DetectionResult> run_all_detections_linux();

// Convert a DetectionResult to an FlValue (map) for sending via EventChannel.
FlValue* detection_result_to_fl_value(const DetectionResult& result);

#endif  // SCREEN_DETECT_H_
```

- [ ] **Step 2: Implement process scanner**

Create `linux/runner/screen_detect.cc` with the process scanning logic:

```cpp
#include "screen_detect.h"

#include <dirent.h>
#include <unistd.h>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cstring>
#include <map>
#include <set>

#ifdef GDK_WINDOWING_X11
#include <gdk/gdkx.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#endif

#include <gio/gio.h>

// Known screen sharing/recording processes → display names
static const std::map<std::string, std::string> KNOWN_APPS = {
    {"zoom", "Zoom"},
    {"teams", "Microsoft Teams"},
    {"webex", "Webex"},
    {"obs", "OBS Studio"},
    {"simplescreenrecorder", "SimpleScreenRecorder"},
    {"kazam", "Kazam"},
    {"anydesk", "AnyDesk"},
    {"teamviewer", "TeamViewer"},
    {"discord", "Discord"},
    {"Discord", "Discord"},
};

// Browser processes → display names
static const std::map<std::string, std::string> BROWSER_APPS = {
    {"chrome", "Chrome"},
    {"chromium", "Chromium"},
    {"firefox", "Firefox"},
    {"msedge", "Edge"},
};

// Window title keywords that indicate active screen sharing
static const std::vector<std::string> SHARING_KEYWORDS = {
    "Sharing your screen",
    "Screen sharing",
    "is sharing your screen",
    "sharing screen",
    "You are presenting",
    "Presenting your screen",
};

// Read /proc/<pid>/comm to get the process name
static std::string read_proc_comm(const std::string& pid_dir) {
  std::ifstream comm_file(pid_dir + "/comm");
  std::string name;
  if (comm_file.is_open()) {
    std::getline(comm_file, name);
  }
  return name;
}

std::vector<DetectionResult> scan_processes_linux() {
  std::vector<DetectionResult> results;
  std::set<std::string> seen_apps;

  DIR* proc_dir = opendir("/proc");
  if (!proc_dir) return results;

  struct dirent* entry;
  while ((entry = readdir(proc_dir)) != nullptr) {
    // Only numeric directories (PIDs)
    if (entry->d_type != DT_DIR) continue;
    bool is_pid = true;
    for (const char* c = entry->d_name; *c; ++c) {
      if (*c < '0' || *c > '9') { is_pid = false; break; }
    }
    if (!is_pid) continue;

    std::string pid_dir = std::string("/proc/") + entry->d_name;
    std::string proc_name = read_proc_comm(pid_dir);
    if (proc_name.empty()) continue;

    // Check known apps
    auto it = KNOWN_APPS.find(proc_name);
    if (it != KNOWN_APPS.end() && seen_apps.find(proc_name) == seen_apps.end()) {
      seen_apps.insert(proc_name);
      DetectionResult r;
      r.type = "process";
      r.app = it->second;
      r.process = proc_name;
      r.confidence = "confirmed";
      r.status = "running";
      results.push_back(r);
      continue;
    }

    // Check browsers
    auto bit = BROWSER_APPS.find(proc_name);
    if (bit != BROWSER_APPS.end() && seen_apps.find(proc_name) == seen_apps.end()) {
      seen_apps.insert(proc_name);
      DetectionResult r;
      r.type = "browser";
      r.app = bit->second;
      r.process = proc_name;
      r.confidence = "potential";
      r.status = "running";
      results.push_back(r);
    }
  }
  closedir(proc_dir);
  return results;
}

#ifdef GDK_WINDOWING_X11
// Helper: get window title via X11
static std::string get_x11_window_name(Display* display, Window window) {
  char* name = nullptr;
  if (XFetchName(display, window, &name) && name) {
    std::string result(name);
    XFree(name);
    return result;
  }
  return "";
}

// Recursively get all X11 windows
static void get_all_windows(Display* display, Window root,
                             std::vector<Window>& windows) {
  Window parent, *children = nullptr;
  unsigned int nchildren = 0;
  if (XQueryTree(display, root, &root, &parent, &children, &nchildren)) {
    for (unsigned int i = 0; i < nchildren; i++) {
      windows.push_back(children[i]);
      get_all_windows(display, children[i], windows);
    }
    if (children) XFree(children);
  }
}
#endif

std::vector<DetectionResult> scan_window_titles_linux() {
  std::vector<DetectionResult> results;

#ifdef GDK_WINDOWING_X11
  Display* display = gdk_x11_get_default_xdisplay();
  if (!display) return results;

  Window root = DefaultRootWindow(display);
  std::vector<Window> windows;
  get_all_windows(display, root, windows);

  for (Window w : windows) {
    std::string title = get_x11_window_name(display, w);
    if (title.empty()) continue;

    for (const auto& keyword : SHARING_KEYWORDS) {
      if (title.find(keyword) != std::string::npos) {
        DetectionResult r;
        r.type = "browser";
        r.app = "Browser";  // Generic — will be refined by dedup
        r.confidence = "likely";
        r.hint = "Window title: '" + title + "'";
        r.status = "running";
        results.push_back(r);
        break;  // One match per window is enough
      }
    }
  }
#endif

  return results;
}

std::vector<DetectionResult> check_pipewire_screencast() {
  std::vector<DetectionResult> results;

  GError* error = nullptr;
  GDBusConnection* conn = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
  if (!conn) {
    if (error) g_error_free(error);
    return results;
  }

  // Call org.freedesktop.portal.ScreenCast to check for active sessions
  // We try to create a session — if the portal responds, it's available
  // For POC: just check if the interface exists on the bus
  GVariant* reply = g_dbus_connection_call_sync(
      conn,
      "org.freedesktop.portal.Desktop",
      "/org/freedesktop/portal/desktop",
      "org.freedesktop.DBus.Properties",
      "Get",
      g_variant_new("(ss)", "org.freedesktop.portal.ScreenCast", "version"),
      G_VARIANT_TYPE("(v)"),
      G_DBUS_CALL_FLAGS_NONE,
      500,  // 500ms timeout
      nullptr,
      &error);

  if (reply) {
    // ScreenCast portal is available on this system.
    // KNOWN LIMITATION: The portal does not expose other processes' active
    // screen cast sessions — we cannot detect if another app is screen-sharing
    // via PipeWire. This function is a stub for future enhancement.
    // TODO: Explore PipeWire node enumeration (pw-cli list-objects) as an
    // alternative detection method.
    g_variant_unref(reply);
  }
  if (error) g_error_free(error);

  g_object_unref(conn);
  return results;
}

std::vector<DetectionResult> run_all_detections_linux() {
  std::vector<DetectionResult> results;

  // 1. Process scan
  auto proc_results = scan_processes_linux();
  results.insert(results.end(), proc_results.begin(), proc_results.end());

  // 2. Window title scan
  auto title_results = scan_window_titles_linux();

  // 3. Deduplicate: upgrade browser confidence if title matches
  // NOTE: This upgrades the first "potential" browser found, which may not be
  // the one owning the matching window title. Acceptable for POC scope.
  for (auto& title_det : title_results) {
    bool merged = false;
    for (auto& existing : results) {
      if (existing.type == "browser" && existing.confidence == "potential") {
        existing.confidence = "likely";
        existing.hint = title_det.hint;
        merged = true;
        break;
      }
    }
    if (!merged) {
      results.push_back(title_det);
    }
  }

  // 4. PipeWire check (currently a stub — see Known Limitations)
  auto pw_results = check_pipewire_screencast();
  results.insert(results.end(), pw_results.begin(), pw_results.end());

  return results;
}

FlValue* detection_result_to_fl_value(const DetectionResult& result) {
  FlValue* map = fl_value_new_map();
  fl_value_set_string_take(map, "type",
      fl_value_new_string(result.type.c_str()));
  fl_value_set_string_take(map, "app",
      fl_value_new_string(result.app.c_str()));
  fl_value_set_string_take(map, "process",
      fl_value_new_string(result.process.c_str()));
  fl_value_set_string_take(map, "confidence",
      fl_value_new_string(result.confidence.c_str()));
  fl_value_set_string_take(map, "hint",
      fl_value_new_string(result.hint.c_str()));
  fl_value_set_string_take(map, "status",
      fl_value_new_string(result.status.c_str()));
  return map;
}
```

- [ ] **Step 3: Add to CMakeLists**

Modify `linux/runner/CMakeLists.txt:9-13` — add `screen_detect.cc`:

```cmake
add_executable(${BINARY_NAME}
  "main.cc"
  "my_application.cc"
  "screen_detect.cc"
  "${FLUTTER_MANAGED_DIR}/generated_plugin_registrant.cc"
)
```

Modify `linux/CMakeLists.txt:55-56` — add `gio-2.0`:

```cmake
pkg_check_modules(GTK REQUIRED IMPORTED_TARGET gtk+-3.0)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
pkg_check_modules(X11 REQUIRED IMPORTED_TARGET x11)
```

Modify `linux/runner/CMakeLists.txt:23-24` — link `gio-2.0`:

```cmake
target_link_libraries(${BINARY_NAME} PRIVATE flutter)
target_link_libraries(${BINARY_NAME} PRIVATE PkgConfig::GTK)
target_link_libraries(${BINARY_NAME} PRIVATE PkgConfig::GIO)
target_link_libraries(${BINARY_NAME} PRIVATE PkgConfig::X11)
```

- [ ] **Step 4: Build to verify compilation**

Run: `cd /home/nst/FlutterProjects/sismed-poc && flutter build linux 2>&1 | tail -20`
Expected: Build succeeds with no errors related to `screen_detect.cc`

- [ ] **Step 5: Commit**

```bash
git add linux/runner/screen_detect.h linux/runner/screen_detect.cc linux/runner/CMakeLists.txt linux/CMakeLists.txt
git commit -m "feat: add Linux screen share detection module

Process scanning via /proc, X11 window title scanning,
and PipeWire D-Bus check stub."
```

---

## Task 2: Linux Channel Integration

**Files:**
- Modify: `linux/runner/my_application.cc:1-263`

- [ ] **Step 1: Add includes and detection state variables**

At the top of `linux/runner/my_application.cc`, after existing includes (line 8), add:

```cpp
#include "screen_detect.h"
#include <vector>
#include <algorithm>
```

After `static guint focus_timer_id = 0;` (line 22), add:

```cpp
// Screen detection state
static guint detect_timer_id = 0;
static FlEventChannel* detect_event_channel = NULL;
static std::vector<DetectionResult> previous_detections;
static gboolean detection_active = FALSE;
```

- [ ] **Step 2: Add detection timer callback**

Before `method_call_handler` (line 126), add:

```cpp
// Screen detection timer — runs every 2 seconds
static gboolean detect_timer_tick(gpointer data) {
  if (!detection_active || detect_event_channel == NULL) {
    return G_SOURCE_REMOVE;
  }

  auto current = run_all_detections_linux();

  // Build list of new detections (not in previous)
  std::vector<DetectionResult> events;

  for (const auto& det : current) {
    bool found = false;
    for (const auto& prev : previous_detections) {
      if (prev.type == det.type && prev.process == det.process) {
        found = true;
        break;
      }
    }
    if (!found) {
      events.push_back(det);
    }
  }

  // Build list of cleared detections (in previous but not current)
  for (const auto& prev : previous_detections) {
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

  previous_detections = current;

  // Send events via EventChannel
  if (!events.empty()) {
    g_autoptr(FlValue) list = fl_value_new_list();
    for (const auto& ev : events) {
      fl_value_append_take(list, detection_result_to_fl_value(ev));
    }
    fl_event_channel_send(detect_event_channel, list, nullptr, nullptr);
  }

  return G_SOURCE_CONTINUE;
}
```

- [ ] **Step 3: Add detection control method handler**

After the detection timer callback, add:

```cpp
// Screen detection control channel handler
static void detect_method_call_handler(FlMethodChannel* channel,
                                        FlMethodCall* method_call,
                                        gpointer user_data) {
  const gchar* method = fl_method_call_get_name(method_call);

  if (strcmp(method, "startDetection") == 0) {
    if (!detection_active) {
      detection_active = TRUE;
      previous_detections.clear();
      if (detect_timer_id == 0) {
        detect_timer_id = g_timeout_add(2000, detect_timer_tick, NULL);
      }
    }
    g_autoptr(FlMethodResponse) response =
        FL_METHOD_RESPONSE(fl_method_success_response_new(
            fl_value_new_bool(TRUE)));
    fl_method_call_respond(method_call, response, NULL);
  } else if (strcmp(method, "stopDetection") == 0) {
    if (detection_active) {
      detection_active = FALSE;
      if (detect_timer_id != 0) {
        g_source_remove(detect_timer_id);
        detect_timer_id = 0;
      }
      previous_detections.clear();
    }
    g_autoptr(FlMethodResponse) response =
        FL_METHOD_RESPONSE(fl_method_success_response_new(
            fl_value_new_bool(TRUE)));
    fl_method_call_respond(method_call, response, NULL);
  } else {
    g_autoptr(FlMethodResponse) response =
        FL_METHOD_RESPONSE(fl_method_not_implemented_response_new());
    fl_method_call_respond(method_call, response, NULL);
  }
}
```

- [ ] **Step 4: Register channels in `my_application_activate`**

In `my_application_activate`, after the kiosk channel registration (after line 254), add:

```cpp
  // Register screen detection channels
  g_autoptr(FlStandardMethodCodec) detect_codec = fl_standard_method_codec_new();

  // EventChannel for streaming detection events to Dart
  detect_event_channel = fl_event_channel_new(
      fl_engine_get_binary_messenger(fl_view_get_engine(FL_VIEW(view))),
      "com.sismed.screendetect/events",
      FL_METHOD_CODEC(detect_codec));

  // MethodChannel for start/stop control
  FlMethodChannel* detect_control_channel = fl_method_channel_new(
      fl_engine_get_binary_messenger(fl_view_get_engine(FL_VIEW(view))),
      "com.sismed.screendetect/control",
      FL_METHOD_CODEC(detect_codec));
  fl_method_channel_set_method_call_handler(
      detect_control_channel, detect_method_call_handler, NULL, NULL);
```

- [ ] **Step 5: Add cleanup in `my_application_shutdown`**

In `my_application_shutdown` (line 291), before the parent class call, add:

```cpp
  // Clean up detection timer and channel
  if (detect_timer_id != 0) {
    g_source_remove(detect_timer_id);
    detect_timer_id = 0;
  }
  detection_active = FALSE;
  if (detect_event_channel != NULL) {
    g_object_unref(detect_event_channel);
    detect_event_channel = NULL;
  }
  previous_detections.clear();
```

- [ ] **Step 6: Build to verify**

Run: `cd /home/nst/FlutterProjects/sismed-poc && flutter build linux 2>&1 | tail -20`
Expected: Build succeeds

- [ ] **Step 7: Commit**

```bash
git add linux/runner/my_application.cc
git commit -m "feat: wire up screen detection channels on Linux

EventChannel for streaming events, MethodChannel for start/stop,
2-second polling timer with change detection."
```

---

## Task 3: Dart UI — ScreenDetectLog Widget

**Files:**
- Create: `lib/screen_detect_log.dart`
- Modify: `lib/main.dart`

- [ ] **Step 1: Create ScreenDetectLog widget**

Create `lib/screen_detect_log.dart`:

```dart
import 'dart:async';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

class DetectionEntry {
  final String type;
  final String app;
  final String process;
  final String confidence;
  final String hint;
  final String status;
  final String timestamp;

  DetectionEntry({
    required this.type,
    required this.app,
    this.process = '',
    this.confidence = '',
    this.hint = '',
    this.status = '',
    required this.timestamp,
  });

  factory DetectionEntry.fromMap(Map<dynamic, dynamic> map) {
    final now = DateTime.now();
    final ts =
        '${now.hour.toString().padLeft(2, '0')}:${now.minute.toString().padLeft(2, '0')}:${now.second.toString().padLeft(2, '0')}';
    return DetectionEntry(
      type: map['type'] as String? ?? '',
      app: map['app'] as String? ?? '',
      process: map['process'] as String? ?? '',
      confidence: map['confidence'] as String? ?? '',
      hint: map['hint'] as String? ?? '',
      status: map['status'] as String? ?? '',
      timestamp: ts,
    );
  }

  Color get color {
    if (type == 'cleared') return Colors.grey;
    if (type == 'capture_api') return Colors.red;
    if (type == 'process') return Colors.red;
    if (type == 'browser') {
      if (confidence == 'likely') return Colors.orange;
      return Colors.yellow;
    }
    return Colors.white;
  }

  String get displayText {
    if (type == 'cleared') return '$app stopped';
    if (type == 'browser') {
      final suffix = confidence == 'likely' ? '(sharing)' : '(potential)';
      final extra = hint.isNotEmpty ? ' — $hint' : '';
      return '$app $suffix$extra';
    }
    if (type == 'capture_api') return '$app active';
    return '$app running';
  }
}

class ScreenDetectLog extends StatefulWidget {
  const ScreenDetectLog({super.key});

  @override
  State<ScreenDetectLog> createState() => _ScreenDetectLogState();
}

class _ScreenDetectLogState extends State<ScreenDetectLog> {
  static const _eventChannel = EventChannel('com.sismed.screendetect/events');
  static const _controlChannel =
      MethodChannel('com.sismed.screendetect/control');
  static const _maxEntries = 20;

  final List<DetectionEntry> _entries = [];
  StreamSubscription? _subscription;
  String _lastScan = '--:--:--';

  @override
  void initState() {
    super.initState();
    _startDetection();
  }

  Future<void> _startDetection() async {
    try {
      await _controlChannel.invokeMethod('startDetection');
      _subscription = _eventChannel.receiveBroadcastStream().listen(
        (dynamic event) {
          if (event is List) {
            setState(() {
              final now = DateTime.now();
              _lastScan =
                  '${now.hour.toString().padLeft(2, '0')}:${now.minute.toString().padLeft(2, '0')}:${now.second.toString().padLeft(2, '0')}';
              for (final item in event) {
                if (item is Map) {
                  _entries.insert(0, DetectionEntry.fromMap(item));
                  if (_entries.length > _maxEntries) {
                    _entries.removeLast();
                  }
                }
              }
            });
          }
        },
      );
    } catch (e) {
      debugPrint('Screen detection error: $e');
    }
  }

  @override
  void dispose() {
    _subscription?.cancel();
    _controlChannel.invokeMethod('stopDetection').catchError((_) {});
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        const Divider(color: Colors.white24),
        Padding(
          padding: const EdgeInsets.symmetric(horizontal: 24, vertical: 8),
          child: Row(
            children: [
              const Icon(Icons.screen_share, color: Colors.white54, size: 20),
              const SizedBox(width: 8),
              const Text(
                'Screen Detect',
                style: TextStyle(
                  fontSize: 16,
                  fontWeight: FontWeight.bold,
                  color: Colors.white54,
                ),
              ),
              const Spacer(),
              Text(
                'Last scan: $_lastScan',
                style: const TextStyle(fontSize: 12, color: Colors.white38),
              ),
            ],
          ),
        ),
        Expanded(
          child: _entries.isEmpty
              ? const Center(
                  child: Text(
                    'No screen capture detected',
                    style: TextStyle(
                      color: Colors.white24,
                      fontStyle: FontStyle.italic,
                    ),
                  ),
                )
              : ListView.builder(
                  padding: const EdgeInsets.symmetric(horizontal: 24),
                  itemCount: _entries.length,
                  itemBuilder: (context, index) {
                    final entry = _entries[index];
                    return Padding(
                      padding: const EdgeInsets.symmetric(vertical: 2),
                      child: Text(
                        '[${entry.timestamp}] ${entry.displayText}',
                        style: TextStyle(
                          fontSize: 14,
                          fontFamily: 'monospace',
                          color: entry.color,
                        ),
                      ),
                    );
                  },
                ),
        ),
      ],
    );
  }
}
```

- [ ] **Step 2: Integrate into main.dart**

Add import at top of `lib/main.dart` (after line 2):

```dart
import 'screen_detect_log.dart';
```

In `lib/main.dart`, replace the `Expanded` key log widget (lines 166-201) and wrap both logs in a column. Replace the single `Expanded` block with two `Expanded` blocks:

Change the `build` method's `Column` children — replace from `Expanded(` (line 166) to the closing `)` before the `],` (line 201):

```dart
            Expanded(
              child: _keyLog.isEmpty
                  ? const Center(
                      child: Text(
                        'Press any key to see events here...',
                        style: TextStyle(
                          color: Colors.white24,
                          fontStyle: FontStyle.italic,
                        ),
                      ),
                    )
                  : ListView.builder(
                      padding: const EdgeInsets.symmetric(horizontal: 24),
                      itemCount: _keyLog.length,
                      itemBuilder: (context, index) {
                        final entry = _keyLog[index];
                        final isBlocked = entry.contains('BLOCKED');
                        final isExit = entry.contains('EXIT');
                        return Padding(
                          padding: const EdgeInsets.symmetric(vertical: 2),
                          child: Text(
                            entry,
                            style: TextStyle(
                              fontSize: 14,
                              fontFamily: 'monospace',
                              color: isExit
                                  ? Colors.red
                                  : isBlocked
                                      ? Colors.orange
                                      : Colors.green,
                            ),
                          ),
                        );
                      },
                    ),
            ),
            const Expanded(
              child: ScreenDetectLog(),
            ),
```

- [ ] **Step 3: Build and test on Linux**

Run: `cd /home/nst/FlutterProjects/sismed-poc && flutter build linux 2>&1 | tail -20`
Expected: Build succeeds

Run: `cd /home/nst/FlutterProjects/sismed-poc && flutter run -d linux`
Expected: App shows both Key Event Log and Screen Detect sections. Screen Detect shows "No screen capture detected" initially. Opening OBS or a browser should trigger detection entries.

- [ ] **Step 4: Commit**

```bash
git add lib/screen_detect_log.dart lib/main.dart
git commit -m "feat: add screen detection UI widget and integrate into kiosk screen

ScreenDetectLog widget with EventChannel listener, color-coded
detection entries, and last-scan timestamp display."
```

---

## Task 4: Windows Process Scanner

**Files:**
- Create: `windows/runner/screen_detect.h`
- Create: `windows/runner/screen_detect.cpp`
- Modify: `windows/runner/CMakeLists.txt:9-17`

- [ ] **Step 1: Create the header file**

Create `windows/runner/screen_detect.h`:

```cpp
#ifndef SCREEN_DETECT_H_
#define SCREEN_DETECT_H_

#include <windows.h>
#include <flutter/encodable_value.h>
#include <string>
#include <vector>

struct DetectionResult {
  std::string type;       // "process", "browser", "capture_api", "cleared"
  std::string app;        // Human-readable name
  std::string process;    // Process name
  std::string confidence; // "confirmed", "likely", "potential"
  std::string hint;       // Extra info
  std::string status;     // "running", "active"
};

// Scan running processes for known screen sharing/recording apps.
std::vector<DetectionResult> ScanProcessesWindows();

// Scan window titles for screen-sharing keywords.
std::vector<DetectionResult> ScanWindowTitlesWindows();

// Run all detection checks and return combined, deduplicated results.
std::vector<DetectionResult> RunAllDetectionsWindows();

// Convert a DetectionResult to Flutter EncodableValue (map).
flutter::EncodableValue DetectionResultToEncodable(const DetectionResult& result);

#endif  // SCREEN_DETECT_H_
```

- [ ] **Step 2: Implement Windows detection**

Create `windows/runner/screen_detect.cpp`:

```cpp
#include "screen_detect.h"

#include <tlhelp32.h>
#include <psapi.h>
#include <algorithm>
#include <map>
#include <set>

// Known screen sharing/recording processes -> display names
static const std::map<std::string, std::string> KNOWN_APPS = {
    {"zoom.exe", "Zoom"},
    {"teams.exe", "Microsoft Teams"},
    {"webex.exe", "Webex"},
    {"obs64.exe", "OBS Studio"},
    {"obs32.exe", "OBS Studio"},
    {"ShareX.exe", "ShareX"},
    {"Bandicam.exe", "Bandicam"},
    {"anydesk.exe", "AnyDesk"},
    {"teamviewer.exe", "TeamViewer"},
    {"discord.exe", "Discord"},
};

static const std::map<std::string, std::string> BROWSER_APPS = {
    {"chrome.exe", "Chrome"},
    {"msedge.exe", "Edge"},
    {"firefox.exe", "Firefox"},
};

static const std::vector<std::string> SHARING_KEYWORDS = {
    "Sharing your screen",
    "Screen sharing",
    "is sharing your screen",
    "sharing screen",
    "You are presenting",
    "Presenting your screen",
};

// Convert wide string to narrow string
static std::string WideToNarrow(const std::wstring& wide) {
  if (wide.empty()) return "";
  int size = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1,
                                  nullptr, 0, nullptr, nullptr);
  std::string result(size - 1, 0);
  WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1,
                       &result[0], size, nullptr, nullptr);
  return result;
}

std::vector<DetectionResult> ScanProcessesWindows() {
  std::vector<DetectionResult> results;
  std::set<std::string> seen;

  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return results;

  PROCESSENTRY32W pe;
  pe.dwSize = sizeof(pe);

  if (Process32FirstW(snapshot, &pe)) {
    do {
      std::string proc_name = WideToNarrow(pe.szExeFile);

      auto it = KNOWN_APPS.find(proc_name);
      if (it != KNOWN_APPS.end() && seen.find(proc_name) == seen.end()) {
        seen.insert(proc_name);
        DetectionResult r;
        r.type = "process";
        r.app = it->second;
        r.process = proc_name;
        r.confidence = "confirmed";
        r.status = "running";
        results.push_back(r);
        continue;
      }

      auto bit = BROWSER_APPS.find(proc_name);
      if (bit != BROWSER_APPS.end() && seen.find(proc_name) == seen.end()) {
        seen.insert(proc_name);
        DetectionResult r;
        r.type = "browser";
        r.app = bit->second;
        r.process = proc_name;
        r.confidence = "potential";
        r.status = "running";
        results.push_back(r);
      }
    } while (Process32NextW(snapshot, &pe));
  }

  CloseHandle(snapshot);
  return results;
}

// Context for EnumWindows callback
struct EnumContext {
  std::vector<DetectionResult>* results;
};

static BOOL CALLBACK EnumWindowsProc(HWND hwnd, LPARAM lParam) {
  auto* ctx = reinterpret_cast<EnumContext*>(lParam);

  if (!IsWindowVisible(hwnd)) return TRUE;

  wchar_t title[512];
  int len = GetWindowTextW(hwnd, title, 512);
  if (len == 0) return TRUE;

  std::string narrow_title = WideToNarrow(title);

  for (const auto& keyword : SHARING_KEYWORDS) {
    if (narrow_title.find(keyword) != std::string::npos) {
      DetectionResult r;
      r.type = "browser";
      r.app = "Browser";
      r.confidence = "likely";
      r.hint = "Window title: '" + narrow_title + "'";
      r.status = "running";
      ctx->results->push_back(r);
      break;
    }
  }
  return TRUE;
}

std::vector<DetectionResult> ScanWindowTitlesWindows() {
  std::vector<DetectionResult> results;
  EnumContext ctx{&results};
  EnumWindows(EnumWindowsProc, reinterpret_cast<LPARAM>(&ctx));
  return results;
}

std::vector<DetectionResult> RunAllDetectionsWindows() {
  std::vector<DetectionResult> results;

  // 1. Process scan
  auto proc_results = ScanProcessesWindows();
  results.insert(results.end(), proc_results.begin(), proc_results.end());

  // 2. Window title scan
  auto title_results = ScanWindowTitlesWindows();

  // 3. Deduplicate: upgrade browser confidence if title matches
  // NOTE: This upgrades the first "potential" browser found, which may not be
  // the one owning the matching window title. Acceptable for POC scope.
  for (auto& title_det : title_results) {
    bool merged = false;
    for (auto& existing : results) {
      if (existing.type == "browser" && existing.confidence == "potential") {
        existing.confidence = "likely";
        existing.hint = title_det.hint;
        merged = true;
        break;
      }
    }
    if (!merged) {
      results.push_back(title_det);
    }
  }

  return results;
}

flutter::EncodableValue DetectionResultToEncodable(
    const DetectionResult& result) {
  return flutter::EncodableValue(flutter::EncodableMap{
      {flutter::EncodableValue("type"),
       flutter::EncodableValue(result.type)},
      {flutter::EncodableValue("app"),
       flutter::EncodableValue(result.app)},
      {flutter::EncodableValue("process"),
       flutter::EncodableValue(result.process)},
      {flutter::EncodableValue("confidence"),
       flutter::EncodableValue(result.confidence)},
      {flutter::EncodableValue("hint"),
       flutter::EncodableValue(result.hint)},
      {flutter::EncodableValue("status"),
       flutter::EncodableValue(result.status)},
  });
}
```

- [ ] **Step 3: Add to CMakeLists**

Modify `windows/runner/CMakeLists.txt:9-17` — add `screen_detect.cpp`:

```cmake
add_executable(${BINARY_NAME} WIN32
  "flutter_window.cpp"
  "main.cpp"
  "screen_detect.cpp"
  "utils.cpp"
  "win32_window.cpp"
  "${FLUTTER_MANAGED_DIR}/generated_plugin_registrant.cc"
  "Runner.rc"
  "runner.exe.manifest"
)
```

- [ ] **Step 4: Commit**

```bash
git add windows/runner/screen_detect.h windows/runner/screen_detect.cpp windows/runner/CMakeLists.txt
git commit -m "feat: add Windows screen share detection module

Process scanning via CreateToolhelp32Snapshot, window title
scanning via EnumWindows for sharing keywords."
```

---

## Task 5: Windows Channel Integration

**Files:**
- Modify: `windows/runner/flutter_window.h:1-57`
- Modify: `windows/runner/flutter_window.cpp:1-259`

- [ ] **Step 1: Add detection members to header**

In `windows/runner/flutter_window.h`, add includes after line 6:

```cpp
#include <flutter/event_channel.h>
#include <flutter/event_stream_handler_functions.h>
```

Add private members after `void DisableKiosk();` (line 54):

```cpp
  // Screen detection
  std::unique_ptr<flutter::MethodChannel<>> detect_control_channel_;
  std::unique_ptr<flutter::EventChannel<>> detect_event_channel_;
  std::unique_ptr<flutter::EventSink<>> detect_event_sink_;
  static UINT_PTR detect_timer_id_;
  static FlutterWindow* instance_;
  bool detection_active_ = false;
  std::vector<DetectionResult> previous_detections_;

  void StartDetection();
  void StopDetection();
  static void CALLBACK DetectTimerProc(HWND hwnd, UINT msg,
                                        UINT_PTR idEvent, DWORD dwTime);
```

Add include at top (after line 1):

```cpp
#include "screen_detect.h"
```

- [ ] **Step 2: Implement detection methods in flutter_window.cpp**

Add include at top of `windows/runner/flutter_window.cpp` (after line 6):

```cpp
#include "screen_detect.h"
#include <vector>
```

Add static member init after line 12:

```cpp
UINT_PTR FlutterWindow::detect_timer_id_ = 0;
FlutterWindow* FlutterWindow::instance_ = nullptr;
```

Add detection methods before `FlutterWindow::FlutterWindow` (line 140):

```cpp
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
```

- [ ] **Step 3: Register channels in OnCreate**

In `FlutterWindow::OnCreate()`, after the kiosk channel registration (after line 192), add:

```cpp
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
```

- [ ] **Step 4: Add cleanup in destructor**

In `FlutterWindow::~FlutterWindow()` (after line 153), add:

```cpp
  StopDetection();
  instance_ = nullptr;
```

- [ ] **Step 5: Commit**

```bash
git add windows/runner/flutter_window.h windows/runner/flutter_window.cpp
git commit -m "feat: wire up screen detection channels on Windows

EventChannel for streaming events, MethodChannel for start/stop,
2-second polling timer with change detection."
```

---

## Task 6: Manual Integration Test

- [ ] **Step 1: Test on Linux**

Run: `cd /home/nst/FlutterProjects/sismed-poc && flutter run -d linux`

Test cases:
1. App starts → Screen Detect section shows "No screen capture detected"
2. Open Firefox/Chrome → detection shows browser as "potential" (yellow)
3. Start OBS → detection shows "OBS Studio running" (red)
4. Close OBS → detection shows "OBS Studio stopped" (grey)
5. Last scan timestamp updates every ~2 seconds
6. Key event log still works as before

- [ ] **Step 2: Fix any issues found**

Address any runtime errors or display issues.

- [ ] **Step 3: Final commit**

```bash
git add -A
git commit -m "fix: address integration test findings"
```

(Only if changes were needed)
