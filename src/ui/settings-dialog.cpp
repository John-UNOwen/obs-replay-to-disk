/* settings-dialog.cpp — the tools-menu settings dialog (handoff 6 WP5 step 2).
 * Every 5.8 setting gets a widget; the status line refreshes from
 * rr_engine_get_status on a 500 ms QTimer; the buffer folder is validated
 * with rr_paths_check_buffer_dir (core/paths) against the effective output
 * folder, the output folder with rr_paths_check_output_dir, and the extra
 * encoder settings with the obs_data parser the engine uses; the disk line
 * comes from rr_space_estimate_bytes (core/space) with the total bitrate of the
 * selected settings source (50 Mbps assumed for constant quality, 5.5 step 3);
 * applying changed settings while the buffer runs offers a restart.
 * Persisting goes through rr_plugin_set_settings -> rr_settings_save
 * (settings.c, clamped via core/settings-clamp). Everything here runs on the
 * UI thread and only enqueues engine commands (D5).
 * License: GPL-2.0-or-later.
 */

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <plugin-support.h> /* obs_log */

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QTimer>
#include <QAbstractButton>
#include <QVBoxLayout>

#include <cstdio>
#include <cstring>

#include "plugin/engine.h"
#include "plugin/plugin-ui.h"
#include "plugin/settings-source.h"
#include "core/paths.h"
#include "core/settings-clamp.h"
#include "core/space.h"
#include "settings-dialog.hpp"
#include "status-util.hpp"

static ReplayToDiskDialog *g_dialog = nullptr;

/* The widgets carry in-range values (spin ranges, 30..1800 length), so only
 * the free-text fields can differ from the saved copy after a clamp.
 * watch_source_name is deliberately NOT compared: it is a display-only
 * "Scene/Group/Name" label re-collected from OBS's live scene tree on every
 * collect(), while the persisted copy carries the name at the last save. The
 * follow source's identity is watch_source_id (uuid-stable across renames), so
 * renaming the source or its scene in OBS must not read as a settings change
 * and offer a buffer restart. */
static bool config_equal(const struct rr_config &a, const struct rr_config &b)
{
	return a.settings_source == b.settings_source && a.autostart == b.autostart &&
	       a.buffer_seconds == b.buffer_seconds && a.save_scope == b.save_scope &&
	       strcmp(a.buffer_dir, b.buffer_dir) == 0 && strcmp(a.output_dir, b.output_dir) == 0 &&
	       strcmp(a.filename_format, b.filename_format) == 0 && strcmp(a.video_encoder, b.video_encoder) == 0 &&
	       a.rate_control == b.rate_control && a.bitrate_kbps == b.bitrate_kbps && a.cq_level == b.cq_level &&
	       strcmp(a.extra_encoder_settings, b.extra_encoder_settings) == 0 && a.audio_tracks == b.audio_tracks &&
	       a.audio_bitrate_kbps == b.audio_bitrate_kbps && a.save_sound == b.save_sound &&
	       a.watch_autostart == b.watch_autostart && a.watch_follow == b.watch_follow &&
	       strcmp(a.watch_names, b.watch_names) == 0 && strcmp(a.watch_source_id, b.watch_source_id) == 0;
}

/* The engine merges this text with obs_data_apply and ignores it when
 * obs_data_create_from_json fails. Apply uses the same parser, so text that
 * would be dropped at the next start is refused. Blank means no extra settings. */
static QString extra_json_problem(const QString &text)
{
	if (text.trimmed().isEmpty())
		return QString();

	const QByteArray bytes = text.toUtf8();
	QJsonParseError err;
	const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
	if (err.error != QJsonParseError::NoError) {
		/* Qt's offset is a byte index into the UTF-8 text, so decode the
		 * prefix first to report a character column. */
		const QString before = QString::fromUtf8(bytes.left(err.offset));
		int line = 1;
		int column = 1;
		for (const QChar ch : before) {
			if (ch == QLatin1Char('\n')) {
				line++;
				column = 1;
			} else {
				column++;
			}
		}
		return rr_qtext("Error.ExtraJson")
			.arg(rr_qtext("Error.ExtraJsonAt").arg(line).arg(column).arg(err.errorString()));
	}
	if (!doc.isObject())
		return rr_qtext("Error.ExtraJsonObject");

	/* Qt accepts duplicate keys and a byte-order mark, OBS's jansson parser
	 * rejects both. Confirm with the parser the engine uses. */
	obs_data_t *parsed = obs_data_create_from_json(bytes.constData());
	if (!parsed)
		return rr_qtext("Error.ExtraJsonRejected");
	obs_data_release(parsed);
	return QString();
}

ReplayToDiskDialog::ReplayToDiskDialog(QWidget *parent) : QDialog(parent)
{
	setWindowTitle(rr_qtext("Dialog.Title"));
	build_ui();
	reload();

	m_timer = new QTimer(this);
	connect(m_timer, &QTimer::timeout, this, &ReplayToDiskDialog::refresh_status);
	m_timer->start(500);
	refresh_status();
}

ReplayToDiskDialog::~ReplayToDiskDialog()
{
	/* Also clears the global when OBS destroys the dialog with the main
	 * window at shutdown, before this module unloads. */
	if (g_dialog == this)
		g_dialog = nullptr;
}

void ReplayToDiskDialog::build_ui()
{
	auto *root = new QVBoxLayout(this);

	/* engine controls + status line (500 ms QTimer) */
	auto *controlRow = new QHBoxLayout();
	m_startStop = new QPushButton(this);
	m_saveBtn = new QPushButton(rr_qtext("Button.Save"), this);
	controlRow->addWidget(m_startStop);
	controlRow->addWidget(m_saveBtn);
	controlRow->addStretch();
	root->addLayout(controlRow);

	m_statusLine = new QLabel(this);
	m_hintLine = new QLabel(this);
	m_savedLine = new QLabel(this);
	m_errorLine = new QLabel(this);
	m_errorLine->setStyleSheet("color: #c03030;");
	m_hintLine->setStyleSheet("color: #808080;");
	for (QLabel *label : {m_statusLine, m_hintLine, m_savedLine, m_errorLine}) {
		label->setTextInteractionFlags(Qt::TextSelectableByMouse);
		label->setWordWrap(false);
		root->addWidget(label);
	}

	connect(m_startStop, &QPushButton::clicked, this, [this]() { on_start_stop(); });
	connect(m_saveBtn, &QPushButton::clicked, this, [this]() {
		rr_plugin_save();
		refresh_status();
	});

	/* live disk estimate + the settings-lock note (1.3 side effect 1) */
	m_diskLine = new QLabel(this);
	root->addWidget(m_diskLine);
	auto *note = new QLabel(rr_qtext("Note.SettingsLocked"), this);
	note->setWordWrap(true);
	root->addWidget(note);

	/* settings source (mutually exclusive): with an OBS source chosen, the
	 * encoder/audio rows below are disabled and the buffer uses OBS's own
	 * Output settings instead (resolved at every buffer start). */
	auto *sourceRow = new QHBoxLayout();
	sourceRow->addWidget(new QLabel(rr_qtext("Label.SettingsSource"), this));
	m_sourceManual = new QRadioButton(rr_qtext("Source.Manual"), this);
	m_sourceStreaming = new QRadioButton(rr_qtext("Source.Streaming"), this);
	m_sourceRecording = new QRadioButton(rr_qtext("Source.Recording"), this);
	sourceRow->addWidget(m_sourceManual);
	sourceRow->addWidget(m_sourceStreaming);
	sourceRow->addWidget(m_sourceRecording);
	sourceRow->addStretch();
	root->addLayout(sourceRow);

	auto *form = new QFormLayout();

	m_autostart = new QCheckBox(rr_qtext("Label.Autostart"), this);
	form->addRow(m_autostart);

	m_minutes = new QSpinBox(this);
	m_minutes->setRange(0, 30);
	m_minutes->setSuffix(rr_qtext("Unit.Minutes"));
	m_seconds = new QSpinBox(this);
	m_seconds->setRange(0, 59);
	m_seconds->setSuffix(rr_qtext("Unit.Seconds"));
	auto *lengthRow = new QHBoxLayout();
	lengthRow->addWidget(m_minutes);
	lengthRow->addWidget(m_seconds);
	lengthRow->addStretch();
	form->addRow(new QLabel(rr_qtext("Label.BufferLength")), lengthRow);

	m_scope = new QComboBox(this);
	m_scope->addItem(rr_qtext("Scope.Window"), RR_SCOPE_WINDOW);
	m_scope->addItem(rr_qtext("Scope.SinceLastSave"), RR_SCOPE_SINCE_LAST_SAVE);
	form->addRow(new QLabel(rr_qtext("Label.SaveScope")), m_scope);

	m_bufferDir = new QLineEdit(this);
	m_outputDir = new QLineEdit(this);
	form->addRow(new QLabel(rr_qtext("Label.BufferDir")), dir_row(m_bufferDir, true));
	form->addRow(new QLabel(rr_qtext("Label.OutputDir")), dir_row(m_outputDir, false));

	m_filename = new QLineEdit(this);
	form->addRow(new QLabel(rr_qtext("Label.Filename")), m_filename);

	m_encoder = new QComboBox(this);
	form->addRow(new QLabel(rr_qtext("Label.Encoder")), m_encoder);

	m_rateControl = new QComboBox(this);
	m_rateControl->addItem(rr_qtext("RC.CBR"), RR_RC_CBR);
	m_rateControl->addItem(rr_qtext("RC.CQP"), RR_RC_CQP);
	form->addRow(new QLabel(rr_qtext("Label.RateControl")), m_rateControl);

	m_bitrate = new QSpinBox(this);
	m_bitrate->setRange(1000, 150000);
	m_bitrate->setSingleStep(1000);
	m_bitrate->setSuffix(rr_qtext("Unit.Kbps"));
	form->addRow(new QLabel(rr_qtext("Label.Bitrate")), m_bitrate);

	m_cq = new QSpinBox(this);
	m_cq->setRange(1, 51);
	form->addRow(new QLabel(rr_qtext("Label.CQ")), m_cq);

	m_extra = new QPlainTextEdit(this);
	m_extra->setMaximumHeight(88); /* ~3 lines */
	form->addRow(new QLabel(rr_qtext("Label.ExtraSettings")), m_extra);

	auto *trackRow = new QHBoxLayout();
	for (int i = 0; i < 6; i++) {
		m_tracks[i] = new QCheckBox(rr_qtext("Label.Track").arg(i + 1), this);
		trackRow->addWidget(m_tracks[i]);
	}
	trackRow->addStretch();
	form->addRow(new QLabel(rr_qtext("Label.AudioTracks")), trackRow);

	m_audioBitrate = new QSpinBox(this);
	m_audioBitrate->setRange(64, 320);
	m_audioBitrate->setSingleStep(16);
	m_audioBitrate->setSuffix(rr_qtext("Unit.Kbps"));
	form->addRow(new QLabel(rr_qtext("Label.AudioBitrate")), m_audioBitrate);

	m_saveSound = new QCheckBox(rr_qtext("Label.SaveSound"), this);
	form->addRow(m_saveSound);

	root->addLayout(form);

	/* process watcher (2 s UI-thread scan, see src/ui/process-watch.cpp) */
	auto *watchBox = new QGroupBox(rr_qtext("Watch.Group"), this);
	auto *watchCol = new QVBoxLayout(watchBox);
	m_watchAutostart = new QCheckBox(rr_qtext("Watch.Autostart"), watchBox);
	m_watchFollow = new QCheckBox(rr_qtext("Watch.Follow"), watchBox);
	watchCol->addWidget(m_watchAutostart);
	watchCol->addWidget(m_watchFollow);
	auto *watchForm = new QFormLayout();
	m_watchNames = new QLineEdit(watchBox);
	watchForm->addRow(new QLabel(rr_qtext("Watch.Names")), m_watchNames);
	m_watchSource = new QComboBox(watchBox);
	watchForm->addRow(new QLabel(rr_qtext("Watch.Source")), m_watchSource);
	watchCol->addLayout(watchForm);
	auto *watchHint = new QLabel(rr_qtext("Watch.Hint"), watchBox);
	watchHint->setWordWrap(true);
	watchHint->setStyleSheet("color: #808080;");
	watchCol->addWidget(watchHint);
	root->addWidget(watchBox);

	auto *buttons =
		new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel, this);
	buttons->button(QDialogButtonBox::Ok)->setText(rr_qtext("Button.OK"));
	buttons->button(QDialogButtonBox::Apply)->setText(rr_qtext("Button.Apply"));
	buttons->button(QDialogButtonBox::Cancel)->setText(rr_qtext("Button.Cancel"));
	connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
		if (apply())
			accept();
	});
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
	connect(buttons->button(QDialogButtonBox::Apply), &QAbstractButton::clicked, this, [this]() { apply(); });
	root->addWidget(buttons);

	/* Refreshes the disk estimate only. Clamping and writing both spins back
	 * per keystroke would replace the line edit text: at either edge the first
	 * typed digit is already out of range. apply() commits the clamp. */
	connect(m_minutes, &QSpinBox::valueChanged, this, [this](int) { on_length_changed(); });
	connect(m_seconds, &QSpinBox::valueChanged, this, [this](int) { on_length_changed(); });
	connect(m_bitrate, &QSpinBox::valueChanged, this, [this](int) { update_disk_line(); });
	connect(m_cq, &QSpinBox::valueChanged, this, [this](int) { update_disk_line(); });
	connect(m_audioBitrate, &QSpinBox::valueChanged, this, [this](int) { update_disk_line(); });
	connect(m_rateControl, &QComboBox::currentIndexChanged, this, [this](int) {
		update_rc_enabled();
		update_disk_line();
	});
	for (int i = 0; i < 6; i++) {
		connect(m_tracks[i], &QCheckBox::toggled, this, [this, i](bool on) {
			if (!on && track_mask() == 0) {
				/* at least one bit (5.8) */
				QMessageBox::warning(this, windowTitle(), rr_qtext("Error.TrackRequired"));
				m_tracks[i]->blockSignals(true);
				m_tracks[i]->setChecked(true);
				m_tracks[i]->blockSignals(false);
				return;
			}
			update_disk_line();
		});
	}

	connect(m_sourceManual, &QRadioButton::toggled, this, [this](bool) { update_source_enabled(); });
	connect(m_sourceStreaming, &QRadioButton::toggled, this, [this](bool) { update_source_enabled(); });
	connect(m_sourceRecording, &QRadioButton::toggled, this, [this](bool) { update_source_enabled(); });
}

QHBoxLayout *ReplayToDiskDialog::dir_row(QLineEdit *edit, bool for_buffer)
{
	auto *row = new QHBoxLayout();
	row->addWidget(edit);
	auto *browse = new QPushButton(rr_qtext("Button.Browse"), this);
	row->addWidget(browse);
	connect(browse, &QPushButton::clicked, this, [this, edit, for_buffer]() {
		QString start = edit->text();
		if (start.isEmpty())
			start = edit->placeholderText();
		const QString dir = QFileDialog::getExistingDirectory(
			this, rr_qtext(for_buffer ? "Picker.BufferDir" : "Picker.OutputDir"), start);
		if (!dir.isEmpty())
			edit->setText(QDir::toNativeSeparators(dir));
	});
	return row;
}

/* 5.8 availability rule: listed by obs_enum_encoder_types, a video encoder
 * whose codec is h264/hevc/av1, and neither DEPRECATED nor INTERNAL. */
void ReplayToDiskDialog::populate_encoders(const char *current)
{
	m_encoder->clear();
	m_encoder->addItem(rr_qtext("Encoder.Auto"), QString());

	const char *type = nullptr;
	for (size_t i = 0; obs_enum_encoder_types(i, &type); i++) {
		if (obs_get_encoder_type(type) != OBS_ENCODER_VIDEO)
			continue;
		const uint32_t caps = obs_get_encoder_caps(type);
		if (caps & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL))
			continue;
		const char *codec = obs_get_encoder_codec(type);
		if (!codec || (strcmp(codec, "h264") != 0 && strcmp(codec, "hevc") != 0 && strcmp(codec, "av1") != 0))
			continue;

		const QString id = QString::fromUtf8(type);
		QString name = QString::fromUtf8(obs_encoder_get_display_name(type));
		if (name.isEmpty())
			name = id;
		m_encoder->addItem(QStringLiteral("%1 (%2)").arg(name, id), id);
	}

	const QString cur = QString::fromUtf8(current ? current : "");
	int idx = m_encoder->findData(cur);
	if (idx < 0 && !cur.isEmpty()) {
		/* Configured but not offered right now: keep it selectable so
		 * the dialog never silently rewrites an explicit choice. */
		m_encoder->addItem(cur + rr_qtext("Encoder.Unavailable"), cur);
		idx = m_encoder->count() - 1;
	}
	m_encoder->setCurrentIndex(idx < 0 ? 0 : idx);
}

/* Write both spins from one total (30..1800 s, clamped through the same helper
 * settings.c uses). reload() and normalize_length() call this, never a
 * keystroke. */
void ReplayToDiskDialog::set_buffer_seconds(int total_sec)
{
	m_bufferSeconds = rr_settings_clamp_window_sec(total_sec);
	m_syncingLength = true;
	m_minutes->setValue(m_bufferSeconds / 60);
	m_seconds->setValue(m_bufferSeconds % 60);
	m_syncingLength = false;
}

/* Commit the pair at Apply/OK: clamp into 30..1800 and show the result in both
 * boxes. Doing this per keystroke swallowed the digits being typed. */
void ReplayToDiskDialog::normalize_length()
{
	set_buffer_seconds(m_minutes->value() * 60 + m_seconds->value());
}

void ReplayToDiskDialog::on_length_changed()
{
	if (m_syncingLength)
		return;
	/* The stored total stays clamped for the estimate. The boxes keep what
	 * was typed until apply() commits it. */
	m_bufferSeconds = rr_settings_clamp_window_sec(m_minutes->value() * 60 + m_seconds->value());
	update_disk_line();
}

int ReplayToDiskDialog::track_mask() const
{
	int mask = 0;
	for (int i = 0; i < 6; i++) {
		if (m_tracks[i]->isChecked())
			mask |= 1 << i;
	}
	return mask;
}

void ReplayToDiskDialog::update_rc_enabled()
{
	const bool manual = m_sourceManual->isChecked();
	const int rc = m_rateControl->currentData().toInt();
	m_bitrate->setEnabled(manual && rc == RR_RC_CBR);
	m_cq->setEnabled(manual && rc == RR_RC_CQP);
}

void ReplayToDiskDialog::update_source_enabled()
{
	/* Greyed fields keep showing the last manual values: with an OBS source
	 * the buffer does not use them, and they return when Manual is selected. */
	const bool manual = m_sourceManual->isChecked();
	m_encoder->setEnabled(manual);
	m_rateControl->setEnabled(manual);
	m_extra->setEnabled(manual);
	m_audioBitrate->setEnabled(manual);
	for (int i = 0; i < 6; i++)
		m_tracks[i]->setEnabled(manual);
	update_rc_enabled();
	update_disk_line(); /* the estimate must follow the source choice too */
}

/* window_capture/game_capture sources across all scenes and groups, for the
 * follow picker. Row 0 is "none"; m_watch_srcs stays index-aligned with the
 * combo. */
static void collect_watch_src(void *data, const char *uuid, const char *display)
{
	auto *pairs = static_cast<QVector<QPair<QString, QString>> *>(data);
	pairs->append(qMakePair(QString::fromUtf8(uuid), QString::fromUtf8(display)));
}

void ReplayToDiskDialog::populate_watch_sources()
{
	m_watch_srcs.clear();
	m_watch_srcs.append(qMakePair(QString(), QString())); /* row 0 = none */

	QVector<QPair<QString, QString>> found;
	rr_process_watch_enum_capture_sources(collect_watch_src, &found);

	m_watchSource->blockSignals(true);
	m_watchSource->clear();
	m_watchSource->addItem(rr_qtext("Watch.SourceNone"));
	for (const auto &p : found) {
		m_watchSource->addItem(p.second);
		m_watch_srcs.append(p);
	}

	const QString want = QString::fromUtf8(m_saved.watch_source_id);
	int idx = -1;
	for (int i = 1; i < m_watch_srcs.size(); i++) {
		if (m_watch_srcs[i].first == want) {
			idx = i;
			break;
		}
	}
	if (idx < 0 && !want.isEmpty()) {
		/* configured but no longer in any scene: keep it selectable so
		 * the dialog never silently drops the choice */
		QString label = QString::fromUtf8(m_saved.watch_source_name);
		if (label.isEmpty())
			label = want;
		m_watchSource->addItem(label + rr_qtext("Watch.SourceMissing"));
		m_watch_srcs.append(qMakePair(want, QString::fromUtf8(m_saved.watch_source_name)));
		idx = m_watch_srcs.size() - 1;
	}
	m_watchSource->setCurrentIndex(idx < 0 ? 0 : idx);
	m_watchSource->blockSignals(false);
}

void ReplayToDiskDialog::reload()
{
	rr_plugin_get_settings(&m_saved);

	struct rr_config def;
	rr_settings_default(&def);
	m_filename->setPlaceholderText(QString::fromUtf8(def.filename_format));

	m_sourceManual->setChecked(m_saved.settings_source == RR_SOURCE_MANUAL);
	m_sourceStreaming->setChecked(m_saved.settings_source == RR_SOURCE_STREAMING);
	m_sourceRecording->setChecked(m_saved.settings_source == RR_SOURCE_RECORDING);
	m_autostart->setChecked(m_saved.autostart);
	set_buffer_seconds(m_saved.buffer_seconds);
	m_scope->setCurrentIndex(m_scope->findData(m_saved.save_scope));
	m_bufferDir->setText(QString::fromUtf8(m_saved.buffer_dir));
	m_outputDir->setText(QString::fromUtf8(m_saved.output_dir));
	m_filename->setText(QString::fromUtf8(m_saved.filename_format));
	populate_encoders(m_saved.video_encoder);
	m_rateControl->setCurrentIndex(m_rateControl->findData(m_saved.rate_control));
	m_bitrate->setValue(m_saved.bitrate_kbps);
	m_cq->setValue(m_saved.cq_level);
	m_extra->setPlainText(QString::fromUtf8(m_saved.extra_encoder_settings));
	for (int i = 0; i < 6; i++) {
		m_tracks[i]->blockSignals(true);
		m_tracks[i]->setChecked((m_saved.audio_tracks & (1 << i)) != 0);
		m_tracks[i]->blockSignals(false);
	}
	m_audioBitrate->setValue(m_saved.audio_bitrate_kbps);
	m_saveSound->setChecked(m_saved.save_sound);
	m_watchAutostart->setChecked(m_saved.watch_autostart);
	m_watchFollow->setChecked(m_saved.watch_follow);
	m_watchNames->setText(QString::fromUtf8(m_saved.watch_names));
	populate_watch_sources();

	/* empty folder fields show the OBS-recording-path default greyed */
	char buf[RR_PATHLEN] = "";
	char out[RR_PATHLEN] = "";
	rr_plugin_effective_dirs(&m_saved, buf, sizeof(buf), out, sizeof(out));
	m_bufferDir->setPlaceholderText(QString::fromUtf8(buf));
	m_outputDir->setPlaceholderText(QString::fromUtf8(out));

	update_source_enabled();
	update_disk_line();
	refresh_status();
}

/* Copy text into a fixed-size config field. Text that fits is copied whole;
 * oversized text is cut at a UTF-8 character boundary, never mid-character,
 * so settings.json always stays valid UTF-8. Returns false when the text did
 * not fit (apply() rejects typed fields before saving; the cut here only
 * guards display-only fields like watch_source_name and the disk-estimate
 * collect). */
static bool copy_utf8_field(char *dst, size_t cap, const QByteArray &src)
{
	if ((size_t)src.size() < cap) {
		memcpy(dst, src.constData(), (size_t)src.size() + 1);
		return true;
	}
	size_t n = cap - 1;
	while (n > 0 && ((unsigned char)src.constData()[(int)n] & 0xC0) == 0x80)
		n--;
	memcpy(dst, src.constData(), n);
	dst[n] = 0;
	return false;
}

void ReplayToDiskDialog::collect(struct rr_config *cfg) const
{
	*cfg = m_saved;
	cfg->settings_source = m_sourceRecording->isChecked()
				       ? RR_SOURCE_RECORDING
				       : (m_sourceStreaming->isChecked() ? RR_SOURCE_STREAMING : RR_SOURCE_MANUAL);
	cfg->autostart = m_autostart->isChecked();
	cfg->buffer_seconds = m_bufferSeconds;
	cfg->save_scope = m_scope->currentData().toInt();
	const QByteArray buf = m_bufferDir->text().toUtf8();
	snprintf(cfg->buffer_dir, sizeof(cfg->buffer_dir), "%s", buf.constData());
	const QByteArray out = m_outputDir->text().toUtf8();
	snprintf(cfg->output_dir, sizeof(cfg->output_dir), "%s", out.constData());
	const QByteArray fname = m_filename->text().toUtf8();
	snprintf(cfg->filename_format, sizeof(cfg->filename_format), "%s", fname.constData());
	const QByteArray enc = m_encoder->currentData().toString().toUtf8();
	snprintf(cfg->video_encoder, sizeof(cfg->video_encoder), "%s", enc.constData());
	cfg->rate_control = m_rateControl->currentData().toInt();
	cfg->bitrate_kbps = m_bitrate->value();
	cfg->cq_level = m_cq->value();
	/* A blank box means no extra settings, the same "{}" the clamp writes
	 * for an empty value, so store that form and the engine skips the parse. */
	const QString extra_text = m_extra->toPlainText();
	const QByteArray extra = extra_text.trimmed().isEmpty() ? QByteArrayLiteral("{}") : extra_text.toUtf8();
	snprintf(cfg->extra_encoder_settings, sizeof(cfg->extra_encoder_settings), "%s", extra.constData());
	cfg->audio_tracks = track_mask();
	cfg->audio_bitrate_kbps = m_audioBitrate->value();
	cfg->save_sound = m_saveSound->isChecked();
	cfg->watch_autostart = m_watchAutostart->isChecked();
	cfg->watch_follow = m_watchFollow->isChecked();
	const QByteArray names = m_watchNames->text().toUtf8();
	copy_utf8_field(cfg->watch_names, sizeof(cfg->watch_names), names);
	const int row = m_watchSource->currentIndex();
	const bool have_src = row > 0 && row < m_watch_srcs.size();
	snprintf(cfg->watch_source_id, sizeof(cfg->watch_source_id), "%s",
		 have_src ? m_watch_srcs[row].first.toUtf8().constData() : "");
	/* display-only (the uuid is the identity) and it comes from an OBS
	 * display name of unbounded length, so it may legitimately not fit:
	 * UTF-8-safe truncation is correct here, a warning would be noise. */
	copy_utf8_field(cfg->watch_source_name, sizeof(cfg->watch_source_name),
			have_src ? m_watch_srcs[row].second.toUtf8() : QByteArray());
}

/* The start path resolves the selected OBS source before the engine preflight,
 * so the estimate resolves the same local copy. No engine, no saved settings. */
void ReplayToDiskDialog::update_disk_line()
{
	struct rr_config cfg;
	collect(&cfg);
	if (cfg.settings_source != RR_SOURCE_MANUAL)
		rr_settings_resolve_source_quiet(&cfg);
	const int64_t est = rr_space_estimate_bytes(rr_config_total_bitrate_kbps(&cfg), cfg.buffer_seconds);
	const double gb = (double)est / (1024.0 * 1024.0 * 1024.0);
	const QString source = cfg.settings_source == RR_SOURCE_STREAMING
				       ? rr_qtext("Source.Streaming")
				       : (cfg.settings_source == RR_SOURCE_RECORDING ? rr_qtext("Source.Recording")
										     : rr_qtext("Disk.SourceManual"));
	m_diskLine->setText(rr_qtext("Disk.Estimate").arg(gb, 0, 'f', 1).arg(gb, 0, 'f', 1).arg(source));
}

bool ReplayToDiskDialog::apply()
{
	/* The boxes can hold a temporarily out-of-range pair while the user is
	 * typing (see build_ui), so commit the clamp before anything reads it. */
	normalize_length();

	struct rr_config cfg;
	collect(&cfg);

	/* A typed value larger than its config field must not be saved cut in
	 * half: snprintf would silently drop the tail (the end of a process
	 * name list, possibly mid-UTF-8-character) and reload would then show
	 * the shortened list as if it were what the user typed. Name the
	 * field, say how far over it is, and refuse the Apply. */
	const char *over_key = nullptr;
	int over_bytes = 0;
	size_t over_cap = 0;
	auto check_len = [&](const char *label_key, const QString &text, size_t cap) {
		if (over_key)
			return;
		const int bytes = text.toUtf8().size();
		if ((size_t)bytes >= cap) {
			over_key = label_key;
			over_bytes = bytes;
			over_cap = cap;
		}
	};
	check_len("Label.BufferDir", m_bufferDir->text(), sizeof(cfg.buffer_dir));
	check_len("Label.OutputDir", m_outputDir->text(), sizeof(cfg.output_dir));
	check_len("Label.Filename", m_filename->text(), sizeof(cfg.filename_format));
	check_len("Label.ExtraSettings", m_extra->toPlainText(), sizeof(cfg.extra_encoder_settings));
	check_len("Watch.Names", m_watchNames->text(), sizeof(cfg.watch_names));
	if (over_key) {
		QString field = rr_qtext(over_key);
		while (field.endsWith(QLatin1Char(':')))
			field.chop(1);
		QMessageBox::warning(
			this, windowTitle(),
			rr_qtext("Error.FieldTooLong").arg(field).arg(over_bytes).arg((qlonglong)(over_cap - 1)));
		return false;
	}

	/* The engine merges only valid JSON and drops the rest. Refuse a value
	 * that it would ignore at the next buffer start. */
	const QString extra_problem = extra_json_problem(m_extra->toPlainText());
	if (!extra_problem.isEmpty()) {
		QMessageBox::warning(this, windowTitle(), extra_problem);
		return false;
	}

	/* buffer folder validated against the effective output folder,
	 * exactly as the engine will at start (5.5 step 2) */
	char buf[RR_PATHLEN] = "";
	char out[RR_PATHLEN] = "";
	rr_plugin_effective_dirs(&cfg, buf, sizeof(buf), out, sizeof(out));
	switch (rr_paths_check_buffer_dir(buf, out)) {
	case RR_PATH_OK:
		break;
	case RR_PATH_DRIVE_ROOT:
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.BufferDriveRoot"));
		return false;
	case RR_PATH_SAME_AS_OUTPUT:
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.BufferSameAsOutput"));
		return false;
	case RR_PATH_NOT_ABSOLUTE:
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.BufferRelative"));
		return false;
	case RR_PATH_DEVICE_PATH:
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.BufferDevicePath"));
		return false;
	default: /* RR_PATH_EMPTY: neither configured nor resolvable */
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.BufferNotResolved"));
		return false;
	}
	/* Output folder: empty means OBS's recording path; a typed value must be
	 * absolute and not a drive root — the engine purges "*.rrpart" files and
	 * writes the saves in exactly that folder (same rule as at start). */
	switch (rr_paths_check_output_dir(cfg.output_dir)) {
	case RR_PATH_OK:
		break;
	case RR_PATH_DRIVE_ROOT:
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.OutputDriveRoot"));
		return false;
	case RR_PATH_DEVICE_PATH:
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.OutputDevicePath"));
		return false;
	default: /* RR_PATH_NOT_ABSOLUTE */
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.OutputRelative"));
		return false;
	}
	if (cfg.audio_tracks == 0) { /* defensive: the checkbox guard prevents this */
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.TrackRequired"));
		return false;
	}
	/* Filename format: a valid Windows file name only — a separator or colon
	 * would let the save escape the output folder, and '< > " | ? *', a
	 * trailing dot/space or a reserved device name would fail every file open
	 * (the engine also re-checks the generated name and falls back to the
	 * default with a warning). */
	if (cfg.filename_format[0] && !rr_paths_is_safe_filename(cfg.filename_format)) {
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.FilenameFormat"));
		return false;
	}

	/* An enabled watcher toggle with an empty parsed name list, or Follow
	 * without a picked source, no-ops on every tick (process-watch.cpp
	 * watch_tick). Refuse before saving, so nothing inert is stored. */
	if (cfg.watch_autostart || cfg.watch_follow) {
		if (rr_process_watch_name_count(cfg.watch_names) == 0) {
			QMessageBox::warning(this, windowTitle(), rr_qtext("Error.WatchNamesEmpty"));
			return false;
		}
	}
	if (cfg.watch_follow && !cfg.watch_source_id[0]) {
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.WatchNoSource"));
		return false;
	}

	struct rr_status st;
	rr_engine_get_status(&st);
	const bool active = (st.state != RR_STATE_OFF);
	const bool changed = !config_equal(cfg, m_saved);

	if (!rr_plugin_set_settings(&cfg)) {
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.SaveSettings"));
		return false;
	}
	reload(); /* shows the clamped values that were actually persisted */

	if (active && changed) {
		const QMessageBox::StandardButton ans =
			QMessageBox::question(this, windowTitle(), rr_qtext("Restart.Question"),
					      QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
		if (ans == QMessageBox::Yes) {
			rr_plugin_stop();
			if (rr_plugin_wait_off(6000)) {
				if (rr_plugin_start() == RR_START_REFUSED_RECORDING)
					show_notice(rr_qtext("Start.RecordingBlocked"));
			} else {
				/* Not OFF yet (a save in flight parks the STOP, a slow stop
				 * can outlast 6 s): the engine would drop this START as
				 * "START ignored", silently leaving the buffer stopped. Say
				 * so instead of pretending the restart happened. */
				obs_log(LOG_WARNING,
					"dialog: buffer restart skipped: the buffer did not stop within 6 s");
				QMessageBox::warning(this, windowTitle(), rr_qtext("Restart.Failed"));
			}
		}
		/* No: the settings are saved; the running buffer keeps its snapshot. */
	}
	refresh_status();
	return true;
}

void ReplayToDiskDialog::on_start_stop()
{
	struct rr_status st;
	rr_engine_get_status(&st);
	if (st.state == RR_STATE_OFF) {
		/* OBS adds the dock hidden, so show the reason here, where the
		 * button was pressed. */
		if (rr_plugin_start() == RR_START_REFUSED_RECORDING)
			show_notice(rr_qtext("Start.RecordingBlocked"));
	} else {
		rr_plugin_stop();
	}
	refresh_status();
}

/* The refusal is transient like the dock flash: 8 s, then the real last
 * error takes the line back. */
void ReplayToDiskDialog::show_notice(const QString &msg)
{
	m_notice = msg;
	m_noticeUntil = QDateTime::currentMSecsSinceEpoch() + 8000;
	refresh_status();
}

void ReplayToDiskDialog::refresh_status()
{
	struct rr_status st;
	rr_engine_get_status(&st);

	m_statusLine->setText(rr_status_first_line(st));
	m_hintLine->setText(rr_save_waiting(st) ? rr_qtext("Status.NothingBuffered") : QString());
	m_savedLine->setText(st.last_saved[0] ? rr_qtext("Status.LastSaved").arg(QString::fromUtf8(st.last_saved))
					      : QString());
	/* A refusal only makes sense while the buffer is off: a later start
	 * clears the line instead of holding a stale error for 8 s. */
	if (st.state != RR_STATE_OFF)
		m_notice.clear();
	QString error;
	if (!m_notice.isEmpty() && QDateTime::currentMSecsSinceEpoch() < m_noticeUntil)
		error = m_notice;
	else if (st.last_error[0])
		error = rr_qtext("Status.LastError").arg(QString::fromUtf8(st.last_error));
	m_errorLine->setText(error);

	const bool off = (st.state == RR_STATE_OFF);
	m_startStop->setText(off ? rr_qtext("Button.Start") : rr_qtext("Button.Stop"));
	m_saveBtn->setEnabled(rr_save_available(st));
}

/* ------------------------------------------------------------- registration */

static void show_dialog(void *)
{
	if (!g_dialog)
		g_dialog = new ReplayToDiskDialog(static_cast<QWidget *>(obs_frontend_get_main_window()));
	g_dialog->reload();
	g_dialog->show();
	g_dialog->raise();
	g_dialog->activateWindow();
}

extern "C" void rr_settings_dialog_install(void)
{
	obs_frontend_add_tools_menu_item(obs_module_text("Tools.Menu"), show_dialog, nullptr);
}

extern "C" void rr_settings_dialog_uninstall(void)
{
	delete g_dialog; /* the destructor clears the global; null delete is fine */
	g_dialog = nullptr;
}

/* The hotkey path: a visible dialog shows the refusal inline and reports that
 * it did; a closed one leaves it to the tray notification. */
extern "C" bool rr_settings_dialog_notice(const char *msg)
{
	if (!g_dialog || !g_dialog->isVisible() || !msg || !*msg)
		return false;
	g_dialog->show_notice(QString::fromUtf8(msg));
	return true;
}
