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
std::vector<DetectionResult> scan_processes_linux();

// Scan X11 window titles for screen-sharing keywords.
std::vector<DetectionResult> scan_window_titles_linux();

// Check PipeWire ScreenCast D-Bus for active sessions.
std::vector<DetectionResult> check_pipewire_screencast();

// Run all detection checks and return combined, deduplicated results.
std::vector<DetectionResult> run_all_detections_linux();

// Convert a DetectionResult to an FlValue (map) for sending via EventChannel.
FlValue* detection_result_to_fl_value(const DetectionResult& result);

#endif  // SCREEN_DETECT_H_
