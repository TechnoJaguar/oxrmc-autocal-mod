/* Output back-ends. The FreeTrack writer follows opentrack's proto-ft/ftnoir_protocol_ft.cpp, the
 * game table opentrack's csv/csv.cpp and the vJoy scaling opentrack's proto-vjoystick:
 *
 * Copyright (c) 2013-2015, 2017 Stanislaw Halik <sthalik@misaki.pl>
 * Copyright (c) 2015 Wim Vriend
 * Copyright (c) 2016, Stanislaw Halik <sthalik@misaki.pl>  (proto-vjoystick)
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 */
#include "outputs.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

#include "clients/fttypes.h"

namespace ovrmc::screen {

namespace {

std::wstring widen(const std::string& s) {
	if (s.empty()) return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
	std::wstring w(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
	return w;
}

std::string narrow(const std::wstring& w) {
	if (w.empty()) return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
	std::string s(static_cast<size_t>(n), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
	return s;
}

std::string lastErrorText(const char* what, DWORD code = GetLastError()) {
	char buf[160];
	std::snprintf(buf, sizeof(buf), "%s failed (error %lu)", what, static_cast<unsigned long>(code));
	return buf;
}

std::vector<std::string> split(const std::string& s, char sep) {
	std::vector<std::string> out;
	size_t start = 0;
	for (;;) {
		const size_t p = s.find(sep, start);
		if (p == std::string::npos) {
			out.push_back(s.substr(start));
			break;
		}
		out.push_back(s.substr(start, p - start));
		start = p + 1;
	}
	return out;
}

static_assert(sizeof(FTHeap) == 108, "FTHeap must be 108 bytes");
static_assert(sizeof(LONG) == 4 && sizeof(float) == 4);
static_assert((offsetof(FTHeap, table) & (sizeof(LONG) - 1)) == 0);

void store(float& place, float value) {
	LONG bits;
	std::memcpy(&bits, &value, sizeof(bits));
	(void)InterlockedExchange(reinterpret_cast<LONG volatile*>(&place), bits);
}
template <typename T> void storeInt(T& place, T value) {
	static_assert(sizeof(T) == 4);
	(void)InterlockedExchange(reinterpret_cast<LONG volatile*>(&place), static_cast<LONG>(value));
}
int32_t load(int32_t& place) { return InterlockedCompareExchange(reinterpret_cast<LONG volatile*>(&place), 0, 0); }

} // namespace

// ---------- game table ----------

bool GameTable::load(const std::filesystem::path& csv) {
	games_.clear();
	loaded_ = false;
	std::ifstream in(csv, std::ios::binary);
	if (!in) return false;
	std::string line;
	while (std::getline(in, line)) {
		while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
		if (line.empty()) continue;
		// 0 No. | 1 Game Name | 2 Game Protocol | 3 Supported since version | 4 Verified | 5 By |
		// 6 International ID | 7 FaceTrackNoIR ID
		const std::vector<std::string> col = split(line, ';');
		if (col.size() != 8) continue;
		char* end = nullptr;
		const long id = std::strtol(col[6].c_str(), &end, 10);
		if (end == col[6].c_str() || *end != '\0') continue; // header row etc.
		GameEntry e;
		e.name = col[1];
		const std::string& key = col[7];
		if (col[3] != "V160" && key.size() == 22) {
			unsigned b[11];
			bool ok = true;
			for (size_t i = 0; i < 11 && ok; ++i) {
				unsigned v = 0;
				ok = std::sscanf(key.c_str() + 2 * i, "%2x", &v) == 1;
				b[i] = v;
			}
			if (ok) {
				// key bytes 2..5 and 6..9, each group stored in reverse order
				e.table = {static_cast<unsigned char>(b[5]), static_cast<unsigned char>(b[4]),
				           static_cast<unsigned char>(b[3]), static_cast<unsigned char>(b[2]),
				           static_cast<unsigned char>(b[9]), static_cast<unsigned char>(b[8]),
				           static_cast<unsigned char>(b[7]), static_cast<unsigned char>(b[6])};
			}
		}
		games_.emplace(static_cast<int>(id), std::move(e)); // first row wins, as in opentrack
	}
	loaded_ = true;
	return true;
}

bool GameTable::lookup(int id, GameEntry& out) const {
	const auto it = games_.find(id);
	if (it == games_.end()) {
		out = GameEntry{};
		return false;
	}
	out = it->second;
	return true;
}

// ---------- FreeTrack ----------

struct FreeTrackOutput::Impl {
	HANDLE mapping = nullptr;
	HANDLE mutex = nullptr;
	FTHeap* heap = nullptr;
};

FreeTrackOutput::FreeTrackOutput() : impl_(std::make_unique<Impl>()) {}
FreeTrackOutput::~FreeTrackOutput() { close(); }
bool FreeTrackOutput::isOpen() const { return impl_->heap != nullptr; }

bool FreeTrackOutput::open(const FreeTrackNames& names, std::string* error) {
	close();
	Impl& s = *impl_;
	s.mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(FTHeap), names.mapping.c_str());
	if (!s.mapping) {
		if (error) *error = lastErrorText("creating the FreeTrack shared memory");
		return false;
	}
	s.heap = static_cast<FTHeap*>(MapViewOfFile(s.mapping, FILE_MAP_WRITE, 0, 0, sizeof(FTHeap)));
	if (!s.heap) {
		if (error) *error = lastErrorText("mapping the FreeTrack shared memory");
		CloseHandle(s.mapping);
		s.mapping = nullptr;
		return false;
	}
	s.mutex = CreateMutexA(nullptr, FALSE, names.mutex.c_str());

	// as proto-ft's initialize()
	s.heap->data.DataID = 1;
	s.heap->data.CamWidth = 100;
	s.heap->data.CamHeight = 250;
	storeInt(s.heap->GameID2, 0);
	for (int32_t& t : s.heap->table_ints) storeInt(t, 0);
	gameId_ = -1;
	gameName_.clear();
	return true;
}

void FreeTrackOutput::write(const Axes& headpose, const Axes& raw) {
	FTHeap* const ft = impl_->heap;
	if (!ft) return;
	constexpr double d2r = kPi / 180;

	const float yaw = static_cast<float>(-headpose[kYawAxis] * d2r);
	const float roll = static_cast<float>(headpose[kRollAxis] * d2r);
	const float tx = static_cast<float>(headpose[kTX] * 10);
	const float ty = static_cast<float>(headpose[kTY] * 10);
	const float tz = static_cast<float>(headpose[kTZ] * 10);

	// HACK: Falcon BMS makes a "bump" if pitch is over the value -sh 20170615
	const bool isCrossing90 = std::fabs(headpose[kPitchAxis] - 90) < .15;
	const float pitch = static_cast<float>(-d2r * (isCrossing90 ? 89.86 : headpose[kPitchAxis]));

	FTData* const data = &ft->data;

	store(data->X, tx);
	store(data->Y, ty);
	store(data->Z, tz);

	store(data->Yaw, yaw);
	store(data->Pitch, pitch);
	store(data->Roll, roll);

	store(data->RawYaw, static_cast<float>(-raw[kYawAxis] * d2r));
	store(data->RawPitch, static_cast<float>(raw[kPitchAxis] * d2r));
	store(data->RawRoll, static_cast<float>(raw[kRollAxis] * d2r));
	store(data->RawX, static_cast<float>(raw[kTX] * 10));
	store(data->RawY, static_cast<float>(raw[kTY] * 10));
	store(data->RawZ, static_cast<float>(raw[kTZ] * 10));

	const int32_t id = load(ft->GameID);

	if (gameId_ != id) {
		GameEntry entry; // zero table when the game (or the csv) is unknown
		const bool known = table_ && table_->lookup(id, entry);

		int32_t ints[2];
		std::memcpy(ints, entry.table.data(), sizeof(ints));
		for (unsigned k = 0; k < 2; k++) storeInt(ft->table_ints[k], ints[k]);

		storeInt(ft->GameID2, id);
		storeInt(data->DataID, static_cast<uint32_t>(0));

		gameId_ = id;
		gameName_ = known ? entry.name : (id != 0 ? "Unknown game" : "");
	} else {
		(void)InterlockedIncrement(reinterpret_cast<LONG volatile*>(&data->DataID));
	}
}

void FreeTrackOutput::close() {
	Impl& s = *impl_;
	if (s.heap) {
		FTData* const d = &s.heap->data;
		for (float* f : {&d->X, &d->Y, &d->Z, &d->Yaw, &d->Pitch, &d->Roll, &d->RawX, &d->RawY, &d->RawZ, &d->RawYaw,
		                 &d->RawPitch, &d->RawRoll})
			store(*f, 0.0f);
		UnmapViewOfFile(s.heap);
		s.heap = nullptr;
	}
	if (s.mapping) CloseHandle(s.mapping);
	if (s.mutex) CloseHandle(s.mutex);
	s.mapping = nullptr;
	s.mutex = nullptr;
	gameId_ = -1; // nothing is connected through a closed interface
	gameName_.clear();
}

// ---------- registration ----------

namespace {
constexpr wchar_t kFtKey[] = L"Freetrack\\FreetrackClient";
constexpr wchar_t kNpKey[] = L"NaturalPoint\\NATURALPOINT\\NPClient Location";

bool readPath(const std::wstring& key, std::string& out) {
	HKEY h;
	if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_QUERY_VALUE, &h) != ERROR_SUCCESS) return false;
	wchar_t buf[1024];
	DWORD size = sizeof(buf) - sizeof(wchar_t), type = 0;
	const LSTATUS r = RegQueryValueExW(h, L"Path", nullptr, &type, reinterpret_cast<BYTE*>(buf), &size);
	RegCloseKey(h);
	if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
	size_t n = size / sizeof(wchar_t);
	while (n > 0 && buf[n - 1] == L'\0') --n;
	out = narrow(std::wstring(buf, n));
	return true;
}

bool writePath(const std::wstring& key, const std::string& value, std::string* error) {
	HKEY h;
	LSTATUS r = RegCreateKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &h, nullptr);
	if (r != ERROR_SUCCESS) {
		if (error) *error = lastErrorText("opening the registry key", static_cast<DWORD>(r));
		return false;
	}
	const std::wstring w = widen(value);
	r = RegSetValueExW(h, L"Path", 0, REG_SZ, reinterpret_cast<const BYTE*>(w.c_str()),
	                   static_cast<DWORD>((w.size() + 1) * sizeof(wchar_t)));
	RegCloseKey(h);
	if (r != ERROR_SUCCESS) {
		if (error) *error = lastErrorText("writing the registry value", static_cast<DWORD>(r));
		return false;
	}
	return true;
}

bool deletePath(const std::wstring& key) {
	HKEY h;
	if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) return true;
	const LSTATUS r = RegDeleteValueW(h, L"Path");
	RegCloseKey(h);
	return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
}
} // namespace

ClientRegistration::ClientRegistration(std::wstring root) : root_(std::move(root)) {}

RegistryState ClientRegistration::query() const {
	RegistryState s;
	s.ftPresent = readPath(root_ + L"\\" + kFtKey, s.ft);
	s.npPresent = readPath(root_ + L"\\" + kNpKey, s.np);
	return s;
}

bool ClientRegistration::apply(const std::string& directory, bool freetrack, bool npclient, std::string* error) const {
	bool ok = true;
	if (freetrack) ok = writePath(root_ + L"\\" + kFtKey, directory, error) && ok;
	if (npclient) ok = writePath(root_ + L"\\" + kNpKey, directory, error) && ok;
	return ok;
}

bool ClientRegistration::restore(const RegistryState& prev, bool freetrack, bool npclient, std::string* error) const {
	bool ok = true;
	if (freetrack) {
		ok = (prev.ftPresent ? writePath(root_ + L"\\" + kFtKey, prev.ft, error) : deletePath(root_ + L"\\" + kFtKey)) && ok;
	}
	if (npclient) {
		ok = (prev.npPresent ? writePath(root_ + L"\\" + kNpKey, prev.np, error) : deletePath(root_ + L"\\" + kNpKey)) && ok;
	}
	if (!ok && error && error->empty()) *error = "could not restore the registry values";
	return ok;
}

std::string ClientRegistration::directoryString(const std::filesystem::path& dir) {
	std::string s = narrow(dir.wstring());
	std::replace(s.begin(), s.end(), '\\', '/');
	if (!s.empty() && s.back() != '/') s += '/';
	return s;
}

bool ClientRegistration::samePath(const std::string& a, const std::string& b) {
	auto norm = [](std::string s) {
		std::replace(s.begin(), s.end(), '\\', '/');
		while (!s.empty() && s.back() == '/') s.pop_back();
		std::wstring w = widen(s);
		if (!w.empty()) CharLowerBuffW(w.data(), static_cast<DWORD>(w.size()));
		return w;
	};
	return norm(a) == norm(b);
}

// ---------- TrackIR.exe stand-in ----------

struct DummyProcess::Impl {
	HANDLE process = nullptr;
	HANDLE job = nullptr;
};

DummyProcess::DummyProcess() : impl_(std::make_unique<Impl>()) {}
DummyProcess::~DummyProcess() { stop(); }

bool DummyProcess::start(const std::filesystem::path& exe, std::string* error) {
	if (running()) return true;
	stop();
	std::error_code ec;
	if (!std::filesystem::exists(exe, ec)) {
		if (error) *error = "TrackIR.exe stand-in not found next to the program";
		return false;
	}
	std::wstring cmd = L"\"" + exe.wstring() + L"\" " + std::to_wstring(GetCurrentProcessId());
	STARTUPINFOW si{};
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi{};
	if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
	                    exe.parent_path().c_str(), &si, &pi)) {
		if (error) *error = lastErrorText("starting TrackIR.exe");
		return false;
	}
	CloseHandle(pi.hThread);
	impl_->process = pi.hProcess;
	// Belt and braces: the job kills it if we die without cleaning up.
	impl_->job = CreateJobObjectW(nullptr, nullptr);
	if (impl_->job) {
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
		info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		SetInformationJobObject(impl_->job, JobObjectExtendedLimitInformation, &info, sizeof(info));
		AssignProcessToJobObject(impl_->job, impl_->process);
	}
	return true;
}

bool DummyProcess::running() const {
	return impl_->process && WaitForSingleObject(impl_->process, 0) == WAIT_TIMEOUT;
}

void DummyProcess::stop() {
	if (impl_->process) {
		TerminateProcess(impl_->process, 0);
		WaitForSingleObject(impl_->process, 500);
		CloseHandle(impl_->process);
		impl_->process = nullptr;
	}
	if (impl_->job) {
		CloseHandle(impl_->job);
		impl_->job = nullptr;
	}
}

// ---------- vJoy ----------

const char* vjoyAxisName(int index) {
	static const char* const names[6] = {"X", "Y", "Z", "RX", "RY", "RZ"};
	return index >= 0 && index < 6 ? names[index] : "-";
}

const char* vjoyStatusText(int status) {
	switch (status) {
	case kVjoyOwn: return "owned by this program";
	case kVjoyFree: return "free";
	case kVjoyBusy: return "in use by another program";
	case kVjoyMiss: return "not configured (add it in 'Configure vJoy')";
	default: return "unknown";
	}
}

namespace {

class RealVjoy final : public VjoyBackend {
public:
	explicit RealVjoy(HMODULE dll) : dll_(dll) {
		vJoyEnabled_ = reinterpret_cast<BOOL(__cdecl*)(void)>(GetProcAddress(dll, "vJoyEnabled"));
		GetVJDStatus_ = reinterpret_cast<int(__cdecl*)(UINT)>(GetProcAddress(dll, "GetVJDStatus"));
		AcquireVJD_ = reinterpret_cast<BOOL(__cdecl*)(UINT)>(GetProcAddress(dll, "AcquireVJD"));
		RelinquishVJD_ = reinterpret_cast<VOID(__cdecl*)(UINT)>(GetProcAddress(dll, "RelinquishVJD"));
		GetVJDAxisExist_ = reinterpret_cast<BOOL(__cdecl*)(UINT, UINT)>(GetProcAddress(dll, "GetVJDAxisExist"));
		GetVJDAxisMin_ = reinterpret_cast<BOOL(__cdecl*)(UINT, UINT, LONG*)>(GetProcAddress(dll, "GetVJDAxisMin"));
		GetVJDAxisMax_ = reinterpret_cast<BOOL(__cdecl*)(UINT, UINT, LONG*)>(GetProcAddress(dll, "GetVJDAxisMax"));
		SetAxis_ = reinterpret_cast<BOOL(__cdecl*)(LONG, UINT, UINT)>(GetProcAddress(dll, "SetAxis"));
	}
	~RealVjoy() override { FreeLibrary(dll_); }
	bool complete() const {
		return vJoyEnabled_ && GetVJDStatus_ && AcquireVJD_ && RelinquishVJD_ && GetVJDAxisExist_ && GetVJDAxisMin_ &&
		       GetVJDAxisMax_ && SetAxis_;
	}
	bool enabled() override { return vJoyEnabled_() != FALSE; }
	int status(unsigned id) override { return GetVJDStatus_(id); }
	bool acquire(unsigned id) override { return AcquireVJD_(id) != FALSE; }
	void relinquish(unsigned id) override { RelinquishVJD_(id); }
	bool axisExists(unsigned id, unsigned usage) override { return GetVJDAxisExist_(id, usage) != FALSE; }
	bool axisRange(unsigned id, unsigned usage, long& min, long& max) override {
		LONG lo = 0, hi = 0;
		if (!GetVJDAxisMin_(id, usage, &lo) || !GetVJDAxisMax_(id, usage, &hi)) return false;
		min = lo;
		max = hi;
		return true;
	}
	bool setAxis(long value, unsigned id, unsigned usage) override { return SetAxis_(value, id, usage) != FALSE; }

private:
	HMODULE dll_;
	BOOL(__cdecl* vJoyEnabled_)(void) = nullptr;
	int(__cdecl* GetVJDStatus_)(UINT) = nullptr;
	BOOL(__cdecl* AcquireVJD_)(UINT) = nullptr;
	VOID(__cdecl* RelinquishVJD_)(UINT) = nullptr;
	BOOL(__cdecl* GetVJDAxisExist_)(UINT, UINT) = nullptr;
	BOOL(__cdecl* GetVJDAxisMin_)(UINT, UINT, LONG*) = nullptr;
	BOOL(__cdecl* GetVJDAxisMax_)(UINT, UINT, LONG*) = nullptr;
	BOOL(__cdecl* SetAxis_)(LONG, UINT, UINT) = nullptr;
};

std::vector<std::filesystem::path> vjoyCandidates() {
	std::vector<std::filesystem::path> out;
	// The vJoy installer records the DLL folder under its uninstall key.
	static const wchar_t* const keys[] = {
		L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{8E31F76F-74C3-47F1-9550-E041EEDC5FBB}_is1",
	};
	for (const wchar_t* key : keys) {
		for (REGSAM view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
			HKEY h;
			if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_QUERY_VALUE | view, &h) != ERROR_SUCCESS) continue;
			for (const wchar_t* value : {L"DllX64Location", L"InstallLocation"}) {
				wchar_t buf[1024];
				DWORD size = sizeof(buf) - sizeof(wchar_t), type = 0;
				if (RegQueryValueExW(h, value, nullptr, &type, reinterpret_cast<BYTE*>(buf), &size) == ERROR_SUCCESS &&
				    type == REG_SZ) {
					buf[size / sizeof(wchar_t)] = L'\0';
					const std::filesystem::path dir(buf);
					out.push_back(dir / L"vJoyInterface.dll");
					out.push_back(dir / L"x64" / L"vJoyInterface.dll");
				}
			}
			RegCloseKey(h);
		}
	}
	out.emplace_back(L"C:\\Program Files\\vJoy\\x64\\vJoyInterface.dll");
	return out;
}

} // namespace

std::unique_ptr<VjoyBackend> loadVjoy(std::string* error, std::filesystem::path* foundAt) {
	for (const std::filesystem::path& p : vjoyCandidates()) {
		std::error_code ec;
		if (!std::filesystem::exists(p, ec)) continue;
		const HMODULE dll = LoadLibraryExW(p.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
		if (!dll) continue;
		auto backend = std::make_unique<RealVjoy>(dll);
		if (!backend->complete()) {
			if (error) *error = "vJoyInterface.dll lacks expected functions";
			return nullptr;
		}
		if (foundAt) *foundAt = p;
		return backend;
	}
	if (error) *error = "vJoy is not installed (vJoyInterface.dll not found)";
	return nullptr;
}

long VjoyOutput::toAxisValue(double val, double halfRange, long minL, long maxL) {
	const double minmax = halfRange > 0 ? halfRange : 1.0;
	const double min = static_cast<double>(minL);
	const double max = static_cast<double>(maxL);
	if (!std::isfinite(val)) val = 0;
	return static_cast<long>(std::clamp((val + minmax) * max / (2 * minmax) - min, min, max));
}

bool VjoyOutput::open(const OutputSettings& s, std::string* error) {
	close();
	if (!backend_) {
		if (error) *error = "vJoy is not installed";
		return false;
	}
	id_ = static_cast<unsigned>(std::clamp(s.vjoyDevice, 1, 16));
	map_ = s.vjoyAxis;
	transRange_ = s.vjoyTranslationRange;
	rotRange_ = s.vjoyRotationRange;
	if (!backend_->enabled()) {
		if (error) *error = "the vJoy driver is not enabled";
		return false;
	}
	const int st = backend_->status(id_);
	if (st != kVjoyFree && st != kVjoyOwn) {
		if (error) *error = "vJoy device " + std::to_string(id_) + " is " + vjoyStatusText(st);
		return false;
	}
	if (!backend_->acquire(id_)) {
		if (error) *error = "could not acquire vJoy device " + std::to_string(id_);
		return false;
	}
	unsigned count = 0;
	for (size_t i = 0; i < 6; ++i) {
		const unsigned usage = kHidUsageX + static_cast<unsigned>(i);
		long lo = 0, hi = 0;
		have_[i] = backend_->axisExists(id_, usage) && backend_->axisRange(id_, usage, lo, hi) && lo != hi;
		min_[i] = have_[i] ? lo : 0;
		max_[i] = have_[i] ? hi : 0;
		if (have_[i]) ++count;
	}
	if (!count) {
		backend_->relinquish(id_);
		if (error) *error = "vJoy device " + std::to_string(id_) + " has none of the axes X, Y, Z, RX, RY, RZ";
		return false;
	}
	open_ = true;
	return true;
}

void VjoyOutput::write(const Axes& pose) {
	if (!open_) return;
	for (size_t i = 0; i < 6; ++i) {
		const int target = map_[i];
		if (target < 0 || target > 5 || !have_[static_cast<size_t>(target)]) continue;
		const size_t t = static_cast<size_t>(target);
		const long v = toAxisValue(pose[i], i < 3 ? transRange_ : rotRange_, min_[t], max_[t]);
		backend_->setAxis(v, id_, kHidUsageX + static_cast<unsigned>(target));
	}
}

void VjoyOutput::close() {
	if (!open_) return;
	// centre the axes we drove, then give the device back
	for (size_t i = 0; i < 6; ++i) {
		const int target = map_[i];
		if (target < 0 || target > 5 || !have_[static_cast<size_t>(target)]) continue;
		const size_t t = static_cast<size_t>(target);
		backend_->setAxis(toAxisValue(0, 1, min_[t], max_[t]), id_, kHidUsageX + static_cast<unsigned>(target));
	}
	backend_->relinquish(id_);
	open_ = false;
}

// ---------- UDP ----------

struct UdpOutput::Impl {
	SOCKET sock = INVALID_SOCKET;
	sockaddr_in dest{};
	bool wsa = false;
};

UdpOutput::UdpOutput() : impl_(std::make_unique<Impl>()) {}
UdpOutput::~UdpOutput() {
	close();
	if (impl_->wsa) WSACleanup();
}
bool UdpOutput::isOpen() const { return impl_->sock != INVALID_SOCKET; }

bool UdpOutput::open(const std::string& host, int port, std::string* error) {
	close();
	Impl& s = *impl_;
	if (!s.wsa) {
		WSADATA data;
		if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
			if (error) *error = "WSAStartup failed";
			return false;
		}
		s.wsa = true;
	}
	if (port < 1 || port > 65535) {
		if (error) *error = "invalid UDP port";
		return false;
	}
	addrinfo hints{};
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_DGRAM;
	addrinfo* res = nullptr;
	if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) {
		if (error) *error = "cannot resolve UDP host '" + host + "'";
		return false;
	}
	std::memcpy(&s.dest, res->ai_addr, sizeof(s.dest));
	freeaddrinfo(res);
	s.dest.sin_port = htons(static_cast<u_short>(port));
	s.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s.sock == INVALID_SOCKET) {
		if (error) *error = lastErrorText("creating the UDP socket", static_cast<DWORD>(WSAGetLastError()));
		return false;
	}
	u_long nonBlocking = 1;
	ioctlsocket(s.sock, FIONBIO, &nonBlocking);
	return true;
}

void UdpOutput::write(const Axes& pose) {
	Impl& s = *impl_;
	if (s.sock == INVALID_SOCKET) return;
	double packet[6]; // x86/x64 are little-endian
	for (size_t i = 0; i < 6; ++i) packet[i] = pose[i];
	sendto(s.sock, reinterpret_cast<const char*>(packet), sizeof(packet), 0, reinterpret_cast<const sockaddr*>(&s.dest),
	       sizeof(s.dest));
}

void UdpOutput::close() {
	if (impl_->sock != INVALID_SOCKET) closesocket(impl_->sock);
	impl_->sock = INVALID_SOCKET;
}

} // namespace ovrmc::screen
