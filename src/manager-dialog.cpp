/*
Schnusky Plugin Manager
Copyright (C) 2026 hjmeneses

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include "manager-dialog.hpp"
#include "checker.hpp"
#include "health-fix.hpp"
#include "store.hpp"
#include "updater.hpp"

#include <obs-module.h>
#include <plugin-support.h>

#include <algorithm>

#include <QApplication>
#include <QCheckBox>
#include <QDate>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QEvent>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QStyle>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

using namespace spm;

namespace {

QString T(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

// Qt no trae traducido su botón Yes dentro de OBS (Cancel sí, lo traduce OBS): se le pone el texto aquí
void translateYes(QMessageBox &box)
{
	if (QAbstractButton *yes = box.button(QMessageBox::Yes))
		yes->setText(T("Button.Yes"));
}

bool confirm(QWidget *parent, const QString &title, const QString &text,
	     QMessageBox::StandardButton preferred = QMessageBox::Yes)
{
	QMessageBox box(QMessageBox::Question, title, text, QMessageBox::Yes | QMessageBox::Cancel, parent);
	box.setDefaultButton(preferred);
	translateYes(box);
	return box.exec() == QMessageBox::Yes;
}

QString originText(Origin o)
{
	switch (o) {
	case Origin::Core:
		return T("Origin.Core");
	case Origin::New:
		return T("Origin.New");
	case Origin::Legacy:
		return T("Origin.Legacy");
	case Origin::ProgramFiles:
		return T("Origin.ProgramFiles");
	case Origin::Other:
		break;
	}
	return T("Origin.Other");
}

QString stateText(LoadState s)
{
	switch (s) {
	case LoadState::Loaded:
		return T("State.Loaded");
	case LoadState::Disabled:
		return T("State.Disabled");
	case LoadState::Failed:
		return T("State.Failed");
	case LoadState::NotLoaded:
		break;
	}
	return T("State.NotLoaded");
}

QString sourceText(VersionSource s)
{
	switch (s) {
	case VersionSource::Core:
		return T("Source.Core");
	case VersionSource::Manifest:
		return T("Source.Manifest");
	case VersionSource::Log:
		return T("Source.Log");
	case VersionSource::FileInfo:
		return T("Source.FileInfo");
	case VersionSource::None:
		break;
	}
	return {};
}

struct ProblemText {
	QString title;
	QString detail;
	QString fix;
};

ProblemText describe(const Problem &p)
{
	const QString first = p.paths.value(0);
	switch (p.kind) {
	case ProblemKind::Duplicate:
		return {T("Problem.Duplicate"), T("Problem.Duplicate.Detail").arg(first, p.paths.value(1)),
			T("Problem.Duplicate.Fix")};
	case ProblemKind::Legacy:
		return {T("Problem.Legacy"), first, T("Problem.Legacy.Fix").arg(p.module)};
	case ProblemKind::ProgramFiles:
		return {T("Problem.ProgramFiles"), first, T("Problem.ProgramFiles.Fix")};
	case ProblemKind::StrayFolder:
		return {T("Problem.StrayFolder"),
			p.detail.isEmpty() ? first : T("Problem.StrayFolder.Dll").arg(first, p.detail),
			T("Problem.StrayFolder.Fix")};
	case ProblemKind::OrphanDll:
		return {T("Problem.Orphan"), T("Problem.Orphan.Detail").arg(first, p.detail), T("Problem.Orphan.Fix")};
	case ProblemKind::FailedToLoad:
		return {T("Problem.Failed"), p.detail.isEmpty() ? first : p.detail, T("Problem.Failed.Fix")};
	case ProblemKind::NoHardware:
		return {T("Problem.NoHardware"), p.detail.isEmpty() ? first : p.detail, T("Problem.NoManifest.Fix")};
	case ProblemKind::NoManifest:
		break;
	}
	return {T("Problem.NoManifest"), T("Problem.NoManifest.Detail"), T("Problem.NoManifest.Fix")};
}

QString fixErrorText(const FixPlan &plan)
{
	switch (plan.error) {
	case FixError::Pending:
		return T("Fix.Cannot.Pending");
	case FixError::Msi:
		return T("Fix.Cannot.Msi");
	case FixError::Missing:
		return T("Fix.Cannot.Missing").arg(plan.errorDetail);
	case FixError::NotSupported:
	case FixError::None:
		break;
	}
	return T("Fix.Cannot.NotSupported");
}

// Lo que va a pasar con un arreglo, para la confirmación
QString planText(const FixPlan &plan)
{
	QStringList parts;
	if (plan.type == QStringLiteral("move")) {
		parts << T("Fix.Confirm.Move").arg(plan.name, plan.target);
		parts << T("Fix.Confirm.Moves").arg(plan.moved.join(QStringLiteral(", ")));
		if (!plan.shared.isEmpty())
			parts << T("Fix.Confirm.Shared").arg(plan.shared.join(QStringLiteral(", ")));
		if (!plan.installers.isEmpty())
			parts << T("Fix.Confirm.Unregister").arg(plan.installers.join(QStringLiteral(", ")));
		if (!plan.installerNote.isEmpty())
			parts << T("Fix.Note.Installer").arg(plan.installerNote);
	} else {
		parts << T("Fix.Confirm.Clean").arg(plan.name, plan.removes.join(QLatin1Char('\n')));
		if (!plan.strayDlls.isEmpty())
			parts << T("Fix.Note.StrayDll").arg(plan.strayDlls);
	}
	if (plan.admin)
		parts << T("Fix.Confirm.Admin");
	const bool rescue = plan.problem.kind == ProblemKind::StrayFolder ||
			    plan.problem.kind == ProblemKind::OrphanDll;
	parts << (rescue ? T("Fix.Confirm.BackupRescue") : T("Fix.Confirm.Backup"));
	return parts.join(QStringLiteral("\n\n"));
}

// "Volver a 1.2.0", "1.2.0 (antes de moverlo)" o "lo que se quitó"
QString backupLabel(const Backup &b)
{
	const QString fix = UpdateService::backupFix(b);
	if (fix == QStringLiteral("move"))
		return T("Backup.BeforeMove").arg(b.version);
	if (fix == QStringLiteral("clean"))
		return T("Backup.Clean");
	return b.version;
}

QTableWidget *makeTable(const QStringList &headers, QWidget *parent)
{
	auto *table = new QTableWidget(0, int(headers.size()), parent);
	table->setHorizontalHeaderLabels(headers);
	table->setEditTriggers(QAbstractItemView::NoEditTriggers);
	table->setSelectionBehavior(QAbstractItemView::SelectRows);
	table->setSelectionMode(QAbstractItemView::SingleSelection);
	table->setAlternatingRowColors(true);
	table->setWordWrap(false);
	table->verticalHeader()->hide();
	table->horizontalHeader()->setStretchLastSection(true);
	table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
	table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
	return table;
}

QTableWidgetItem *item(const QString &text, const QString &tooltip = QString())
{
	auto *it = new QTableWidgetItem(text);
	if (!tooltip.isEmpty())
		it->setToolTip(tooltip);
	return it;
}

// Ancho y alto mínimos según la fuente, sin hoja de estilo: el tema de OBS sigue dibujando el botón
void roomyButton(QPushButton *button)
{
	if (!button)
		return;
	const QFontMetrics fm(button->font());
	const int padX = fm.horizontalAdvance(QStringLiteral("MM"));
	const int padY = fm.height() / 2;
	button->setMinimumWidth(fm.horizontalAdvance(button->text()) + 2 * padX);
	button->setMinimumHeight(fm.height() + 2 * padY);
}

void openFolderOf(const QString &path)
{
	if (path.isEmpty())
		return;
	const QFileInfo fi(path);
	const QString dir = fi.isDir() ? fi.absoluteFilePath() : fi.absolutePath();
	QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

QString updateText(const CheckResult &r)
{
	switch (r.status) {
	case UpdateStatus::UpToDate:
		return T("Update.UpToDate");
	case UpdateStatus::UpdateAvailable:
		return T("Update.Available");
	case UpdateStatus::Unconfirmed:
		return T("Update.Unconfirmed");
	case UpdateStatus::UnknownInstalled:
		return T("Update.UnknownInstalled");
	case UpdateStatus::NoSource:
		return T("Update.NoSource");
	case UpdateStatus::RateLimited:
		return T("Update.RateLimited");
	case UpdateStatus::Error:
		return T("Update.Error");
	case UpdateStatus::Ignored:
		return T("Update.Ignored");
	case UpdateStatus::NeedsNewerObs:
		return T("Update.NeedsNewerObs").arg(r.newerObs);
	case UpdateStatus::NotChecked:
		break;
	}
	return {};
}

QString latestSourceText(LatestSource s)
{
	switch (s) {
	case LatestSource::GitHub:
		return QStringLiteral("GitHub");
	case LatestSource::Forum:
		return T("Latest.Forum");
	case LatestSource::Catalog:
		return T("Latest.Catalog");
	case LatestSource::None:
		break;
	}
	return {};
}

// Página que conviene abrir para un plugin: la del último release, si no el repo o el foro
QString pageFor(const CheckResult &r)
{
	if (!r.latestUrl.isEmpty())
		return r.latestUrl;
	if (!r.repo.isEmpty())
		return QStringLiteral("https://github.com/") + r.repo;
	return r.forumUrl;
}

// Lo mismo que acepta el chequeo: owner/repo, URL de GitHub o página del recurso en el foro
bool validSource(const QString &text)
{
	static const QRegularExpression plain(QStringLiteral("^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$"));
	return plain.match(text).hasMatch() ||
	       text.startsWith(QStringLiteral("https://github.com/"), Qt::CaseInsensitive) ||
	       text.startsWith(QStringLiteral("https://obsproject.com/forum/resources/"), Qt::CaseInsensitive);
}

// Colores de los iconos de la fila: tenue en reposo, acento al pasar el ratón
QColor dimColor(const QPalette &palette)
{
	QColor c = palette.color(QPalette::Text);
	c.setAlpha(120);
	return c;
}

QColor accentColor(const QPalette &palette)
{
	QColor c = palette.color(QPalette::Highlight);
	return c.lightness() < 150 ? c.lighter(170) : c;
}

QPixmap drawGlyph(const QColor &color, bool ban)
{
	constexpr qreal scale = 2.0; // nítido en pantallas con escala
	QPixmap pm(int(16 * scale), int(16 * scale));
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	p.scale(scale, scale);
	p.setPen(QPen(color, 1.3));
	p.drawEllipse(QPointF(8, 8), 6.2, 6.2);
	if (ban) {
		p.drawLine(QPointF(3.6, 12.4), QPointF(12.4, 3.6));
	} else {
		p.setPen(QPen(color, 1.6, Qt::SolidLine, Qt::RoundCap));
		p.drawLine(QPointF(8, 7.3), QPointF(8, 11.3));
		p.setPen(Qt::NoPen);
		p.setBrush(color);
		p.drawEllipse(QPointF(8, 4.9), 1.0, 1.0);
	}
	p.end();
	pm.setDevicePixelRatio(scale);
	return pm;
}

// ⓘ de contorno para "detalles"; en la fila seleccionada, con el color del texto seleccionado
QIcon infoIcon(const QPalette &palette, bool lit)
{
	QIcon icon(drawGlyph(lit ? accentColor(palette) : dimColor(palette), false));
	icon.addPixmap(drawGlyph(palette.color(QPalette::HighlightedText), false), QIcon::Selected);
	return icon;
}

// ⊘ gris: plugin apagado o que no cargó por decisión de OBS (no un error)
QIcon offIcon(const QPalette &palette)
{
	return QIcon(drawGlyph(palette.color(QPalette::PlaceholderText), true));
}
// Flecha hacia arriba con el color de acento del tema (la estándar es oscura y no se ve en temas oscuros)
QIcon arrowIcon(const QPalette &palette, bool onAccent = false)
{
	constexpr qreal scale = 2.0;
	QPixmap pm(int(16 * scale), int(16 * scale));
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	p.scale(scale, scale);
	QColor color = palette.color(onAccent ? QPalette::HighlightedText : QPalette::Highlight);
	if (!onAccent && color.lightness() < 150)
		color = color.lighter(170);
	p.setPen(QPen(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	QPainterPath arrow;
	arrow.moveTo(8, 13.5);
	arrow.lineTo(8, 3);
	arrow.moveTo(3.5, 7.5);
	arrow.lineTo(8, 3);
	arrow.lineTo(12.5, 7.5);
	p.drawPath(arrow);
	p.end();
	pm.setDevicePixelRatio(scale);
	return QIcon(pm);
}

// Botón compacto para dentro de una celda: aire a los lados, alto de la fila
QPushButton *cellButton(const QString &text, QWidget *parent)
{
	auto *b = new QPushButton(text, parent);
	const QFontMetrics fm(b->font());
	b->setMinimumWidth(fm.horizontalAdvance(text) + 2 * fm.horizontalAdvance(QStringLiteral("MM")));
	b->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
	b->setCursor(Qt::PointingHandCursor);
	return b;
}

// La acción principal con el color de acento; el resto de botones siguen el tema
void accentButton(QPushButton *b)
{
	const QPalette pal = b->palette();
	const QColor bg = pal.color(QPalette::Highlight);
	const QColor fg = pal.color(QPalette::HighlightedText);
	b->setStyleSheet(
		QStringLiteral("QPushButton { background-color: %1; color: %2; border: none; border-radius: 4px;"
			       " padding: 3px 12px; }"
			       "QPushButton:hover { background-color: %3; }"
			       "QPushButton:pressed { background-color: %4; }"
			       "QPushButton:disabled { background-color: %5; color: %6; }")
			.arg(bg.name(), fg.name(), bg.lighter(115).name(), bg.darker(115).name(),
			     pal.color(QPalette::Button).name(), pal.color(QPalette::PlaceholderText).name()));
	b->setIcon(arrowIcon(pal, true));
}

// Lo necesario para actualizar un módulo, con lo que ya se sabe del inventario y de la revisión
bool requestFor(const Inventory &inv, const QString &module, UpdateRequest *req)
{
	for (const Plugin &p : inv.plugins) {
		if (p.module != module)
			continue;
		const CheckResult r = CheckService::instance()->results().value(module);
		*req = {p.module,     p.displayName, r.repo,   r.latest,  p.version,
			p.binaryPath, p.dataPath,    p.origin, r.forumUrl};
		req->viaForum = r.source == LatestSource::Forum;
		return true;
	}
	return false;
}

QString link(const QString &url)
{
	const QString e = url.toHtmlEscaped();
	return QStringLiteral("<a href=\"%1\">%1</a>").arg(e);
}

// Columnas de la tabla de plugins; lo demás está en los detalles (el ojo)
enum PluginColumn { ColEye, ColName, ColVersion, ColLatest, ColUpdate, ColMore };
// Columnas del árbol de salud: grupo por tipo de problema, un hijo por plugin
enum ProblemColumn { PColProblem, PColDetail, PColFix, PColAction };
// Columnas de la pestaña de nuevos
enum NewColumn { NColPlugin, NColAuthor, NColPublished, NColUpdated, NColDownloads, NColNotes, NColAction, NColCount };

constexpr int RoleBinary = Qt::UserRole;
constexpr int RoleCore = Qt::UserRole + 1;
constexpr int RoleIndex = Qt::UserRole + 2; // índice en inventory_.plugins (las filas se reordenan)
constexpr int RoleHasUpdate = Qt::UserRole + 3;

} // namespace

ManagerDialog::ManagerDialog(QWidget *parent) : QDialog(parent)
{
	setWindowTitle(T("WindowTitle"));
	setAttribute(Qt::WA_DeleteOnClose, false);
	resize(1180, 640);

	summary_ = new QLabel(this);
	summary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
	summary_->setWordWrap(true);

	// Lo que pasó al cerrar OBS: un aviso que se cierra, no una línea más del resumen
	banner_ = new QFrame(this);
	banner_->setObjectName(QStringLiteral("appliedBanner"));
	auto *bannerLayout = new QHBoxLayout(banner_);
	bannerLayout->setContentsMargins(10, 6, 6, 6);
	bannerText_ = new QLabel(banner_);
	bannerText_->setWordWrap(true);
	bannerText_->setTextInteractionFlags(Qt::TextSelectableByMouse);
	bannerLayout->addWidget(bannerText_, 1);
	auto *bannerClose = new QToolButton(banner_);
	bannerClose->setText(QStringLiteral("✕"));
	bannerClose->setAutoRaise(true);
	bannerClose->setToolTip(T("Banner.Close"));
	connect(bannerClose, &QToolButton::clicked, this, [this] {
		applied_.clear();
		banner_->hide();
	});
	bannerLayout->addWidget(bannerClose);
	banner_->hide();

	catalogBanner_ = new QFrame(this);
	catalogBanner_->setObjectName(QStringLiteral("catalogBanner"));
	catalogBanner_->setStyleSheet(
		QStringLiteral("QFrame#catalogBanner { background-color: rgba(60, 130, 220, 40);"
			       " border: 1px solid rgba(60, 130, 220, 140); border-radius: 6px; }"));
	auto *catalogLayout = new QHBoxLayout(catalogBanner_);
	catalogLayout->setContentsMargins(10, 6, 6, 6);
	catalogText_ = new QLabel(catalogBanner_);
	catalogText_->setWordWrap(true);
	catalogLayout->addWidget(catalogText_, 1);
	catalogUpdate_ = new QPushButton(catalogBanner_);
	connect(catalogUpdate_, &QPushButton::clicked, this, [this] { startUpdate(QString::fromUtf8(PLUGIN_NAME)); });
	catalogLayout->addWidget(catalogUpdate_);
	catalogBanner_->hide();

	plugins_ = makeTable(
		{QString(), T("Col.Plugin"), T("Col.Installed"), T("Col.Latest"), T("Col.Update"), QString()}, this);
	plugins_->horizontalHeader()->setStretchLastSection(false);
	for (int col : {int(ColEye), int(ColVersion), int(ColLatest), int(ColUpdate), int(ColMore)})
		plugins_->horizontalHeader()->setSectionResizeMode(col, QHeaderView::ResizeToContents);
	plugins_->horizontalHeader()->setSectionResizeMode(ColName, QHeaderView::Stretch);
	// Filas con aire: caben los botones de actualizar sin apretarse
	plugins_->verticalHeader()->setDefaultSectionSize(QFontMetrics(plugins_->font()).height() * 2 + 6);
	plugins_->setContextMenuPolicy(Qt::CustomContextMenu);
	plugins_->setMouseTracking(true);
	plugins_->viewport()->installEventFilter(this);
	connect(plugins_, &QTableWidget::cellEntered, this, [this](int row, int column) { setHover(row, column); });
	connect(plugins_, &QWidget::customContextMenuRequested, this, [this](const QPoint &p) { showMenu(p); });

	problems_ = new QTreeWidget(this);
	problems_->setColumnCount(4);
	problems_->setHeaderLabels({T("Col.Problem"), T("Col.Detail"), T("Col.Fix"), QString()});
	problems_->setAlternatingRowColors(true);
	problems_->setUniformRowHeights(true);
	problems_->setSelectionMode(QAbstractItemView::SingleSelection);
	problems_->header()->setStretchLastSection(false);
	problems_->header()->setSectionResizeMode(PColFix, QHeaderView::Stretch);
	problems_->header()->setSectionResizeMode(PColAction, QHeaderView::ResizeToContents);
	// Las columnas se miden con lo visible: al abrir un grupo se vuelven a medir
	connect(problems_, &QTreeWidget::itemExpanded, this, [this] {
		problems_->resizeColumnToContents(PColProblem);
		problems_->resizeColumnToContents(PColDetail);
		problems_->setColumnWidth(PColDetail, qMin(problems_->columnWidth(PColDetail), 520));
	});

	tabs_ = new QTabWidget(this);
	// La tabla con un aviso encima para cuando el filtro la deja vacía
	auto *pluginsPage = new QWidget(this);
	auto *pluginsGrid = new QGridLayout(pluginsPage);
	pluginsGrid->setContentsMargins(0, 0, 0, 0);
	pluginsGrid->addWidget(plugins_, 0, 0);
	empty_ = new QLabel(pluginsPage);
	empty_->setAlignment(Qt::AlignCenter);
	empty_->setAttribute(Qt::WA_TransparentForMouseEvents);
	QFont emptyFont = empty_->font();
	emptyFont.setPointSizeF(emptyFont.pointSizeF() * 1.25);
	empty_->setFont(emptyFont);
	empty_->hide();
	pluginsGrid->addWidget(empty_, 0, 0, Qt::AlignCenter);
	tabs_->addTab(pluginsPage, T("Tab.Plugins"));
	tabs_->addTab(problems_, T("Tab.Health"));

	// Nuevos en el foro (SPEC.md, sección 9c): una tabla con su explicación arriba
	newPage_ = new QWidget(this);
	auto *newLayout = new QVBoxLayout(newPage_);
	newLayout->setContentsMargins(0, 6, 0, 0);
#if defined(_WIN32)
	auto *newHint = new QLabel(T("New.Hint"), newPage_);
#elif defined(__APPLE__)
	auto *newHint = new QLabel(T("New.Hint.NoInstall").arg(QStringLiteral("macOS")), newPage_);
#else
	auto *newHint = new QLabel(T("New.Hint.NoInstall").arg(QStringLiteral("Linux")), newPage_);
#endif
	newHint->setWordWrap(true);
	newLayout->addWidget(newHint);
	auto *newGrid = new QGridLayout;
	newPlugins_ = new QTableWidget(0, NColCount, newPage_);
	newPlugins_->setHorizontalHeaderLabels({T("New.Col.Plugin"), T("New.Col.Author"), T("New.Col.Published"),
						T("New.Col.Updated"), T("New.Col.Downloads"), T("New.Col.Notes"),
						QString()});
	newPlugins_->verticalHeader()->hide();
	newPlugins_->setEditTriggers(QAbstractItemView::NoEditTriggers);
	newPlugins_->setSelectionBehavior(QAbstractItemView::SelectRows);
	newPlugins_->setSelectionMode(QAbstractItemView::SingleSelection);
	newPlugins_->setAlternatingRowColors(true);
	newPlugins_->setWordWrap(false);
	newPlugins_->setTextElideMode(Qt::ElideMiddle); // que no se pierda la versión, al final del nombre
	newPlugins_->horizontalHeader()->setSectionResizeMode(NColNotes, QHeaderView::Stretch);
	newPlugins_->horizontalHeader()->setSectionResizeMode(NColAction, QHeaderView::ResizeToContents);
	newGrid->addWidget(newPlugins_, 0, 0);
	newEmpty_ = new QLabel(newPage_);
	newEmpty_->setAlignment(Qt::AlignCenter);
	newEmpty_->setAttribute(Qt::WA_TransparentForMouseEvents);
	newEmpty_->hide();
	newGrid->addWidget(newEmpty_, 0, 0, Qt::AlignCenter);
	newLayout->addLayout(newGrid, 1);
	tabs_->addTab(newPage_, T("Tab.New"));

	// Vale para las tres pestañas y no le quita alto a la tabla
	listDate_ = new QLabel(this);
	listDate_->setTextInteractionFlags(Qt::TextSelectableByMouse);
	listDate_->setContentsMargins(12, 0, 6, 0);
	tabs_->setCornerWidget(listDate_, Qt::TopRightCorner);
	connect(tabs_, &QTabWidget::currentChanged, this, [this] { updateTabControls(); });

	status_ = new QLabel(this);
	status_->setTextInteractionFlags(Qt::TextSelectableByMouse);

	showCore_ = new QCheckBox(T("ShowCore"), this);
	connect(showCore_, &QCheckBox::toggled, this, [this] { applyFilter(); });
	onlyUpdates_ = new QCheckBox(T("OnlyUpdates"), this);
	connect(onlyUpdates_, &QCheckBox::toggled, this, [this] { applyFilter(); });

	updateAll_ = new QPushButton(this);
	updateAll_->setIcon(arrowIcon(palette()));
	updateAll_->hide();
	connect(updateAll_, &QPushButton::clicked, this, [this] { startUpdateAll(); });
	checkNow_ = new QPushButton(T("CheckNow"), this);
	connect(checkNow_, &QPushButton::clicked, this, [this] { refresh(true); });
	auto *exportButton = new QPushButton(T("Export"), this);
	connect(exportButton, &QPushButton::clicked, this, [this] { exportList(); });
	auto *importButton = new QPushButton(T("Import"), this);
	connect(importButton, &QPushButton::clicked, this, [this] { importList(); });
	auto *settingsButton = new QPushButton(T("Settings"), this);
	connect(settingsButton, &QPushButton::clicked, this, [this] { openSettings(); });

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);

	// Aire alrededor del texto: el tema deja los bordes pegados a la etiqueta
	for (QPushButton *b :
	     {checkNow_, exportButton, importButton, settingsButton, buttons->button(QDialogButtonBox::Close)})
		roomyButton(b);

	// Salud: todo contraído al abrir; este botón abre o cierra todos los grupos
	expandAll_ = new QPushButton(T("Health.ExpandAll"), this);
	expandAll_->setCheckable(true);
	connect(expandAll_, &QPushButton::toggled, this, [this](bool on) {
		if (on)
			problems_->expandAll();
		else
			problems_->collapseAll();
		expandAll_->setText(on ? T("Health.CollapseAll") : T("Health.ExpandAll"));
	});
	roomyButton(expandAll_);
	expandAll_->setMinimumWidth(
		qMax(expandAll_->minimumWidth(),
		     QFontMetrics(expandAll_->font()).horizontalAdvance(T("Health.CollapseAll")) +
			     4 * QFontMetrics(expandAll_->font()).horizontalAdvance(QLatin1Char('M'))));

	auto *filters = new QHBoxLayout;
	filters->addWidget(showCore_);
	filters->addWidget(onlyUpdates_);
	filters->addWidget(expandAll_);
	filters->addStretch(1);
	filters->addWidget(status_);

	auto *bottom = new QHBoxLayout;
	bottom->addWidget(settingsButton);
	bottom->addWidget(exportButton);
	bottom->addWidget(importButton);
	bottom->addStretch(1);
	bottom->addWidget(updateAll_);
	bottom->addWidget(checkNow_);
	bottom->addWidget(buttons);

	auto *layout = new QVBoxLayout(this);
	layout->addWidget(summary_);
	layout->addWidget(catalogBanner_);
	layout->addWidget(banner_);
	layout->addWidget(tabs_, 1);
	layout->addLayout(filters);
	layout->addLayout(bottom);

	// Detalles: clic en el ojo o doble clic en la fila
	connect(plugins_, &QTableWidget::cellClicked, this, [this](int row, int column) {
		if (column == ColEye)
			showDetails(row);
		else if (column == ColMore)
			showMenu(plugins_->visualRect(plugins_->model()->index(row, ColMore)).bottomLeft());
	});
	connect(plugins_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) { showDetails(row); });
	// Salud: doble clic en un plugin abre su carpeta (en un grupo, lo abre o cierra como siempre)
	connect(problems_, &QTreeWidget::itemDoubleClicked, this, [](QTreeWidgetItem *it, int) {
		if (it && it->parent())
			openFolderOf(it->data(PColProblem, RoleBinary).toString());
	});

	auto *service = CheckService::instance();
	connect(service, &CheckService::progress, this, [this](int done, int total) { updateStatus(done, total); });
	connect(service, &CheckService::finished, this, [this] {
		fillResults();
		fillNew();
		updateStatus();
	});

	// Actualizaciones (hito 3a): elegir archivo -> confirmar -> descargar y preparar -> aplicar al cerrar OBS
	auto *updates = UpdateService::instance();
	connect(updates, &UpdateService::resolved, this, [this](const QString &module, const Asset &asset) {
		UpdateRequest req;
		if (!requestOf(module, &req))
			return;
		const CheckResult r = CheckService::instance()->results().value(module);
		if (bulkRunning_) {
			if (!UpdateService::instance()->prepare(req, asset))
				continueBulk(module, T("Update.Busy"));
			return;
		}
		const QString target = asset.version.isEmpty() ? (req.detectModule ? req.version : r.latest)
							       : asset.version;
		QString info = T(req.detectModule ? "New.Confirm.Text" : "Update.Confirm.Text")
				       .arg(nameOf(module),
					    req.installedVersion.isEmpty()
						    ? (req.detectModule ? QString() : T("Version.Unknown"))
						    : req.installedVersion,
					    target)
				       .arg(asset.forum ? T("Update.Confirm.ForumFile") : asset.name)
				       .arg(asset.forum ? T("Update.Confirm.SizeLater")
							: QLocale().formattedDataSize(asset.size))
				       .arg(asset.sha256.isEmpty() ? T("Update.Confirm.NoChecksum") : asset.sha256);
		if (req.origin == Origin::ProgramFiles && !req.binaryPath.isEmpty())
			info += QStringLiteral("\n\n") + T("Update.Confirm.Moves");
		if (asset.msi)
			info += QStringLiteral("\n\n") + T("Update.Confirm.Msi");
		QStringList old;
		for (const InstallerRecord &rec : UpdateService::installerRecords(req)) {
			if (!(asset.msi && rec.kind == QStringLiteral("msi")))
				old << QStringLiteral("%1 %2").arg(rec.name, rec.version).trimmed();
		}
		if (!old.isEmpty())
			info += QStringLiteral("\n\n") +
				T("Update.Confirm.Installers").arg(old.join(QStringLiteral(", ")));
		if (req.detectModule && !req.forumUrl.isEmpty())
			info += QStringLiteral("\n\n") + T("New.Confirm.Forum").arg(req.forumUrl);
		if (!confirm(this, T(req.detectModule ? "New.Confirm.Title" : "Update.Confirm.Title"), info)) {
			updateStatus();
			return;
		}
		UpdateService::instance()->prepare(req, asset);
		status_->setText(T("Update.Downloading").arg(nameOf(module)).arg(0));
	});
	connect(updates, &UpdateService::progress, this, [this](const QString &module, qint64 done, qint64 total) {
		const int pct = total > 0 ? int(done * 100 / total) : 0;
		status_->setText(T("Update.Downloading").arg(nameOf(module)).arg(pct));
	});
	connect(updates, &UpdateService::prepared, this, [this](const QString &module) {
		// Un plugin nuevo que resultó ser un instalador .exe: se pregunta otra vez, ya sabiendo qué es, y
		// con Enter se cancela
		auto *service = UpdateService::instance();
		const QString real = service->preparedModule(module);
		if (service->pendingType(real) == QStringLiteral("installer") &&
		    !confirm(this, T("New.Confirm.Title"), T("New.Confirm.Installer").arg(nameOf(module)),
			     QMessageBox::Cancel)) {
			service->cancelPending(real);
			fillNew();
			updateStatus();
			return;
		}
		fillResults();
		fillNew();
		const QString renamed = service->pendingRename(real);
		status_->setText(renamed.isEmpty() ? T("Update.Prepared").arg(nameOf(module))
						   : T("Update.PreparedRenamed").arg(nameOf(module), renamed));
		if (bulkRunning_)
			continueBulk(module, QString());
	});
	connect(updates, &UpdateService::failed, this, [this](const QString &module, const QString &message) {
		// Un plugin nuevo que se instala desde la Microsoft Store: se recuerda para no volver a ofrecer Instalar
		if (module.startsWith(QStringLiteral("forum-")) && message == T("Update.Error.ForumStore")) {
			Settings s = Settings::load();
			s.storeOnlyNew.insert(module.mid(6));
			s.save();
			fillNew();
		}
		fillResults();
		updateStatus();
		if (bulkRunning_)
			continueBulk(module, message);
		else
			QMessageBox::warning(this, T("Update.Failed.Title"),
					     T("Update.Failed.Text").arg(nameOf(module), message));
	});

	// Lo que aplicó el ayudante al cerrar OBS: se muestra en esta ventana y ya no en la siguiente
	applied_ = UpdateService::lastResults();
	if (!applied_.isEmpty())
		UpdateService::markResultsSeen();

	refresh();
	updateTabControls();
}

void ManagerDialog::startUpdate(const QString &module)
{
	UpdateRequest req;
	if (!requestOf(module, &req))
		return;
	const QString why = UpdateService::cannotUpdate(req);
	if (!why.isEmpty()) {
		QMessageBox::information(this, T("Update.Confirm.Title"), why);
		return;
	}
	// El catálogo de la red da otra fuente que la copia incluida en el plugin: se muestra antes y después
	const CheckResult r = CheckService::instance()->results().value(module);
	if (!r.sourceBefore.isEmpty()) {
		QStringList now;
		if (!req.repo.isEmpty())
			now << QStringLiteral("https://github.com/") + req.repo;
		if (!req.forumUrl.isEmpty())
			now << req.forumUrl;
		QMessageBox box(
			QMessageBox::Warning, T("SourceChanged.Title"),
			T("SourceChanged.Text").arg(nameOf(module), r.sourceBefore, now.join(QLatin1Char('\n'))),
			QMessageBox::Cancel, this);
		auto *go = box.addButton(T("SourceChanged.Continue"), QMessageBox::AcceptRole);
		box.setDefaultButton(QMessageBox::Cancel);
		box.exec();
		if (box.clickedButton() != go)
			return;
	}
	if (!UpdateService::instance()->resolve(req)) {
		QMessageBox::information(this, T("Update.Confirm.Title"), T("Update.Busy"));
		return;
	}
	status_->setText(T("Update.Resolving").arg(nameOf(module)));
	fillResults();
}

// Lo que "Actualizar todo" puede hacer: con versión nueva confirmada, sin cambio pendiente y con fuente
QStringList ManagerDialog::updatable() const
{
	QStringList out;
	auto *updates = UpdateService::instance();
	const QStringList pending = updates->pendingModules();
	const auto &results = CheckService::instance()->results();
	for (const Plugin &p : inventory_.plugins) {
		const auto it = results.constFind(p.module);
		// Con la fuente cambiada no va en lote: se confirma de a uno
		if (it == results.constEnd() || it->status != UpdateStatus::UpdateAvailable ||
		    pending.contains(p.module) || !it->sourceBefore.isEmpty())
			continue;
		UpdateRequest req;
		if (requestOf(p.module, &req) && UpdateService::cannotUpdate(req).isEmpty())
			out << p.module;
	}
	return out;
}

void ManagerDialog::startUpdateAll()
{
	const QStringList list = updatable();
	if (list.isEmpty() || bulkRunning_ || UpdateService::instance()->busy())
		return;
	const auto &results = CheckService::instance()->results();
	QStringList lines;
	for (const QString &m : list) {
		UpdateRequest req;
		requestOf(m, &req);
		lines << T("UpdateAll.Line").arg(nameOf(m), req.installedVersion, results.value(m).latest);
	}
	if (!confirm(this, T("UpdateAll.Title"), T("UpdateAll.Text").arg(lines.join(QLatin1Char('\n')))))
		return;
	bulk_ = list;
	bulkErrors_.clear();
	bulkRunning_ = true;
	continueBulk(QString(), QString());
}

// Uno tras otro: el servicio prepara de a uno. Los errores se juntan y se muestran al final
void ManagerDialog::continueBulk(const QString &finished, const QString &error)
{
	if (!finished.isEmpty() && !error.isEmpty())
		bulkErrors_ << T("Update.Failed.Text").arg(nameOf(finished), error);
	while (!bulk_.isEmpty()) {
		const QString m = bulk_.takeFirst();
		UpdateRequest req;
		if (!requestOf(m, &req))
			continue;
		if (UpdateService::instance()->resolve(req)) {
			status_->setText(T("Update.Resolving").arg(nameOf(m)));
			fillResults();
			return;
		}
		bulkErrors_ << T("Update.Failed.Text").arg(nameOf(m), T("Update.Busy"));
	}
	bulkRunning_ = false;
	importReqs_.clear();
	fillResults();
	if (!bulkErrors_.isEmpty())
		QMessageBox::warning(this, T("Update.Failed.Title"), bulkErrors_.join(QLatin1Char('\n')));
	else
		status_->setText(T("UpdateAll.Done"));
}

bool ManagerDialog::requestOf(const QString &module, UpdateRequest *req) const
{
	if (requestFor(inventory_, module, req))
		return true;
	const auto it = importReqs_.constFind(module);
	if (it == importReqs_.constEnd())
		return false;
	*req = *it;
	return true;
}

// Importar plugins.json (SPEC.md, sección 9b): lo que falta y tiene fuente se instala con el mismo
// mecanismo que una actualización, la última versión de cada uno
void ManagerDialog::importList()
{
	const QString path = QFileDialog::getOpenFileName(
		this, T("Import"), QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),
		QStringLiteral("JSON (*.json)"));
	if (path.isEmpty())
		return;
	QFile file(path);
	const QJsonObject doc = file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object()
							       : QJsonObject();
	if (doc.value(QStringLiteral("format")).toString() != QStringLiteral("schnusky-plugin-manager/plugins/1")) {
		QMessageBox::warning(this, T("Import"), T("Import.BadFile"));
		return;
	}

	QSet<QString> installed;
	for (const Plugin &p : inventory_.plugins)
		installed.insert(p.module.toLower());
	struct Candidate {
		UpdateRequest req;
		QString version;
		bool manual;
	};
	QVector<Candidate> missing;
	static const QRegularExpression ownerRepo(QStringLiteral("^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$"));
	static const QRegularExpression githubUrl(QStringLiteral("github\\.com/([A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+)"));
	for (const QJsonValue v : doc.value(QStringLiteral("plugins")).toArray()) {
		const QJsonObject o = v.toObject();
		const QString module = o.value(QStringLiteral("module")).toString();
		if (module.isEmpty() || installed.contains(module.toLower()))
			continue;
		const QJsonObject source = o.value(QStringLiteral("source")).toObject();
		QString repo = source.value(QStringLiteral("github")).toString();
		QString forum = source.value(QStringLiteral("forum")).toString();
		const QString assigned = source.value(QStringLiteral("assigned")).toString();
		if (repo.isEmpty() && ownerRepo.match(assigned).hasMatch())
			repo = assigned;
		if (repo.isEmpty() && githubUrl.match(assigned).hasMatch())
			repo = githubUrl.match(assigned).captured(1);
		if (forum.isEmpty() && assigned.contains(QStringLiteral("obsproject.com/forum/resources/")))
			forum = assigned;
		UpdateRequest req;
		req.module = module;
		req.displayName = o.value(QStringLiteral("name")).toString(module);
		req.repo = repo;
		req.forumUrl = forum;
		req.origin = Origin::New;
		missing.append({req, o.value(QStringLiteral("version")).toString(), repo.isEmpty() && forum.isEmpty()});
	}
	if (missing.isEmpty()) {
		QMessageBox::information(this, T("Import"), T("Import.NothingMissing"));
		return;
	}

	// Lista con casillas: lo que tiene fuente viene marcado; lo demás se instala a mano
	QDialog pick(this);
	pick.setWindowTitle(T("Import"));
	auto *layout = new QVBoxLayout(&pick);
	auto *label = new QLabel(T("Import.Text").arg(QDir::toNativeSeparators(path)), &pick);
	label->setWordWrap(true);
	layout->addWidget(label);
	auto *list = new QListWidget(&pick);
	for (const Candidate &c : missing) {
		const QString where = !c.req.repo.isEmpty()       ? QStringLiteral("GitHub ") + c.req.repo
				      : !c.req.forumUrl.isEmpty() ? T("Latest.Forum")
								  : T("Import.Manual");
		auto *it = new QListWidgetItem(
			QStringLiteral("%1  ·  %2  ·  %3")
				.arg(c.req.displayName, c.version.isEmpty() ? T("Version.Unknown") : c.version, where),
			list);
		it->setData(Qt::UserRole, c.req.module);
		if (c.manual) {
			it->setFlags(it->flags() & ~Qt::ItemIsUserCheckable & ~Qt::ItemIsEnabled);
		} else {
			it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
			it->setCheckState(Qt::Checked);
		}
	}
	layout->addWidget(list, 1);
	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &pick);
	buttons->button(QDialogButtonBox::Ok)->setText(T("Import.Install"));
	for (QPushButton *b : {buttons->button(QDialogButtonBox::Ok), buttons->button(QDialogButtonBox::Cancel)})
		roomyButton(b);
	connect(buttons, &QDialogButtonBox::accepted, &pick, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &pick, &QDialog::reject);
	layout->addWidget(buttons);
	pick.resize(640, 420);
	if (pick.exec() != QDialog::Accepted)
		return;

	QStringList chosen;
	for (int i = 0; i < list->count(); ++i) {
		if (list->item(i)->checkState() == Qt::Checked)
			chosen << list->item(i)->data(Qt::UserRole).toString();
	}
	if (chosen.isEmpty() || bulkRunning_ || UpdateService::instance()->busy())
		return;
	importReqs_.clear();
	for (const Candidate &c : missing) {
		if (chosen.contains(c.req.module))
			importReqs_.insert(c.req.module, c.req);
	}
	bulk_ = chosen;
	bulkErrors_.clear();
	bulkRunning_ = true;
	continueBulk(QString(), QString());
}

// Nombre para mostrar: el del plugin; si solo tiene el id del módulo, el del catálogo
QString ManagerDialog::nameOf(const QString &module) const
{
	for (const Plugin &p : inventory_.plugins) {
		if (p.module != module)
			continue;
		if (p.displayName.compare(p.module, Qt::CaseInsensitive) != 0 && !p.displayName.isEmpty())
			return p.displayName;
		const QString catalog = CheckService::instance()->results().value(module).catalogName;
		return catalog.isEmpty() ? p.module : catalog;
	}
	return importReqs_.contains(module) ? importReqs_.value(module).displayName : module;
}

// La tabla vacía dice por qué, en vez de quedarse en blanco
void ManagerDialog::updateEmptyState()
{
	bool any = false;
	for (int row = 0; row < plugins_->rowCount() && !any; ++row)
		any = !plugins_->isRowHidden(row);
	if (any) {
		empty_->hide();
		return;
	}
	if (CheckService::instance()->running())
		empty_->setText(T("Empty.Checking"));
	else
		empty_->setText(onlyUpdates_->isChecked() ? T("Empty.AllGood") : T("Empty.Nothing"));
	empty_->show();
}

void ManagerDialog::startRollback(const QString &module)
{
	auto *updates = UpdateService::instance();
	const QVector<Backup> list = updates->backups(module);
	if (list.isEmpty())
		return;
	for (const Plugin &p : inventory_.plugins) {
		if (p.module != module)
			continue;
		const Backup &b = list.first();
		const bool clean = UpdateService::backupFix(b) == QStringLiteral("clean");
		if (!confirm(this, T("Rollback.Title"),
			     clean ? T("Rollback.TextClean").arg(nameOf(module))
				   : T("Rollback.Text").arg(nameOf(module), p.version, backupLabel(b))))
			return;
		const UpdateRequest req{p.module,  p.displayName, QString(),  b.version,
					p.version, p.binaryPath,  p.dataPath, p.origin};
		QString error;
		if (!updates->scheduleRollback(req, b, &error))
			QMessageBox::warning(this, T("Rollback.Title"), error);
		fillResults();
		status_->setText(T("Update.Prepared").arg(nameOf(module)));
		return;
	}
}

// "Salud (2 errores · 5 avisos)": errores es lo que no cargó; lo demás son avisos
void ManagerDialog::updateHealthTab()
{
	int errors = 0;
	for (const Problem &pr : inventory_.problems)
		errors += pr.kind == ProblemKind::FailedToLoad;
	const int warnings = int(inventory_.problems.size()) - errors;
	QStringList counts;
	if (errors > 0)
		counts << (errors == 1 ? T("Health.Error1") : T("Health.ErrorsN").arg(errors));
	if (warnings > 0)
		counts << (warnings == 1 ? T("Health.Warning1") : T("Health.WarningsN").arg(warnings));
	tabs_->setTabText(1, counts.isEmpty() ? T("Tab.Health")
					      : T("Tab.HealthCounts").arg(counts.join(QStringLiteral(" · "))));
}

namespace {
// "OBS Background Removal" y "obs-backgroundremoval" -> "backgroundremoval": para saber si ya se tiene
QString plainKey(const QString &s)
{
	QString k = s.toLower();
	static const QRegularExpression nonWord(QStringLiteral("[^a-z0-9]"));
	k.remove(nonWord);
	if (k.startsWith(QStringLiteral("obs")) && k.size() > 5)
		k = k.mid(3);
	return k;
}

// ".../resources/trackspin.2934/" -> "2934"
QString forumIdOf(const QString &url)
{
	static const QRegularExpression id(QStringLiteral("/resources/[^/]*?\\.?(\\d+)/?$"));
	return id.match(url).captured(1);
}

// Instalar es solo de Windows: en los demás la pestaña de nuevos lleva a la página del foro
#ifdef _WIN32
constexpr bool kCanInstall = true;
#else
constexpr bool kCanInstall = false;
#endif

// Las plataformas del plugin incluyen esta; si la página no las dice, no se descarta
bool runsHere(const QString &platforms)
{
#if defined(_WIN32)
	const auto here = QStringLiteral("Windows");
#elif defined(__APPLE__)
	const auto here = QStringLiteral("mac"); // "Mac OS X" en el foro, "macOS" en el catálogo
#else
	const auto here = QStringLiteral("Linux");
#endif
	return platforms.isEmpty() || platforms.contains(here, Qt::CaseInsensitive);
}
} // namespace

// Pestaña de nuevos: lo publicado o actualizado en el foro el último mes que sirve aquí y no está instalado
// (SPEC.md, 9c)
void ManagerDialog::fillNew()
{
	auto *service = CheckService::instance();
	const Settings settings = Settings::load();
	const Sources sources = Sources::load();
	auto *updates = UpdateService::instance();
	const QStringList pending = updates->pendingModules();
	const int obsMajorNow = int(obs_get_version() >> 24);

	// Lo que ya se tiene: por página del foro, por módulo y por nombre
	QSet<QString> haveIds, haveNames, haveModules;
	for (const Plugin &p : inventory_.plugins) {
		haveModules.insert(p.module.toLower());
		const CheckResult r = service->results().value(p.module);
		for (const QString &n : {p.module, p.displayName, r.catalogName}) {
			if (!n.isEmpty())
				haveNames.insert(plainKey(n));
		}
		if (!r.forumUrl.isEmpty())
			haveIds.insert(forumIdOf(r.forumUrl));
	}
	QHash<QString, QString> pendingIds; // id del foro -> módulo con cambio pendiente
	for (auto it = sources.byModule.constBegin(); it != sources.byModule.constEnd(); ++it) {
		const QString id = forumIdOf(it.value());
		if (id.isEmpty())
			continue;
		if (pending.contains(it.key()))
			pendingIds.insert(id, it.key());
	}

	newPlugins_->setRowCount(0);
	int shown = 0;
	for (const NewPlugin &n : service->discovered()) {
		if (settings.dismissedNew.contains(n.id) || haveIds.contains(n.id) ||
		    haveNames.contains(plainKey(n.title)) ||
		    std::any_of(n.modules.begin(), n.modules.end(),
				[&](const QString &m) { return haveModules.contains(m.toLower()); }))
			continue;
		// Para este equipo: su sistema y 64 bits, si la página lo dice
		if (!runsHere(n.platforms))
			continue;
		if (!n.bits.isEmpty() && !n.bits.contains(QStringLiteral("64")))
			continue;

		const int row = newPlugins_->rowCount();
		newPlugins_->insertRow(row);
		auto *name =
			new QTableWidgetItem(n.version.isEmpty() ? n.title : n.title + QLatin1Char(' ') + n.version);
		QStringList tip{name->text(), n.tagline, n.url};
		if (!n.source.isEmpty())
			tip << T("Tip.Repository").arg(n.source);
		if (!n.minObs.isEmpty())
			tip << QStringLiteral("OBS ≥ %1").arg(n.minObs);
		tip.removeAll(QString());
		name->setToolTip(tip.join(QLatin1Char('\n')));
		newPlugins_->setItem(row, NColPlugin, name);
		newPlugins_->setItem(row, NColAuthor, new QTableWidgetItem(n.author));
		auto dateItem = [](const QDateTime &d) {
			return new QTableWidgetItem(QLocale().toString(d.toLocalTime().date(), QLocale::ShortFormat));
		};
		newPlugins_->setItem(row, NColPublished, dateItem(n.published));
		newPlugins_->setItem(row, NColUpdated, dateItem(n.updated));
		auto *dl =
			new QTableWidgetItem(n.downloads < 0 ? QStringLiteral("—") : QLocale().toString(n.downloads));
		dl->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
		newPlugins_->setItem(row, NColDownloads, dl);

		// Notas: informan, no impiden instalar (salvo un OBS más nuevo que el que corre)
		QStringList notes;
		const int needs = n.minObs.section(QLatin1Char('.'), 0, 0).toInt();
		const bool tooNew = needs > obsMajorNow;
		// Ya se intentó y la descarga lleva a la Microsoft Store: no hay nada que instalar desde aquí
		const bool storeOnly = settings.storeOnlyNew.contains(n.id);
		if (tooNew)
			notes << T("New.NeedsObs").arg(n.minObs);
		if (storeOnly)
			notes << T("New.StoreOnly");
		if (n.source.isEmpty())
			notes << T("New.NoSource");
		if (n.downloads >= 0 && n.downloads < 100)
			notes << T("New.FewDownloads");
		// Por qué está en la lista. Con menos de una semana de publicado casi nadie lo ha probado: se dice cuánto
		const qint64 days = n.published.toLocalTime().date().daysTo(QDate::currentDate());
		notes.prepend(!n.fresh    ? T("New.Updated")
			      : days >= 7 ? T("New.Fresh")
			      : days <= 0 ? T("New.RecentToday")
			      : days == 1 ? T("New.RecentYesterday")
					  : T("New.Recent").arg(days));
		auto *note = new QTableWidgetItem(notes.join(QStringLiteral(" · ")));
		note->setToolTip(note->text());
		newPlugins_->setItem(row, NColNotes, note);

		auto *cell = new QWidget;
		auto *lay = new QHBoxLayout(cell);
		lay->setContentsMargins(4, 2, 4, 2);
		lay->setSpacing(6);
		if (pendingIds.contains(n.id)) {
			lay->addWidget(new QLabel(T("New.Pending"), cell));
		} else if (kCanInstall && !storeOnly) {
			auto *install = cellButton(T("New.Install"), cell);
			accentButton(install);
			install->setEnabled(!tooNew && !updates->busy() && !bulkRunning_);
			connect(install, &QPushButton::clicked, this, [this, n] { installNew(n); });
			lay->addWidget(install);
		}
		auto *forum = cellButton(T("New.Forum"), cell);
		connect(forum, &QPushButton::clicked, this, [url = n.url] { QDesktopServices::openUrl(QUrl(url)); });
		lay->addWidget(forum);
		auto *dismiss = cellButton(T("New.Dismiss"), cell);
		connect(dismiss, &QPushButton::clicked, this, [this, id = n.id] {
			Settings s = Settings::load();
			s.dismissedNew.insert(id);
			s.save();
			fillNew();
		});
		lay->addWidget(dismiss);
		newPlugins_->setCellWidget(row, NColAction, cell);
		++shown;
	}
	newPlugins_->resizeColumnsToContents();
	// Un nombre largo no debe sacar los botones de la ventana; completo sale en la ayuda
	newPlugins_->setColumnWidth(NColPlugin, qMin(newPlugins_->columnWidth(NColPlugin),
						     QFontMetrics(newPlugins_->font()).averageCharWidth() * 44));
	newPlugins_->horizontalHeader()->setSectionResizeMode(NColNotes, QHeaderView::Stretch);
	newEmpty_->setText(service->lastCheck().isValid() ? T("New.Empty") : T("New.NotChecked"));
	newEmpty_->setVisible(shown == 0);
	tabs_->setTabText(tabs_->indexOf(newPage_), shown > 0 ? T("Tab.NewN").arg(shown) : T("Tab.New"));
}

// Se instala por el mismo camino que una actualización: la descarga del foro (que puede mandar a GitHub), la
// revisión del binario y el aplicador al cerrar OBS. El módulo sale del archivo
void ManagerDialog::installNew(const NewPlugin &plugin)
{
	UpdateRequest req;
	req.module = QStringLiteral("forum-") + plugin.id;
	req.displayName = plugin.title;
	req.version = plugin.version;
	req.forumUrl = plugin.url;
	req.detectModule = true;
	importReqs_.insert(req.module, req);
	if (!UpdateService::instance()->resolve(req)) {
		QMessageBox::information(this, T("Update.Confirm.Title"), T("Update.Busy"));
		return;
	}
	status_->setText(T("Update.Resolving").arg(plugin.title));
}

// Cada pestaña muestra solo sus controles
void ManagerDialog::updateTabControls()
{
	const bool health = tabs_->currentWidget() == problems_;
	const bool plugins = !health && tabs_->currentWidget() != newPage_;
	showCore_->setVisible(plugins);
	onlyUpdates_->setVisible(plugins);
	expandAll_->setVisible(health);
}

void ManagerDialog::refresh(bool force)
{
	inventory_ = collect();

	int thirdParty = 0;
	for (const Plugin &p : inventory_.plugins) {
		if (p.origin != Origin::Core)
			++thirdParty;
	}
	// Errores: lo que no cargó. Lo demás (formato viejo, Program Files, duplicados…) son avisos
	int errors = 0;
	for (const Problem &pr : inventory_.problems)
		errors += pr.kind == ProblemKind::FailedToLoad;

	QString text = T("Summary").arg(inventory_.obsVersion).arg(thirdParty);
	if (errors > 0)
		text += QStringLiteral(" · ") + T("Summary.Errors").arg(errors);
	summary_->setText(text);
	summary_->setToolTip(inventory_.logPath.isEmpty() ? T("Summary.NoLog")
							  : T("Summary.Log").arg(inventory_.logPath));

	fillPlugins();
	fillProblems();
	updateHealthTab();

	// Las DLL sin dueño en Program Files: hay que leer cientos de MB, así que llegan después
	const int scan = ++orphanScan_;
	findOrphansAsync(inventory_, this, [this, scan](const QVector<Problem> &found) {
		if (scan != orphanScan_ || found.isEmpty())
			return;
		inventory_.problems += found;
		std::stable_sort(inventory_.problems.begin(), inventory_.problems.end(),
				 [](const Problem &a, const Problem &b) { return int(a.kind) < int(b.kind); });
		fillProblems();
		updateHealthTab();
	});

	// Primero lo que ya se sabía; la revisión llega después sin bloquear la ventana
	fillResults();
	fillNew();
	banner_->setVisible(!applied_.isEmpty());
	if (!applied_.isEmpty()) {
		bool allOk = true;
		QStringList parts;
		for (const ApplyResult &a : applied_) {
			const QString name = nameOf(a.module);
			allOk = allOk && a.ok;
			if (!a.ok)
				parts << T("Applied.Fail").arg(name, a.version, a.message);
			else if (a.type == QStringLiteral("move"))
				parts << T("Applied.Move").arg(name);
			else if (a.type == QStringLiteral("clean"))
				parts << T("Applied.Clean").arg(name);
			else
				parts << (a.type == QStringLiteral("rollback") ? T("Applied.Rollback")
									       : T("Applied.Update"))
						 .arg(name, a.version);
		}
		bannerText_->setText(T("Applied.Header") + QLatin1Char(' ') + parts.join(QStringLiteral(" · ")));
		// Verde si todo salió bien, rojo si algo falló; tenue para no competir con la tabla
		const QColor tone = allOk ? QColor(46, 160, 90) : QColor(210, 70, 70);
		banner_->setStyleSheet(QStringLiteral("QFrame#appliedBanner { background-color: rgba(%1, %2, %3, 40);"
						      " border: 1px solid rgba(%1, %2, %3, 140); border-radius: 6px; }")
					       .arg(tone.red())
					       .arg(tone.green())
					       .arg(tone.blue()));
	}
	auto *service = CheckService::instance();
	service->start(CheckService::itemsFrom(inventory_), force);
	updateStatus();
}

// ⓘ y ⋯ en tenue; el que está bajo el ratón, con el acento
void ManagerDialog::setHover(int row, int column)
{
	if (column != ColEye && column != ColMore)
		row = column = -1;
	if (row == hoverRow_ && column == hoverCol_)
		return;
	const QPalette pal = plugins_->palette();
	auto paint = [&](int r, int col, bool lit) {
		auto *it = (r >= 0 && col >= 0) ? plugins_->item(r, col) : nullptr;
		if (!it)
			return;
		if (col == ColEye)
			it->setIcon(infoIcon(pal, lit));
		else
			it->setForeground(QBrush(lit ? accentColor(pal) : dimColor(pal)));
	};
	paint(hoverRow_, hoverCol_, false);
	hoverRow_ = row;
	hoverCol_ = column;
	paint(row, column, true);
	plugins_->viewport()->setCursor(row >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
}

bool ManagerDialog::eventFilter(QObject *obj, QEvent *event)
{
	if (obj == plugins_->viewport() && event->type() == QEvent::Leave)
		setHover(-1, -1);
	return QDialog::eventFilter(obj, event);
}

const Plugin *ManagerDialog::pluginAt(int row) const
{
	const auto *it = plugins_->item(row, ColName);
	if (!it)
		return nullptr;
	const int index = it->data(RoleIndex).toInt();
	return index >= 0 && index < inventory_.plugins.size() ? &inventory_.plugins[index] : nullptr;
}

void ManagerDialog::fillPlugins()
{
	// Módulos con algún problema que no sea solo la falta de manifest
	QHash<QString, QStringList> flagged;
	for (const Problem &pr : inventory_.problems) {
		if (pr.kind != ProblemKind::NoManifest && pr.kind != ProblemKind::NoHardware)
			flagged[pr.module.toLower()] << describe(pr).title;
	}
	const QIcon warning = style()->standardIcon(QStyle::SP_MessageBoxWarning);
	const QIcon critical = style()->standardIcon(QStyle::SP_MessageBoxCritical);
	const QIcon off = offIcon(plugins_->palette());
	const QIcon details = infoIcon(plugins_->palette(), false);
	const QBrush dimText(dimColor(plugins_->palette()));
	hoverRow_ = -1;
	hoverCol_ = -1;

	plugins_->setSortingEnabled(false);
	plugins_->setRowCount(0);
	plugins_->setRowCount(int(inventory_.plugins.size()));
	int row = 0;
	for (const Plugin &p : inventory_.plugins) {
		auto *info = item(QString(), T("Tip.Details"));
		info->setIcon(details);

		// Sin columna de estado: el nombre lleva un icono solo si algo no está bien, y el porqué al pasar el ratón
		QStringList tip{p.module};
		if (p.state != LoadState::Loaded)
			tip << stateText(p.state) +
					(p.failReason.isEmpty() ? QString() : QStringLiteral(": ") + p.failReason);
		const QStringList issues = flagged.value(p.module.toLower());
		if (!issues.isEmpty())
			tip << T("Tip.Issues").arg(issues.join(QStringLiteral(", ")));
		auto *name = item(p.displayName, tip.join(QLatin1Char('\n')));
		name->setData(RoleBinary, p.binaryPath);
		name->setData(RoleCore, p.origin == Origin::Core);
		name->setData(RoleIndex, row);
		if (p.state == LoadState::Failed)
			name->setIcon(critical);
		else if (!issues.isEmpty())
			name->setIcon(warning);
		else if (p.state != LoadState::Loaded)
			name->setIcon(off);
		// Apagado: el nombre en gris, para que se lea como "no activo" sin tooltip
		if (p.state == LoadState::Disabled || p.state == LoadState::NotLoaded)
			name->setForeground(QBrush(plugins_->palette().color(QPalette::PlaceholderText)));

		plugins_->setItem(row, ColEye, info);
		plugins_->setItem(row, ColName, name);
		plugins_->setItem(row, ColVersion,
				  item(p.version.isEmpty() ? T("Version.Unknown") : p.version,
				       sourceText(p.versionSource)));
		plugins_->setItem(row, ColLatest, item(QString()));
		plugins_->setItem(row, ColUpdate, item(QString()));
		auto *more = item(p.origin == Origin::Core ? QString() : QStringLiteral(" ⋯ "), T("Tip.More"));
		more->setTextAlignment(Qt::AlignCenter);
		more->setForeground(dimText);
		plugins_->setItem(row, ColMore, more);
		++row;
	}
	plugins_->setSortingEnabled(true);
}

// Un grupo por tipo de problema, contraído; si el arreglo es el mismo para todos, va una vez en el grupo
void ManagerDialog::fillProblems()
{
	problems_->clear();
	const QIcon warning = style()->standardIcon(QStyle::SP_MessageBoxWarning);
	const QStringList pending = UpdateService::instance()->pendingModules();
	auto actionCell = [this](QTreeWidgetItem *it, QWidget *content) {
		auto *cell = new QWidget;
		auto *lay = new QHBoxLayout(cell);
		lay->setContentsMargins(4, 1, 4, 1);
		lay->setSpacing(8);
		lay->addWidget(content);
		lay->addStretch(1);
		content->setParent(cell);
		problems_->setItemWidget(it, PColAction, cell);
		return lay;
	};

	// inventory_.problems ya viene ordenado por tipo
	for (qsizetype i = 0; i < inventory_.problems.size();) {
		const ProblemKind kind = inventory_.problems[i].kind;
		qsizetype end = i;
		while (end < inventory_.problems.size() && inventory_.problems[end].kind == kind)
			++end;

		QVector<ProblemText> texts;
		bool sameFix = true;
		for (qsizetype k = i; k < end; ++k) {
			texts.append(describe(inventory_.problems[k]));
			sameFix = sameFix && texts.last().fix == texts.first().fix;
		}

		auto *group = new QTreeWidgetItem(problems_);
		group->setText(PColProblem, QStringLiteral("%1 (%2)").arg(texts.first().title).arg(end - i));
		const bool notice = kind == ProblemKind::NoManifest || kind == ProblemKind::NoHardware;
		group->setIcon(PColProblem, notice ? QIcon() : warning);
		if (sameFix) {
			group->setText(PColFix, texts.first().fix);
			group->setToolTip(PColFix, texts.first().fix);
		}
		QFont bold = group->font(PColProblem);
		bold.setBold(true);
		group->setFont(PColProblem, bold);

		QVector<Problem> toFix; // los del grupo que se pueden arreglar y no tienen nada pendiente
		for (qsizetype k = i; k < end; ++k) {
			const Problem &pr = inventory_.problems[k];
			const ProblemText &t = texts[k - i];
			auto *child = new QTreeWidgetItem(group);
			if (fixable(kind)) {
				if (pending.contains(pr.module, Qt::CaseInsensitive)) {
					auto *lay = actionCell(child, new QLabel(T("Fix.PendingRow")));
					auto *cancel = cellButton(T("Update.CancelShort"), nullptr);
					const QString module = pr.module;
					connect(cancel, &QPushButton::clicked, this, [this, module] {
						UpdateService::instance()->cancelPending(module);
						fillProblems();
						fillResults();
					});
					lay->insertWidget(1, cancel);
				} else {
					toFix.append(pr);
					auto *button = cellButton(T("Fix.Button"), nullptr);
					connect(button, &QPushButton::clicked, this, [this, pr] { startFix({pr}); });
					actionCell(child, button);
				}
			}
			child->setText(PColProblem, pr.module);
			child->setData(PColProblem, RoleBinary, pr.paths.value(0));
			child->setText(PColDetail, t.detail);
			child->setToolTip(PColDetail, pr.paths.join(QLatin1Char('\n')));
			if (!sameFix) {
				child->setText(PColFix, t.fix);
				child->setToolTip(PColFix, t.fix);
			}
		}
		if (toFix.size() > 1) {
			auto *all = cellButton(T("Fix.All").arg(toFix.size()), nullptr);
			connect(all, &QPushButton::clicked, this, [this, toFix] { startFix(toFix); });
			actionCell(group, all);
		}
		i = end;
	}

	if (expandAll_->isChecked())
		problems_->expandAll();
	else
		problems_->collapseAll();
	problems_->resizeColumnToContents(PColProblem);
	problems_->resizeColumnToContents(PColDetail);
	problems_->setColumnWidth(PColDetail, qMin(problems_->columnWidth(PColDetail), 520));
}

// Hito 4: planear, confirmar y dejar en staging; el aplicador lo hace al cerrar OBS
void ManagerDialog::startFix(const QVector<Problem> &list)
{
	// Program Files se lee en otro hilo; mientras, la pestaña no deja pedir otro arreglo
	if (planning_)
		return;
	planning_ = true;
	problems_->setEnabled(false);
	QApplication::setOverrideCursor(Qt::BusyCursor);
	planFixesAsync(list, inventory_, this, [this](const QVector<FixPlan> &plans) {
		QApplication::restoreOverrideCursor();
		problems_->setEnabled(true);
		planning_ = false;
		confirmFix(plans);
	});
}

void ManagerDialog::confirmFix(const QVector<FixPlan> &plans)
{
	QVector<FixPlan> ready;
	QStringList skipped;
	for (const FixPlan &p : plans) {
		if (p.error == FixError::None)
			ready.append(p);
		else
			skipped << QStringLiteral("%1: %2").arg(p.name, fixErrorText(p));
	}
	if (ready.isEmpty()) {
		QMessageBox::information(this, T("Fix.Title"),
					 T("Fix.Confirm.Skipped").arg(skipped.join(QLatin1Char('\n'))));
		return;
	}

	QMessageBox box(QMessageBox::Question, T("Fix.Title"), QString(), QMessageBox::Yes | QMessageBox::Cancel, this);
	box.setDefaultButton(QMessageBox::Yes);
	translateYes(box);
	if (ready.size() == 1) {
		QString text = planText(ready.first());
		if (!skipped.isEmpty())
			text += QStringLiteral("\n\n") + T("Fix.Confirm.Skipped").arg(skipped.join(QLatin1Char('\n')));
		box.setText(text);
	} else {
		bool admin = false;
		QStringList names, details;
		for (const FixPlan &p : ready) {
			admin = admin || p.admin;
			names << p.name;
			details << QStringLiteral("— %1 —\n%2").arg(p.name, planText(p));
		}
		QStringList parts{T("Fix.Confirm.Bulk").arg(ready.size()).arg(names.join(QStringLiteral(", ")))};
		if (admin)
			parts << T("Fix.Confirm.Admin");
		if (!skipped.isEmpty())
			parts << T("Fix.Confirm.Skipped").arg(skipped.join(QLatin1Char('\n')));
		parts << T("Fix.Confirm.BulkDetails");
		box.setText(parts.join(QStringLiteral("\n\n")));
		box.setDetailedText(details.join(QStringLiteral("\n\n")));
	}
	if (box.exec() != QMessageBox::Yes)
		return;

	QStringList errors;
	int done = 0;
	for (const FixPlan &p : ready) {
		QString error;
		if (scheduleFix(p, &error))
			++done;
		else
			errors << QStringLiteral("%1: %2").arg(p.name, error);
	}
	fillProblems();
	fillResults();
	status_->setText(T("Fix.Prepared").arg(done));
	if (!errors.isEmpty())
		QMessageBox::warning(this, T("Fix.Title"), errors.join(QLatin1Char('\n')));
}

void ManagerDialog::fillResults()
{
	const auto &results = CheckService::instance()->results();
	auto *updates = UpdateService::instance();
	const QStringList pending = updates->pendingModules();

	plugins_->setSortingEnabled(false);
	for (int row = 0; row < plugins_->rowCount(); ++row) {
		const Plugin *p = pluginAt(row);
		if (!p || p->origin == Origin::Core)
			continue;
		const auto it = results.constFind(p->module);
		auto *latest = plugins_->item(row, ColLatest);
		auto *update = plugins_->item(row, ColUpdate);
		plugins_->item(row, ColName)->setText(nameOf(p->module));
		plugins_->removeCellWidget(row, ColUpdate);
		if (it == results.constEnd()) {
			latest->setText(QString());
			update->setText(QString());
			continue;
		}
		const CheckResult &r = *it;

		QString tip;
		if (!r.latest.isEmpty())
			tip = T("Tip.LatestFrom").arg(latestSourceText(r.source), pageFor(r));
		if (!r.catalogVersion.isEmpty())
			tip += QLatin1Char('\n') + T("Tip.Catalog").arg(r.catalogVersion);
		if (!r.repo.isEmpty())
			tip += QLatin1Char('\n') +
			       T("Tip.Repository").arg(QStringLiteral("https://github.com/") + r.repo);
		if (!r.forumUrl.isEmpty())
			tip += QLatin1Char('\n') + T("Tip.Forum").arg(r.forumUrl);
		tip += QLatin1Char('\n') +
		       T("Tip.Channel")
			       .arg(r.channel == QStringLiteral("beta") ? T("Channel.Beta") : T("Channel.Stable"));
		if (!r.newerVersion.isEmpty())
			tip += QLatin1Char('\n') +
			       T("Tip.NewerObs").arg(r.newerVersion).arg(r.newerObs).arg(int(obs_get_version() >> 24));
		if (!r.sourceBefore.isEmpty())
			tip += QLatin1Char('\n') + T("Tip.SourceChanged").arg(r.sourceBefore);
		if (!r.note.isEmpty())
			tip += QLatin1Char('\n') + r.note;

		latest->setText(r.latest);
		latest->setToolTip(tip.trimmed());
		update->setText(updateText(r));
		update->setToolTip(tip.trimmed());
		update->setIcon(QIcon());

		const bool hasUpdate = r.status == UpdateStatus::UpdateAvailable;
		const bool isPending = pending.contains(p->module);
		QFont font = latest->font();
		font.setBold(hasUpdate);
		latest->setFont(font);
		plugins_->item(row, ColName)
			->setData(RoleHasUpdate, hasUpdate || isPending || r.status == UpdateStatus::Unconfirmed);

		// La acción en la fila: el botón de actualizar, o lo pendiente con su Cancelar
		const QString module = p->module;
		if (isPending || hasUpdate) {
			auto *cell = new QWidget;
			auto *lay = new QHBoxLayout(cell);
			lay->setContentsMargins(4, 2, 4, 2);
			lay->setSpacing(8);
			if (isPending) {
				const QString type = updates->pendingType(module);
				auto *label =
					new QLabel(type == QStringLiteral("move") || type == QStringLiteral("clean")
							   ? T("Fix.PendingRow")
							   : T("Update.Pending").arg(updates->pendingVersion(module)),
						   cell);
				lay->addWidget(label);
				auto *cancel = cellButton(T("Update.CancelShort"), cell);
				connect(cancel, &QPushButton::clicked, this, [this, module] {
					UpdateService::instance()->cancelPending(module);
					fillResults();
					updateStatus();
				});
				lay->addWidget(cancel);
			} else {
				auto *button = cellButton(T("Update.Button").arg(r.latest), cell);
				accentButton(button);
				button->setEnabled(!updates->busy() && !bulkRunning_);
				connect(button, &QPushButton::clicked, this, [this, module] { startUpdate(module); });
				lay->addWidget(button);
			}
			lay->addStretch(1);
			update->setText(QString());
			plugins_->setCellWidget(row, ColUpdate, cell);
		}
	}
	plugins_->setSortingEnabled(true);
	applyFilter();
}

void ManagerDialog::updateStatus(int done, int total)
{
	auto *service = CheckService::instance();
	checkNow_->setEnabled(!service->running());
	updateEmptyState();
	// "Actualizar todo (N)" solo cuando hay más de uno que se puede actualizar desde aquí
	const qsizetype n = updatable().size();
	updateAll_->setVisible(n > 1 && !service->running());
	updateAll_->setEnabled(!bulkRunning_ && !UpdateService::instance()->busy());
	updateAll_->setText(T("UpdateAll.Button").arg(n));
	roomyButton(updateAll_);
	updateListDate();
	if (service->running()) {
		status_->setText(total > 0 ? T("Status.Checking").arg(done).arg(total) : T("Status.Starting"));
		return;
	}

	// Solo lo instalado: un plugin quitado puede seguir en la caché de resultados
	int updates = 0, unconfirmed = 0, needsObs = 0;
	for (const Plugin &p : inventory_.plugins) {
		const auto st = service->results().value(p.module).status;
		updates += st == UpdateStatus::UpdateAvailable;
		unconfirmed += st == UpdateStatus::Unconfirmed;
		needsObs += st == UpdateStatus::NeedsNewerObs;
	}
	if (!service->lastCheck().isValid()) {
		status_->setText(T("Status.Never"));
		return;
	}
	QString text =
		T("Status.Checked").arg(QLocale().toString(service->lastCheck().toLocalTime(), QLocale::ShortFormat));
	text += QStringLiteral(" · ") + (updates == 0   ? T("Status.Updates0")
					 : updates == 1 ? T("Status.Updates1")
							: T("Status.UpdatesN").arg(updates));
	if (unconfirmed > 0)
		text += QStringLiteral(" · ") + T("Status.Unconfirmed").arg(unconfirmed);
	if (needsObs > 0)
		text += QStringLiteral(" · ") + T("Status.NeedsNewerObs").arg(needsObs);
	if (service->githubRemaining() >= 0)
		text += QStringLiteral(" · ") + T("Status.GitHub").arg(service->githubRemaining());
	// Solo cuando las versiones no salieron del catálogo propio; su fecha va aparte (updateListDate)
	const QJsonObject catalog = service->catalogState();
	status_->setToolTip(catalog.value(QStringLiteral("error")).toString());
	if (!catalog.isEmpty() && !catalog.value(QStringLiteral("live")).toBool())
		text += QStringLiteral(" · ") + (catalog.value(QStringLiteral("forced")).toBool()
							 ? T("Status.DirectForced")
							 : T("Status.Direct"));
	status_->setText(text);
	updateCatalogBanner();
}

// Fecha del catálogo que se usó en la última revisión, no la del que haya ahora en la red
void ManagerDialog::updateListDate()
{
	const QJsonObject catalog = CheckService::instance()->catalogState();
	const QDateTime generated =
		QDateTime::fromString(catalog.value(QStringLiteral("generated")).toString(), Qt::ISODate);
	listDate_->setVisible(generated.isValid());
	if (!generated.isValid())
		return;
	// Con el reloj de la PC atrasado la edad sale negativa: cuenta como recién generada
	const qint64 hours = qMax<qint64>(0, generated.secsTo(QDateTime::currentDateTimeUtc()) / 3600);
	const QString age = hours < 1    ? T("List.AgeNow")
			    : hours < 48 ? T("List.AgeHours").arg(hours)
					 : T("List.AgeDays").arg(hours / 24);
	const bool bundled = catalog.value(QStringLiteral("bundled")).toBool();
	listDate_->setText(T(bundled ? "List.Bundled" : "List.Generated")
				   .arg(QLocale().toString(generated.toLocalTime(), QLocale::ShortFormat), age));
	listDate_->setToolTip(T(bundled ? "List.BundledTip" : "List.GeneratedTip"));
}

// Fijo arriba: el administrador con versión nueva, o el catálogo que avisa que se retira (SPEC del catálogo, 9.6)
void ManagerDialog::updateCatalogBanner()
{
	auto *service = CheckService::instance();
	const QString self = QString::fromUtf8(PLUGIN_NAME);
	const CheckResult r = service->results().value(self);
	const bool selfUpdate = r.status == UpdateStatus::UpdateAvailable &&
				!UpdateService::instance()->pendingModules().contains(self);
	const QString retire = service->catalogState().value(QStringLiteral("retire")).toString();
	QStringList parts;
	if (selfUpdate)
		parts << T("Catalog.SelfUpdate").arg(r.latest);
	if (!retire.isEmpty())
		parts << T("Catalog.Retire")
				 .arg(QLocale().toString(QDateTime::fromString(retire, Qt::ISODate).toLocalTime().date(),
							 QLocale::ShortFormat));
	catalogBanner_->setVisible(!parts.isEmpty());
	catalogText_->setText(parts.join(QStringLiteral("\n")));
	catalogUpdate_->setVisible(selfUpdate);
	catalogUpdate_->setText(T("Update.Button").arg(r.latest));
	catalogUpdate_->setEnabled(!UpdateService::instance()->busy() && !bulkRunning_);
	roomyButton(catalogUpdate_);
}

void ManagerDialog::applyFilter()
{
	const bool core = showCore_->isChecked();
	const bool onlyUpdates = onlyUpdates_->isChecked();
	for (int row = 0; row < plugins_->rowCount(); ++row) {
		const auto *it = plugins_->item(row, ColName);
		const bool isCore = it && it->data(RoleCore).toBool();
		const bool hasUpdate = it && it->data(RoleHasUpdate).toBool();
		plugins_->setRowHidden(row, (isCore && !core) || (onlyUpdates && !hasUpdate));
	}
	updateEmptyState();
}

void ManagerDialog::showMenu(const QPoint &pos)
{
	const int row = plugins_->rowAt(pos.y());
	const Plugin *p = pluginAt(row);
	if (!p)
		return;
	const QString module = p->module;
	const QString binary = p->binaryPath;
	const CheckResult r = CheckService::instance()->results().value(module);

	QMenu menu(this);
	connect(menu.addAction(infoIcon(menu.palette(), false), T("Menu.Details")), &QAction::triggered, this,
		[this, row] { showDetails(row); });
	const QString page = pageFor(r);
	QAction *openPage = menu.addAction(T("Menu.OpenPage"));
	openPage->setEnabled(!page.isEmpty());
	connect(openPage, &QAction::triggered, this, [page] { QDesktopServices::openUrl(QUrl(page)); });
	connect(menu.addAction(T("Menu.OpenFolder")), &QAction::triggered, this, [binary] { openFolderOf(binary); });

	if (p->origin != Origin::Core) {
		// Actualizar, cancelar lo pendiente o volver al respaldo (hito 3a)
		menu.addSeparator();
		auto *updates = UpdateService::instance();
		if (updates->pendingModules().contains(module)) {
			connect(menu.addAction(T("Menu.CancelPending")), &QAction::triggered, this, [this, module] {
				UpdateService::instance()->cancelPending(module);
				fillResults();
				updateStatus();
			});
		} else {
			QAction *upd = menu.addAction(T("Menu.Update").arg(r.latest));
			upd->setEnabled(r.status == UpdateStatus::UpdateAvailable && !updates->busy());
			connect(upd, &QAction::triggered, this, [this, module] { startUpdate(module); });
			const QVector<Backup> saved = updates->backups(module);
			if (!saved.isEmpty()) {
				connect(menu.addAction(T("Menu.Rollback").arg(backupLabel(saved.first()))),
					&QAction::triggered, this, [this, module] { startRollback(module); });
			}
		}

		menu.addSeparator();
		Settings settings = Settings::load();
		const bool beta = r.channel == QStringLiteral("beta");
		QAction *followBeta = menu.addAction(T("Menu.FollowBeta"));
		followBeta->setCheckable(true);
		followBeta->setChecked(beta);
		connect(followBeta, &QAction::triggered, this, [this, module](bool on) {
			Settings s = Settings::load();
			s.channel.insert(module, on ? QStringLiteral("beta") : QStringLiteral("stable"));
			s.save();
			refresh();
		});

		connect(menu.addAction(T("Menu.AssignSource")), &QAction::triggered, this, [this, module] {
			Sources sources = Sources::load();
			bool ok = false;
			const QString text = QInputDialog::getText(this, T("Menu.AssignSource"),
								   T("AssignSource.Prompt").arg(module),
								   QLineEdit::Normal, sources.byModule.value(module),
								   &ok)
						     .trimmed();
			if (!ok)
				return;
			if (text.isEmpty()) {
				sources.byModule.remove(module);
			} else if (validSource(text)) {
				sources.byModule.insert(module, text);
			} else {
				QMessageBox::warning(this, T("Menu.AssignSource"), T("AssignSource.Invalid"));
				return;
			}
			sources.save();
			refresh();
		});

		const bool ignored = settings.ignored.contains(module);
		connect(menu.addAction(ignored ? T("Menu.Unignore") : T("Menu.Ignore")), &QAction::triggered, this,
			[this, module, ignored] {
				Settings s = Settings::load();
				if (ignored)
					s.ignored.remove(module);
				else
					s.ignored.insert(module);
				s.save();
				refresh();
			});
	}
	menu.exec(plugins_->viewport()->mapToGlobal(pos));
}

// Todo lo que no cabe en la tabla, en una ventanita no modal por plugin
void ManagerDialog::showDetails(int row)
{
	const Plugin *p = pluginAt(row);
	if (!p)
		return;
	const CheckResult r = CheckService::instance()->results().value(p->module);

	auto *dlg = new QDialog(this);
	dlg->setAttribute(Qt::WA_DeleteOnClose);
	dlg->setWindowTitle(p->displayName);

	auto *form = new QFormLayout;
	form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	auto addRow = [&](const char *label, const QString &value, bool rich = false) {
		if (value.isEmpty())
			return;
		auto *v = new QLabel(dlg);
		v->setTextFormat(rich ? Qt::RichText : Qt::PlainText);
		v->setText(value);
		v->setWordWrap(true);
		v->setOpenExternalLinks(rich);
		v->setTextInteractionFlags(rich ? Qt::TextBrowserInteraction : Qt::TextSelectableByMouse);
		form->addRow(T(label), v);
	};

	addRow("Col.Module", p->module);
	addRow("Col.Origin", originText(p->origin));
	addRow("Col.State",
	       p->failReason.isEmpty() ? stateText(p->state) : stateText(p->state) + QLatin1Char('\n') + p->failReason);
	addRow("Col.Installed", p->version.isEmpty()
					? T("Version.Unknown")
					: QStringLiteral("%1 (%2)").arg(p->version, sourceText(p->versionSource)));
	if (p->origin != Origin::Core) {
		if (!r.latest.isEmpty())
			addRow("Col.Latest", QStringLiteral("%1 (%2)").arg(r.latest, latestSourceText(r.source)));
		addRow("Col.Update", updateText(r));
		if (!r.channel.isEmpty())
			addRow("Details.Channel",
			       r.channel == QStringLiteral("beta") ? T("Channel.Beta") : T("Channel.Stable"));
		addRow("Details.Catalog", r.catalogVersion);
		if (!r.repo.isEmpty())
			addRow("Details.Repository", link(QStringLiteral("https://github.com/") + r.repo), true);
		if (!r.forumUrl.isEmpty())
			addRow("Details.Forum", link(r.forumUrl), true);
		if (!r.latestUrl.isEmpty() && r.latestUrl != r.forumUrl)
			addRow("Details.Release", link(r.latestUrl), true);
	}
	{
		UpdateRequest req;
		requestOf(p->module, &req);
		QStringList recs;
		for (const InstallerRecord &rec : UpdateService::installerRecords(req))
			recs << T("Details.InstallerLine")
					.arg(rec.kind == QStringLiteral("msi")    ? QStringLiteral("MSI")
					     : rec.kind == QStringLiteral("inno") ? QStringLiteral("Inno")
										  : T("Details.InstallerOther"),
					     rec.name.contains(rec.version)
						     ? rec.name
						     : QStringLiteral("%1 %2").arg(rec.name, rec.version).trimmed());
		if (!recs.isEmpty())
			addRow("Details.Installer", recs.join(QLatin1Char('\n')));
	}
	addRow("Details.File", p->binaryPath);
	addRow("Details.Data", p->dataPath);

	QStringList issues;
	for (const Problem &pr : inventory_.problems) {
		if (pr.module.compare(p->module, Qt::CaseInsensitive) == 0)
			issues << describe(pr).title;
	}
	addRow("Tab.Health", issues.join(QLatin1Char('\n')));
	addRow("Details.Note", r.note);

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dlg);
	connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::close);
	const QString binary = p->binaryPath;
	if (r.status == UpdateStatus::UpdateAvailable &&
	    !UpdateService::instance()->pendingModules().contains(p->module)) {
		auto *upd = buttons->addButton(T("Menu.Update").arg(r.latest), QDialogButtonBox::ActionRole);
		const QString module = p->module;
		connect(upd, &QPushButton::clicked, dlg, [this, dlg, module] {
			dlg->close();
			startUpdate(module);
		});
	}
	auto *folder = buttons->addButton(T("Menu.OpenFolder"), QDialogButtonBox::ActionRole);
	connect(folder, &QPushButton::clicked, dlg, [binary] { openFolderOf(binary); });
	const QString page = pageFor(r);
	if (!page.isEmpty()) {
		auto *open = buttons->addButton(T("Menu.OpenPage"), QDialogButtonBox::ActionRole);
		connect(open, &QPushButton::clicked, dlg, [page] { QDesktopServices::openUrl(QUrl(page)); });
	}
	for (QAbstractButton *b : buttons->buttons())
		roomyButton(qobject_cast<QPushButton *>(b));

	auto *layout = new QVBoxLayout(dlg);
	layout->addLayout(form);
	layout->addStretch(1);
	layout->addWidget(buttons);
	dlg->resize(640, dlg->sizeHint().height());
	dlg->show();
}

// plugins.json (SPEC.md, sección 9b): la lista para respaldo o para otra máquina
void ManagerDialog::exportList()
{
	const QString start =
		QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
			.filePath(
				QStringLiteral("obs-plugins-%1.json").arg(QDate::currentDate().toString(Qt::ISODate)));
	const QString path = QFileDialog::getSaveFileName(this, T("Export"), start, QStringLiteral("JSON (*.json)"));
	if (path.isEmpty())
		return;

	const auto &results = CheckService::instance()->results();
	const Sources sources = Sources::load();
	QJsonArray list;
	for (const Plugin &p : inventory_.plugins) {
		if (p.origin == Origin::Core)
			continue;
		const CheckResult r = results.value(p.module);
		QJsonObject source;
		if (!r.repo.isEmpty())
			source.insert(QStringLiteral("github"), r.repo);
		if (!r.forumUrl.isEmpty())
			source.insert(QStringLiteral("forum"), r.forumUrl);
		if (sources.byModule.contains(p.module))
			source.insert(QStringLiteral("assigned"), sources.byModule.value(p.module));

		QJsonObject o;
		o.insert(QStringLiteral("module"), p.module);
		o.insert(QStringLiteral("name"), p.displayName);
		o.insert(QStringLiteral("version"), p.version);
		o.insert(QStringLiteral("versionFrom"), sourceText(p.versionSource));
		o.insert(QStringLiteral("location"), originText(p.origin));
		o.insert(QStringLiteral("state"), stateText(p.state));
		o.insert(QStringLiteral("channel"), r.channel.isEmpty() ? QStringLiteral("stable") : r.channel);
		if (!r.latest.isEmpty())
			o.insert(QStringLiteral("latest"), r.latest);
		o.insert(QStringLiteral("source"), source);
		if (source.isEmpty())
			o.insert(QStringLiteral("manualInstall"), true); // sin fuente conocida: instalar a mano
		list.append(o);
	}

	QJsonObject doc;
	doc.insert(QStringLiteral("format"), QStringLiteral("schnusky-plugin-manager/plugins/1"));
	doc.insert(QStringLiteral("exported"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
	doc.insert(QStringLiteral("obsVersion"), inventory_.obsVersion);
	doc.insert(QStringLiteral("plugins"), list);

	QSaveFile file(path);
	if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(doc).toJson(QJsonDocument::Indented)) < 0 ||
	    !file.commit()) {
		QMessageBox::warning(this, T("Export"), T("Export.Failed").arg(path));
		return;
	}
	status_->setText(T("Export.Done").arg(list.size()).arg(QDir::toNativeSeparators(path)));
}

void ManagerDialog::openSettings()
{
	Settings settings = Settings::load();

	QDialog dlg(this);
	dlg.setWindowTitle(T("Settings"));
	auto *daily = new QCheckBox(T("Settings.Daily"), &dlg);
	daily->setChecked(settings.dailyCheck);
	auto *token = new QLineEdit(settings.githubToken, &dlg);
	token->setEchoMode(QLineEdit::Password);
	token->setPlaceholderText(T("Settings.TokenPlaceholder"));
	auto *tokenNote = new QLabel(T("Settings.TokenNote"), &dlg);
	tokenNote->setWordWrap(true);
	auto *direct = new QCheckBox(T("Settings.ForceDirect"), &dlg);
	direct->setChecked(settings.forceDirect);
	auto *directNote = new QLabel(T("Settings.ForceDirectNote"), &dlg);
	directNote->setWordWrap(true);
	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
	connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	for (QAbstractButton *b : buttons->buttons())
		roomyButton(qobject_cast<QPushButton *>(b));

	auto *form = new QFormLayout;
	form->addRow(daily);
	form->addRow(T("Settings.Token"), token);
	form->addRow(tokenNote);
	form->addRow(direct);
	form->addRow(directNote);
	auto *layout = new QVBoxLayout(&dlg);
	layout->addLayout(form);
	layout->addWidget(buttons);
	dlg.resize(520, dlg.sizeHint().height());

	if (dlg.exec() != QDialog::Accepted)
		return;
	settings.dailyCheck = daily->isChecked();
	settings.githubToken = token->text().trimmed();
	const bool directChanged = settings.forceDirect != direct->isChecked();
	settings.forceDirect = direct->isChecked();
	settings.save();
	if (directChanged)
		refresh(true); // revisar ya con el modo nuevo
}
