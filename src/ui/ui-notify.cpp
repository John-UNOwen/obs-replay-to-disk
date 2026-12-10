/* ui-notify.cpp — feedback for a refused buffer start when the action was the
 * toggle hotkey, which has no window of its own. The open dialog shows it
 * inline. Otherwise it goes to the OBS tray icon, the same channel OBS uses
 * for its own output errors (default on, Settings > General). The dock line is
 * set by the start gate itself, and OBS adds docks hidden. UI thread only.
 * License: GPL-2.0-or-later.
 */

#include <obs-module.h>
#include <obs-frontend-api.h>

#include <QString>
#include <QSystemTrayIcon>

#include "plugin/plugin-ui.h"

extern "C" void rr_ui_start_refused(const char *msg)
{
	if (!msg || !*msg)
		return;
	if (rr_settings_dialog_notice(msg))
		return;

	auto *tray = static_cast<QSystemTrayIcon *>(obs_frontend_get_system_tray());
	if (!tray || !tray->isVisible() || !QSystemTrayIcon::supportsMessages())
		return;
	tray->showMessage(QString::fromUtf8(obs_module_text("PluginName")), QString::fromUtf8(msg),
			  QSystemTrayIcon::Warning, 8000);
}
