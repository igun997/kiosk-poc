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

std::vector<DetectionResult> ScanProcessesWindows();
std::vector<DetectionResult> ScanWindowTitlesWindows();
std::vector<DetectionResult> RunAllDetectionsWindows();
flutter::EncodableValue DetectionResultToEncodable(const DetectionResult& result);

#endif  // SCREEN_DETECT_H_
