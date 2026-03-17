# Screen Share Detection POC — Design Spec

**Date:** 2026-03-17
**Status:** Approved
**Project:** sismed-poc (Flutter Kiosk POC)

## Goal

Add passive screen share/capture detection to the existing kiosk POC. Detect when any screen sharing, screen recording, or screen capture activity is happening and display it on-screen in real time. This is for **awareness/audit** — no blocking or prevention.

## Platforms

- Windows 10/11
- Linux (X11 + PipeWire/Wayland where available)

## Approach: Hybrid (Process Scan + Lightweight API Check)

Combines two detection strategies:

1. **Process scanning** (polling every 2s) — enumerate running processes against a known list of screen sharing/recording apps
2. **OS API-level checks** (same 2s cycle) — lightweight queries to detect any app using screen capture APIs, catching unknown tools

## Architecture

```
┌──────────────────────────────────────────────┐
│           Flutter UI Layer (Dart)            │
│  • KioskScreen (existing)                    │
│  • ScreenDetectLog (new widget section)      │
│  • EventChannel("com.sismed.screendetect")   │
└──────────┬───────────────────────────────────┘
           │  Events pushed via EventChannel
   ┌───────┴────────┐
   │                │
┌──▼────────────┐ ┌─▼──────────────────┐
│ Windows Native│ │ Linux Native       │
│ Detection     │ │ Detection          │
├───────────────┤ ├────────────────────┤
│ • Process scan│ │ • /proc scan       │
│ • Window scan│ │ • PipeWire check   │
│ • Title scan │ │ • Title scan       │
│ • Timer-based│ │ • Timer-based      │
│   polling    │ │   polling          │
└───────────────┘ └────────────────────┘
```

### Channel Design

- **EventChannel** `com.sismed.screendetect/events` — native pushes detection events to Dart as a stream
- **MethodChannel** `com.sismed.screendetect/control` — Dart calls `startDetection`/`stopDetection`
- Separate from existing `com.sismed.kiosk` channel — detection is independent of kiosk mode
- Cleanup: `stopDetection` called in widget `dispose()`, native timer and EventChannel stream cleaned up on stop

## Detection Logic

### Process Scanning

Known app list (extensible):

| Category | Windows Processes | Linux Processes |
|----------|------------------|-----------------|
| Conferencing | `zoom.exe`, `teams.exe`, `webex.exe` | `zoom`, `teams`, `webex` |
| Screen Recording | `obs64.exe`, `obs32.exe`, `ShareX.exe`, `Bandicam.exe` | `obs`, `simplescreenrecorder`, `kazam` |
| Remote Desktop | `anydesk.exe`, `teamviewer.exe` | `anydesk`, `teamviewer` |
| Discord | `discord.exe` | `discord`, `Discord` |

### Browser Detection

| Browser | Windows Process | Linux Process |
|---------|----------------|---------------|
| Chrome | `chrome.exe` | `chrome`, `chromium` |
| Firefox | `firefox.exe` | `firefox` |
| Edge | `msedge.exe` | `msedge` |

Browsers use two-tier confidence:

- **"potential"** — browser process is running (always true when open)
- **"likely"** — window title matches screen sharing keywords ("Sharing your screen", "Screen sharing", "is sharing your screen")

Detection strategies:
- **Linux:** Read `/proc/<pid>/cmdline` for capture-related flags; scan window titles via X11
- **Windows:** Check command line via WMI/process query; scan window titles via `EnumWindows`

### OS API-Level Checks

**Windows:**
- Enumerate windows with known screen capture class names (e.g., OBS preview windows, capture overlays)
- Window title scanning via `EnumWindows` for capture-related keywords
- Note: No reliable Win32 API exists to detect if another process is using screen capture APIs passively. Process scanning + window title heuristics are the primary detection on Windows.

**Linux:**
- Query `org.freedesktop.portal.ScreenCast` D-Bus interface for active PipeWire screen cast sessions
- Note: XComposite redirected windows are not useful for detection (compositor redirects all windows by default). PipeWire D-Bus is the primary API-level detection on Linux.

### Deduplication

If process scan AND API check detect the same activity, prefer the more specific process match.

### Change Detection

Native side keeps previous scan state and only pushes events when detections change (new detection or cleared detection). Avoids flooding the UI.

## Event Format

### Process Detection
```json
{
  "type": "process",
  "app": "OBS Studio",
  "process": "obs64.exe",
  "timestamp": "13:45:02",
  "status": "running"
}
```

### API-Level Detection
```json
{
  "type": "capture_api",
  "method": "pipewire_screencast",
  "timestamp": "13:45:02",
  "status": "active"
}
```

### Browser Detection
```json
{
  "type": "browser",
  "app": "Chrome",
  "process": "chrome",
  "confidence": "likely",
  "hint": "Window title: 'You are sharing your screen'",
  "timestamp": "13:45:02",
  "status": "running"
}
```

### Cleared Detection
```json
{
  "type": "cleared",
  "app": "OBS Studio",
  "timestamp": "13:45:10"
}
```

## UI Design

Extends existing `KioskScreen` with a second log section:

```
┌──────────────────────────────────┐
│  🔒 Kiosk Mode Active           │
│                                  │
│  ── Key Events ──                │
│  13:45:01 [BLOCKED] Alt+Tab     │
│  13:45:03 [PASSED]  A           │
│                                  │
│  ── Screen Detect ──             │
│  13:45:02 🔴 OBS Studio running  │
│  13:45:02 🟡 Chrome (potential)  │
│  13:45:04 🔴 PipeWire capture    │
│                                  │
│  Last scan: 13:45:04             │
└──────────────────────────────────┘
```

**Color coding:**
- **Red** — confirmed screen capture app detected
- **Orange** — "likely" browser sharing (window title match confirms sharing)
- **Yellow** — browser with potential screen sharing (process running, unconfirmed)
- **Grey** — detection cleared (app closed / capture stopped)

**Behavior:**
- Max 20 entries, auto-scrolls to latest
- Shows "No screen capture detected" when clean
- "Last scan" timestamp at bottom

## Data Flow

```
Native (2s timer tick)
  → Run process scan
  → Run API-level checks
  → Run browser detection
  → Deduplicate results
  → Compare with previous scan (only emit changes)
  → Push event list via EventChannel sink

Dart (stream listener)
  → Receive detection events
  → Update UI state (add/remove from log)
  → Render ScreenDetectLog widget
```

## Graceful Degradation

- If PipeWire D-Bus interface not available → skip, rely on process scan
- If window title scan returns no results → not an error, just no matches
- Detection always works at minimum via process scanning

## File Changes

| File | Change |
|------|--------|
| `lib/screen_detect_log.dart` | **New** — widget for detection log display |
| `lib/main.dart` | **Modified** — add EventChannel listener, integrate ScreenDetectLog |
| `windows/runner/screen_detect.cpp` | **New** — Windows detection logic |
| `windows/runner/screen_detect.h` | **New** — Windows detection header |
| `linux/runner/screen_detect.cc` | **New** — Linux detection logic |
| `linux/runner/screen_detect.h` | **New** — Linux detection header |
| `windows/runner/flutter_window.cpp` | **Modified** — register channels, wire up detection |
| `linux/runner/my_application.cc` | **Modified** — register channels, wire up detection |
| `windows/runner/CMakeLists.txt` | **Modified** — add new source files |
| `linux/runner/CMakeLists.txt` | **Modified** — add new source files |
