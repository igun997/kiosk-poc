import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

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
  bool _kioskEnabled = false;
  String _status = 'Initializing...';

  @override
  void initState() {
    super.initState();
    _enableKiosk();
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
    if (event is KeyDownEvent &&
        event.logicalKey == LogicalKeyboardKey.keyC &&
        _kioskEnabled) {
      _disableKioskAndExit();
      return KeyEventResult.handled;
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
        child: Center(
          child: Column(
            mainAxisAlignment: MainAxisAlignment.center,
            children: [
              Icon(
                _kioskEnabled ? Icons.lock : Icons.lock_open,
                size: 80,
                color: _kioskEnabled ? Colors.green : Colors.red,
              ),
              const SizedBox(height: 24),
              Text(
                _status,
                style: const TextStyle(
                  fontSize: 32,
                  fontWeight: FontWeight.bold,
                  color: Colors.white,
                ),
              ),
              const SizedBox(height: 16),
              Text(
                _kioskEnabled
                    ? 'Alt+Tab, Alt+F4, and Win key are blocked.\nPress C to exit kiosk mode.'
                    : 'Kiosk mode is not active.',
                textAlign: TextAlign.center,
                style: const TextStyle(
                  fontSize: 18,
                  color: Colors.white70,
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}
