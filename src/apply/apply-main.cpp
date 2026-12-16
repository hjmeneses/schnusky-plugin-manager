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

// schnusky-pm-apply.exe (SPEC.md, sección 9.4): aplica con OBS cerrado lo que el plugin dejó preparado en
// staging/<módulo>/job.txt. Respalda lo actual en backups/<módulo>/<versión>_<fecha>/, aplica y, si algo
// falla, restaura. Sin Qt: corre cuando OBS ya terminó y sus DLL no están a la mano.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace {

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

struct Job {
	fs::path dir;
	std::map<std::string, std::string> kv;
	std::vector<fs::path> removes;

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
		else
			job.kv.emplace(key, value);
	}
	return !job.get("type").empty() && !job.get("module").empty() && !job.get("target").empty();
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

// ¿Se puede hacer todo sin UAC? Hace falta escribir donde se borra y donde se instala
bool canWriteAll(const std::vector<Job> &jobs)
{
	for (const Job &job : jobs) {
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

// backups/<módulo>/<versión>_<fecha>/{items/<n>, restore.txt, version.txt}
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
	std::ofstream version(dir / L"version.txt", std::ios::binary);
	version << job.get("oldVersion") << '\n';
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

struct Outcome {
	bool ok;
	std::string message;
};

Outcome runJob(const Job &job, const fs::path &backups)
{
	const std::string type = job.get("type");
	const fs::path target = widen(job.get("target"));
	// Antes de tocar nada: que lo que se va a poner exista
	std::error_code check;
	if (type == "update" &&
	    !fs::is_regular_file(fs::path(widen(job.get("ready"))) / widen(job.get("module") + ".dll"), check))
		return {false, "the prepared files are missing; nothing was changed"};
	if (type == "rollback" && !fs::is_regular_file(fs::path(widen(job.get("backup"))) / L"restore.txt", check))
		return {false, "the backup is missing; nothing was changed"};
	fs::path backup;
	try {
		backup = backupCurrent(backups, job);
	} catch (const std::exception &e) {
		return {false, std::string("backup failed: ") + e.what()};
	}

	try {
		std::error_code ec;
		for (const fs::path &p : job.removes)
			fs::remove_all(p);
		if (type == "update") {
			fs::remove_all(target, ec);
			copyAny(widen(job.get("ready")), target);
		} else if (type == "rollback") {
			const fs::path chosen = widen(job.get("backup"));
			restoreBackup(chosen);
			fs::remove_all(chosen, ec); // ya está en uso otra vez
		} else {
			throw std::runtime_error("unknown job type " + type);
		}
	} catch (const std::exception &e) {
		// Vuelta atrás: quitar lo nuevo y dejar lo que había
		std::error_code ec;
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
	return {true, type == "update" ? "installed " + job.get("version") : "restored " + job.get("version")};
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

std::wstring quote(const std::wstring &s)
{
	return L"\"" + s + L"\"";
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	int argc = 0;
	LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	std::vector<std::wstring> raw(argv, argv + argc);
	LocalFree(argv);
	auto args = parseArgs(raw);

	const fs::path staging = args[L"--staging"];
	const fs::path backups = args[L"--backups"];
	const fs::path result = args[L"--result"];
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
	if (args[L"--elevated"].empty() && !canWriteAll(jobs)) {
		wchar_t self[MAX_PATH];
		GetModuleFileNameW(nullptr, self, MAX_PATH);
		const std::wstring params = L"--staging " + quote(staging.wstring()) + L" --backups " +
					    quote(backups.wstring()) + L" --result " + quote(result.wstring()) +
					    L" --elevated 1";
		SHELLEXECUTEINFOW sei{};
		sei.cbSize = sizeof(sei);
		sei.fMask = SEE_MASK_NOCLOSEPROCESS;
		sei.lpVerb = L"runas";
		sei.lpFile = self;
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
		if (o.ok)
			fs::remove_all(job.dir, ec);
		else
			++failures;
	}
	return failures ? 1 : 0;
}
