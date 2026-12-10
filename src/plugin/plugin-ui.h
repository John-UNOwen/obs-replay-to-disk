/* plugin-ui.h — UI bridge for the Qt dialog/dock (handoff 6 WP5).
 *
 * The worker owns all OBS objects (D5) and never calls obs_frontend_*. The
 * dialog and the dock therefore work through these functions: they read and
 * write the plugin's settings, resolve the OBS recording path (OBS 33 has no
 * obs_frontend_get_recording_directory — this is the WP3 resolver the
 * autostart and selftest paths use), and enqueue engine commands. All of
 * them must be called on the UI thread.
 * License: GPL-2.0-or-later.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "plugin/settings.h"

/* Canonical libobs handle name (obs-defs.h declares the same typedef; all
 * users of this header include obs-module.h first, an identical typedef is
 * fine in C and C++). */
typedef struct obs_source obs_source_t;

#ifdef __cplusplus
extern "C" {
#endif

/* Copy the plugin's current settings as saved (a buffer_dir/output_dir of
 * "" means "the OBS recording path", 5.8/D12). */
void rr_plugin_get_settings(struct rr_config *out);

/* Clamp cfg and persist it via rr_settings_save (5.8; settings.c does the
 * clamping through core/settings-clamp). Updates the plugin's copy so
 * autostart and the toggle hotkey use the new values and so the next start
 * resolves the folders again. Returns false on write failure. */
bool rr_plugin_set_settings(const struct rr_config *cfg);

/* The folders a start with cfg would actually use (empty fields resolved
 * from the OBS recording path). Used for the greyed default text and the
 * buffer-folder validation, so both match the engine exactly. */
void rr_plugin_effective_dirs(const struct rr_config *cfg, char *buffer_dir, size_t buffer_sz, char *output_dir,
			      size_t output_sz);

/* Why rr_plugin_start() did or did not queue a start. The recording refusal is
 * returned, not only logged, so the start button and the toggle hotkey can
 * show it where the user acted. */
enum rr_start_result {
	RR_START_QUEUED = 0,
	RR_START_REFUSED_RECORDING = 1,
};

/* Enqueue START with a snapshot of the current settings whose folders are
 * resolved here, on the UI thread (5.4: the worker never resolves them).
 * rr_plugin_stop/save only enqueue; state rules are the engine's (5.3).
 * rr_plugin_wait_off mirrors rr_engine_wait_off. */
enum rr_start_result rr_plugin_start(void);
void rr_plugin_stop(void);
void rr_plugin_save(void);
bool rr_plugin_wait_off(uint32_t timeout_ms);

/* UI install/teardown (handoff 6 WP5 steps 2-3). Defined by the Qt sources
 * under src/ui/, which build only when ENABLE_QT is on (RR_UI defined);
 * call them only under #ifdef RR_UI. They run on the UI thread at module
 * load/unload. */
void rr_settings_dialog_install(void);
void rr_settings_dialog_uninstall(void);
void rr_status_dock_install(void);
void rr_status_dock_uninstall(void);

/* Process watcher (src/ui/process-watch.cpp, RR_UI): a 2 s UI-thread timer
 * for watch_follow / watch_autostart. install runs at module load, uninstall
 * at unload, refresh after rr_plugin_set_settings. The enumeration walks
 * every scene and group for window_capture/game_capture sources (uuid +
 * "Scene/Group/Name") for the dialog picker. All UI thread. */
void rr_process_watch_install(void);
void rr_process_watch_uninstall(void);
void rr_process_watch_refresh(void);
void rr_process_watch_pin_source(obs_source_t *src, const char *uuid); /* selftest only */
void rr_process_watch_enum_capture_sources(void (*cb)(void *data, const char *uuid, const char *display), void *data);
bool rr_process_watch_selftest_group_probe(void); /* selftest only */

/* Number of process names a raw watch list parses to (comma separated, base
 * name, ".exe" optional, case folded). The dialog refuses an enabled watcher
 * toggle when this is 0, using the same parse as the watcher's own scan. */
int rr_process_watch_name_count(const char *raw);

/* Output gating (src/ui/outputs-gate.cpp, RR_UI): while the buffer runs, OBS's
 * stream/record/replay buttons stay disabled unless that output is running.
 * install/uninstall run at module load/unload, the probe is selftest only. */
void rr_outputs_gate_install(void);
void rr_outputs_gate_uninstall(void);
bool rr_outputs_gate_debug_enabled(bool *stream, bool *record, bool *replay);

/* Show msg as an extra line in the status dock for 8 s (UI thread). */
void rr_status_dock_flash(const char *msg);

/* The open settings dialog shows a refused start in its error line for 8 s;
 * true when it was visible. Otherwise rr_ui_start_refused raises a Windows
 * notification from the OBS tray icon. UI thread. */
bool rr_settings_dialog_notice(const char *msg);
void rr_ui_start_refused(const char *msg);

#ifdef __cplusplus
}
#endif
