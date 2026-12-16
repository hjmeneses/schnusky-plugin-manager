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

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <plugin-support.h>

#include <QMainWindow>
#include <QMessageBox>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

const char *obs_module_description(void)
{
	return obs_module_text("Description");
}

static void open_manager(void *)
{
	// Hito 1 reemplaza este aviso por el diálogo de inventario y salud (SPEC.md, sección 4)
	auto *main = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	QMessageBox::information(main, QString::fromUtf8(obs_module_text("MenuTitle")),
				 QString::fromUtf8(obs_module_text("NotReady")));
}

bool obs_module_load(void)
{
	obs_frontend_add_tools_menu_item(obs_module_text("MenuTitle"), open_manager, nullptr);
	obs_log(LOG_INFO, "plugin loaded successfully (version %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
	obs_log(LOG_INFO, "plugin unloaded");
}
