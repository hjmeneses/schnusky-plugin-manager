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

#include "checker.hpp"
#include "health-fix.hpp"
#include "inventory.hpp"
#include "manager-dialog.hpp"
#include "store.hpp"
#include "updater.hpp"

#include <QAction>
#include <QDateTime>
#include <QMainWindow>
#include <QPointer>
#include <QTimer>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

const char *obs_module_description(void)
{
	return obs_module_text("Description");
}

// Una sola ventana; se crea al abrirla por primera vez, nunca al arrancar OBS
static QPointer<ManagerDialog> dialog;
static QPointer<QAction> menuAction;
static bool serviceConnected = false;

// Sin ventanas emergentes (SPEC.md, sección 4): las actualizaciones se cuentan en el texto del menú
static void update_menu_text()
{
	if (!menuAction)
		return;
	const int updates = spm::CheckService::instance()->updateCount();
	menuAction->setText(updates > 0 ? QString::fromUtf8(obs_module_text("MenuTitleUpdates")).arg(updates)
					: QString::fromUtf8(obs_module_text("MenuTitle")));
}

static spm::CheckService *service()
{
	auto *s = spm::CheckService::instance();
	if (!serviceConnected) {
		QObject::connect(s, &spm::CheckService::finished, s, [] { update_menu_text(); });
		serviceConnected = true;
	}
	return s;
}

static void open_manager()
{
	service();
	if (!dialog) {
		auto *main = static_cast<QMainWindow *>(obs_frontend_get_main_window());
		dialog = new ManagerDialog(main);
	} else {
		dialog->refresh();
	}
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

// Chequeo diario (decisión 2 de la SPEC): 2 minutos después de que OBS termina de cargar, en su propio hilo
static void daily_check()
{
	const spm::Settings settings = spm::Settings::load();
	if (!settings.dailyCheck)
		return;
	auto *s = service();
	update_menu_text(); // lo que encontró la revisión anterior
	const QDateTime last = s->lastCheck();
	if (last.isValid() && last.secsTo(QDateTime::currentDateTimeUtc()) < 24 * 60 * 60)
		return;
	obs_log(LOG_INFO, "daily check started");
	s->start(spm::CheckService::itemsFrom(spm::collect()), false);
}

static void on_frontend_event(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		auto *main = static_cast<QMainWindow *>(obs_frontend_get_main_window());
		QTimer::singleShot(2 * 60 * 1000, main, [] { daily_check(); });
	} else if (event == OBS_FRONTEND_EVENT_EXIT) {
		// Que una revisión o descarga a medias no retrase el cierre
		spm::CheckService::shutdown();
		spm::stopOrphanScan();
		serviceConnected = false;
		spm::UpdateService::shutdown();
		// Lo preparado se aplica cuando OBS termine de cerrar (SPEC.md, sección 9.4)
		spm::UpdateService::launchApplierIfPending();
	}
}

bool obs_module_load(void)
{
	menuAction = static_cast<QAction *>(obs_frontend_add_tools_menu_qaction(obs_module_text("MenuTitle")));
	QObject::connect(menuAction, &QAction::triggered, [] { open_manager(); });
	obs_frontend_add_event_callback(on_frontend_event, nullptr);
	obs_log(LOG_INFO, "plugin loaded successfully (version %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
	obs_frontend_remove_event_callback(on_frontend_event, nullptr);
	spm::CheckService::shutdown();
	spm::stopOrphanScan();
	spm::UpdateService::shutdown();
	obs_log(LOG_INFO, "plugin unloaded");
}
