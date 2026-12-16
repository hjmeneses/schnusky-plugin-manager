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
#include "store.hpp"

#include <obs-module.h>

#include <QCheckBox>
#include <QDate>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QStyle>
#include <QTabWidget>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

using namespace spm;

namespace {

QString T(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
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
		return {T("Problem.StrayFolder"), first, T("Problem.StrayFolder.Fix")};
	case ProblemKind::FailedToLoad:
		return {T("Problem.Failed"), p.detail.isEmpty() ? first : p.detail, T("Problem.Failed.Fix")};
	case ProblemKind::NoManifest:
		break;
	}
	return {T("Problem.NoManifest"), T("Problem.NoManifest.Detail"), T("Problem.NoManifest.Fix")};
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

// Columnas de la tabla de plugins
enum PluginColumn { ColName, ColModule, ColOrigin, ColVersion, ColSource, ColLatest, ColUpdate, ColState };
// Columnas de la tabla de salud
enum ProblemColumn { PColProblem, PColModule, PColDetail, PColFix };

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

	plugins_ = makeTable({T("Col.Plugin"), T("Col.Module"), T("Col.Origin"), T("Col.Installed"),
			      T("Col.VersionSource"), T("Col.Latest"), T("Col.Update"), T("Col.State")},
			     this);
	plugins_->setContextMenuPolicy(Qt::CustomContextMenu);
	connect(plugins_, &QWidget::customContextMenuRequested, this, [this](const QPoint &p) { showMenu(p); });
	problems_ = makeTable({T("Col.Problem"), T("Col.Plugin"), T("Col.Detail"), T("Col.Fix")}, this);

	tabs_ = new QTabWidget(this);
	tabs_->addTab(plugins_, T("Tab.Plugins"));
	tabs_->addTab(problems_, T("Tab.Health"));

	status_ = new QLabel(this);
	status_->setTextInteractionFlags(Qt::TextSelectableByMouse);

	showCore_ = new QCheckBox(T("ShowCore"), this);
	connect(showCore_, &QCheckBox::toggled, this, [this] { applyFilter(); });
	onlyUpdates_ = new QCheckBox(T("OnlyUpdates"), this);
	connect(onlyUpdates_, &QCheckBox::toggled, this, [this] { applyFilter(); });

	checkNow_ = new QPushButton(T("CheckNow"), this);
	connect(checkNow_, &QPushButton::clicked, this, [this] { refresh(true); });
	auto *exportButton = new QPushButton(T("Export"), this);
	connect(exportButton, &QPushButton::clicked, this, [this] { exportList(); });
	auto *settingsButton = new QPushButton(T("Settings"), this);
	connect(settingsButton, &QPushButton::clicked, this, [this] { openSettings(); });

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);

	// Aire alrededor del texto: el tema deja los bordes pegados a la etiqueta
	for (QPushButton *b : {checkNow_, exportButton, settingsButton, buttons->button(QDialogButtonBox::Close)})
		roomyButton(b);

	auto *filters = new QHBoxLayout;
	filters->addWidget(showCore_);
	filters->addWidget(onlyUpdates_);
	filters->addStretch(1);
	filters->addWidget(status_);

	auto *bottom = new QHBoxLayout;
	bottom->addWidget(settingsButton);
	bottom->addWidget(exportButton);
	bottom->addStretch(1);
	bottom->addWidget(checkNow_);
	bottom->addWidget(buttons);

	auto *layout = new QVBoxLayout(this);
	layout->addWidget(summary_);
	layout->addWidget(tabs_, 1);
	layout->addLayout(filters);
	layout->addLayout(bottom);

	// Doble clic: en "Última" o "Actualización" abre la página; en lo demás, la carpeta
	connect(plugins_, &QTableWidget::cellDoubleClicked, this, [this](int row, int column) {
		const Plugin *p = pluginAt(row);
		if (!p)
			return;
		if (column == ColLatest || column == ColUpdate) {
			const QString page = pageFor(CheckService::instance()->results().value(p->module));
			if (!page.isEmpty())
				QDesktopServices::openUrl(QUrl(page));
			return;
		}
		openFolderOf(p->binaryPath);
	});
	connect(problems_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
		if (auto *it = problems_->item(row, PColProblem))
			openFolderOf(it->data(RoleBinary).toString());
	});

	auto *service = CheckService::instance();
	connect(service, &CheckService::progress, this, [this](int done, int total) { updateStatus(done, total); });
	connect(service, &CheckService::finished, this, [this] {
		fillResults();
		updateStatus();
	});

	refresh();
}

void ManagerDialog::refresh(bool force)
{
	inventory_ = collect();

	int thirdParty = 0;
	for (const Plugin &p : inventory_.plugins) {
		if (p.origin != Origin::Core)
			++thirdParty;
	}
	QString text = T("Summary").arg(inventory_.obsVersion).arg(thirdParty).arg(inventory_.problems.size());
	text += QLatin1Char('\n');
	text += inventory_.logPath.isEmpty() ? T("Summary.NoLog") : T("Summary.Log").arg(inventory_.logPath);
	summary_->setText(text);

	fillPlugins();
	fillProblems();
	tabs_->setTabText(1, T("Tab.HealthCount").arg(inventory_.problems.size()));

	// Primero lo que ya se sabía; la revisión llega después sin bloquear la ventana
	fillResults();
	auto *service = CheckService::instance();
	service->start(CheckService::itemsFrom(inventory_), force);
	updateStatus();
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
	QSet<QString> flagged;
	for (const Problem &pr : inventory_.problems) {
		if (pr.kind != ProblemKind::NoManifest)
			flagged.insert(pr.module.toLower());
	}
	const QIcon warning = style()->standardIcon(QStyle::SP_MessageBoxWarning);

	plugins_->setSortingEnabled(false);
	plugins_->setRowCount(0);
	plugins_->setRowCount(int(inventory_.plugins.size()));
	int row = 0;
	for (const Plugin &p : inventory_.plugins) {
		QString tip = T("Tip.Binary").arg(p.binaryPath);
		if (!p.dataPath.isEmpty())
			tip += QLatin1Char('\n') + T("Tip.Data").arg(p.dataPath);
		if (!p.repository.isEmpty())
			tip += QLatin1Char('\n') + T("Tip.Repository").arg(p.repository);

		auto *name = item(p.displayName, tip);
		name->setData(RoleBinary, p.binaryPath);
		name->setData(RoleCore, p.origin == Origin::Core);
		name->setData(RoleIndex, row);
		if (flagged.contains(p.module.toLower()))
			name->setIcon(warning);

		plugins_->setItem(row, ColName, name);
		plugins_->setItem(row, ColModule, item(p.module, tip));
		plugins_->setItem(row, ColOrigin, item(originText(p.origin), p.binaryPath));
		plugins_->setItem(row, ColVersion, item(p.version.isEmpty() ? T("Version.Unknown") : p.version));
		plugins_->setItem(row, ColSource, item(sourceText(p.versionSource)));
		plugins_->setItem(row, ColLatest, item(QString()));
		plugins_->setItem(row, ColUpdate, item(QString()));
		plugins_->setItem(row, ColState, item(stateText(p.state), p.failReason));
		++row;
	}
	plugins_->setSortingEnabled(true);
	plugins_->resizeColumnsToContents();
}

void ManagerDialog::fillProblems()
{
	problems_->setSortingEnabled(false);
	problems_->setRowCount(0);
	problems_->setRowCount(int(inventory_.problems.size()));
	int row = 0;
	for (const Problem &pr : inventory_.problems) {
		const ProblemText t = describe(pr);
		auto *title = item(t.title);
		title->setData(RoleBinary, pr.paths.value(0));
		problems_->setItem(row, PColProblem, title);
		problems_->setItem(row, PColModule, item(pr.module));
		problems_->setItem(row, PColDetail, item(t.detail, pr.paths.join(QLatin1Char('\n'))));
		problems_->setItem(row, PColFix, item(t.fix, t.fix));
		++row;
	}
	problems_->setSortingEnabled(true);
	problems_->resizeColumnsToContents();
}

void ManagerDialog::fillResults()
{
	const auto &results = CheckService::instance()->results();
	const QIcon up = style()->standardIcon(QStyle::SP_ArrowUp);

	plugins_->setSortingEnabled(false);
	for (int row = 0; row < plugins_->rowCount(); ++row) {
		const Plugin *p = pluginAt(row);
		if (!p || p->origin == Origin::Core)
			continue;
		const auto it = results.constFind(p->module);
		auto *latest = plugins_->item(row, ColLatest);
		auto *update = plugins_->item(row, ColUpdate);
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
		if (!r.note.isEmpty())
			tip += QLatin1Char('\n') + r.note;

		latest->setText(r.latest);
		latest->setToolTip(tip.trimmed());
		update->setText(updateText(r));
		update->setToolTip(tip.trimmed());

		const bool hasUpdate = r.status == UpdateStatus::UpdateAvailable;
		QFont font = update->font();
		font.setBold(hasUpdate);
		update->setFont(font);
		latest->setFont(font);
		update->setIcon(hasUpdate ? up : QIcon());
		plugins_->item(row, ColName)->setData(RoleHasUpdate, hasUpdate || r.status == UpdateStatus::Unconfirmed);
	}
	plugins_->setSortingEnabled(true);
	plugins_->resizeColumnToContents(ColLatest);
	plugins_->resizeColumnToContents(ColUpdate);
	applyFilter();
}

void ManagerDialog::updateStatus(int done, int total)
{
	auto *service = CheckService::instance();
	checkNow_->setEnabled(!service->running());
	if (service->running()) {
		status_->setText(total > 0 ? T("Status.Checking").arg(done).arg(total) : T("Status.Starting"));
		return;
	}

	int updates = 0, unconfirmed = 0;
	for (const CheckResult &r : service->results()) {
		updates += r.status == UpdateStatus::UpdateAvailable;
		unconfirmed += r.status == UpdateStatus::Unconfirmed;
	}
	if (!service->lastCheck().isValid()) {
		status_->setText(T("Status.Never"));
		return;
	}
	QString text = T("Status.Done")
			       .arg(QLocale().toString(service->lastCheck().toLocalTime(), QLocale::ShortFormat))
			       .arg(updates)
			       .arg(unconfirmed);
	if (service->githubRemaining() >= 0)
		text += QStringLiteral(" · ") + T("Status.GitHub").arg(service->githubRemaining());
	status_->setText(text);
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
	const QString page = pageFor(r);
	QAction *openPage = menu.addAction(T("Menu.OpenPage"));
	openPage->setEnabled(!page.isEmpty());
	connect(openPage, &QAction::triggered, this, [page] { QDesktopServices::openUrl(QUrl(page)); });
	connect(menu.addAction(T("Menu.OpenFolder")), &QAction::triggered, this, [binary] { openFolderOf(binary); });

	if (p->origin != Origin::Core) {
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
	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
	connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	for (QAbstractButton *b : buttons->buttons())
		roomyButton(qobject_cast<QPushButton *>(b));

	auto *form = new QFormLayout;
	form->addRow(daily);
	form->addRow(T("Settings.Token"), token);
	form->addRow(tokenNote);
	auto *layout = new QVBoxLayout(&dlg);
	layout->addLayout(form);
	layout->addWidget(buttons);
	dlg.resize(520, dlg.sizeHint().height());

	if (dlg.exec() != QDialog::Accepted)
		return;
	settings.dailyCheck = daily->isChecked();
	settings.githubToken = token->text().trimmed();
	settings.save();
}
