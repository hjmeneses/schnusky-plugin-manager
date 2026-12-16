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

#include "inventory.hpp"

#include <QDialog>

class QCheckBox;
class QLabel;
class QTabWidget;
class QTableWidget;

// Diálogo no modal de Herramientas (SPEC.md, sección 4)
class ManagerDialog : public QDialog {
public:
	explicit ManagerDialog(QWidget *parent);

	void refresh();

private:
	void fillPlugins();
	void fillProblems();
	void applyCoreFilter();

	spm::Inventory inventory_;
	QLabel *summary_ = nullptr;
	QTabWidget *tabs_ = nullptr;
	QTableWidget *plugins_ = nullptr;
	QTableWidget *problems_ = nullptr;
	QCheckBox *showCore_ = nullptr;
};
