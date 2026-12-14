// Output back-ends of the screen correction: FreeTrack 2.0 / TrackIR shared memory, vJoy, UDP,
// plus the client-DLL registry registration and the TrackIR.exe stand-in process. No Qt.
// Every object name, registry root and port is injectable so tests never touch the real ones.
#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include "filters.h"
#include "profile.h"

namespace ovrmc::screen {

// ---------- TrackIR game-key table ----------
// Not shipped with this program. A user may supply one (the format of opentrack's "facetracknoir supported
// games.csv"); without it every game is served key-free, which is all that games on the plain interface need.
struct GameEntry {
	std::string name;
	std::array<unsigned char, 8> table{};
};

class GameTable {
public:
	// Columns: No;Game Name;Game protocol;Supported since;Verified;By;INTERNATIONAL_ID;FTN_ID
	bool load(const std::filesystem::path& csv);
	void clear() {
		games_.clear();
		loaded_ = false;
	}
	bool loaded() const { return loaded_; }
	size_t size() const { return games_.size(); }
	// Unknown id: returns false, zero table.
	bool lookup(int id, GameEntry& out) const;

private:
	std::map<int, GameEntry> games_;
	bool loaded_ = false;
};

// ---------- FreeTrack 2.0 + TrackIR handshake ----------
struct FreeTrackNames {
	std::string mapping = "FT_SharedMem";
	std::string mutex = "FT_Mutext";
};

class FreeTrackOutput {
public:
	FreeTrackOutput();
	~FreeTrackOutput();
	FreeTrackOutput(const FreeTrackOutput&) = delete;
	FreeTrackOutput& operator=(const FreeTrackOutput&) = delete;

	bool open(const FreeTrackNames& names, std::string* error = nullptr);
	bool isOpen() const;
	// pose / raw in the opentrack convention (cm, degrees). Fills the shared memory exactly like
	// opentrack's proto-ft and answers a pending GameID (table + GameID2).
	void write(const Axes& pose, const Axes& raw);
	// Zero pose, then unmap.
	void close();

	void setGameTable(const GameTable* table) { table_ = table; }
	int gameId() const { return gameId_ < 0 ? 0 : gameId_; }
	std::string gameName() const { return gameName_; }

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
	const GameTable* table_ = nullptr;
	int gameId_ = -1;
	std::string gameName_;
};

// ---------- client DLL registration ----------
struct RegistryState {
	bool ftPresent = false, npPresent = false;
	std::string ft, np; // the "Path" values (UTF-8)
	bool operator==(const RegistryState&) const = default;
};

class ClientRegistration {
public:
	// root: key under HKEY_CURRENT_USER that holds "Freetrack" and "NaturalPoint" (tests pass a private one).
	explicit ClientRegistration(std::wstring root = L"Software");
	RegistryState query() const;
	// Writes the Path values for the selected interfaces (the others are left alone).
	bool apply(const std::string& directory, bool freetrack, bool npclient, std::string* error = nullptr) const;
	// Puts back what query() returned earlier (absent values are deleted).
	bool restore(const RegistryState& previous, bool freetrack, bool npclient, std::string* error = nullptr) const;
	// Forward slashes and a trailing '/', as games expect.
	static std::string directoryString(const std::filesystem::path& dir);
	static bool samePath(const std::string& a, const std::string& b);

private:
	std::wstring root_;
};

// ---------- TrackIR.exe stand-in ----------
class DummyProcess {
public:
	DummyProcess();
	~DummyProcess();
	bool start(const std::filesystem::path& exe, std::string* error = nullptr);
	bool running() const;
	void stop(); // terminates only the process this object started

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

// ---------- vJoy ----------
enum VjoyStatus { kVjoyOwn = 0, kVjoyFree = 1, kVjoyBusy = 2, kVjoyMiss = 3, kVjoyUnknown = 4 };
constexpr unsigned kHidUsageX = 0x30; // X, Y, Z, RX, RY, RZ = 0x30..0x35
const char* vjoyAxisName(int index);       // "X" .. "RZ"
const char* vjoyStatusText(int status);

class VjoyBackend {
public:
	virtual ~VjoyBackend() = default;
	virtual bool enabled() = 0;
	virtual int status(unsigned id) = 0;
	virtual bool acquire(unsigned id) = 0;
	virtual void relinquish(unsigned id) = 0;
	virtual bool axisExists(unsigned id, unsigned usage) = 0;
	virtual bool axisRange(unsigned id, unsigned usage, long& min, long& max) = 0;
	virtual bool setAxis(long value, unsigned id, unsigned usage) = 0;
};
// Loads the installed vJoyInterface.dll (registry install location, then C:\Program Files\vJoy\x64).
// Returns null (and the reason) when it is not installed.
std::unique_ptr<VjoyBackend> loadVjoy(std::string* error = nullptr, std::filesystem::path* foundAt = nullptr);

class VjoyOutput {
public:
	explicit VjoyOutput(VjoyBackend* backend) : backend_(backend) {}
	~VjoyOutput() { close(); }
	bool open(const OutputSettings& settings, std::string* error = nullptr);
	bool isOpen() const { return open_; }
	void write(const Axes& pose);
	void close(); // RelinquishVJD
	// opentrack's proto-vjoystick scaling: value in [-halfRange, +halfRange] -> [min, max].
	static long toAxisValue(double value, double halfRange, long min, long max);

private:
	VjoyBackend* backend_;
	bool open_ = false;
	unsigned id_ = 1;
	std::array<int, 6> map_{0, 1, 2, 3, 4, 5};
	double transRange_ = 50, rotRange_ = 180;
	std::array<long, 6> min_{}, max_{}; // per target axis index
	std::array<bool, 6> have_{};
};

// ---------- opentrack-compatible UDP ----------
class UdpOutput {
public:
	UdpOutput();
	~UdpOutput();
	bool open(const std::string& host, int port, std::string* error = nullptr);
	bool isOpen() const;
	// 6 little-endian doubles: x, y, z (cm), yaw, pitch, roll (degrees).
	void write(const Axes& pose);
	void close();

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

} // namespace ovrmc::screen
