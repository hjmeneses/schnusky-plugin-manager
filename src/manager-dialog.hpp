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

#pragma once

#include "health-fix.hpp"
#include "inventory.hpp"
#include "updater.hpp"

#include <QDialog>
#include <QHash>

class QCheckBox;
class QFrame;
class QLabel;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QTreeWidget;

namespace spm {
struct NewPlugin;
}

// Diálogo no modal de Herramientas (SPEC.md, sección 4)
class ManagerDialog : public QDialog {
public:
	explicit ManagerDialog(QWidget *parent);

	// Vuelve a leer el inventario y revisa versiones; force ignora la caché de 24 h
	void refresh(bool force = false);

protected:
	bool eventFilter(QObject *obj, QEvent *event) override;

private:
	void setHover(int row, int column);
	void fillPlugins();
	void fillProblems();
	void fillResults();
	void updateStatus(int done = -1, int total = -1);
	void applyFilter();
	void showMenu(const QPoint &pos);
	void showDetails(int row);
	void startUpdate(const QString &module);
	void startRollback(const QString &module);
	void startUpdateAll();
	void startFix(const QVector<spm::Problem> &list);
	void confirmFix(const QVector<spm::FixPlan> &plans);
	bool planning_ = false;
	void continueBulk(const QString &finished, const QString &error);
	QString nameOf(const QString &module) const;
	QStringList updatable() const;
	void updateEmptyState();
	void exportList();
	void importList();
	bool requestOf(const QString &module, spm::UpdateRequest *req) const;
	void openSettings();
	void updateTabControls();
	void updateCatalogBanner();
	void updateListDate();
	void updateHealthTab();
	void fillNew();
	void installNew(const spm::NewPlugin &plugin);
	const spm::Plugin *pluginAt(int row) const;

	spm::Inventory inventory_;
	QVector<spm::ApplyResult> applied_; // lo que hizo el aplicador al cerrar OBS la última vez
	QLabel *summary_ = nullptr;
	int hoverRow_ = -1; // celda de ⓘ o ⋯ bajo el ratón
	int hoverCol_ = -1;
	QFrame *banner_ = nullptr;
	QLabel *bannerText_ = nullptr;
	// El administrador mismo desactualizado, o el catálogo que avisa que se retira (SPEC del catálogo, 9.6):
	// fijo arriba, no una fila más de la tabla que el orden puede mandar abajo
	QFrame *catalogBanner_ = nullptr;
	QLabel *catalogText_ = nullptr;
	QPushButton *catalogUpdate_ = nullptr;
	QLabel *status_ = nullptr;
	QLabel *listDate_ = nullptr; // cuándo se generó la lista de plugins, a la derecha de las pestañas
	QTabWidget *tabs_ = nullptr;
	QTableWidget *plugins_ = nullptr;
	QTreeWidget *problems_ = nullptr;
	QWidget *newPage_ = nullptr;
	QTableWidget *newPlugins_ = nullptr;
	QLabel *newEmpty_ = nullptr;
	QCheckBox *showCore_ = nullptr;
	QCheckBox *onlyUpdates_ = nullptr;
	QPushButton *expandAll_ = nullptr;
	QPushButton *checkNow_ = nullptr;
	QPushButton *updateAll_ = nullptr;
	QLabel *empty_ = nullptr; // "todo al día" cuando el filtro deja la tabla vacía
	QStringList bulk_;        // lo que falta de "Actualizar todo"
	QStringList bulkErrors_;
	bool bulkRunning_ = false;
	int orphanScan_ = 0;                            // cada refresh descarta lo que llegue de una búsqueda anterior
	QHash<QString, spm::UpdateRequest> importReqs_; // plugins que se instalan desde una lista importada
};
