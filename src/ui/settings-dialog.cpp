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
#include <util/config-file.h>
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
#include <QSpinBox>
#include <QStringList>
#include <QTimer>
#include <QToolButton>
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
	setMinimumWidth(620); /* folder paths stay readable */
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

/* Form rows in every section share one label column width, so the fields of
 * all sections line up even though each section has its own QFormLayout. */
static QFormLayout *section_form(QWidget *body)
{
	auto *form = new QFormLayout(body);
	form->setContentsMargins(0, 0, 0, 0);
	form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
	return form;
}

static QLabel *muted_label(QWidget *parent)
{
	auto *label = new QLabel(parent);
	label->setStyleSheet("color: #909090;");
	return label;
}

/* A fold button reads as a heading, not a pressed button: the OBS theme
 * fills checked tool buttons with the accent colour. */
static void flat_fold_button(QToolButton *button, bool bold)
{
	button->setCheckable(true);
	button->setAutoRaise(true);
	button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	button->setCursor(Qt::PointingHandCursor);
	button->setStyleSheet(
		QStringLiteral("QToolButton, QToolButton:checked, QToolButton:hover, QToolButton:pressed {"
			       " background: transparent; border: none; padding: 2px 0px;%1 }")
			.arg(bold ? QStringLiteral(" font-weight: bold;") : QString()));
}

/* The OBS theme pads the top of every group box for its title. These boxes
 * draw their own header row, so drop that padding. */
static QGroupBox *plain_box(QWidget *parent)
{
	auto *box = new QGroupBox(parent);
	box->setStyleSheet("QGroupBox { padding-top: 6px; }");
	return box;
}

/* Open or closed per section, kept in OBS's user.ini so it survives restarts
 * without touching the plugin's settings.json. */
static const char *const k_section_cfg = "ReplayToDisk";
static const char *const k_section_keys[] = {"BufferOpen", "FilesOpen", "EncodingOpen", "WatchOpen"};
static const bool k_section_default[] = {true, true, true, false};

static bool section_saved_open(int id)
{
	config_t *cfg = obs_frontend_get_user_config();
	if (!cfg || !config_has_user_value(cfg, k_section_cfg, k_section_keys[id]))
		return k_section_default[id];
	return config_get_bool(cfg, k_section_cfg, k_section_keys[id]);
}

static void section_save_open(int id, bool open)
{
	config_t *cfg = obs_frontend_get_user_config();
	if (!cfg)
		return;
	config_set_bool(cfg, k_section_cfg, k_section_keys[id], open);
	config_save_safe(cfg, "tmp", nullptr);
}

/* A collapsible section: a header button with an arrow, a muted summary
 * shown only while collapsed, and the body the caller fills. */
QWidget *ReplayToDiskDialog::add_section(QVBoxLayout *root, int id, const char *title_key)
{
	QGroupBox *box = plain_box(this);
	auto *col = new QVBoxLayout(box);
	auto *headRow = new QHBoxLayout();
	Section &sec = m_sections[id];
	sec.header = new QToolButton(box);
	sec.header->setText(rr_qtext(title_key));
	flat_fold_button(sec.header, true);
	sec.summary = muted_label(box);
	sec.summary->setTextFormat(Qt::PlainText);
	sec.summary->setMinimumWidth(1); /* elided by the layout, never widens the dialog */
	sec.summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	headRow->addWidget(sec.header);
	headRow->addWidget(sec.summary, 1);
	headRow->addStretch(); /* keeps the header left while the summary is hidden */
	col->addLayout(headRow);
	sec.body = new QWidget(box);
	col->addWidget(sec.body);
	root->addWidget(box);
	connect(sec.header, &QToolButton::toggled, this, [this, id](bool open) { set_section_open(id, open, true); });
	return sec.body;
}

void ReplayToDiskDialog::set_section_open(int id, bool open, bool remember)
{
	Section &sec = m_sections[id];
	sec.header->blockSignals(true);
	sec.header->setChecked(open);
	sec.header->blockSignals(false);
	sec.header->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
	sec.body->setVisible(open);
	sec.summary->setVisible(!open);
	if (remember)
		section_save_open(id, open);
	update_section_summaries();
	fit_height();
}

/* Apply names a field in a message box. Open its section first so the
 * field is on screen when the box closes. */
void ReplayToDiskDialog::reveal_section(int id)
{
	if (!m_sections[id].header->isChecked())
		set_section_open(id, true, true);
}

/* One line per collapsed section, so a closed section still says what it
 * holds. Built from the widgets, not the saved copy, so it follows edits. */
void ReplayToDiskDialog::update_section_summaries()
{
	if (!m_sections[SEC_WATCH].summary)
		return;
	struct rr_config cfg;
	collect(&cfg);

	const int sec = m_minutes->value() * 60 + m_seconds->value();
	QString length = rr_qtext("Summary.Minutes").arg(sec / 60);
	if (sec % 60)
		length += QLatin1Char(' ') + rr_qtext("Summary.Seconds").arg(sec % 60);
	m_sections[SEC_BUFFER].summary->setText(
		rr_qtext("Summary.Buffer").arg(length, m_scope->currentText(), m_diskLine->text()));

	QString out = m_outputDir->text();
	if (out.isEmpty())
		out = m_outputDir->placeholderText();
	m_sections[SEC_FILES].summary->setText(rr_qtext("Summary.Files").arg(out));

	if (cfg.settings_source != RR_SOURCE_MANUAL)
		rr_settings_resolve_source_quiet(&cfg);
	const QString src = cfg.settings_source == RR_SOURCE_MANUAL ? rr_qtext("Summary.Manual")
								    : m_source->currentText();
	m_sections[SEC_ENCODING].summary->setText(src + QStringLiteral(": ") + source_summary(cfg));

	QString watch;
	if (!cfg.watch_autostart && !cfg.watch_follow)
		watch = rr_qtext("Summary.WatchOff");
	else
		watch = rr_qtext("Summary.WatchOn").arg(m_watchNames->text().trimmed());
	m_sections[SEC_WATCH].summary->setText(watch);
	for (const Section &s : m_sections)
		s.summary->setToolTip(s.summary->text());
}

void ReplayToDiskDialog::build_ui()
{
	auto *root = new QVBoxLayout(this);

	/* Status: state, controls and the event lines (500 ms QTimer). The event
	 * lines hide while empty, so an idle buffer shows one row. */
	QGroupBox *statusBox = plain_box(this);
	auto *statusCol = new QVBoxLayout(statusBox);
	auto *controlRow = new QHBoxLayout();
	m_stateDot = new QLabel(QString(QChar(0x25CF)), statusBox);
	m_statusLine = new QLabel(statusBox);
	m_statusLine->setTextInteractionFlags(Qt::TextSelectableByMouse);
	QFont bold = m_statusLine->font();
	bold.setBold(true);
	m_statusLine->setFont(bold);
	m_startStop = new QPushButton(statusBox);
	m_saveBtn = new QPushButton(rr_qtext("Button.Save"), statusBox);
	controlRow->addWidget(m_stateDot);
	controlRow->addWidget(m_statusLine);
	controlRow->addStretch();
	controlRow->addWidget(m_startStop);
	controlRow->addWidget(m_saveBtn);
	statusCol->addLayout(controlRow);

	m_hintLine = muted_label(statusBox);
	m_savedLine = new QLabel(statusBox);
	m_errorLine = new QLabel(statusBox);
	m_errorLine->setStyleSheet("color: #e05050;");
	for (QLabel *label : {m_hintLine, m_savedLine, m_errorLine}) {
		label->setTextInteractionFlags(Qt::TextSelectableByMouse);
		label->setWordWrap(true);
		label->hide();
		statusCol->addWidget(label);
	}
	root->addWidget(statusBox);

	connect(m_startStop, &QPushButton::clicked, this, [this]() { on_start_stop(); });
	connect(m_saveBtn, &QPushButton::clicked, this, [this]() {
		rr_plugin_save();
		refresh_status();
	});

	/* Buffer: what is kept and what a save writes. The disk estimate sits
	 * next to the length because the length is what moves it. */
	QWidget *bufferBox = add_section(root, SEC_BUFFER, "Group.Buffer");
	auto *bufferForm = section_form(bufferBox);
	m_minutes = new QSpinBox(bufferBox);
	m_minutes->setRange(0, 30);
	m_minutes->setSuffix(rr_qtext("Unit.Minutes"));
	m_seconds = new QSpinBox(bufferBox);
	m_seconds->setRange(0, 59);
	m_seconds->setSuffix(rr_qtext("Unit.Seconds"));
	m_diskLine = muted_label(bufferBox);
	auto *lengthRow = new QHBoxLayout();
	lengthRow->addWidget(m_minutes);
	lengthRow->addWidget(m_seconds);
	lengthRow->addSpacing(8);
	lengthRow->addWidget(m_diskLine);
	lengthRow->addStretch();
	bufferForm->addRow(rr_qtext("Label.BufferLength"), lengthRow);

	m_scope = new QComboBox(bufferBox);
	m_scope->addItem(rr_qtext("Scope.Window"), RR_SCOPE_WINDOW);
	m_scope->addItem(rr_qtext("Scope.SinceLastSave"), RR_SCOPE_SINCE_LAST_SAVE);
	bufferForm->addRow(rr_qtext("Label.SaveScope"), m_scope);

	m_autostart = new QCheckBox(rr_qtext("Label.Autostart"), bufferBox);
	bufferForm->addRow(m_autostart);
	m_saveSound = new QCheckBox(rr_qtext("Label.SaveSound"), bufferBox);
	bufferForm->addRow(m_saveSound);

	/* Files */
	QWidget *filesBox = add_section(root, SEC_FILES, "Group.Files");
	auto *filesForm = section_form(filesBox);
	m_bufferDir = new QLineEdit(filesBox);
	m_outputDir = new QLineEdit(filesBox);
	filesForm->addRow(rr_qtext("Label.BufferDir"), dir_row(m_bufferDir, true));
	filesForm->addRow(rr_qtext("Label.OutputDir"), dir_row(m_outputDir, false));
	m_filename = new QLineEdit(filesBox);
	filesForm->addRow(rr_qtext("Label.Filename"), m_filename);

	/* Video and audio: with an OBS source the manual rows are hidden and a
	 * summary of what OBS's Output settings resolve to takes their place
	 * (the buffer resolves them again at every start). */
	QWidget *encBox = add_section(root, SEC_ENCODING, "Group.Encoding");
	auto *encCol = new QVBoxLayout(encBox);
	encCol->setContentsMargins(0, 0, 0, 0);
	auto *sourceForm = new QFormLayout();
	sourceForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	m_source = new QComboBox(encBox);
	m_source->addItem(rr_qtext("Source.Recording"), RR_SOURCE_RECORDING);
	m_source->addItem(rr_qtext("Source.Streaming"), RR_SOURCE_STREAMING);
	m_source->addItem(rr_qtext("Source.Manual"), RR_SOURCE_MANUAL);
	m_sourceSummary = muted_label(encBox);
	m_sourceSummary->setWordWrap(true);
	m_sourceSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
	auto *sourceField = new QVBoxLayout();
	sourceField->setSpacing(4);
	sourceField->addWidget(m_source);
	sourceField->addWidget(m_sourceSummary);
	sourceForm->addRow(rr_qtext("Label.SettingsSource"), sourceField);
	encCol->addLayout(sourceForm);

	m_manualPane = new QWidget(encBox);
	m_manualForm = new QFormLayout(m_manualPane);
	m_manualForm->setContentsMargins(0, 0, 0, 0);
	m_manualForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

	m_encoder = new QComboBox(m_manualPane);
	m_manualForm->addRow(rr_qtext("Label.Encoder"), m_encoder);

	m_rateControl = new QComboBox(m_manualPane);
	m_rateControl->addItem(rr_qtext("RC.CBR"), RR_RC_CBR);
	m_rateControl->addItem(rr_qtext("RC.CQP"), RR_RC_CQP);
	m_manualForm->addRow(rr_qtext("Label.RateControl"), m_rateControl);

	m_bitrate = new QSpinBox(m_manualPane);
	m_bitrate->setRange(1000, 150000);
	m_bitrate->setSingleStep(1000);
	m_bitrate->setSuffix(rr_qtext("Unit.Kbps"));
	m_manualForm->addRow(rr_qtext("Label.Bitrate"), m_bitrate);

	m_cq = new QSpinBox(m_manualPane);
	m_cq->setRange(1, 51);
	m_manualForm->addRow(rr_qtext("Label.CQ"), m_cq);

	auto *trackRow = new QHBoxLayout();
	for (int i = 0; i < 6; i++) {
		m_tracks[i] = new QCheckBox(QString::number(i + 1), m_manualPane);
		m_tracks[i]->setToolTip(rr_qtext("Label.Track").arg(i + 1));
		trackRow->addWidget(m_tracks[i]);
	}
	trackRow->addStretch();
	m_manualForm->addRow(rr_qtext("Label.AudioTracks"), trackRow);

	m_audioBitrate = new QSpinBox(m_manualPane);
	m_audioBitrate->setRange(64, 320);
	m_audioBitrate->setSingleStep(16);
	m_audioBitrate->setSuffix(rr_qtext("Unit.Kbps"));
	m_manualForm->addRow(rr_qtext("Label.AudioBitrate"), m_audioBitrate);

	/* The JSON box is for encoder options the form has no field for, so it
	 * stays folded unless it holds something. */
	m_extraToggle = new QToolButton(m_manualPane);
	m_extraToggle->setText(rr_qtext("Label.ExtraSettings"));
	flat_fold_button(m_extraToggle, false);
	m_extraToggle->setArrowType(Qt::RightArrow);
	m_manualForm->addRow(m_extraToggle);
	m_extra = new QPlainTextEdit(m_manualPane);
	m_extra->setMaximumHeight(88); /* ~3 lines */
	m_extra->setPlaceholderText(QStringLiteral("{ \"key\": \"value\" }"));
	m_manualForm->addRow(m_extra);
	connect(m_extraToggle, &QToolButton::toggled, this, [this](bool on) { set_extra_open(on); });

	encCol->addWidget(m_manualPane);

	/* Process watcher (2 s UI-thread scan, see src/ui/process-watch.cpp).
	 * The app list comes first because both options act on it. */
	QWidget *watchBox = add_section(root, SEC_WATCH, "Watch.Group");
	auto *watchForm = section_form(watchBox);
	m_watchNames = new QLineEdit(watchBox);
	m_watchNames->setPlaceholderText(rr_qtext("Watch.NamesPlaceholder"));
	m_watchNames->setToolTip(rr_qtext("Watch.NamesTip"));
	watchForm->addRow(rr_qtext("Watch.Names"), m_watchNames);
	m_watchAutostart = new QCheckBox(rr_qtext("Watch.Autostart"), watchBox);
	watchForm->addRow(m_watchAutostart);
	m_watchFollow = new QCheckBox(rr_qtext("Watch.Follow"), watchBox);
	m_watchSource = new QComboBox(watchBox);
	m_watchSource->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	m_watchSource->setMinimumContentsLength(16);
	auto *followRow = new QHBoxLayout();
	followRow->addWidget(m_watchFollow);
	followRow->addWidget(m_watchSource, 1);
	watchForm->addRow(followRow);
	connect(m_watchFollow, &QCheckBox::toggled, m_watchSource, &QWidget::setEnabled);

	root->addStretch();
	auto *note = muted_label(this);
	note->setText(rr_qtext("Note.SettingsLocked"));
	note->setWordWrap(true);
	root->addWidget(note);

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

	connect(m_source, &QComboBox::currentIndexChanged, this, [this](int) {
		update_source_enabled();
		fit_height();
	});
	connect(m_scope, &QComboBox::currentIndexChanged, this, [this](int) { update_section_summaries(); });
	connect(m_encoder, &QComboBox::currentIndexChanged, this, [this](int) { update_section_summaries(); });
	connect(m_outputDir, &QLineEdit::textChanged, this, [this](const QString &) { update_section_summaries(); });
	connect(m_watchNames, &QLineEdit::textChanged, this, [this](const QString &) { update_section_summaries(); });
	connect(m_watchAutostart, &QCheckBox::toggled, this, [this](bool) { update_section_summaries(); });
	connect(m_watchFollow, &QCheckBox::toggled, this, [this](bool) { update_section_summaries(); });
	for (int id = 0; id < SEC_COUNT; id++)
		set_section_open(id, section_saved_open(id), false);

	/* Each section has its own form, so give every row label the widest
	 * label's width and the fields of all sections start in one column. */
	QList<QWidget *> labels;
	int labelWidth = 0;
	for (QFormLayout *form : findChildren<QFormLayout *>()) {
		for (int row = 0; row < form->rowCount(); row++) {
			QLayoutItem *item = form->itemAt(row, QFormLayout::LabelRole);
			if (!item || !item->widget())
				continue;
			labels << item->widget();
			labelWidth = qMax(labelWidth, item->widget()->sizeHint().width());
		}
	}
	for (QWidget *label : labels)
		label->setMinimumWidth(labelWidth);
}

void ReplayToDiskDialog::set_extra_open(bool open)
{
	m_extraToggle->blockSignals(true);
	m_extraToggle->setChecked(open);
	m_extraToggle->blockSignals(false);
	m_extraToggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
	m_manualForm->setRowVisible(m_extra, open);
	fit_height();
}

/* Hiding rows leaves the window at its old height, so shrink it to what the
 * layout needs at the current width. Deferred until the layout has settled. */
void ReplayToDiskDialog::fit_height()
{
	QTimer::singleShot(0, this, [this]() {
		if (!layout() || !isVisible())
			return;
		layout()->activate();
		const int h = layout()->hasHeightForWidth() ? layout()->totalHeightForWidth(width())
							    : layout()->totalSizeHint().height();
		resize(width(), h);
	});
}

int ReplayToDiskDialog::selected_source() const
{
	return m_source->currentData().toInt();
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

/* Only the value the selected rate control uses is shown. */
void ReplayToDiskDialog::update_rc_enabled()
{
	const int rc = m_rateControl->currentData().toInt();
	m_manualForm->setRowVisible(m_bitrate, rc == RR_RC_CBR);
	m_manualForm->setRowVisible(m_cq, rc == RR_RC_CQP);
	fit_height();
}

void ReplayToDiskDialog::update_source_enabled()
{
	/* Hidden fields keep the last manual values: with an OBS source the
	 * buffer does not use them, and they return when Manual is selected. */
	const bool manual = selected_source() == RR_SOURCE_MANUAL;
	m_manualPane->setVisible(manual);
	m_sourceSummary->setVisible(!manual);
	update_rc_enabled();
	update_disk_line(); /* the estimate and summary follow the source choice */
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

	m_source->blockSignals(true);
	const int src_idx = m_source->findData(m_saved.settings_source);
	m_source->setCurrentIndex(src_idx < 0 ? m_source->findData(RR_SOURCE_MANUAL) : src_idx);
	m_source->blockSignals(false);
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
	m_watchSource->setEnabled(m_saved.watch_follow);

	const QString extra_saved = QString::fromUtf8(m_saved.extra_encoder_settings).trimmed();
	set_extra_open(!extra_saved.isEmpty() && extra_saved != QStringLiteral("{}"));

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
	cfg->settings_source = selected_source();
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
	m_diskLine->setText(rr_qtext("Disk.Short").arg(gb, 0, 'f', 1));
	m_diskLine->setToolTip(rr_qtext("Disk.Estimate").arg(gb, 0, 'f', 1).arg(gb, 0, 'f', 1).arg(source));
	if (cfg.settings_source != RR_SOURCE_MANUAL)
		m_sourceSummary->setText(source_summary(cfg));
	update_section_summaries();
}

/* One line saying what OBS's Output settings resolve to, the same values
 * the next buffer start will use. */
QString ReplayToDiskDialog::source_summary(const struct rr_config &cfg) const
{
	QString encoder = rr_qtext("Encoder.Auto");
	if (cfg.video_encoder[0]) {
		const char *name = obs_encoder_get_display_name(cfg.video_encoder);
		encoder = QString::fromUtf8(name && *name ? name : cfg.video_encoder);
	}
	const QString video = cfg.rate_control == RR_RC_CQP ? rr_qtext("Summary.CQP").arg(cfg.cq_level)
							    : rr_qtext("Summary.CBR").arg(cfg.bitrate_kbps);
	QStringList tracks;
	for (int i = 0; i < 6; i++) {
		if (cfg.audio_tracks & (1 << i))
			tracks << QString::number(i + 1);
	}
	const QString audio =
		rr_qtext(tracks.size() == 1 ? "Summary.Track" : "Summary.Tracks").arg(tracks.join(QStringLiteral(", ")));
	return rr_qtext("Summary.Line").arg(encoder, video, audio).arg(cfg.audio_bitrate_kbps);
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
		if (strcmp(over_key, "Watch.Names") == 0) {
			reveal_section(SEC_WATCH);
		} else if (strcmp(over_key, "Label.ExtraSettings") == 0) {
			reveal_section(SEC_ENCODING);
			set_extra_open(true);
		} else {
			reveal_section(SEC_FILES);
		}
		QMessageBox::warning(
			this, windowTitle(),
			rr_qtext("Error.FieldTooLong").arg(field).arg(over_bytes).arg((qlonglong)(over_cap - 1)));
		return false;
	}

	/* The engine merges only valid JSON and drops the rest. Refuse a value
	 * that it would ignore at the next buffer start. Only Manual uses the
	 * box, and with an OBS source it is hidden, so it is checked there. */
	const QString extra_problem =
		cfg.settings_source == RR_SOURCE_MANUAL ? extra_json_problem(m_extra->toPlainText()) : QString();
	if (!extra_problem.isEmpty()) {
		reveal_section(SEC_ENCODING);
		set_extra_open(true);
		QMessageBox::warning(this, windowTitle(), extra_problem);
		return false;
	}

	/* buffer folder validated against the effective output folder,
	 * exactly as the engine will at start (5.5 step 2) */
	char buf[RR_PATHLEN] = "";
	char out[RR_PATHLEN] = "";
	rr_plugin_effective_dirs(&cfg, buf, sizeof(buf), out, sizeof(out));
	const int buf_check = rr_paths_check_buffer_dir(buf, out);
	const int out_check = rr_paths_check_output_dir(cfg.output_dir);
	const bool name_ok = !cfg.filename_format[0] || rr_paths_is_safe_filename(cfg.filename_format);
	if (buf_check != RR_PATH_OK || out_check != RR_PATH_OK || !name_ok)
		reveal_section(SEC_FILES);
	switch (buf_check) {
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
	switch (out_check) {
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
		reveal_section(SEC_ENCODING);
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.TrackRequired"));
		return false;
	}
	/* Filename format: a valid Windows file name only — a separator or colon
	 * would let the save escape the output folder, and '< > " | ? *', a
	 * trailing dot/space or a reserved device name would fail every file open
	 * (the engine also re-checks the generated name and falls back to the
	 * default with a warning). */
	if (!name_ok) {
		QMessageBox::warning(this, windowTitle(), rr_qtext("Error.FilenameFormat"));
		return false;
	}

	/* An enabled watcher toggle with an empty parsed name list, or Follow
	 * without a picked source, no-ops on every tick (process-watch.cpp
	 * watch_tick). Refuse before saving, so nothing inert is stored. */
	if (cfg.watch_autostart || cfg.watch_follow) {
		if (rr_process_watch_name_count(cfg.watch_names) == 0) {
			reveal_section(SEC_WATCH);
			QMessageBox::warning(this, windowTitle(), rr_qtext("Error.WatchNamesEmpty"));
			return false;
		}
	}
	if (cfg.watch_follow && !cfg.watch_source_id[0]) {
		reveal_section(SEC_WATCH);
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
	const char *dot = "#808080"; /* off */
	if (st.state == RR_STATE_BUFFERING)
		dot = "#3fb950";
	else if (st.state == RR_STATE_SAVING)
		dot = "#4c9fe8";
	else if (st.state != RR_STATE_OFF)
		dot = "#d29922"; /* starting or stopping */
	/* The OBS theme sets label fonts by style sheet, so size the dot there too. */
	m_stateDot->setStyleSheet(QStringLiteral("color: %1; font-size: 16pt;").arg(QLatin1String(dot)));

	auto set_line = [](QLabel *label, const QString &text) {
		if (label->text() != text)
			label->setText(text);
		label->setVisible(!text.isEmpty());
	};
	set_line(m_hintLine, rr_save_waiting(st) ? rr_qtext("Status.NothingBuffered") : QString());
	set_line(m_savedLine,
		 st.last_saved[0] ? rr_qtext("Status.LastSaved").arg(QString::fromUtf8(st.last_saved)) : QString());
	/* A refusal only makes sense while the buffer is off: a later start
	 * clears the line instead of holding a stale error for 8 s. */
	if (st.state != RR_STATE_OFF)
		m_notice.clear();
	QString error;
	if (!m_notice.isEmpty() && QDateTime::currentMSecsSinceEpoch() < m_noticeUntil)
		error = m_notice;
	else if (st.last_error[0])
		error = rr_qtext("Status.LastError").arg(QString::fromUtf8(st.last_error));
	set_line(m_errorLine, error);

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
