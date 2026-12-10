/* recording-path.h: the OBS recording folder from a profile.
 * Pure C: no libobs, so the resolution order is unit-testable.
 * License: GPL-2.0-or-later.
 */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* OBS recording folder for `mode`, `rec_type` and the three path keys:
 * mirrors OBS 33 GetCurrentOutputPath() (OBSBasic_OutputHandler.cpp:97).
 * `fallback` is used when the selected value is empty. */
void rr_obs_recording_dir(const char *mode, const char *rec_type, const char *adv_rec_path, const char *adv_ff_path,
			  const char *simple_path, const char *fallback, char *out, size_t out_sz);

#ifdef __cplusplus
}
#endif
