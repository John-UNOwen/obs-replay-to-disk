/* engine.h — buffer engine interface (handoff 5.10; states 5.3).
 * All functions are called from the UI thread, are thread-safe and return at
 * once; the worker thread owns the encoders, the output, the ledger (D5).
 * Once rr_engine_shutdown begins, every entry point here is a no-op until the
 * DLL unmaps: OBS 33 has no proc_handler_remove, so the global
 * rolling_replay_save proc stays callable through the final unload window and
 * must not reach the engine state after shutdown started.
 * License: GPL-2.0-or-later.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "plugin/settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/* States (handoff 5.3). SAVING is entered by the save flow (5.6) only; a
 * SAVE accepted in any other state is logged and ignored (5.3). */
enum rr_state {
	RR_STATE_OFF = 0,
	RR_STATE_STARTING,
	RR_STATE_BUFFERING,
	RR_STATE_SAVING,
	RR_STATE_STOPPING,
};

struct rr_status {
	int state;
	double buffered_sec;
	int64_t buffer_bytes;
	char last_saved[512];
	char last_error[256];
	/* True while the buffer holds closed footage a save could select (the
	 * first segment has closed). The UI keeps Save unavailable until then;
	 * "since last save" is the engine's answer, not this gate. */
	bool can_save;
};

void rr_engine_init(void);                         /* starts the worker */
void rr_engine_shutdown(void);                     /* QUIT + join, bounded */
void rr_engine_start(const struct rr_config *cfg); /* cfg is copied */
void rr_engine_stop(void);
void rr_engine_save(void);
bool rr_engine_wait_off(uint32_t timeout_ms); /* for PROFILE_CHANGING */

/* The save-sound setting of the live settings. A save that is refused before
 * any session exists still honors it. Thread-safe. */
void rr_engine_set_save_sound(bool on);

/* B8/D16, before a video reset (a profile switch): OBS resets the video
 * subsystem on the switch, and libobs only performs that reset while no
 * raw-video consumer is active — the plugin's output and video encoder hold
 * one each until the session is released, so the buffer has to reach OFF (all
 * objects released) before the switch proceeds. A fixed short wait cannot
 * cover it (STOP is deferred while SAVING, and a plain stop takes up to
 * 5 s + 2 s), so this blocks the calling (UI) thread and escalates within a
 * bounded time: stop, then cancel a running save, then a forced stop on the
 * worker. Returns false when the engine still is not OFF afterwards. */
bool rr_engine_halt_for_video_reset(void);
void rr_engine_get_status(struct rr_status *out); /* copies a mutex-guarded snapshot */

/* Self-test only (handoff 7.2 RR_SELFTEST_REFERENCE): the worker also records
 * an unsplit reference.mkv on the same encoders into this output folder. Call
 * before rr_engine_start; an empty string disables it. Not used in normal
 * operation. */
void rr_engine_selftest_reference(const char *out_dir);

#ifdef __cplusplus
}
#endif
