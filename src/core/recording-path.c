/* recording-path.c: the OBS recording folder from a profile. See
 * recording-path.h.
 * License: GPL-2.0-or-later.
 */
#include "recording-path.h"

#include <stdio.h>
#include <string.h>

void rr_obs_recording_dir(const char *mode, const char *rec_type, const char *adv_rec_path, const char *adv_ff_path,
			  const char *simple_path, const char *fallback, char *out, size_t out_sz)
{
	const char *path = simple_path;

	/* Mirror OBSBasic::GetCurrentOutputPath(): the mode picks the section,
	 * and in advanced mode RecType picks the key. */
	if (mode && strcmp(mode, "Advanced") == 0) {
		if (rec_type && strcmp(rec_type, "FFmpeg") == 0)
			path = adv_ff_path;
		else
			path = adv_rec_path;
	}
	if (!path || !*path)
		path = fallback;

	if (out && out_sz)
		snprintf(out, out_sz, "%s", path ? path : "");
}
