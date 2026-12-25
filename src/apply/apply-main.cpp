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

// schnusky-pm-apply.exe (SPEC.md, sección 9): aplica con OBS cerrado lo que el plugin dejó preparado en
// staging/<módulo>/job.txt. Respalda lo actual en backups/<módulo>/<versión>_<fecha>/, aplica y, si algo
// falla, restaura. Abierto sin argumentos es el modo rescate (sección 9.8): una ventana para volver al
// último respaldo o apartar un plugin cuando OBS no arranca. Sin Qt: corre cuando OBS no está.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace {

// --- texto

std::wstring widen(const std::string &s)
{
	if (s.empty())
		return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
	std::wstring out(size_t(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
	return out;
}

std::string narrow(const std::wstring &s)
{
	if (s.empty())
		return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
	std::string out(size_t(n), '\0');
	WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n, nullptr, nullptr);
	return out;
}

bool spanish()
{
	return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_SPANISH;
}

const wchar_t *tr(const wchar_t *es, const wchar_t *en)
{
	return spanish() ? es : en;
}

std::string timestamp(bool forPath)
{
	SYSTEMTIME t;
	GetLocalTime(&t);
	char buf[32];
	if (forPath)
		snprintf(buf, sizeof(buf), "%04u%02u%02u-%02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
			 t.wSecond);
	else
		snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour,
			 t.wMinute, t.wSecond);
	return buf;
}

std::wstring quote(const std::wstring &s)
{
	return L"\"" + s + L"\"";
}

// --- trabajos

struct Job {
	fs::path dir;
	std::map<std::string, std::string> kv;
	std::vector<fs::path> removes;
	std::vector<std::string> unregister; // claves de "Aplicaciones instaladas" que dejan de valer
	// move (hito 4): qué se copia y a dónde, relativo a target. Se arma en job.dir/ready antes de tocar nada
	std::vector<std::pair<fs::path, fs::path>> copies;

	std::string get(const std::string &k) const
	{
		const auto it = kv.find(k);
		return it == kv.end() ? std::string() : it->second;
	}
};

bool readJob(const fs::path &dir, Job &job)
{
	std::ifstream in(dir / L"job.txt", std::ios::binary);
	if (!in)
		return false;
	job.dir = dir;
	std::string line;
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		const size_t eq = line.find('=');
		if (eq == std::string::npos || eq == 0)
			continue;
		const std::string key = line.substr(0, eq);
		const std::string value = line.substr(eq + 1);
		if (key == "remove")
			job.removes.push_back(fs::path(widen(value)));
		else if (key == "unregister")
			job.unregister.push_back(value);
		else if (key == "copy") {
			// copy=<origen>|<destino relativo>; '|' no puede ir en una ruta de Windows
			const size_t bar = value.find('|');
			if (bar != std::string::npos)
				job.copies.emplace_back(fs::path(widen(value.substr(0, bar))),
							fs::path(widen(value.substr(bar + 1))));
		} else
			job.kv.emplace(key, value);
	}
	return !job.get("type").empty() && !job.get("module").empty() && !job.get("target").empty();
}

bool writeJob(const fs::path &staging, const std::vector<std::pair<std::string, std::string>> &fields,
	      const std::string &module)
{
	const fs::path dir = staging / widen(module);
	std::error_code ec;
	fs::create_directories(dir, ec);
	std::ofstream out(dir / L"job.txt", std::ios::binary | std::ios::trunc);
	for (const auto &f : fields)
		out << f.first << '=' << f.second << '\n';
	return bool(out);
}

// Sanitiza el nombre de una versión para usarlo en una carpeta
std::string safeName(std::string s)
{
	for (char &c : s) {
		if (!(isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_'))
			c = '_';
	}
	return s.empty() ? std::string("unknown") : s;
}

bool canWriteIn(const fs::path &dir)
{
	const fs::path probe = dir / L".schnusky-pm-write-test";
	HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
			       FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
	if (h == INVALID_HANDLE_VALUE)
		return false;
	CloseHandle(h);
	return true;
}

// Poder crear no es poder borrar: en ProgramData los usuarios crean archivos, pero no borran los que dejó un
// instalador con administrador (dueño SYSTEM). Se abre cada uno pidiendo DELETE, sin borrarlo
bool canDeleteOne(const fs::path &p, bool dir)
{
	HANDLE h = CreateFileW(p.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
			       OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | (dir ? FILE_FLAG_BACKUP_SEMANTICS : 0),
			       nullptr);
	if (h == INVALID_HANDLE_VALUE)
		return GetLastError() != ERROR_ACCESS_DENIED;
	CloseHandle(h);
	return true;
}

bool canDeleteTree(const fs::path &root)
{
	std::error_code ec;
	if (!fs::exists(root, ec))
		return true;
	const bool isDir = fs::is_directory(root, ec) && !fs::is_symlink(root, ec);
	if (!canDeleteOne(root, isDir))
		return false;
	if (!isDir)
		return true;
	for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
	     !ec && it != end; it.increment(ec)) {
		std::error_code e;
		const bool d = it->is_directory(e) && !it->is_symlink(e);
		if (!canDeleteOne(it->path(), d))
			return false;
	}
	return true;
}

// ¿Se puede hacer todo sin UAC? Hace falta escribir donde se borra y donde se instala, y poder borrar lo que
// se quita o se reemplaza. MSI y el registro de la máquina siempre piden administrador
bool canWriteAll(const std::vector<Job> &jobs)
{
	for (const Job &job : jobs) {
		if (job.get("type") == "msi" || !job.get("msiuninstall").empty())
			return false;
		for (const std::string &key : job.unregister) {
			if (key.rfind("HKLM\\", 0) == 0)
				return false;
		}
		std::vector<fs::path> dirs;
		const fs::path target = widen(job.get("target"));
		dirs.push_back(target.parent_path());
		std::error_code ec;
		if (fs::is_directory(target, ec))
			dirs.push_back(target);
		for (const fs::path &r : job.removes) {
			dirs.push_back(r.parent_path());
			if (fs::is_directory(r, ec))
				dirs.push_back(r);
		}
		for (const fs::path &d : dirs) {
			std::error_code e;
			if (fs::exists(d, e) && !canWriteIn(d))
				return false;
		}
		for (const fs::path &r : job.removes) {
			if (!canDeleteTree(r))
				return false;
		}
		const std::string type = job.get("type");
		if ((type == "update" || type == "move" || type == "rollback") && !canDeleteTree(target))
			return false;
	}
	return true;
}

void copyAny(const fs::path &from, const fs::path &to)
{
	if (fs::is_directory(from)) {
		fs::create_directories(to);
		fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
	} else {
		fs::create_directories(to.parent_path());
		fs::copy_file(from, to, fs::copy_options::overwrite_existing);
	}
}

// Corre un programa de Windows sin ventana y espera; devuelve su código de salida (o -1)
int runProcess(const std::wstring &exe, const std::wstring &args)
{
	std::wstring cmd = quote(exe) + L" " + args;
	STARTUPINFOW si{};
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi{};
	if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
		return -1;
	WaitForSingleObject(pi.hProcess, INFINITE);
	DWORD code = 0;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return int(code);
}

std::wstring systemExe(const wchar_t *name)
{
	wchar_t dir[MAX_PATH];
	GetSystemDirectoryW(dir, MAX_PATH);
	return (fs::path(dir) / name).wstring();
}

// "HKLM\Software\...\X" -> raíz y subclave para la API del registro
bool splitKey(const std::string &key, HKEY &root, std::wstring &sub)
{
	if (key.rfind("HKLM\\", 0) == 0)
		root = HKEY_LOCAL_MACHINE;
	else if (key.rfind("HKCU\\", 0) == 0)
		root = HKEY_CURRENT_USER;
	else
		return false;
	sub = widen(key.substr(5));
	// Solo entradas de "Aplicaciones instaladas", nunca otra cosa
	std::wstring lower = sub;
	std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
	return lower.find(L"\\currentversion\\uninstall\\") != std::wstring::npos;
}

// backups/<módulo>/<versión>_<fecha>/{items/<n>, restore.txt, version.txt, registry/<n>.reg}
fs::path backupCurrent(const fs::path &backups, const Job &job)
{
	const fs::path dir =
		backups / widen(job.get("module")) / widen(safeName(job.get("oldVersion")) + "_" + timestamp(true));
	fs::create_directories(dir / L"items");
	std::ofstream restore(dir / L"restore.txt", std::ios::binary);
	int n = 0;
	for (const fs::path &p : job.removes) {
		std::error_code ec;
		if (!fs::exists(p, ec))
			continue;
		const fs::path item = dir / L"items" / std::to_wstring(n);
		copyAny(p, item);
		restore << n << '=' << narrow(p.wstring()) << '\n';
		++n;
	}
	// El registro del instalador viejo, para poder devolverlo con "reg import"
	int r = 0;
	for (const std::string &key : job.unregister) {
		HKEY root;
		std::wstring sub;
		if (!splitKey(key, root, sub))
			continue;
		fs::create_directories(dir / L"registry");
		const fs::path file = dir / L"registry" / (std::to_wstring(r++) + L".reg");
		if (runProcess(systemExe(L"reg.exe"),
			       L"export " + quote(widen(key)) + L" " + quote(file.wstring()) + L" /y") == 0)
			restore << "reg=" << narrow(file.wstring()) << '\n';
	}
	std::ofstream version(dir / L"version.txt", std::ios::binary);
	version << job.get("oldVersion") << '\n';
	// Qué arreglo de salud lo hizo: "clean" se devuelve sin quitar lo que hay ahora
	if (!job.get("fix").empty()) {
		std::ofstream fix(dir / L"fix.txt", std::ios::binary);
		fix << job.get("fix") << '\n';
	}
	return dir;
}

void restoreBackup(const fs::path &backup)
{
	std::ifstream in(backup / L"restore.txt", std::ios::binary);
	std::string line;
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		const size_t eq = line.find('=');
		if (eq == std::string::npos)
			continue;
		if (line.rfind("reg=", 0) == 0) {
			runProcess(systemExe(L"reg.exe"), L"import " + quote(widen(line.substr(4))));
			continue;
		}
		const fs::path original = widen(line.substr(eq + 1));
		const fs::path item = backup / L"items" / widen(line.substr(0, eq));
		std::error_code ec;
		fs::remove_all(original, ec);
		copyAny(item, original);
	}
}

// Se guardan los 2 respaldos más recientes por plugin (SPEC.md, sección 9.4)
void prune(const fs::path &moduleBackups)
{
	std::error_code ec;
	std::vector<fs::directory_entry> dirs;
	for (const auto &e : fs::directory_iterator(moduleBackups, ec)) {
		if (e.is_directory())
			dirs.push_back(e);
	}
	std::sort(dirs.begin(), dirs.end(), [](const fs::directory_entry &a, const fs::directory_entry &b) {
		return a.last_write_time() > b.last_write_time();
	});
	for (size_t i = 2; i < dirs.size(); ++i)
		fs::remove_all(dirs[i].path(), ec);
}

// installed/<módulo>.txt: qué archivos puso cada plugin (SPEC.md, sección 9.7)
void recordInstalled(const fs::path &configDir, const Job &job)
{
	const fs::path target = widen(job.get("target"));
	std::error_code ec;
	if (!fs::is_directory(target, ec))
		return;
	fs::create_directories(configDir / L"installed", ec);
	std::ofstream out(configDir / L"installed" / (widen(job.get("module")) + L".txt"),
			  std::ios::binary | std::ios::trunc);
	out << "# " << job.get("module") << ' ' << job.get("version") << ' ' << timestamp(false) << '\n';
	for (const auto &e : fs::recursive_directory_iterator(target, ec)) {
		if (e.is_regular_file())
			out << narrow(e.path().wstring()) << '\n';
	}
}

struct Outcome {
	bool ok;
	std::string message;
};

bool msiOk(int code)
{
	return code == 0 || code == 1641 || code == 3010; // 1641/3010: listo, pide reiniciar
}

Outcome runJob(const Job &job, const fs::path &backups)
{
	const std::string type = job.get("type");
	const fs::path target = widen(job.get("target"));
	// Antes de tocar nada: que lo que se va a poner exista
	std::error_code check;
	if (type == "update" &&
	    !fs::is_regular_file(fs::path(widen(job.get("ready"))) / widen(job.get("module") + ".dll"), check))
		return {false, "the prepared files are missing; nothing was changed"};
	if (type == "msi" && !fs::is_regular_file(fs::path(widen(job.get("msi"))), check))
		return {false, "the downloaded installer is missing; nothing was changed"};
	if (type == "rollback" && !fs::is_regular_file(fs::path(widen(job.get("backup"))) / L"restore.txt", check))
		return {false, "the backup is missing; nothing was changed"};
	// Instalador .exe de un plugin nuevo (SPEC.md, sección 9c): se abre a la vista, nunca en silencio, y él
	// mismo pide permiso si lo necesita. No hay nada que respaldar: el plugin no estaba
	if (type == "installer") {
		const fs::path exe = widen(job.get("installer"));
		if (!fs::is_regular_file(exe, check))
			return {false, "the downloaded installer is missing; nothing was changed"};
		SHELLEXECUTEINFOW sei{};
		sei.cbSize = sizeof(sei);
		sei.fMask = SEE_MASK_NOCLOSEPROCESS;
		sei.lpVerb = L"open";
		sei.lpFile = exe.c_str();
		sei.nShow = SW_SHOWNORMAL;
		if (!ShellExecuteExW(&sei) || !sei.hProcess)
			return {false, "the installer did not start (" + std::to_string(GetLastError()) + ")"};
		WaitForSingleObject(sei.hProcess, INFINITE);
		DWORD code = 0;
		GetExitCodeProcess(sei.hProcess, &code);
		CloseHandle(sei.hProcess);
		if (code != 0)
			return {false, "the installer returned " + std::to_string(code) + " (cancelled or failed)"};
		return {true, "the installer finished; OBS checks the plugin when it starts"};
	}
	// move: el formato nuevo se arma aparte con copias; si algo falta o no se copia, no se tocó nada
	const fs::path ready = type == "move" ? job.dir / L"ready" : fs::path(widen(job.get("ready")));
	if (type == "move") {
		std::error_code ec;
		fs::remove_all(ready, ec);
		for (const auto &c : job.copies) {
			if (!fs::exists(c.first, check) || c.second.is_absolute() || c.second.empty())
				return {false,
					"cannot move: missing " + narrow(c.first.wstring()) + "; nothing was changed"};
		}
		try {
			for (const auto &c : job.copies)
				copyAny(c.first, ready / c.second);
		} catch (const std::exception &e) {
			fs::remove_all(ready, ec);
			return {false, std::string("copy failed: ") + e.what() + "; nothing was changed"};
		}
		if (!fs::is_regular_file(ready / widen(job.get("module") + ".dll"), check))
			return {false, "the plugin DLL is missing from the move; nothing was changed"};
	}
	fs::path backup;
	try {
		backup = backupCurrent(backups, job);
	} catch (const std::exception &e) {
		return {false, std::string("backup failed: ") + e.what()};
	}

	try {
		std::error_code ec;
		// Un MSI viejo que se reemplaza por zip: su desinstalador va primero, mientras sus archivos siguen ahí
		if (!job.get("msiuninstall").empty()) {
			const int code = runProcess(systemExe(L"msiexec.exe"),
						    L"/x " + widen(job.get("msiuninstall")) + L" /passive /norestart");
			if (!msiOk(code) && code != 1605) // 1605: ya no estaba instalado
				throw std::runtime_error("msiexec /x returned " + std::to_string(code));
		}
		if (type == "msi") {
			// El MSI reemplaza lo suyo; lo que hay en remove solo se respalda
			const fs::path log = job.dir / L"msiexec.log";
			const int code = runProcess(systemExe(L"msiexec.exe"), L"/i " + quote(widen(job.get("msi"))) +
										       L" /passive /norestart /l*v " +
										       quote(log.wstring()));
			if (!msiOk(code))
				throw std::runtime_error("msiexec /i returned " + std::to_string(code));
		} else {
			for (const fs::path &p : job.removes)
				fs::remove_all(p);
			if (type == "update" || type == "move") {
				fs::remove_all(target, ec);
				copyAny(ready, target);
			} else if (type == "rollback") {
				const fs::path chosen = widen(job.get("backup"));
				restoreBackup(chosen);
				fs::remove_all(chosen, ec); // ya está en uso otra vez
			} else if (type != "disable" && type != "clean") {
				throw std::runtime_error("unknown job type " + type);
			}
		}
		// El instalador viejo ya no describe lo que hay: fuera su registro (respaldado arriba)
		for (const std::string &key : job.unregister) {
			HKEY root;
			std::wstring sub;
			if (splitKey(key, root, sub))
				RegDeleteTreeW(root, sub.c_str()), RegDeleteKeyW(root, sub.c_str());
		}
	} catch (const std::exception &e) {
		// Vuelta atrás: quitar lo nuevo y dejar lo que había
		std::error_code ec;
		// clean no pone nada en target: ahí está el plugin bueno (una copia duplicada se quita de otro lado)
		if (type != "msi" && type != "clean")
			fs::remove_all(target, ec);
		try {
			restoreBackup(backup);
		} catch (const std::exception &e2) {
			return {false, std::string(e.what()) + "; restore also failed: " + e2.what() +
					       "; backup kept at " + narrow(backup.wstring())};
		}
		// Restaurado: ese respaldo ya no hace falta y no debe desplazar a uno bueno
		fs::remove_all(backup, ec);
		return {false, std::string(e.what()) + "; previous version restored"};
	}

	prune(backups / widen(job.get("module")));
	if (type == "update" || type == "msi" || type == "move")
		recordInstalled(backups.parent_path(), job);
	if (type == "disable")
		return {true, "set aside; restore it from its backup"};
	if (type == "clean")
		return {true, "removed; it is kept in a backup"};
	if (type == "move")
		return {true, "moved to " + narrow(target.wstring())};
	return {true, type == "rollback" ? "restored " + job.get("version") : "installed " + job.get("version")};
}

void appendResult(const fs::path &result, const Job &job, const Outcome &o)
{
	std::ofstream out(result, std::ios::binary | std::ios::app);
	std::string msg = o.message;
	std::replace(msg.begin(), msg.end(), '\t', ' ');
	std::replace(msg.begin(), msg.end(), '\n', ' ');
	out << timestamp(false) << '\t' << (o.ok ? "ok" : "fail") << '\t' << job.get("type") << '\t'
	    << job.get("module") << '\t' << job.get("version") << '\t' << msg << '\n';
}

std::map<std::wstring, std::wstring> parseArgs(std::vector<std::wstring> &raw)
{
	std::map<std::wstring, std::wstring> args;
	for (size_t i = 1; i < raw.size(); ++i) {
		if (raw[i].rfind(L"--", 0) != 0)
			continue;
		const std::wstring key = raw[i];
		const bool hasValue = i + 1 < raw.size() && raw[i + 1].rfind(L"--", 0) != 0;
		args[key] = hasValue ? raw[++i] : std::wstring(L"1");
	}
	return args;
}

std::wstring selfPath()
{
	wchar_t self[MAX_PATH];
	GetModuleFileNameW(nullptr, self, MAX_PATH);
	return self;
}

// Aplica todo lo pendiente en staging. Si hace falta, se relanza con UAC y espera
int runPending(const fs::path &staging, const fs::path &backups, const fs::path &result, bool elevated)
{
	std::vector<Job> jobs;
	std::error_code ec;
	for (const auto &e : fs::directory_iterator(staging, ec)) {
		Job job;
		if (e.is_directory() && e.path().filename() != L"apply" && readJob(e.path(), job))
			jobs.push_back(job);
	}
	if (jobs.empty())
		return 0;

	// Sin permisos donde hay que escribir: el mismo programa otra vez, con UAC (SPEC.md, sección 9.4)
	if (!elevated && !canWriteAll(jobs)) {
		const std::wstring self = selfPath();
		const std::wstring params = L"--staging " + quote(staging.wstring()) + L" --backups " +
					    quote(backups.wstring()) + L" --result " + quote(result.wstring()) +
					    L" --elevated 1";
		SHELLEXECUTEINFOW sei{};
		sei.cbSize = sizeof(sei);
		sei.fMask = SEE_MASK_NOCLOSEPROCESS;
		sei.lpVerb = L"runas";
		sei.lpFile = self.c_str();
		sei.lpParameters = params.c_str();
		sei.nShow = SW_HIDE;
		if (!ShellExecuteExW(&sei)) {
			const DWORD err = GetLastError();
			for (const Job &job : jobs)
				appendResult(result, job,
					     {false, err == ERROR_CANCELLED
							     ? "administrator permission was declined; it stays pending"
							     : "could not ask for administrator permission"});
			return 4;
		}
		WaitForSingleObject(sei.hProcess, INFINITE);
		DWORD code = 0;
		GetExitCodeProcess(sei.hProcess, &code);
		CloseHandle(sei.hProcess);
		return int(code);
	}

	int failures = 0;
	for (const Job &job : jobs) {
		const Outcome o = runJob(job, backups);
		appendResult(result, job, o);
		// Un instalador se abre una sola vez: si se canceló o falló, dejarlo pendiente lo volvería a abrir en
		// cada cierre de OBS. El plugin sigue en "Nuevos" para intentarlo otra vez
		if (o.ok || job.get("type") == "installer")
			fs::remove_all(job.dir, ec);
		if (!o.ok)
			++failures;
	}
	return failures ? 1 : 0;
}

// --- modo rescate (SPEC.md, sección 9.8)

bool obsRunning()
{
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE)
		return false;
	PROCESSENTRY32W pe{};
	pe.dwSize = sizeof(pe);
	bool found = false;
	for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
		found = _wcsicmp(pe.szExeFile, L"obs64.exe") == 0;
	CloseHandle(snap);
	return found;
}

fs::path knownFolder(REFKNOWNFOLDERID id)
{
	PWSTR p = nullptr;
	fs::path out;
	if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)))
		out = p;
	CoTaskMemFree(p);
	return out;
}

struct RescueEntry {
	std::string module;
	fs::path folder; // carpeta del plugin en el formato nuevo, si la tiene
	fs::path backup; // respaldo más reciente, si hay
	std::string backupVersion;
	std::string backupFix; // "clean": se devuelve sin quitar lo que hay ahora
};

struct Rescue {
	fs::path config, staging, backups, result, plugins;
	std::vector<RescueEntry> entries;
	HWND list = nullptr, info = nullptr, restoreBtn = nullptr, disableBtn = nullptr;
};

Rescue g_rescue;

void loadEntries(Rescue &r)
{
	std::map<std::string, RescueEntry> byModule;
	std::error_code ec;
	for (const auto &e : fs::directory_iterator(r.plugins, ec)) {
		const std::string m = narrow(e.path().filename().wstring());
		if (!e.is_directory() || m == "schnusky-plugin-manager")
			continue;
		if (fs::exists(e.path() / (e.path().filename().wstring() + L".dll"), ec))
			byModule[m].folder = e.path();
	}
	for (const auto &e : fs::directory_iterator(r.backups, ec)) {
		if (!e.is_directory())
			continue;
		const std::string m = narrow(e.path().filename().wstring());
		fs::path newest;
		fs::file_time_type newestTime{};
		for (const auto &b : fs::directory_iterator(e.path(), ec)) {
			if (b.is_directory() && fs::exists(b.path() / L"restore.txt") &&
			    b.last_write_time() > newestTime) {
				newest = b.path();
				newestTime = b.last_write_time();
			}
		}
		if (newest.empty())
			continue;
		RescueEntry &entry = byModule[m];
		entry.backup = newest;
		std::ifstream v(newest / L"version.txt");
		std::getline(v, entry.backupVersion);
		std::ifstream fix(newest / L"fix.txt");
		std::getline(fix, entry.backupFix);
	}
	r.entries.clear();
	for (auto &[m, entry] : byModule) {
		entry.module = m;
		r.entries.push_back(entry);
	}
	// Primero los que tienen respaldo: son los que se pueden devolver
	std::stable_sort(r.entries.begin(), r.entries.end(), [](const RescueEntry &a, const RescueEntry &b) {
		return !a.backup.empty() && b.backup.empty();
	});
}

void fillList(Rescue &r)
{
	SendMessageW(r.list, LB_RESETCONTENT, 0, 0);
	for (const RescueEntry &e : r.entries) {
		std::wstring line = widen(e.module);
		if (!e.backup.empty() && e.folder.empty() && e.backupVersion == "disabled")
			line += std::wstring(L"    \x2014  ") +
				tr(L"apartado (se puede devolver)", L"set aside (can be put back)");
		else if (!e.backup.empty())
			line += std::wstring(L"    \x2014  ") + tr(L"respaldo: ", L"backup: ") + widen(e.backupVersion);
		SendMessageW(r.list, LB_ADDSTRING, 0, LPARAM(line.c_str()));
	}
	EnableWindow(r.restoreBtn, FALSE);
	EnableWindow(r.disableBtn, FALSE);
}

const RescueEntry *selected(Rescue &r)
{
	const LRESULT i = SendMessageW(r.list, LB_GETCURSEL, 0, 0);
	return (i >= 0 && size_t(i) < r.entries.size()) ? &r.entries[size_t(i)] : nullptr;
}

// Lo mismo que hace el plugin: un trabajo en staging y el flujo normal, con respaldo y UAC si hace falta
void rescueAction(HWND hwnd, bool restore)
{
	Rescue &r = g_rescue;
	const RescueEntry *e = selected(r);
	if (!e)
		return;
	if (obsRunning()) {
		MessageBoxW(hwnd, tr(L"OBS está abierto. Ciérralo primero.", L"OBS is running. Close it first."),
			    L"Schnusky Plugin Manager", MB_ICONWARNING);
		return;
	}
	const std::wstring name = widen(e->module);
	const std::wstring question =
		restore ? std::wstring(tr(L"¿Volver ", L"Restore ")) + name +
				  tr(L" a la versión respaldada ", L" to the backed-up version ") +
				  widen(e->backupVersion) + L"?"
			: std::wstring(tr(L"¿Apartar ", L"Set aside ")) + name +
				  tr(L"? OBS no lo cargará; queda en un respaldo para devolverlo después.",
				     L"? OBS will not load it; it is kept in a backup so it can be put back later.");
	if (MessageBoxW(hwnd, question.c_str(), L"Schnusky Plugin Manager", MB_ICONQUESTION | MB_OKCANCEL) != IDOK)
		return;

	std::vector<std::pair<std::string, std::string>> job{
		{"type", restore ? "rollback" : "disable"},
		{"module", e->module},
		{"version", restore ? e->backupVersion : std::string("disabled")},
		{"oldVersion", restore ? std::string("rescue") : std::string("disabled")},
		{"target", narrow((r.plugins / widen(e->module)).wstring())},
	};
	if (restore)
		job.push_back({"backup", narrow(e->backup.wstring())});
	if (!e->folder.empty() && !(restore && e->backupFix == "clean"))
		job.push_back({"remove", narrow(e->folder.wstring())});
	writeJob(r.staging, job, e->module);

	const int code = runPending(r.staging, r.backups, r.result, false);
	std::wstring msg;
	if (code == 0)
		msg = restore ? tr(L"Listo: se restauró el respaldo.", L"Done: the backup was restored.")
			      : tr(L"Listo: el plugin quedó apartado.", L"Done: the plugin was set aside.");
	else
		msg = tr(L"No se pudo. El detalle queda en apply-result.txt y se verá al abrir el administrador.",
			 L"It failed. The details are in apply-result.txt and show up in the manager.");
	MessageBoxW(hwnd, msg.c_str(), L"Schnusky Plugin Manager", code == 0 ? MB_ICONINFORMATION : MB_ICONERROR);
	loadEntries(r);
	fillList(r);
}

LRESULT CALLBACK rescueProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	Rescue &r = g_rescue;
	switch (msg) {
	case WM_COMMAND:
		if (HWND(lp) == r.list && HIWORD(wp) == LBN_SELCHANGE) {
			const RescueEntry *e = selected(r);
			EnableWindow(r.restoreBtn, e && !e->backup.empty());
			EnableWindow(r.disableBtn, e && !e->folder.empty());
		} else if (LOWORD(wp) == 1) {
			rescueAction(hwnd, true);
		} else if (LOWORD(wp) == 2) {
			rescueAction(hwnd, false);
		} else if (LOWORD(wp) == 3) {
			ShellExecuteW(hwnd, L"open", r.backups.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		} else if (LOWORD(wp) == IDCANCEL) {
			DestroyWindow(hwnd);
		}
		return 0;
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

int rescueMode(HINSTANCE inst)
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	Rescue &r = g_rescue;
	r.config = knownFolder(FOLDERID_RoamingAppData) / L"obs-studio" / L"plugin_config" / L"schnusky-plugin-manager";
	r.staging = r.config / L"staging";
	r.backups = r.config / L"backups";
	r.result = r.config / L"apply-result.txt";
	r.plugins = knownFolder(FOLDERID_ProgramData) / L"obs-studio" / L"plugins";
	loadEntries(r);

	WNDCLASSW wc{};
	wc.lpfnWndProc = rescueProc;
	wc.hInstance = inst;
	wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
	wc.hbrBackground = HBRUSH(COLOR_BTNFACE + 1);
	wc.lpszClassName = L"SchnuskyRescue";
	RegisterClassW(&wc);

	const UINT dpi = GetDpiForSystem();
	auto px = [dpi](int v) {
		return MulDiv(v, int(dpi), 96);
	};
	HWND hwnd =
		CreateWindowExW(0, wc.lpszClassName,
				tr(L"Schnusky Plugin Manager: modo rescate", L"Schnusky Plugin Manager: rescue mode"),
				WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT,
				px(620), px(480), nullptr, nullptr, inst, nullptr);

	NONCLIENTMETRICSW ncm{};
	ncm.cbSize = sizeof(ncm);
	SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi);
	HFONT font = CreateFontIndirectW(&ncm.lfMessageFont);
	auto make = [&](const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id) {
		HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, px(x), px(y), px(w), px(h), hwnd,
					 HMENU(INT_PTR(id)), inst, nullptr);
		SendMessageW(c, WM_SETFONT, WPARAM(font), TRUE);
		return c;
	};
	r.info = make(L"STATIC",
		      tr(L"Para cuando OBS no arranca por un plugin. Con OBS cerrado: vuelve un plugin a su último "
			 L"respaldo o apártalo para que OBS no lo cargue. Todo queda respaldado.",
			 L"For when OBS will not start because of a plugin. With OBS closed: put a plugin back to its "
			 L"last backup, or set it aside so OBS does not load it. Everything is backed up."),
		      0, 16, 12, 580, 48, 0);
	r.list = make(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 16, 66, 580, 300,
		      100);
	r.restoreBtn =
		make(L"BUTTON", tr(L"Volver al respaldo", L"Restore backup"), BS_PUSHBUTTON, 16, 380, 170, 32, 1);
	r.disableBtn = make(L"BUTTON", tr(L"Apartar plugin", L"Set plugin aside"), BS_PUSHBUTTON, 196, 380, 150, 32, 2);
	make(L"BUTTON", tr(L"Abrir respaldos", L"Open backups"), BS_PUSHBUTTON, 356, 380, 130, 32, 3);
	make(L"BUTTON", tr(L"Cerrar", L"Close"), BS_PUSHBUTTON, 496, 380, 100, 32, IDCANCEL);
	fillList(r);

	ShowWindow(hwnd, SW_SHOWNORMAL);
	MSG m;
	while (GetMessageW(&m, nullptr, 0, 0) > 0) {
		if (!IsDialogMessageW(hwnd, &m)) {
			TranslateMessage(&m);
			DispatchMessageW(&m);
		}
	}
	DeleteObject(font);
	return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
	int argc = 0;
	LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	std::vector<std::wstring> raw(argv, argv + argc);
	LocalFree(argv);
	auto args = parseArgs(raw);

	const fs::path staging = args[L"--staging"];
	const fs::path backups = args[L"--backups"];
	const fs::path result = args[L"--result"];
	if (staging.empty() && backups.empty() && result.empty())
		return rescueMode(inst);
	if (staging.empty() || backups.empty() || result.empty())
		return 2;

	// Esperar a que OBS suelte las DLL
	if (!args[L"--wait-pid"].empty()) {
		const DWORD pid = DWORD(std::stoul(args[L"--wait-pid"]));
		if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
			const DWORD w = WaitForSingleObject(h, 2 * 60 * 1000);
			CloseHandle(h);
			if (w == WAIT_TIMEOUT)
				return 3; // OBS sigue abierto; los trabajos quedan para el próximo cierre
		}
		Sleep(500);
	}
	return runPending(staging, backups, result, !args[L"--elevated"].empty());
}
