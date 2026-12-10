/* settings-dialog.hpp — the tools-menu settings dialog (handoff 6 WP5 step 2):
 * every 5.8 setting, engine controls and a 500 ms status line.
 * License: GPL-2.0-or-later.
 */
#pragma once

#include <QDialog>
#include <QPair>
#include <QString>
#include <QVector>

#include "plugin/settings.h"

class QCheckBox;
class QComboBox;
class QFormLayout;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTimer;
class QVBoxLayout;
class QToolButton;
class QWidget;

class ReplayToDiskDialog : public QDialog {
	Q_OBJECT

public:
	explicit ReplayToDiskDialog(QWidget *parent = nullptr);
	~ReplayToDiskDialog() override;

	/* Re-read the host settings into the widgets (on every open). */
	void reload();

	/* Show msg in the error line for 8 s (a start refused because OBS is
	 * recording), then fall back to the engine's last error. */
	void show_notice(const QString &msg);

private:
	enum { SEC_BUFFER, SEC_FILES, SEC_ENCODING, SEC_WATCH, SEC_COUNT };
	struct Section {
		QToolButton *header = nullptr;
		QLabel *summary = nullptr;
		QWidget *body = nullptr;
	};

	void build_ui();
	QWidget *add_section(QVBoxLayout *root, int id, const char *title_key);
	void set_section_open(int id, bool open, bool remember);
	void reveal_section(int id);
	void update_section_summaries();
	QHBoxLayout *dir_row(QLineEdit *edit, bool for_buffer);
	void populate_encoders(const char *current);
	void set_buffer_seconds(int total_sec);
	void normalize_length();
	int track_mask() const;
	void on_length_changed();
	void update_rc_enabled();
	void update_source_enabled();
	void set_extra_open(bool open);
	void fit_height();
	int selected_source() const;
	QString source_summary(const struct rr_config &cfg) const;
	void populate_watch_sources();
	void collect(struct rr_config *cfg) const;
	void update_disk_line();
	bool apply();
	void refresh_status();
	void on_start_stop();

	QPushButton *m_startStop = nullptr;
	QPushButton *m_saveBtn = nullptr;
	QLabel *m_stateDot = nullptr;
	QLabel *m_statusLine = nullptr;
	QLabel *m_hintLine = nullptr;
	QLabel *m_savedLine = nullptr;
	QLabel *m_errorLine = nullptr;
	QLabel *m_diskLine = nullptr;

	QComboBox *m_source = nullptr;
	QLabel *m_sourceSummary = nullptr;
	QWidget *m_manualPane = nullptr;
	QFormLayout *m_manualForm = nullptr;
	QToolButton *m_extraToggle = nullptr;
	QCheckBox *m_autostart = nullptr;
	QSpinBox *m_minutes = nullptr;
	QSpinBox *m_seconds = nullptr;
	QComboBox *m_scope = nullptr;
	QLineEdit *m_bufferDir = nullptr;
	QLineEdit *m_outputDir = nullptr;
	QLineEdit *m_filename = nullptr;
	QComboBox *m_encoder = nullptr;
	QComboBox *m_rateControl = nullptr;
	QSpinBox *m_bitrate = nullptr;
	QSpinBox *m_cq = nullptr;
	QPlainTextEdit *m_extra = nullptr;
	QCheckBox *m_tracks[6] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
	QSpinBox *m_audioBitrate = nullptr;
	QCheckBox *m_saveSound = nullptr;

	QCheckBox *m_watchAutostart = nullptr;
	QCheckBox *m_watchFollow = nullptr;
	QLineEdit *m_watchNames = nullptr;
	QComboBox *m_watchSource = nullptr;
	/* combo rows, index-aligned with m_watchSource (row 0 = none): uuid, display */
	QVector<QPair<QString, QString>> m_watch_srcs;

	Section m_sections[SEC_COUNT];
	QTimer *m_timer = nullptr;
	int m_bufferSeconds = 1800;
	bool m_syncingLength = false;
	QString m_notice;
	qint64 m_noticeUntil = 0;
	struct rr_config m_saved;
};

extern "C" {

/* Add the "Replay to Disk…" tools-menu item / tear it down. UI thread. */
void rr_settings_dialog_install(void);
void rr_settings_dialog_uninstall(void);
}
