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

#include <obs-module.h>

#include <QCheckBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSet>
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

// Columnas de la tabla de plugins
enum PluginColumn { ColName, ColModule, ColOrigin, ColVersion, ColSource, ColState, ColCount };
// Columnas de la tabla de salud
enum ProblemColumn { PColProblem, PColModule, PColDetail, PColFix, PColCount };

} // namespace

ManagerDialog::ManagerDialog(QWidget *parent) : QDialog(parent)
{
	setWindowTitle(T("WindowTitle"));
	setAttribute(Qt::WA_DeleteOnClose, false);
	resize(1000, 600);

	summary_ = new QLabel(this);
	summary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
	summary_->setWordWrap(true);

	plugins_ = makeTable({T("Col.Plugin"), T("Col.Module"), T("Col.Origin"), T("Col.Installed"),
			      T("Col.VersionSource"), T("Col.State")},
			     this);
	problems_ = makeTable({T("Col.Problem"), T("Col.Plugin"), T("Col.Detail"), T("Col.Fix")}, this);

	tabs_ = new QTabWidget(this);
	tabs_->addTab(plugins_, T("Tab.Plugins"));
	tabs_->addTab(problems_, T("Tab.Health"));

	showCore_ = new QCheckBox(T("ShowCore"), this);
	connect(showCore_, &QCheckBox::toggled, this, [this] { applyCoreFilter(); });

	auto *checkNow = new QPushButton(T("CheckNow"), this);
	connect(checkNow, &QPushButton::clicked, this, [this] { refresh(); });

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);

	// Aire alrededor del texto: el tema deja los bordes pegados a la etiqueta
	for (QPushButton *b : {checkNow, buttons->button(QDialogButtonBox::Close)})
		roomyButton(b);

	auto *bottom = new QHBoxLayout;
	bottom->addWidget(showCore_);
	bottom->addStretch(1);
	bottom->addWidget(checkNow);
	bottom->addWidget(buttons);

	auto *layout = new QVBoxLayout(this);
	layout->addWidget(summary_);
	layout->addWidget(tabs_, 1);
	layout->addLayout(bottom);

	// Doble clic: abrir la carpeta del plugin o del problema
	connect(plugins_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
		if (auto *it = plugins_->item(row, ColName))
			openFolderOf(it->data(Qt::UserRole).toString());
	});
	connect(problems_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
		if (auto *it = problems_->item(row, PColProblem))
			openFolderOf(it->data(Qt::UserRole).toString());
	});

	refresh();
}

void ManagerDialog::refresh()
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
		name->setData(Qt::UserRole, p.binaryPath);
		name->setData(Qt::UserRole + 1, p.origin == Origin::Core);
		if (flagged.contains(p.module.toLower()))
			name->setIcon(warning);

		plugins_->setItem(row, ColName, name);
		plugins_->setItem(row, ColModule, item(p.module, tip));
		plugins_->setItem(row, ColOrigin, item(originText(p.origin), p.binaryPath));
		plugins_->setItem(row, ColVersion, item(p.version.isEmpty() ? T("Version.Unknown") : p.version));
		plugins_->setItem(row, ColSource, item(sourceText(p.versionSource)));
		plugins_->setItem(row, ColState, item(stateText(p.state), p.failReason));
		++row;
	}
	plugins_->setSortingEnabled(true);
	plugins_->resizeColumnsToContents();
	applyCoreFilter();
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
		title->setData(Qt::UserRole, pr.paths.value(0));
		problems_->setItem(row, PColProblem, title);
		problems_->setItem(row, PColModule, item(pr.module));
		problems_->setItem(row, PColDetail, item(t.detail, pr.paths.join(QLatin1Char('\n'))));
		problems_->setItem(row, PColFix, item(t.fix, t.fix));
		++row;
	}
	problems_->setSortingEnabled(true);
	problems_->resizeColumnsToContents();
}

void ManagerDialog::applyCoreFilter()
{
	const bool show = showCore_->isChecked();
	for (int row = 0; row < plugins_->rowCount(); ++row) {
		const auto *it = plugins_->item(row, ColName);
		const bool core = it && it->data(Qt::UserRole + 1).toBool();
		plugins_->setRowHidden(row, core && !show);
	}
}
