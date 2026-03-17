#include "screen_detect.h"

#include <tlhelp32.h>
#include <psapi.h>
#include <algorithm>
#include <map>
#include <set>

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
    "is sharing a tab",
    "is sharing a window",
    "is sharing your entire screen",
};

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

struct EnumContext {
  std::vector<DetectionResult>* results;
};

// Identify browser by getting the process name from window's PID
static std::string IdentifyBrowserFromWindow(HWND hwnd) {
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid == 0) return "";

  HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!proc) return "";

  wchar_t exe_path[MAX_PATH];
  DWORD size = MAX_PATH;
  std::string result;
  if (QueryFullProcessImageNameW(proc, 0, exe_path, &size)) {
    std::string exe = WideToNarrow(exe_path);
    // Extract filename from full path
    auto pos = exe.find_last_of("\\/");
    std::string filename = (pos != std::string::npos) ? exe.substr(pos + 1) : exe;
    auto it = BROWSER_APPS.find(filename);
    if (it != BROWSER_APPS.end()) result = it->second;
  }
  CloseHandle(proc);
  return result;
}

static BOOL CALLBACK EnumWindowsProc(HWND hwnd, LPARAM lParam) {
  auto* ctx = reinterpret_cast<EnumContext*>(lParam);

  if (!IsWindowVisible(hwnd)) return TRUE;

  wchar_t title[512];
  int len = GetWindowTextW(hwnd, title, 512);
  if (len == 0) return TRUE;

  std::string narrow_title = WideToNarrow(title);

  for (const auto& keyword : SHARING_KEYWORDS) {
    if (narrow_title.find(keyword) != std::string::npos) {
      // Identify which browser owns this window
      std::string browser = IdentifyBrowserFromWindow(hwnd);
      if (browser.empty()) browser = "Browser (unknown)";

      DetectionResult r;
      r.type = "browser";
      r.app = browser;
      r.confidence = "likely";
      r.hint = "Window: '" + narrow_title + "'";
      r.status = "sharing";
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

  auto proc_results = ScanProcessesWindows();
  results.insert(results.end(), proc_results.begin(), proc_results.end());

  auto title_results = ScanWindowTitlesWindows();

  // Merge by matching browser name — if Chrome process is "potential" and
  // Chrome window title confirms sharing, upgrade to "likely"
  for (auto& title_det : title_results) {
    bool merged = false;
    for (auto& existing : results) {
      if (existing.type == "browser" && existing.app == title_det.app) {
        existing.confidence = "likely";
        existing.hint = title_det.hint;
        existing.status = "sharing";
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
