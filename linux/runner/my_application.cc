#include "my_application.h"

#include <flutter_linux/flutter_linux.h>
#ifdef GDK_WINDOWING_X11
#include <gdk/gdkx.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#endif

#include "flutter/generated_plugin_registrant.h"
#include "screen_detect.h"
#include <vector>

struct _MyApplication {
  GtkApplication parent_instance;
  char** dart_entrypoint_arguments;
};

G_DEFINE_TYPE(MyApplication, my_application, GTK_TYPE_APPLICATION)

// Kiosk state — default TRUE so delete-event is blocked from the start
static gboolean kiosk_enabled = TRUE;
static GtkWindow* kiosk_window = NULL;
static guint focus_timer_id = 0;

// Screen detection state
static guint detect_timer_id = 0;
static FlEventChannel* detect_event_channel = NULL;
static std::vector<DetectionResult> previous_detections;
static gboolean detection_active = FALSE;

// Block window close (Alt+F4 sends delete-event via WM)
static gboolean on_delete_event(GtkWidget* widget, GdkEvent* event,
                                 gpointer data) {
  if (!kiosk_enabled) {
    return FALSE;
  }
  g_message("Kiosk: blocked close attempt");
  return TRUE;
}

// Focus guard timer — runs every 100ms to ensure our window stays focused
static gboolean focus_guard_tick(gpointer data) {
  if (!kiosk_enabled || kiosk_window == NULL) {
    return G_SOURCE_REMOVE;
  }

  GtkWidget* widget = GTK_WIDGET(kiosk_window);
  if (!gtk_widget_get_visible(widget)) {
    return G_SOURCE_CONTINUE;
  }

#ifdef GDK_WINDOWING_X11
  GdkWindow* gdk_win = gtk_widget_get_window(widget);
  if (gdk_win != NULL) {
    Display* display = gdk_x11_get_default_xdisplay();
    Window xwindow = gdk_x11_window_get_xid(gdk_win);

    // Check if our window has focus
    Window focused_window;
    int revert_to;
    XGetInputFocus(display, &focused_window, &revert_to);

    if (focused_window != xwindow) {
      // Reclaim focus and raise window
      gtk_window_present(kiosk_window);
      XSetInputFocus(display, xwindow, RevertToParent, CurrentTime);
      XRaiseWindow(display, xwindow);
      XFlush(display);
      g_message("Kiosk: reclaimed focus");
    }
  }
#endif

  return G_SOURCE_CONTINUE;
}

// Idle callback to reclaim focus
static gboolean reclaim_focus_idle(gpointer data) {
  if (!kiosk_enabled || kiosk_window == NULL) {
    return G_SOURCE_REMOVE;
  }
#ifdef GDK_WINDOWING_X11
  GdkWindow* gdk_win = gtk_widget_get_window(GTK_WIDGET(kiosk_window));
  if (gdk_win != NULL) {
    Display* display = gdk_x11_get_default_xdisplay();
    Window xwindow = gdk_x11_window_get_xid(gdk_win);
    gtk_window_present(kiosk_window);
    XSetInputFocus(display, xwindow, RevertToParent, CurrentTime);
    XRaiseWindow(display, xwindow);
    XFlush(display);
  }
#endif
  return G_SOURCE_REMOVE;
}

// Focus-out event handler — immediately try to reclaim focus
static gboolean on_focus_out(GtkWidget* widget, GdkEventFocus* event,
                              gpointer data) {
  if (!kiosk_enabled) {
    return FALSE;
  }
  g_idle_add(reclaim_focus_idle, NULL);
  return FALSE;
}

// GDK key filter — block hotkeys that reach us
static GdkFilterReturn kiosk_key_filter(GdkXEvent* xevent,
                                         GdkEvent* event,
                                         gpointer data) {
#ifdef GDK_WINDOWING_X11
  XEvent* xe = (XEvent*)xevent;
  if (xe->type == KeyPress || xe->type == KeyRelease) {
    XKeyEvent* key_event = (XKeyEvent*)xe;
    KeySym keysym = XLookupKeysym(key_event, 0);

    // Block Alt+Tab
    if (keysym == XK_Tab && (key_event->state & Mod1Mask)) {
      return GDK_FILTER_REMOVE;
    }
    // Block Alt+F4
    if (keysym == XK_F4 && (key_event->state & Mod1Mask)) {
      return GDK_FILTER_REMOVE;
    }
    // Block Super/Win key
    if (keysym == XK_Super_L || keysym == XK_Super_R) {
      return GDK_FILTER_REMOVE;
    }
  }
#endif
  return GDK_FILTER_CONTINUE;
}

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

// Platform channel method call handler
static void method_call_handler(FlMethodChannel* channel,
                                 FlMethodCall* method_call,
                                 gpointer user_data) {
  const gchar* method = fl_method_call_get_name(method_call);

  if (strcmp(method, "enableKiosk") == 0) {
    if (kiosk_window != NULL) {
      gtk_window_fullscreen(kiosk_window);
      gtk_window_set_keep_above(kiosk_window, TRUE);

      GdkWindow* gdk_win =
          gtk_widget_get_window(GTK_WIDGET(kiosk_window));
      if (gdk_win != NULL) {
        gdk_window_add_filter(gdk_win, kiosk_key_filter, NULL);

#ifdef GDK_WINDOWING_X11
        Display* display = gdk_x11_get_default_xdisplay();
        Window xwindow = gdk_x11_window_get_xid(gdk_win);
        XGrabKeyboard(display, xwindow, True,
                       GrabModeAsync, GrabModeAsync, CurrentTime);
#endif
      }

      // Start focus guard timer (every 100ms)
      if (focus_timer_id == 0) {
        focus_timer_id = g_timeout_add(100, focus_guard_tick, NULL);
      }

      kiosk_enabled = TRUE;
    }
    g_autoptr(FlMethodResponse) response =
        FL_METHOD_RESPONSE(fl_method_success_response_new(
            fl_value_new_bool(TRUE)));
    fl_method_call_respond(method_call, response, NULL);
  } else if (strcmp(method, "disableKiosk") == 0) {
    if (kiosk_window != NULL && kiosk_enabled) {
      // Stop focus guard
      if (focus_timer_id != 0) {
        g_source_remove(focus_timer_id);
        focus_timer_id = 0;
      }

      GdkWindow* gdk_win =
          gtk_widget_get_window(GTK_WIDGET(kiosk_window));
      if (gdk_win != NULL) {
#ifdef GDK_WINDOWING_X11
        Display* display = gdk_x11_get_default_xdisplay();
        XUngrabKeyboard(display, CurrentTime);
#endif
        gdk_window_remove_filter(gdk_win, kiosk_key_filter, NULL);
      }
      gtk_window_set_keep_above(kiosk_window, FALSE);
      gtk_window_unfullscreen(kiosk_window);
      kiosk_enabled = FALSE;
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

// Called when first Flutter frame received.
static void first_frame_cb(MyApplication* self, FlView* view) {
  gtk_widget_show(gtk_widget_get_toplevel(GTK_WIDGET(view)));
}

// Implements GApplication::activate.
static void my_application_activate(GApplication* application) {
  MyApplication* self = MY_APPLICATION(application);
  GtkWindow* window =
      GTK_WINDOW(gtk_application_window_new(GTK_APPLICATION(application)));

  // Store window reference for kiosk mode
  kiosk_window = window;

  // Block window close via delete-event (Alt+F4 from WM)
  g_signal_connect(window, "delete-event", G_CALLBACK(on_delete_event), NULL);

  // Focus guard: reclaim focus immediately when lost
  g_signal_connect(window, "focus-out-event", G_CALLBACK(on_focus_out), NULL);

  gboolean use_header_bar = TRUE;
#ifdef GDK_WINDOWING_X11
  GdkScreen* screen = gtk_window_get_screen(window);
  if (GDK_IS_X11_SCREEN(screen)) {
    const gchar* wm_name = gdk_x11_screen_get_window_manager_name(screen);
    if (g_strcmp0(wm_name, "GNOME Shell") != 0) {
      use_header_bar = FALSE;
    }
  }
#endif
  if (use_header_bar) {
    GtkHeaderBar* header_bar = GTK_HEADER_BAR(gtk_header_bar_new());
    gtk_widget_show(GTK_WIDGET(header_bar));
    gtk_header_bar_set_title(header_bar, "sismed_poc");
    gtk_header_bar_set_show_close_button(header_bar, TRUE);
    gtk_window_set_titlebar(window, GTK_WIDGET(header_bar));
  } else {
    gtk_window_set_title(window, "sismed_poc");
  }

  gtk_window_set_default_size(window, 1280, 720);

  g_autoptr(FlDartProject) project = fl_dart_project_new();
  fl_dart_project_set_dart_entrypoint_arguments(
      project, self->dart_entrypoint_arguments);

  FlView* view = fl_view_new(project);
  GdkRGBA background_color;
  gdk_rgba_parse(&background_color, "#000000");
  fl_view_set_background_color(view, &background_color);
  gtk_widget_show(GTK_WIDGET(view));
  gtk_container_add(GTK_CONTAINER(window), GTK_WIDGET(view));

  // Register kiosk platform channel
  g_autoptr(FlStandardMethodCodec) codec = fl_standard_method_codec_new();
  FlMethodChannel* kiosk_channel = fl_method_channel_new(
      fl_engine_get_binary_messenger(
          fl_view_get_engine(FL_VIEW(view))),
      "com.sismed.kiosk",
      FL_METHOD_CODEC(codec));
  fl_method_channel_set_method_call_handler(
      kiosk_channel, method_call_handler, NULL, NULL);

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

  g_signal_connect_swapped(view, "first-frame", G_CALLBACK(first_frame_cb),
                           self);
  gtk_widget_realize(GTK_WIDGET(view));

  fl_register_plugins(FL_PLUGIN_REGISTRY(view));

  gtk_widget_grab_focus(GTK_WIDGET(view));
}

// Implements GApplication::local_command_line.
static gboolean my_application_local_command_line(GApplication* application,
                                                  gchar*** arguments,
                                                  int* exit_status) {
  MyApplication* self = MY_APPLICATION(application);
  self->dart_entrypoint_arguments = g_strdupv(*arguments + 1);

  g_autoptr(GError) error = nullptr;
  if (!g_application_register(application, nullptr, &error)) {
    g_warning("Failed to register: %s", error->message);
    *exit_status = 1;
    return TRUE;
  }

  g_application_activate(application);
  *exit_status = 0;

  return TRUE;
}

// Implements GApplication::startup.
static void my_application_startup(GApplication* application) {
  G_APPLICATION_CLASS(my_application_parent_class)->startup(application);
}

// Implements GApplication::shutdown.
static void my_application_shutdown(GApplication* application) {
  if (focus_timer_id != 0) {
    g_source_remove(focus_timer_id);
    focus_timer_id = 0;
  }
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
  G_APPLICATION_CLASS(my_application_parent_class)->shutdown(application);
}

// Implements GObject::dispose.
static void my_application_dispose(GObject* object) {
  MyApplication* self = MY_APPLICATION(object);
  g_clear_pointer(&self->dart_entrypoint_arguments, g_strfreev);
  G_OBJECT_CLASS(my_application_parent_class)->dispose(object);
}

static void my_application_class_init(MyApplicationClass* klass) {
  G_APPLICATION_CLASS(klass)->activate = my_application_activate;
  G_APPLICATION_CLASS(klass)->local_command_line =
      my_application_local_command_line;
  G_APPLICATION_CLASS(klass)->startup = my_application_startup;
  G_APPLICATION_CLASS(klass)->shutdown = my_application_shutdown;
  G_OBJECT_CLASS(klass)->dispose = my_application_dispose;
}

static void my_application_init(MyApplication* self) {}

MyApplication* my_application_new() {
  g_set_prgname(APPLICATION_ID);

  return MY_APPLICATION(g_object_new(my_application_get_type(),
                                     "application-id", APPLICATION_ID, "flags",
                                     G_APPLICATION_NON_UNIQUE, nullptr));
}
