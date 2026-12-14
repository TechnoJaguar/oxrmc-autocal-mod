// Output, client-DLL, registry, settings and end-to-end tests. See test_util.h for the safety rules.
#include "test_util.h"

#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

#include "../../core/virtual_tracker.h"
#include "../../runtime/runtime.h"
#include "../engine.h"
#include "../model.h"
#include "../profile.h"

using namespace ovrmc;
using namespace ovrmc::screen;

// ============================================================ FreeTrack round trip

void testFreeTrack() {
	std::printf("freetrack (private objects %s / %s)\n", ftEnv().names.mapping.c_str(), ftEnv().names.mutex.c_str());
	CHECK(sizeof(FTHeap) == 108);
	CHECK(sizeof(FTData) == 92);
	CHECK(ftEnv().names.mapping != "FT_SharedMem" && ftEnv().names.mutex != "FT_Mutext");
	FreeTrackOutput out;
	std::string err;
	CHECK(out.open(ftEnv().names, &err));
	FtClient client;
	CHECK(client.load());
	if (!client.getData) return;
	CHECK(std::strcmp(client.version(), "1.0.0.0") == 0);
	CHECK(std::strcmp(client.provider(), "FreeTrack") == 0);
	client.reportName(123);
	client.reportId(123);

	const Axes pose{1.5, -2.0, 3.0, 10.0, -5.0, 7.0}; // TX TY TZ cm, yaw pitch roll deg
	const Axes raw{0.5, 0.25, -0.75, 20.0, 30.0, -40.0};
	out.write(pose, raw);
	FTData d{};
	CHECK(client.getData(&d) == TRUE);
	const double d2r = kPi / 180;
	// proto-ft conventions: mm; radians; yaw and pitch negated, roll as is
	CHECK_NEAR(d.X, 15.0, 1e-5);
	CHECK_NEAR(d.Y, -20.0, 1e-5);
	CHECK_NEAR(d.Z, 30.0, 1e-5);
	CHECK_NEAR(d.Yaw, -10.0 * d2r, 1e-7);
	CHECK_NEAR(d.Pitch, 5.0 * d2r, 1e-7);
	CHECK_NEAR(d.Roll, 7.0 * d2r, 1e-7);
	// raw block: yaw negated, pitch and roll as is (that is what opentrack does)
	CHECK_NEAR(d.RawYaw, -20.0 * d2r, 1e-7);
	CHECK_NEAR(d.RawPitch, 30.0 * d2r, 1e-7);
	CHECK_NEAR(d.RawRoll, -40.0 * d2r, 1e-7);
	CHECK_NEAR(d.RawX, 5.0, 1e-5);
	CHECK_NEAR(d.RawY, 2.5, 1e-5);
	CHECK_NEAR(d.RawZ, -7.5, 1e-5);
	CHECK(d.CamWidth == 100);
	CHECK(d.CamHeight == 250);
	CHECK(d.X1 == 0 && d.Y4 == 0);
	// DataID: reset by the first write (game id handshake), then +1 per write
	CHECK(d.DataID == 0);
	for (int i = 1; i <= 5; ++i) {
		out.write(pose, raw);
		CHECK(client.getData(&d) == TRUE);
		CHECK(d.DataID == static_cast<uint32_t>(i));
	}
	std::printf("  X %.1f Y %.1f Z %.1f mm, Yaw %.5f Pitch %.5f Roll %.5f rad, DataID %u after 6 writes\n", d.X, d.Y, d.Z, d.Yaw,
	            d.Pitch, d.Roll, d.DataID);
	// pitch "bump" guard near +90 degrees
	out.write(Axes{0, 0, 0, 0, 90.0, 0}, raw);
	client.getData(&d);
	CHECK_NEAR(d.Pitch, -89.86 * d2r, 1e-6);
	// zero pose on stop (the client keeps the mapping alive)
	out.write(pose, raw);
	out.close();
	CHECK(!out.isOpen());
	client.getData(&d);
	CHECK(d.X == 0 && d.Y == 0 && d.Z == 0 && d.Yaw == 0 && d.Pitch == 0 && d.Roll == 0);
	CHECK(d.RawX == 0 && d.RawYaw == 0);
}

// ============================================================ TrackIR round trip

#ifdef OVRMC_HAVE_NPCLIENT
namespace {

#pragma pack(push, 1)
struct TirData {
	short status;
	short frame;
	unsigned cksum;
	float roll, pitch, yaw;
	float tx, ty, tz;
	float padding[9];
};
#pragma pack(pop)

// Independent checksum (64-bit arithmetic with explicit wrap-around) for sizes that are a multiple of 4.
uint32_t refChecksum(const unsigned char* b, unsigned size) {
	auto wrap = [](long long v) { return static_cast<long long>(static_cast<int32_t>(static_cast<uint32_t>(v & 0xffffffffLL))); };
	auto sar = [](long long v, int n) { return v >= 0 ? v >> n : -((-v - 1) >> n) - 1; };
	long long c = size;
	for (unsigned i = 0; i + 3 < size; i += 4) {
		const long long a0 = static_cast<int16_t>(static_cast<uint16_t>(b[i] | (b[i + 1] << 8)));
		long long a2 = static_cast<int16_t>(static_cast<uint16_t>(b[i + 2] | (b[i + 3] << 8)));
		c = wrap(c + a0);
		a2 = wrap(a2 ^ wrap(c * 32));
		a2 = wrap(a2 * 2048);
		c = wrap(c ^ a2);
		c = wrap(c + sar(c, 11));
	}
	c = wrap(c ^ wrap(c * 8));
	c = wrap(c + sar(c, 5));
	c = wrap(c ^ wrap(c * 16));
	c = wrap(c + sar(c, 17));
	c = wrap(c ^ wrap(c * 33554432LL));
	c = wrap(c + sar(c, 6));
	return static_cast<uint32_t>(c);
}

// Inverse of the client's XOR pass.
void decode(unsigned char* buf, unsigned size, const unsigned char* key) {
	unsigned char var = 0x88;
	unsigned k = 0;
	unsigned i = size;
	do {
		--i;
		const unsigned char plain = static_cast<unsigned char>(buf[i] ^ key[k] ^ var);
		buf[i] = plain;
		var = static_cast<unsigned char>(var + i + plain);
		k = (k + 1) % 8;
	} while (i != 0);
}

bool checksumValid(TirData f) {
	const unsigned stored = f.cksum;
	f.cksum = 0;
	return refChecksum(reinterpret_cast<const unsigned char*>(&f), sizeof(f)) == stored;
}

} // namespace

void testTrackIr() {
	std::printf("trackir (private objects)\n");
	CHECK(sizeof(TirData) == 68);
	// No game list is shipped. The reader is tested with a list made up here: one row on the keyed
	// ("enhanced") interface with an invented key, one "V160" row without a key.
	const std::filesystem::path listFile = std::filesystem::temp_directory_path() / ("ovrmc_test_game_list_" + std::to_string(GetCurrentProcessId()) + ".csv");
	{
		FILE* f = nullptr;
		CHECK(_wfopen_s(&f, listFile.c_str(), L"wb") == 0 && f);
		if (f) {
			std::fputs("No;Game Name;Game protocol;Supported since;Verified;By;INTERNATIONAL_ID;FTN_ID\r\n", f);
			std::fputs("1;Keyed Test Game;FreeTrack20;V170;V;test;1006;0058A1B2C3D40511223300\r\n", f);
			std::fputs("2;Plain Test Game;FreeTrack20;V160;;;13601;0001AABBCCDD0102030400\r\n", f);
			std::fputs("a line that is not a row\r\n", f);
			std::fclose(f);
		}
	}
	GameTable table;
	CHECK(table.load(listFile));
	CHECK(table.size() == 2);
	GameEntry dcs;
	CHECK(table.lookup(1006, dcs));
	CHECK(dcs.name == "Keyed Test Game");
	// key bytes 2..5 and 6..9 of the id column, each group in reverse order
	const unsigned char dcsKey[8] = {0xD4, 0xC3, 0xB2, 0xA1, 0x33, 0x22, 0x11, 0x05};
	CHECK(std::memcmp(dcs.table.data(), dcsKey, 8) == 0);
	GameEntry old;
	CHECK(table.lookup(13601, old)); // a "V160" row: listed, but no key
	CHECK(old.name == "Plain Test Game");
	CHECK(old.table == (std::array<unsigned char, 8>{}));
	GameEntry unknown;
	CHECK(!table.lookup(64999, unknown));
	GameTable none;
	CHECK(!none.load(listFile.wstring() + L".missing") && !none.loaded());
	table.clear();
	CHECK(!table.loaded() && table.size() == 0);
	CHECK(table.load(listFile));
	std::error_code listEc;
	std::filesystem::remove(listFile, listEc);
	FreeTrackOutput out;
	out.setGameTable(&table);
	CHECK(out.open(ftEnv().names));

	const std::filesystem::path p = std::filesystem::path(OVRMC_SCREEN_DIR) / "NPClient64.dll";
	const HMODULE dll = LoadLibraryW(p.c_str());
	CHECK(dll != nullptr);
	if (!dll) return;
	auto getData = reinterpret_cast<int (*)(TirData*)>(GetProcAddress(dll, "NP_GetData"));
	auto queryVersion = reinterpret_cast<int (*)(unsigned short*)>(GetProcAddress(dll, "NP_QueryVersion"));
	auto getSignature = reinterpret_cast<int (*)(void*)>(GetProcAddress(dll, "NP_GetSignature"));
	auto registerId = reinterpret_cast<int (*)(unsigned short)>(GetProcAddress(dll, "NP_RegisterProgramProfileID"));
	auto registerWindow = reinterpret_cast<int (*)(HWND)>(GetProcAddress(dll, "NP_RegisterWindowHandle"));
	auto requestData = reinterpret_cast<int (*)(unsigned short)>(GetProcAddress(dll, "NP_RequestData"));
	auto startData = reinterpret_cast<int (*)()>(GetProcAddress(dll, "NP_StartDataTransmission"));
	auto stopData = reinterpret_cast<int (*)()>(GetProcAddress(dll, "NP_StopDataTransmission"));
	auto stopCursor = reinterpret_cast<int (*)()>(GetProcAddress(dll, "NP_StopCursor"));
	auto recenter = reinterpret_cast<int (*)()>(GetProcAddress(dll, "NP_ReCenter"));
	auto unregisterWindow = reinterpret_cast<int (*)()>(GetProcAddress(dll, "NP_UnregisterWindowHandle"));
	CHECK(getData && queryVersion && getSignature && registerId && registerWindow && requestData && startData && stopData &&
	      stopCursor && recenter && unregisterWindow);
	if (!getData || !queryVersion || !getSignature || !registerId) return;
	// ordinals of the original interface
	CHECK(GetProcAddress(dll, MAKEINTRESOURCEA(8)) == reinterpret_cast<FARPROC>(getData));
	CHECK(GetProcAddress(dll, MAKEINTRESOURCEA(10)) == reinterpret_cast<FARPROC>(getSignature));
	CHECK(GetProcAddress(dll, MAKEINTRESOURCEA(11)) == reinterpret_cast<FARPROC>(queryVersion));
	CHECK(GetProcAddress(dll, MAKEINTRESOURCEA(13)) == reinterpret_cast<FARPROC>(registerId));
	CHECK(GetProcAddress(dll, MAKEINTRESOURCEA(1)) != nullptr && GetProcAddress(dll, MAKEINTRESOURCEA(21)) != nullptr);

	unsigned short version = 0;
	CHECK(queryVersion(&version) == 0);
	CHECK(version == 0x0500);
	std::vector<char> sig(400, 'x');
	CHECK(getSignature(sig.data()) == 0);
	CHECK(std::strncmp(sig.data(), "precise head tracking\n put your head into the game\n", 51) == 0);
	CHECK(std::strncmp(sig.data() + 200, "hardware camera\n software processing data\n", 42) == 0);
	CHECK(sig[199] == 0 && sig[399] == 0);
	CHECK(std::strlen(sig.data()) == 106 && std::strlen(sig.data() + 200) == 98);

	// what a game does on start-up
	CHECK(registerWindow(nullptr) == 0);
	CHECK(registerId(1006) == 0);
	CHECK(requestData(119) == 0);
	CHECK(stopCursor() == 0);
	CHECK(startData() == 0);

	const Axes pose{1.5, -2.0, 3.0, 10.0, -5.0, 7.0};
	out.write(pose, pose); // the tracker sees GameID 1006: publishes the key, echoes the id
	CHECK(out.gameId() == 1006);
	CHECK(out.gameName() == "Keyed Test Game");
	out.write(pose, pose);

	TirData f{};
	const int rc = getData(&f);
	CHECK(rc == 0);
	// with a key the frame is obfuscated: as delivered it must NOT look valid...
	CHECK(!(f.status == 0 && checksumValid(f)));
	decode(reinterpret_cast<unsigned char*>(&f), sizeof(f), dcsKey);
	// ...and after undoing the XOR pass it must
	CHECK(f.status == 0);
	CHECK(checksumValid(f));
	const double k = 16383.0;
	CHECK_NEAR(f.yaw, -10.0 / 180.0 * k, 0.01); // FT yaw = -yaw
	CHECK_NEAR(f.pitch, 5.0 / 180.0 * k, 0.01); // FT pitch = -pitch
	CHECK_NEAR(f.roll, 7.0 / 180.0 * k, 0.01);
	CHECK_NEAR(f.tx, 15.0 / 500.0 * k, 0.01);   // mm * 16383 / 500
	CHECK_NEAR(f.ty, -20.0 / 500.0 * k, 0.01);
	CHECK_NEAR(f.tz, 30.0 / 500.0 * k, 0.01);
	for (float pad : f.padding) CHECK(pad == 0.0f);
	std::printf("  keyed game (id 1006): yaw %.2f pitch %.2f roll %.2f tx %.2f ty %.2f tz %.2f, checksum 0x%08X valid\n", f.yaw,
	            f.pitch, f.roll, f.tx, f.ty, f.tz, f.cksum);
	const short frame1 = f.frame;
	getData(&f);
	decode(reinterpret_cast<unsigned char*>(&f), sizeof(f), dcsKey);
	CHECK(f.frame == static_cast<short>(frame1 + 1));
	CHECK(checksumValid(f));

	// a game without a key table entry: id echoed, zero table, plain frames
	CHECK(registerId(64999) == 0);
	out.write(pose, pose);
	CHECK(out.gameId() == 64999);
	CHECK(out.gameName() == "Unknown game");
	CHECK(getData(&f) == 0);
	CHECK(f.status == 0);
	CHECK(checksumValid(f));
	CHECK_NEAR(f.yaw, -10.0 / 180.0 * k, 0.01);
	CHECK_NEAR(f.tz, 30.0 / 500.0 * k, 0.01);
	std::printf("  unknown id 64999 (no key): plain frame, checksum 0x%08X valid\n", f.cksum);

	// no csv at all: the id is still echoed, with a zero table
	out.close();
	FreeTrackOutput bare;
	CHECK(bare.open(ftEnv().names));
	CHECK(registerId(1006) == 0);
	bare.write(pose, pose);
	CHECK(bare.gameId() == 1006);
	CHECK(getData(&f) == 0);
	CHECK(f.status == 0 && checksumValid(f)); // not obfuscated
	// clamping and the "no data" status
	bare.write(Axes{600, 0, 0, 179.9999, 0, 0}, pose);
	getData(&f);
	CHECK_NEAR(f.tx, k, 1e-3);
	CHECK(f.yaw >= -k && f.yaw < -k + 1);
	bare.write(Axes{}, Axes{});
	CHECK(getData(&f) == 1);
	CHECK(f.status == 1 && checksumValid(f));
	CHECK(recenter() == 0 && stopData() == 0 && unregisterWindow() == 0);
	bare.close();
	FreeLibrary(dll);

	// the stand-in process (our own TrackIR.exe; only the instance started here is stopped)
	DummyProcess dummy;
	std::string err;
	CHECK(dummy.start(std::filesystem::path(OVRMC_SCREEN_DIR) / "TrackIR.exe", &err));
	CHECK(dummy.running());
	Sleep(100);
	CHECK(dummy.running());
	dummy.stop();
	CHECK(!dummy.running());
	CHECK(!dummy.start(std::filesystem::path(OVRMC_SCREEN_DIR) / "no-such.exe", &err));
}
#endif

// ============================================================ vJoy

namespace {

class FakeVjoy final : public VjoyBackend {
public:
	bool isEnabled = true;
	int deviceStatus = kVjoyFree;
	bool acquired = false;
	int acquireCalls = 0, relinquishCalls = 0;
	bool exists[6] = {true, true, true, true, true, true};
	long lo = 0, hi = 32767;
	long value[6] = {-1, -1, -1, -1, -1, -1};
	unsigned lastId = 0;
	bool enabled() override { return isEnabled; }
	int status(unsigned) override { return deviceStatus; }
	bool acquire(unsigned id) override {
		++acquireCalls;
		lastId = id;
		acquired = true;
		return true;
	}
	void relinquish(unsigned) override {
		++relinquishCalls;
		acquired = false;
	}
	bool axisExists(unsigned, unsigned usage) override { return exists[usage - 0x30]; }
	bool axisRange(unsigned, unsigned, long& min, long& max) override {
		min = lo;
		max = hi;
		return true;
	}
	bool setAxis(long v, unsigned, unsigned usage) override {
		if (!acquired) return false;
		value[usage - 0x30] = v;
		return true;
	}
};

} // namespace

void testVjoy() {
	std::printf("vjoy\n");
	// opentrack scaling: (val + range) * max / (2 * range) - min, clamped
	CHECK(VjoyOutput::toAxisValue(0, 50, 0, 32767) == 16383);
	CHECK(VjoyOutput::toAxisValue(50, 50, 0, 32767) == 32767);
	CHECK(VjoyOutput::toAxisValue(-50, 50, 0, 32767) == 0);
	CHECK(VjoyOutput::toAxisValue(25, 50, 0, 32767) == 24575);
	CHECK(VjoyOutput::toAxisValue(500, 50, 0, 32767) == 32767);
	CHECK(VjoyOutput::toAxisValue(-500, 50, 0, 32767) == 0);
	CHECK(VjoyOutput::toAxisValue(90, 180, 0, 32767) == 24575);
	CHECK(VjoyOutput::toAxisValue(-180, 180, 0, 32767) == 0);
	CHECK(VjoyOutput::toAxisValue(10, 20, 0, 32767) == 24575); // smaller half-range = more resolution
	CHECK(VjoyOutput::toAxisValue(0, 50, 1, 32768) == 16383);  // vJoy's real limits are 1..32768
	CHECK(VjoyOutput::toAxisValue(-50, 50, 1, 32768) == 1);
	CHECK(VjoyOutput::toAxisValue(std::nan(""), 50, 0, 32767) == 16383);

	FakeVjoy fake;
	OutputSettings s;
	s.vjoy = true;
	{ // default map: TX,TY,TZ -> X,Y,Z; yaw,pitch,roll -> RX,RY,RZ; +-50 cm / +-180 deg
		VjoyOutput out(&fake);
		std::string err;
		CHECK(out.open(s, &err));
		CHECK(fake.acquireCalls == 1 && fake.lastId == 1);
		out.write(Axes{25, -50, 0, 90, -180, 180});
		CHECK(fake.value[0] == 24575);
		CHECK(fake.value[1] == 0);
		CHECK(fake.value[2] == 16383);
		CHECK(fake.value[3] == 24575);
		CHECK(fake.value[4] == 0);
		CHECK(fake.value[5] == 32767);
		out.close();
		CHECK(fake.relinquishCalls == 1 && !fake.acquired);
		CHECK(fake.value[0] == 16383); // centred before release
	}
	{ // remapped, other device, smaller ranges, a missing axis
		s.vjoyDevice = 3;
		s.vjoyAxis = {-1, -1, -1, 0, 1, 5}; // yaw -> X, pitch -> Y, roll -> RZ
		s.vjoyRotationRange = 45;
		s.vjoyTranslationRange = 10;
		fake.exists[5] = false;
		for (long& v : fake.value) v = -1;
		{
			VjoyOutput out(&fake);
			CHECK(out.open(s));
			CHECK(fake.lastId == 3);
			out.write(Axes{9, 9, 9, 22.5, -45, 30});
			CHECK(fake.value[0] == 24575); // yaw 22.5 of 45
			CHECK(fake.value[1] == 0);
			CHECK(fake.value[2] == -1 && fake.value[3] == -1 && fake.value[4] == -1);
			CHECK(fake.value[5] == -1); // RZ does not exist on this device
		} // destructor relinquishes
		CHECK(fake.relinquishCalls == 2);
		fake.exists[5] = true;
	}
	{ // failures are reported, nothing is acquired
		const int before = fake.acquireCalls;
		VjoyOutput out(&fake);
		std::string err;
		fake.deviceStatus = kVjoyBusy;
		CHECK(!out.open(s, &err));
		CHECK(err.find("in use") != std::string::npos);
		fake.deviceStatus = kVjoyMiss;
		CHECK(!out.open(s, &err));
		fake.deviceStatus = kVjoyFree;
		fake.isEnabled = false;
		CHECK(!out.open(s, &err));
		CHECK(fake.acquireCalls == before);
		VjoyOutput none(nullptr);
		CHECK(!none.open(s, &err));
		none.write(Axes{});
	}
	{ // through the engine: start acquires, stop relinquishes
		FakeVjoy dev;
		EngineOptions opt;
		opt.ftNames = ftEnv().names;
		opt.vjoyBackend = &dev;
		opt.dryOutputs = true;
		opt.telemetryMapping = L"Local\\" + std::wstring(L"OVRMC_Test_NoSuchRig_") + std::to_wstring(GetCurrentProcessId());
		Engine engine(opt);
		Profile p;
		p.outputs.freetrack = false;
		p.outputs.vjoy = true;
		engine.setProfile(p);
		engine.start();
		engine.startOutputs();
		Sleep(100);
		const EngineSnapshot snap = engine.snapshot();
		CHECK(snap.vjoy.state == OutputState::Active);
		CHECK(snap.freetrack.state == OutputState::Off);
		CHECK(!snap.telemetryConnected);
		CHECK(dev.acquired && dev.value[3] == 16383); // neutral pose while there is no telemetry
		engine.stopOutputs();
		CHECK(!dev.acquired && dev.relinquishCalls == 1);
		engine.stop();
	}
	{ // the installed vJoy: status queries only - NEVER acquire here
		std::string err;
		std::filesystem::path at;
		const std::unique_ptr<VjoyBackend> real = loadVjoy(&err, &at);
		if (!real) {
			std::printf("  installed vJoy: not found (%s) - status query skipped\n", err.c_str());
		} else {
			const bool en = real->enabled();
			const int st = real->status(1);
			std::printf("  installed vJoy: %s, vJoyEnabled = %d, GetVJDStatus(1) = %d (%s)\n", at.string().c_str(), en, st,
			            vjoyStatusText(st));
			CHECK(st >= kVjoyOwn && st <= kVjoyUnknown);
			CHECK(st != kVjoyOwn); // we never own it
		}
	}
}

// ============================================================ UDP

void testUdp() {
	std::printf("udp\n");
	WSADATA wsa;
	CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
	const SOCKET rx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = 0; // any free port: never one of the motion software's
	CHECK(bind(rx, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
	int len = sizeof(addr);
	getsockname(rx, reinterpret_cast<sockaddr*>(&addr), &len);
	const int port = ntohs(addr.sin_port);
	CHECK(port != 20777 && port != 33001 && port != 4242 && port != 0);
	if (port == 20777 || port == 33001 || port == 4242 || port == 0) return;
	DWORD timeout = 2000;
	setsockopt(rx, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

	UdpOutput out;
	std::string err;
	CHECK(out.open("127.0.0.1", port, &err));
	const Axes pose{1.25, -2.5, 3.75, 10, -20, 30};
	out.write(pose);
	unsigned char buf[128];
	const int n = recv(rx, reinterpret_cast<char*>(buf), sizeof(buf), 0);
	CHECK(n == 48);
	if (n == 48) {
		for (size_t i = 0; i < 6; ++i) {
			// little-endian IEEE-754 doubles
			uint64_t bits = 0;
			for (int b = 7; b >= 0; --b) bits = (bits << 8) | buf[i * 8 + static_cast<size_t>(b)];
			double v;
			std::memcpy(&v, &bits, sizeof(v));
			CHECK_NEAR(v, pose[i], 0);
		}
	}
	std::printf("  received %d bytes on private loopback port %d\n", n, port);
	out.close();
	CHECK(!out.isOpen());
	CHECK(!out.open("127.0.0.1", 0, &err));
	closesocket(rx);
	WSACleanup();
}

// ============================================================ registry

void testRegistry() {
	const std::wstring parent = L"Software\\OVRMC-Test";
	const std::wstring root = parent + L"\\screen-" + std::to_wstring(GetCurrentProcessId());
	std::printf("registry (private root HKCU\\%ls)\n", root.c_str());
	const ClientRegistration reg(root);
	RegistryState s = reg.query();
	CHECK(!s.ftPresent && !s.npPresent);

	CHECK(ClientRegistration::directoryString(L"C:\\Games\\ovrmc\\screen") == "C:/Games/ovrmc/screen/");
	CHECK(ClientRegistration::directoryString(L"C:/x/") == "C:/x/");
	CHECK(ClientRegistration::samePath("C:/Games/Screen/", "c:\\games\\screen"));
	CHECK(!ClientRegistration::samePath("C:/Games/Screen/", "C:/Games/Other/"));

	// another tracker is registered for FreeTrack; nothing for TrackIR
	std::string err;
	CHECK(reg.apply("C:/Program Files/opentrack/", true, false, &err));
	const RegistryState before = reg.query();
	CHECK(before.ftPresent && before.ft == "C:/Program Files/opentrack/");
	CHECK(!before.npPresent);

	const std::string ours = ClientRegistration::directoryString(L"C:\\OVRMC Test\\sch\u00f6n\\screen");
	CHECK(reg.apply(ours, true, true, &err));
	s = reg.query();
	CHECK(s.ftPresent && s.npPresent);
	CHECK(s.ft == ours && s.np == ours);
	CHECK(s.ft.back() == '/' && s.ft.find('\\') == std::string::npos);

	// raw check of key names, value name and type
	HKEY h;
	CHECK(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\NaturalPoint\\NATURALPOINT\\NPClient Location").c_str(), 0, KEY_QUERY_VALUE,
	                    &h) == ERROR_SUCCESS);
	wchar_t buf[512];
	DWORD size = sizeof(buf), type = 0;
	CHECK(RegQueryValueExW(h, L"Path", nullptr, &type, reinterpret_cast<BYTE*>(buf), &size) == ERROR_SUCCESS);
	CHECK(type == REG_SZ);
	CHECK(std::wstring(buf) == L"C:/OVRMC Test/sch\u00f6n/screen/");
	RegCloseKey(h);
	CHECK(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\Freetrack\\FreetrackClient").c_str(), 0, KEY_QUERY_VALUE, &h) ==
	      ERROR_SUCCESS);
	RegCloseKey(h);

	// "only while running": put back what was there
	CHECK(reg.restore(before, true, true, &err));
	s = reg.query();
	CHECK(s == before);
	CHECK(s.ft == "C:/Program Files/opentrack/" && !s.npPresent);

	// clean up: our private subtree, then the parent if nobody else uses it
	CHECK(RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str()) == ERROR_SUCCESS);
	RegDeleteKeyW(HKEY_CURRENT_USER, parent.c_str());
	CHECK(RegOpenKeyExW(HKEY_CURRENT_USER, root.c_str(), 0, KEY_QUERY_VALUE, &h) != ERROR_SUCCESS);
}

// ============================================================ settings

void testSettings() {
	wchar_t tmp[MAX_PATH];
	GetTempPathW(MAX_PATH, tmp);
	const std::filesystem::path dir = std::filesystem::path(tmp) / ("ovrmc-screen-test-" + std::to_string(GetCurrentProcessId()));
	std::filesystem::create_directories(dir);
	SetEnvironmentVariableW(L"OVRMC_CONFIG_DIR", dir.c_str());
	std::printf("settings (OVRMC_CONFIG_DIR = %s)\n", dir.string().c_str());
	CHECK(configDirectory() == dir);
	const std::filesystem::path file = screenConfigPath();
	CHECK(file == dir / "ScreenCorrection.ini");

	AppSettings fresh;
	std::string err;
	CHECK(loadScreenSettings(fresh, file, &err)); // missing file: starter profiles
	CHECK(fresh.profiles.size() == 3);
	CHECK(fresh.activeProfile == "Default");
	CHECK(!fresh.profiles[0].notes.empty());
	CHECK(fresh.profiles[1].geometry.mixEnabled && !fresh.profiles[1].axes[kTX].enabled);
	CHECK(fresh.profiles[2].outputs.vjoy && !fresh.profiles[2].outputs.freetrack);
	CHECK(!std::filesystem::exists(file));

	AppSettings s = fresh;
	s.activeProfile = "Rally sim";
	s.startMinimized = true;
	s.autoStart = true;
	s.hotkeyCentre = "CTRL+SHIFT+F9";
	s.hotkeyToggle = "NONE";
	s.registration = RegistrationMode::WhileRunning;
	s.registerNpclient = false;
	s.regSaved = true;
	s.regPrevFtPresent = true;
	s.regPrevFt = "C:/Program Files/opentrack/";
	Profile p;
	p.name = "Rally sim";
	p.notes = "line one\nline two with = and ; and \\ backslash";
	p.source.type = SourceType::Srs;
	p.source.gain = {1.1, -0.9, 1, 0.5, -1, 2};
	p.source.latency = 0.042;
	p.source.constantPitch = -3.5;
	p.geometry.fromVr = true;
	p.geometry.eyeForward = -23.25;
	p.geometry.eyeUp = 47.125;
	p.geometry.eyeRight = 1.5;
	p.geometry.trimUp = -2;
	p.geometry.trimForward = 0.5;
	p.geometry.layout = ScreenLayout::Triple;
	p.geometry.screenWidth = 119.5;
	p.geometry.screenHeight = 67.25;
	p.geometry.eyeDistance = 70;
	p.geometry.bezel = 2.5;
	p.geometry.sideAngle = 52;
	p.geometry.curveRadius = 180;
	p.geometry.fovType = FovType::Vertical;
	p.geometry.gameFov = 58.5;
	p.geometry.mixEnabled = true;
	p.geometry.mixYaw = 0.75;
	p.geometry.mixPitch = -1.25;
	p.axes[kYawAxis].points = {{5, 0}, {12.5, 10.25}, {30, 45}};
	p.axes[kYawAxis].pointsAlt = {{30, 15}};
	p.axes[kYawAxis].asymmetric = true;
	p.axes[kYawAxis].maxInput = 30;
	p.axes[kYawAxis].maxOutput = 90;
	p.axes[kYawAxis].factor = -1.75;
	p.axes[kYawAxis].invertPost = true;
	p.axes[kTX].points = {{7.5, 3.125}};
	p.axes[kTX].maxInput = 20;
	p.axes[kTX].maxOutput = 150;
	p.axes[kTX].source = kTZ;
	p.axes[kTY].enabled = false;
	p.axes[kTZ].source = kSourceDisabled;
	p.axes[kPitchAxis].invertPre = true;
	p.axes[kPitchAxis].zero = 1.5;
	p.axes[kRollAxis].limit = 12;
	p.filter.kind = FilterKind::Accela;
	p.filter.accelaRotSensitivity = 2.25;
	p.filter.accelaPosDeadzone = 0.35;
	p.filter.ewmaMax = 0.55;
	p.filter.smoothRotation = 0.2;
	p.outputs.freetrack = false;
	p.outputs.trackir = true;
	p.outputs.vjoy = true;
	p.outputs.vjoyDevice = 2;
	p.outputs.vjoyAxis = {-1, -1, -1, 0, 1, 2};
	p.outputs.vjoyRotationRange = 30;
	p.outputs.vjoyTranslationRange = 12.5;
	p.outputs.udp = true;
	p.outputs.udpHost = "192.168.1.20";
	p.outputs.udpPort = 5555;
	s.profiles.push_back(p);
	Profile second;
	second.name = "Flight";
	second.filter.kind = FilterKind::Ewma;
	second.source.type = SourceType::FlyPt;
	s.profiles.push_back(second);

	CHECK(saveScreenSettings(s, file, &err));
	CHECK(std::filesystem::exists(file));
	CHECK(!std::filesystem::exists(file.wstring() + L".tmp"));
	AppSettings back;
	CHECK(loadScreenSettings(back, file, &err));
	CHECK(back.profiles.size() == 5);
	CHECK(back == s);
	if (!(back == s)) {
		for (size_t i = 0; i < back.profiles.size() && i < s.profiles.size(); ++i)
			if (!(back.profiles[i] == s.profiles[i])) std::printf("  profile %zu (%s) differs\n", i, s.profiles[i].name.c_str());
	}
	const Profile* rp = back.find("Rally sim");
	CHECK(rp != nullptr);
	if (rp) {
		CHECK(rp->axes[kYawAxis].points.size() == 3);
		CHECK(rp->axes[kYawAxis].points[1] == (SplinePoint{12.5, 10.25}));
		CHECK(rp->axes[kYawAxis].pointsAlt.size() == 1);
		CHECK(rp->notes == p.notes);
		// the reloaded curve evaluates identically
		const Spline a(p.axes[kYawAxis].points, 30, 90);
		const Spline b(rp->axes[kYawAxis].points, rp->axes[kYawAxis].maxInput, rp->axes[kYawAxis].maxOutput);
		for (double x = 0; x < 35; x += 0.7) CHECK_NEAR(a.value(x), b.value(x), 0);
	}
	CHECK(&back.active() == back.find("Rally sim"));
	std::printf("  5 profiles (incl. 3 + 1 + 1 curve points) survive save -> load unchanged\n");
	// overwrite (atomic replace of an existing file) and reload
	back.activeProfile = "Flight";
	back.profiles.erase(back.profiles.begin());
	CHECK(saveScreenSettings(back, file, &err));
	AppSettings third;
	CHECK(loadScreenSettings(third, file, &err));
	CHECK(third == back);
	CHECK(third.profiles.size() == 4);
	// out-of-range / garbage values are clamped or ignored, an unknown active profile falls back
	{
		FILE* f = _wfopen(file.c_str(), L"wb");
		CHECK(f != nullptr);
		if (f) {
			std::fputs("[app]\nactive_profile = nope\n[profile:X]\nyaw.factor = 99\nlatency = abc\nyaw.max_input = 33\n"
			           "out.udp_port = 700000\nyaw.points = 5,5; bogus; 10,-3; 20,25\nfilter = wat\n",
			           f);
			std::fclose(f);
		}
		AppSettings odd;
		CHECK(loadScreenSettings(odd, file, &err));
		CHECK(odd.profiles.size() == 1 && odd.activeProfile == "X");
		const Profile& x = odd.profiles[0];
		CHECK_NEAR(x.axes[kYawAxis].factor, 2.5, 0);
		CHECK_NEAR(x.source.latency, 0, 0);
		CHECK(x.axes[kYawAxis].maxInput == 30);
		CHECK(x.outputs.udpPort == 65535);
		CHECK(x.axes[kYawAxis].points.size() == 2);
		CHECK(x.filter.kind == FilterKind::None);
	}
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
}

// ============================================================ threaded end-to-end

void testE2e() {
	std::printf("e2e (private telemetry mapping, private FreeTrack objects)\n");
	const std::wstring mapName = L"Local\\OVRMC_Test_Rig_" + std::to_wstring(GetCurrentProcessId());
	CHECK(mapName != VirtualTracker::mappingName(TrackerType::FlyPt));
	const HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 6 * sizeof(double), mapName.c_str());
	CHECK(map != nullptr);
	double* rig = map ? static_cast<double*>(MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, 0)) : nullptr;
	CHECK(rig != nullptr);
	if (!rig) return;
	for (int i = 0; i < 6; ++i) rig[i] = 0;

	EngineOptions opt;
	opt.ftNames = ftEnv().names;
	opt.telemetryMapping = mapName;
	opt.telemetryMappingType = TrackerType::FlyPt;
	opt.dryOutputs = true; // FreeTrack only; no TrackIR.exe, no vJoy, no UDP
	Engine engine(opt);

	const double latency = 0.100, gainPitch = 2.0;
	Profile p;
	p.source.latency = latency;
	p.source.gain[kPitch] = gainPitch;
	p.geometry.eyeUp = 47;
	p.geometry.eyeForward = 23;
	p.outputs.freetrack = true;
	engine.setProfile(p);
	engine.start();
	engine.startOutputs();
	CHECK(engine.outputsRunning());

	FtClient client;
	CHECK(client.load());
	if (!client.getData) return;

	// publisher: pitch = A sin(2 pi f t), like motion software would
	const double amp = 2.5, freq = 0.5; // telemetry degrees; after gain: 5 degrees
	std::atomic<bool> quit{false};
	const double t0 = nowSeconds();
	std::thread publisher([&] {
		timeBeginPeriod(1);
		while (!quit) {
			const double t = nowSeconds() - t0;
			rig[kPitch] = amp * std::sin(2 * kPi * freq * t);
			Sleep(1);
		}
		timeEndPeriod(1);
	});

	struct Sample {
		double t, pitchDeg;
	};
	std::vector<Sample> samples;
	Sleep(400); // let the delay line fill
	while (nowSeconds() - t0 < 4.5) {
		FTData d{};
		client.getData(&d);
		samples.push_back({nowSeconds() - t0, d.Pitch * kRadToDeg});
		Sleep(5);
	}
	// FlyPT pitch p -> rig Rx(p) -> head pitch -p (opentrack convention) -> FreeTrack Pitch = +p
	auto rms = [&](double delay) {
		double sum = 0;
		for (const Sample& s : samples) {
			const double expect = gainPitch * amp * std::sin(2 * kPi * freq * (s.t - delay));
			sum += (s.pitchDeg - expect) * (s.pitchDeg - expect);
		}
		return std::sqrt(sum / static_cast<double>(samples.size()));
	};
	double best = 0, bestRms = 1e9;
	for (double delay = 0; delay <= 0.3; delay += 0.001) {
		const double e = rms(delay);
		if (e < bestRms) {
			bestRms = e;
			best = delay;
		}
	}
	std::printf("  %zu read-backs over 4 s: best-fit delay %.0f ms (configured %.0f ms), rms error %.3f deg of +-%.1f deg;"
	            " rms assuming no delay %.3f deg\n",
	            samples.size(), best * 1000, latency * 1000, bestRms, gainPitch * amp, rms(0));
	CHECK(samples.size() > 300);
	// configured delay plus at most ~one engine tick, the publisher's 1-2 ms and the read phase
	CHECK(best >= latency - 0.002 && best <= latency + 0.015);
	CHECK(bestRms < 0.1);
	CHECK(rms(0) > 5 * bestRms);

	quit = true;
	publisher.join();

	// static pose: all six FreeTrack fields against the model evaluated directly
	const Dof still{30, -20, 15, 4, -3, 2.5}; // mm / deg
	for (int i = 0; i < 6; ++i) rig[i] = still[static_cast<size_t>(i)];
	Sleep(400);
	FTData d{};
	client.getData(&d);
	Dof conditioned = still;
	conditioned[kPitch] *= gainPitch;
	const HeadPose h = headPoseFor(VirtualTracker::rigPose(TrackerType::FlyPt, conditioned, 0), leverArm(p.geometry));
	CHECK_NEAR(d.X, h.axes[kTX] * 10, 1e-3);
	CHECK_NEAR(d.Y, h.axes[kTY] * 10, 1e-3);
	CHECK_NEAR(d.Z, h.axes[kTZ] * 10, 1e-3);
	CHECK_NEAR(d.Yaw, -h.axes[kYawAxis] * kDegToRad, 1e-6);
	CHECK_NEAR(d.Pitch, -h.axes[kPitchAxis] * kDegToRad, 1e-6);
	CHECK_NEAR(d.Roll, h.axes[kRollAxis] * kDegToRad, 1e-6);
	std::printf("  static pose via client DLL: X %.2f Y %.2f Z %.2f mm, yaw %.3f pitch %.3f roll %.3f deg\n", d.X, d.Y, d.Z,
	            d.Yaw * kRadToDeg, d.Pitch * kRadToDeg, d.Roll * kRadToDeg);

	const EngineSnapshot snap = engine.snapshot();
	CHECK(snap.telemetryConnected);
	CHECK(snap.sourceType == TrackerType::FlyPt);
	CHECK(snap.freetrack.state == OutputState::Active);
	CHECK(snap.trackir.state == OutputState::Off && snap.vjoy.state == OutputState::Off && snap.udp.state == OutputState::Off);
	std::printf("  engine tick rate %.1f Hz over %llu ticks\n", snap.tickRate, snap.ticks);
	CHECK(snap.tickRate > 200 && snap.tickRate < 300);
	CHECK_NEAR(snap.rawDof[kPitch], still[kPitch], 1e-12);
	CHECK_NEAR(snap.dof[kPitch], still[kPitch] * gainPitch, 1e-12);

	// disable -> neutral pose; enable -> back; centre -> zero; output test pulse -> only that axis
	engine.setEnabled(false);
	Sleep(60);
	client.getData(&d);
	CHECK(d.X == 0 && d.Yaw == 0 && d.Pitch == 0);
	engine.setEnabled(true);
	Sleep(60);
	client.getData(&d);
	CHECK_NEAR(d.Pitch, -h.axes[kPitchAxis] * kDegToRad, 1e-6);
	engine.centre();
	Sleep(60);
	client.getData(&d);
	CHECK_NEAR(d.Pitch, 0, 1e-9);
	CHECK_NEAR(d.X, 0, 1e-6);
	engine.clearCentre();
	TestSignal sig;
	sig.target = TestSignal::Target::Output;
	sig.axis = kYawAxis;
	sig.amplitude = 20;
	sig.period = 2;
	sig.countdown = 0.1;
	sig.duration = 0;
	engine.startTest(sig);
	Sleep(250); // inside the first +A quarter (0.1 .. 0.6 s)
	client.getData(&d);
	CHECK_NEAR(d.Yaw, -20 * kDegToRad, 1e-6);
	CHECK(d.Pitch == 0 && d.X == 0 && d.Roll == 0);
	CHECK(engine.snapshot().testActive);
	// rig test: synthetic rig pitch through the whole model
	sig.target = TestSignal::Target::Rig;
	sig.axis = kPitch;
	sig.amplitude = 4;
	engine.startTest(sig);
	Sleep(250);
	client.getData(&d);
	const HeadPose synth = headPoseFor(VirtualTracker::rigPose(TrackerType::FlyPt, Dof{0, 0, 0, 0, 0, 4}, 0), leverArm(p.geometry));
	CHECK_NEAR(d.Pitch, 4 * kDegToRad, 1e-6);
	CHECK_NEAR(d.Z, synth.axes[kTZ] * 10, 1e-3);
	CHECK(std::fabs(d.Z) > 10); // lever arm at work (about 33 mm)
	engine.stopTest();

	// stop: zero pose
	engine.stopOutputs();
	CHECK(!engine.outputsRunning());
	client.getData(&d);
	CHECK(d.X == 0 && d.Y == 0 && d.Z == 0 && d.Yaw == 0 && d.Pitch == 0 && d.Roll == 0);
	engine.stop();

	UnmapViewOfFile(rig);
	CloseHandle(map);
}
