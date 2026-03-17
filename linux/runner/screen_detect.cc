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

// Known screen sharing/recording processes -> display names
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

// Browser processes -> display names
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
    "is sharing a tab",
    "is sharing a window",
    "is sharing your entire screen",
};

// Map X11 WM_CLASS instance names to browser display names
static const std::map<std::string, std::string> WM_CLASS_TO_BROWSER = {
    {"google-chrome", "Chrome"},
    {"Google-chrome", "Chrome"},
    {"chromium", "Chromium"},
    {"Chromium", "Chromium"},
    {"chromium-browser", "Chromium"},
    {"firefox", "Firefox"},
    {"Firefox", "Firefox"},
    {"Navigator", "Firefox"},
    {"microsoft-edge", "Edge"},
    {"Microsoft-edge", "Edge"},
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
    if (entry->d_type != DT_DIR) continue;
    bool is_pid = true;
    for (const char* c = entry->d_name; *c; ++c) {
      if (*c < '0' || *c > '9') { is_pid = false; break; }
    }
    if (!is_pid) continue;

    std::string pid_dir = std::string("/proc/") + entry->d_name;
    std::string proc_name = read_proc_comm(pid_dir);
    if (proc_name.empty()) continue;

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
static std::string get_x11_window_name(Display* display, Window window) {
  char* name = nullptr;
  if (XFetchName(display, window, &name) && name) {
    std::string result(name);
    XFree(name);
    return result;
  }
  return "";
}

// Get WM_CLASS for a window — returns the instance name (first string)
// and class name (second string) which identify the application
static std::pair<std::string, std::string> get_x11_wm_class(
    Display* display, Window window) {
  XClassHint class_hint;
  if (XGetClassHint(display, window, &class_hint)) {
    std::string instance = class_hint.res_name ? class_hint.res_name : "";
    std::string cls = class_hint.res_class ? class_hint.res_class : "";
    if (class_hint.res_name) XFree(class_hint.res_name);
    if (class_hint.res_class) XFree(class_hint.res_class);
    return {instance, cls};
  }
  return {"", ""};
}

// Identify which browser owns a window using WM_CLASS
static std::string identify_browser_from_wm_class(
    Display* display, Window window) {
  auto [instance, cls] = get_x11_wm_class(display, window);

  // Check instance name first (more specific)
  auto it = WM_CLASS_TO_BROWSER.find(instance);
  if (it != WM_CLASS_TO_BROWSER.end()) return it->second;

  // Check class name
  it = WM_CLASS_TO_BROWSER.find(cls);
  if (it != WM_CLASS_TO_BROWSER.end()) return it->second;

  return "";
}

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

  // Track which browsers we've already matched to avoid duplicates
  std::set<std::string> matched_browsers;

  for (Window w : windows) {
    std::string title = get_x11_window_name(display, w);
    if (title.empty()) continue;

    for (const auto& keyword : SHARING_KEYWORDS) {
      if (title.find(keyword) != std::string::npos) {
        // Use WM_CLASS to identify exactly which browser is sharing
        std::string browser = identify_browser_from_wm_class(display, w);
        if (browser.empty()) browser = "Browser (unknown)";

        // Only report each browser once
        if (matched_browsers.find(browser) != matched_browsers.end()) break;
        matched_browsers.insert(browser);

        DetectionResult r;
        r.type = "browser";
        r.app = browser;
        r.confidence = "likely";
        r.hint = "Window: '" + title + "'";
        r.status = "sharing";
        results.push_back(r);
        break;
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

  GVariant* reply = g_dbus_connection_call_sync(
      conn,
      "org.freedesktop.portal.Desktop",
      "/org/freedesktop/portal/desktop",
      "org.freedesktop.DBus.Properties",
      "Get",
      g_variant_new("(ss)", "org.freedesktop.portal.ScreenCast", "version"),
      G_VARIANT_TYPE("(v)"),
      G_DBUS_CALL_FLAGS_NONE,
      500,
      nullptr,
      &error);

  if (reply) {
    // KNOWN LIMITATION: The portal does not expose other processes' active
    // screen cast sessions. This function is a stub for future enhancement.
    // TODO: Explore PipeWire node enumeration as an alternative.
    g_variant_unref(reply);
  }
  if (error) g_error_free(error);

  g_object_unref(conn);
  return results;
}

std::vector<DetectionResult> run_all_detections_linux() {
  std::vector<DetectionResult> results;

  auto proc_results = scan_processes_linux();
  results.insert(results.end(), proc_results.begin(), proc_results.end());

  auto title_results = scan_window_titles_linux();

  // Merge title results with process results by matching browser name.
  // If Chrome is detected as "potential" from process scan and "likely" from
  // title scan, upgrade the process entry to "likely" with the sharing hint.
  for (auto& title_det : title_results) {
    bool merged = false;
    for (auto& existing : results) {
      if (existing.type == "browser" && existing.app == title_det.app) {
        // Exact browser match — upgrade confidence
        existing.confidence = "likely";
        existing.hint = title_det.hint;
        existing.status = "sharing";
        merged = true;
        break;
      }
    }
    if (!merged) {
      // Title detected a browser we didn't find in process scan
      results.push_back(title_det);
    }
  }

  // PipeWire check (currently a stub)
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
