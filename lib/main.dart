import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'screen_detect_log.dart';

void main() {
  WidgetsFlutterBinding.ensureInitialized();
  runApp(const KioskApp());
}

class KioskApp extends StatelessWidget {
  const KioskApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'Sismed POC - Kiosk',
      debugShowCheckedModeBanner: false,
      theme: ThemeData.dark(useMaterial3: true),
      home: const KioskScreen(),
    );
  }
}

class KioskScreen extends StatefulWidget {
  const KioskScreen({super.key});

  @override
  State<KioskScreen> createState() => _KioskScreenState();
}

class _KioskScreenState extends State<KioskScreen> {
  static const _channel = MethodChannel('com.sismed.kiosk');
  static const _maxLogEntries = 20;
  bool _kioskEnabled = false;
  String _status = 'Initializing...';
  final List<String> _keyLog = [];

  @override
  void initState() {
    super.initState();
    _enableKiosk();
  }

  void _addKeyLog(String entry) {
    setState(() {
      final now = DateTime.now();
      final timestamp =
          '${now.hour.toString().padLeft(2, '0')}:${now.minute.toString().padLeft(2, '0')}:${now.second.toString().padLeft(2, '0')}';
      _keyLog.insert(0, '[$timestamp] $entry');
      if (_keyLog.length > _maxLogEntries) {
        _keyLog.removeLast();
      }
    });
  }

  Future<void> _enableKiosk() async {
    try {
      await _channel.invokeMethod('enableKiosk');
      setState(() {
        _kioskEnabled = true;
        _status = 'KIOSK MODE ACTIVE';
      });
    } catch (e) {
      setState(() {
        _status = 'Failed to enable kiosk: $e';
      });
    }
  }

  Future<void> _disableKioskAndExit() async {
    try {
      await _channel.invokeMethod('disableKiosk');
    } catch (e) {
      debugPrint('Error disabling kiosk: $e');
    }
    SystemNavigator.pop();
  }

  KeyEventResult _handleKeyEvent(FocusNode node, KeyEvent event) {
    if (event is KeyDownEvent) {
      final keyLabel = event.logicalKey.keyLabel;
      final isCtrl = HardwareKeyboard.instance.isControlPressed;
      final isAlt = HardwareKeyboard.instance.isAltPressed;
      final isShift = HardwareKeyboard.instance.isShiftPressed;
      final isMeta = HardwareKeyboard.instance.isMetaPressed;

      final modifiers = [
        if (isCtrl) 'Ctrl',
        if (isAlt) 'Alt',
        if (isShift) 'Shift',
        if (isMeta) 'Super',
      ].join('+');

      final combo =
          modifiers.isNotEmpty ? '$modifiers + $keyLabel' : keyLabel;

      if (event.logicalKey == LogicalKeyboardKey.keyC && _kioskEnabled) {
        _addKeyLog('$combo → EXIT KIOSK');
        _disableKioskAndExit();
        return KeyEventResult.handled;
      }

      _addKeyLog('$combo → passed to Flutter');
    }
    return KeyEventResult.ignored;
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      backgroundColor: Colors.black,
      body: Focus(
        autofocus: true,
        onKeyEvent: _handleKeyEvent,
        child: Column(
          children: [
            const SizedBox(height: 60),
            Icon(
              _kioskEnabled ? Icons.lock : Icons.lock_open,
              size: 60,
              color: _kioskEnabled ? Colors.green : Colors.red,
            ),
            const SizedBox(height: 16),
            Text(
              _status,
              style: const TextStyle(
                fontSize: 28,
                fontWeight: FontWeight.bold,
                color: Colors.white,
              ),
            ),
            const SizedBox(height: 8),
            Text(
              _kioskEnabled
                  ? 'Alt+Tab, Alt+F4, and Win key are blocked.\nPress C to exit kiosk mode.'
                  : 'Kiosk mode is not active.',
              textAlign: TextAlign.center,
              style: const TextStyle(fontSize: 16, color: Colors.white70),
            ),
            const SizedBox(height: 24),
            const Divider(color: Colors.white24),
            Padding(
              padding: const EdgeInsets.symmetric(horizontal: 24, vertical: 8),
              child: Row(
                children: [
                  const Icon(Icons.keyboard, color: Colors.white54, size: 20),
                  const SizedBox(width: 8),
                  const Text(
                    'Key Event Log',
                    style: TextStyle(
                      fontSize: 16,
                      fontWeight: FontWeight.bold,
                      color: Colors.white54,
                    ),
                  ),
                  const Spacer(),
                  Text(
                    '${_keyLog.length} events',
                    style: const TextStyle(
                      fontSize: 12,
                      color: Colors.white38,
                    ),
                  ),
                ],
              ),
            ),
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
          ],
        ),
      ),
    );
  }
}
