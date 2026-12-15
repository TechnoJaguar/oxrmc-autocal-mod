// NPClient(64).dll - TrackIR-API client for OpenVR-MotionCompensation's screen correction.
//
// Written from scratch for this project against the publicly documented interface of the
// NaturalPoint "NPClient" DLL (export names and ordinals, the frame layout, the value scaling and
// the shared-memory handshake used by FreeTrack-compatible trackers). The data that has to match
// bit for bit for games to accept the DLL lives in np_interop.h. No CRT calls besides what the
// compiler needs; no allocation; no threads.
#include <windows.h>

#include <stdint.h>

#include "fttypes.h"
#include "np_interop.h"

#if defined(_MSC_VER) && !defined(_WIN64)
#define NP_API __stdcall
#else
#define NP_API
#endif

namespace {

// ---- what games see ----
#pragma pack(push, 1)
struct TirFrame {
	int16_t status;      // 0 = tracking, 1 = no data
	int16_t frame;       // running frame number
	uint32_t checksum;
	float roll, pitch, yaw;
	float tx, ty, tz;
	float reserved[9];
};
struct TirSignature {
	char dll[npinterop::kSignatureSize];
	char app[npinterop::kSignatureSize];
};
#pragma pack(pop)
static_assert(sizeof(TirFrame) == 68, "frame layout");
static_assert(sizeof(TirSignature) == 400, "signature layout");
static_assert(sizeof(FTHeap) == 108, "shared memory layout");

constexpr float kAxisMax = 16383.0f;
constexpr double kPiD = 3.14159265358979323846;
constexpr int kStatusOk = 0, kStatusNoData = 1;
constexpr uint16_t kInterfaceVersion = 0x0500;

// ---- link to the tracker's shared memory ----
struct Link {
	HANDLE mapping = nullptr;
	volatile FTHeap* heap = nullptr;

	bool attach() {
		if (heap) return true;
		char name[128];
		const DWORD n = GetEnvironmentVariableA(OVRMC_FT_HEAP_ENV, name, sizeof(name));
		const char* object = (n > 0 && n < sizeof(name)) ? name : FREETRACK_HEAP;
		mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(FTHeap), object);
		if (!mapping) return false;
		heap = static_cast<volatile FTHeap*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(FTHeap)));
		if (!heap) {
			CloseHandle(mapping);
			mapping = nullptr;
			return false;
		}
		return true;
	}
	void detach() {
		if (heap) UnmapViewOfFile(const_cast<FTHeap*>(heap));
		if (mapping) CloseHandle(mapping);
		heap = nullptr;
		mapping = nullptr;
	}
};

// ---- per-process state ----
struct Session {
	Link link;
	bool registered = false;   // the game announced its profile id
	bool keyKnown = false;     // the tracker answered the announcement
	bool keyed = false;        // ...with a non-zero key
	unsigned char key[8] = {};
	int16_t frame = 0;

	// The tracker acknowledges a profile id by echoing it (GameID2) after publishing the key.
	void pollKey() {
		if (keyKnown || !registered || !link.heap) return;
		const int32_t id = link.heap->GameID;
		if (id != link.heap->GameID2) return;
		bool any = false;
		for (int i = 0; i < 8; ++i) {
			key[i] = link.heap->table[i];
			any = any || key[i] != 0;
		}
		keyed = any;
		keyKnown = true;
	}
};

Session g;

float scaled(float value, double fullScale) {
	const double v = static_cast<double>(value) * static_cast<double>(kAxisMax) / fullScale;
	if (!(v == v)) return 0.0f; // NaN
	if (v > kAxisMax) return kAxisMax;
	if (v < -kAxisMax) return -kAxisMax;
	return static_cast<float>(v);
}

} // namespace

extern "C" {

// Ordinals 1..7: private entry points of the original DLL. Games do not call them.
int NP_API NPPriv_ClientNotify(void) { return 0; }
int NP_API NPPriv_GetLastError(void) { return 0; }
int NP_API NPPriv_SetData(void) { return 0; }
int NP_API NPPriv_SetLastError(void) { return 0; }
int NP_API NPPriv_SetParameter(void) { return 0; }
int NP_API NPPriv_SetSignature(void) { return 0; }
int NP_API NPPriv_SetVersion(void) { return 0; }

int NP_API NP_GetData(TirFrame* out) {
	if (!out) return kStatusNoData;
	float yaw = 0, pitch = 0, roll = 0, x = 0, y = 0, z = 0;
	if (g.link.attach()) {
		const volatile FTData& d = g.link.heap->data;
		// radians -> +-16383 at +-180 degrees; millimetres -> +-16383 at +-500 mm
		yaw = scaled(d.Yaw, kPiD);
		pitch = scaled(d.Pitch, kPiD);
		roll = scaled(d.Roll, kPiD);
		x = scaled(d.X, 500.0);
		y = scaled(d.Y, 500.0);
		z = scaled(d.Z, 500.0);
		g.pollKey();
	}
	const bool tracking = yaw != 0 || pitch != 0 || roll != 0 || x != 0 || y != 0 || z != 0;

	TirFrame f;
	f.status = static_cast<int16_t>(tracking ? kStatusOk : kStatusNoData);
	f.frame = ++g.frame;
	f.checksum = 0;
	f.roll = roll;
	f.pitch = pitch;
	f.yaw = yaw;
	f.tx = x;
	f.ty = y;
	f.tz = z;
	for (float& r : f.reserved) r = 0.0f;
	f.checksum = npinterop::npChecksum(reinterpret_cast<const unsigned char*>(&f), sizeof(f));
	if (g.keyed) npinterop::npObfuscate(reinterpret_cast<unsigned char*>(&f), sizeof(f), g.key, sizeof(g.key));

	*out = f;
	return tracking ? kStatusOk : kStatusNoData;
}

int NP_API NP_GetParameter(int, int) { return 0; }

int NP_API NP_GetSignature(TirSignature* out) {
	if (!out) return 1;
	for (unsigned i = 0; i < npinterop::kSignatureSize; ++i) {
		out->dll[i] = i < sizeof(npinterop::kDllSignature) ? npinterop::kDllSignature[i] : '\0';
		out->app[i] = i < sizeof(npinterop::kAppSignature) ? npinterop::kAppSignature[i] : '\0';
	}
	return 0;
}

int NP_API NP_QueryVersion(unsigned short* version) {
	if (version) *version = kInterfaceVersion;
	return 0;
}

int NP_API NP_ReCenter(void) { return 0; }

int NP_API NP_RegisterProgramProfileID(unsigned short id) {
	if (g.link.attach()) {
		g.link.heap->GameID = id;
		g.registered = true;
		g.keyKnown = false; // wait for the tracker's answer to this id
		g.keyed = false;
	}
	return 0;
}

int NP_API NP_RegisterWindowHandle(HWND) { return 0; }
int NP_API NP_RequestData(unsigned short) { return 0; }
int NP_API NP_SetParameter(int, int) { return 0; }
int NP_API NP_StartCursor(void) { return 0; }
int NP_API NP_StartDataTransmission(void) { return 0; }
int NP_API NP_StopCursor(void) { return 0; }
int NP_API NP_StopDataTransmission(void) { return 0; }
int NP_API NP_UnregisterWindowHandle(void) { return 0; }

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
	if (reason == DLL_PROCESS_ATTACH) {
		DisableThreadLibraryCalls(instance);
	} else if (reason == DLL_PROCESS_DETACH) {
		// The game is closing: take its id back, or the tracker keeps reporting it as connected (and keeps its
		// profile selected) until another game registers.
		if (g.registered && g.link.heap) g.link.heap->GameID = 0;
		g.link.detach();
	}
	return TRUE;
}

} // extern "C"
