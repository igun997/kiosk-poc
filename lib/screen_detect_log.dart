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
      if (status == 'sharing' || confidence == 'likely') {
        final extra = hint.isNotEmpty ? ' — $hint' : '';
        return '$app SHARING SCREEN$extra';
      }
      return '$app running (not sharing)';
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
