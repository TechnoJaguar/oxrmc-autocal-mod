// A minimal OpenXR runtime for tests: no headset, no compositor, real D3D11 swapchain textures.
// The OpenXR loader loads it through XR_RUNTIME_JSON, so the layer and the wizard's OpenXR mode
// run exactly as they do with a real runtime: loader negotiation, implicit/explicit layer chain,
// session, frame loop.
//
// Its "headset" rides on a simulated rig:  head(t) = Cor * Rig(telemetry(t)) * Mount, and it plays
// the motion software too: the telemetry is published on the mapping named by OXRMC_NULLRT_SOURCE
// (flypt | srs | rotovr) while a session exists. XrTime is QueryPerformanceCounter in nanoseconds.
//
//   OXRMC_NULLRT_STATS  file that receives "frames=.. maxLayers=.. uploads=.." when the session ends
//   OXRMC_NULLRT_DUMP   file that receives the largest quad layer's picture as a 32-bit BMP (frame 90)
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include <windows.h>
#include <unknwn.h>
#include <d3d11.h>
#include <dxgi.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../core/virtual_tracker.h"
#include "../xr_math.h"

using namespace ovrmc;
using namespace ovrmc::xr;

namespace {

double g_secondsPerTick = 0;
double nowSec() {
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return static_cast<double>(t.QuadPart) * g_secondsPerTick;
}
XrTime toXr(double seconds) { return static_cast<XrTime>(seconds * 1e9); }
double fromXr(XrTime t) { return static_cast<double>(t) * 1e-9; }
Pose make(double x, double y, double z, double yaw, double pitch, double roll) {
	return {{x, y, z}, fromEuler({pitch * kDegToRad, yaw * kDegToRad, roll * kDegToRad})};
}

// ------------------------------------------------------------------ the rig (keep in step with xr_e2e.cpp)

const Pose kCor = make(0.20, 0.35, -0.10, 20, 0, 0);
const Pose kMount = make(0.05, 0.85, -0.15, 0, 0, 0);
const Pose kStageFromLocal = make(1.0, 0.0, 0.5, 30, 0, 0);
TrackerType g_type = TrackerType::Srs;
double g_t0 = 0;

Dof telemetryAt(double seconds) {
	Dof d{};
	const double t = seconds - g_t0;
	d[kPitch] = 4.0 * std::sin(2 * kPi * 0.50 * t);
	d[kRoll] = 3.0 * std::sin(2 * kPi * 0.37 * t + 1.0);
	d[kHeave] = 10.0 * std::sin(2 * kPi * 0.80 * t);
	return d;
}
Pose headAt(double seconds) { return compose(compose(kCor, VirtualTracker::rigPose(g_type, telemetryAt(seconds), 0.0)), kMount); }

struct Telemetry {
	HANDLE mapping = nullptr;
	double* view = nullptr;
	std::thread thread;
	std::atomic<bool> run{false};
	void start() {
		if (run.load()) return;
		SetLastError(0);
		mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 6 * sizeof(double), VirtualTracker::mappingName(g_type));
		if (!mapping || GetLastError() == ERROR_ALREADY_EXISTS) return; // real motion software owns it: publish nothing
		view = static_cast<double*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, 6 * sizeof(double)));
		if (!view) return;
		run = true;
		thread = std::thread([this] {
			// Sleep(1) may take 15 ms; motion software publishes far more often than that.
			const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /*CREATE_WAITABLE_TIMER_HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
			while (run.load()) {
				const Dof d = telemetryAt(nowSec());
				for (size_t i = 0; i < kDofCount; ++i) view[i] = d[i];
				LARGE_INTEGER due;
				due.QuadPart = -5000; // 0.5 ms
				if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 20);
				else {
					const double until = nowSec() + 0.0005;
					while (nowSec() < until) YieldProcessor();
				}
			}
			if (timer) CloseHandle(timer);
		});
	}
	void stop() {
		run = false;
		if (thread.joinable()) thread.join();
		if (view) UnmapViewOfFile(view);
		if (mapping) CloseHandle(mapping);
		view = nullptr;
		mapping = nullptr;
	}
} g_telemetry;

// ------------------------------------------------------------------ objects

enum class SpaceKind { View, Local, Stage };
struct Space {
	SpaceKind kind;
	Pose offset;
};
struct Swapchain {
	std::vector<ID3D11Texture2D*> images;
	uint32_t width = 0, height = 0;
	uint32_t next = 0, acquired = 0, lastReleased = 0;
	bool everReleased = false;
};
struct Session {
	ID3D11Device* device = nullptr;
	bool running = false;
	int frames = 0, maxLayers = 0, uploads = 0;
	bool dumped = false;
};

std::mutex g_mutex;
Session* g_session = nullptr;
std::deque<XrEventDataSessionStateChanged> g_events;
char g_instanceTag = 0;
const XrInstance kInstance = reinterpret_cast<XrInstance>(&g_instanceTag);

std::string envString(const char* name) {
	char buffer[1024];
	const DWORD n = GetEnvironmentVariableA(name, buffer, sizeof(buffer));
	return n > 0 && n < sizeof(buffer) ? std::string(buffer, n) : std::string();
}

void queueState(XrSessionState state) {
	XrEventDataSessionStateChanged e{XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED};
	e.session = reinterpret_cast<XrSession>(g_session);
	e.state = state;
	e.time = toXr(nowSec());
	g_events.push_back(e);
}

bool stagePose(XrSpace handle, double seconds, Pose& out) {
	const Space* space = reinterpret_cast<const Space*>(handle);
	if (!space) return false;
	switch (space->kind) {
	case SpaceKind::View: out = compose(headAt(seconds), space->offset); break;
	case SpaceKind::Local: out = compose(kStageFromLocal, space->offset); break;
	case SpaceKind::Stage: out = space->offset; break;
	}
	return true;
}

void dumpTexture(Session& session, ID3D11Texture2D* texture, const std::string& path) {
	D3D11_TEXTURE2D_DESC desc{};
	texture->GetDesc(&desc);
	desc.Usage = D3D11_USAGE_STAGING;
	desc.BindFlags = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	desc.MiscFlags = 0;
	ID3D11Texture2D* staging = nullptr;
	if (FAILED(session.device->CreateTexture2D(&desc, nullptr, &staging))) return;
	ID3D11DeviceContext* context = nullptr;
	session.device->GetImmediateContext(&context);
	context->CopyResource(staging, texture);
	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
		if (FILE* f = fopen(path.c_str(), "wb")) {
			BITMAPFILEHEADER file{};
			BITMAPINFOHEADER header{};
			header.biSize = sizeof(header);
			header.biWidth = static_cast<LONG>(desc.Width);
			header.biHeight = -static_cast<LONG>(desc.Height); // top-down
			header.biPlanes = 1;
			header.biBitCount = 32;
			file.bfType = 0x4D42;
			file.bfOffBits = sizeof(file) + sizeof(header);
			file.bfSize = file.bfOffBits + desc.Width * desc.Height * 4;
			fwrite(&file, sizeof(file), 1, f);
			fwrite(&header, sizeof(header), 1, f);
			std::vector<uint8_t> row(desc.Width * 4);
			for (UINT y = 0; y < desc.Height; ++y) {
				const uint8_t* source = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
				for (UINT x = 0; x < desc.Width; ++x) { // RGBA -> BGRA
					row[x * 4 + 0] = source[x * 4 + 2];
					row[x * 4 + 1] = source[x * 4 + 1];
					row[x * 4 + 2] = source[x * 4 + 0];
					row[x * 4 + 3] = source[x * 4 + 3];
				}
				fwrite(row.data(), 1, row.size(), f);
			}
			fclose(f);
		}
		context->Unmap(staging, 0);
	}
	context->Release();
	staging->Release();
}

// ------------------------------------------------------------------ API

XrResult XRAPI_CALL rtEnumerateInstanceExtensionProperties(const char*, uint32_t capacity, uint32_t* count, XrExtensionProperties* properties) {
	static const char* const names[] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME, XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME};
	*count = 2;
	if (capacity == 0) return XR_SUCCESS;
	if (capacity < 2) return XR_ERROR_SIZE_INSUFFICIENT;
	for (int i = 0; i < 2; ++i) {
		strcpy_s(properties[i].extensionName, names[i]);
		properties[i].extensionVersion = 1;
	}
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtCreateInstance(const XrInstanceCreateInfo*, XrInstance* instance) {
	LARGE_INTEGER frequency;
	QueryPerformanceFrequency(&frequency);
	g_secondsPerTick = 1.0 / static_cast<double>(frequency.QuadPart);
	g_t0 = nowSec();
	const std::string source = envString("OXRMC_NULLRT_SOURCE");
	g_type = source == "flypt" ? TrackerType::FlyPt : source == "rotovr" ? TrackerType::RotoVr : TrackerType::Srs;
	*instance = kInstance;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtDestroyInstance(XrInstance) { return XR_SUCCESS; }
XrResult XRAPI_CALL rtGetInstanceProperties(XrInstance, XrInstanceProperties* p) {
	strcpy_s(p->runtimeName, "OXRMC null runtime");
	p->runtimeVersion = XR_MAKE_VERSION(0, 1, 0);
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtResultToString(XrInstance, XrResult value, char buffer[XR_MAX_RESULT_STRING_SIZE]) {
	snprintf(buffer, XR_MAX_RESULT_STRING_SIZE, "XrResult(%d)", static_cast<int>(value));
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtStructureTypeToString(XrInstance, XrStructureType value, char buffer[XR_MAX_STRUCTURE_NAME_SIZE]) {
	snprintf(buffer, XR_MAX_STRUCTURE_NAME_SIZE, "XrStructureType(%d)", static_cast<int>(value));
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtGetSystem(XrInstance, const XrSystemGetInfo* info, XrSystemId* id) {
	if (info->formFactor != XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY) return XR_ERROR_FORM_FACTOR_UNSUPPORTED;
	*id = 1;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtGetSystemProperties(XrInstance, XrSystemId, XrSystemProperties* p) {
	p->systemId = 1;
	strcpy_s(p->systemName, "Null Headset");
	p->graphicsProperties = {4096, 4096, 16};
	p->trackingProperties = {XR_TRUE, XR_TRUE};
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtEnumerateEnvironmentBlendModes(XrInstance, XrSystemId, XrViewConfigurationType, uint32_t capacity, uint32_t* count,
                                                     XrEnvironmentBlendMode* modes) {
	*count = 1;
	if (capacity >= 1) modes[0] = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtGetD3D11GraphicsRequirementsKHR(XrInstance, XrSystemId, XrGraphicsRequirementsD3D11KHR* requirements) {
	requirements->minFeatureLevel = D3D_FEATURE_LEVEL_10_0;
	requirements->adapterLuid = {};
	IDXGIFactory1* factory = nullptr;
	if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
		IDXGIAdapter1* adapter = nullptr;
		if (factory->EnumAdapters1(0, &adapter) == S_OK) {
			DXGI_ADAPTER_DESC1 desc{};
			adapter->GetDesc1(&desc);
			requirements->adapterLuid = desc.AdapterLuid;
			adapter->Release();
		}
		factory->Release();
	}
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtCreateSession(XrInstance, const XrSessionCreateInfo* info, XrSession* session) {
	ID3D11Device* device = nullptr;
	for (auto* chain = static_cast<const XrBaseInStructure*>(info->next); chain; chain = chain->next)
		if (chain->type == XR_TYPE_GRAPHICS_BINDING_D3D11_KHR) device = reinterpret_cast<const XrGraphicsBindingD3D11KHR*>(chain)->device;
	if (!device) return XR_ERROR_GRAPHICS_DEVICE_INVALID;
	std::lock_guard lock(g_mutex);
	if (g_session) return XR_ERROR_LIMIT_REACHED;
	g_session = new Session;
	g_session->device = device;
	device->AddRef();
	*session = reinterpret_cast<XrSession>(g_session);
	g_events.clear();
	queueState(XR_SESSION_STATE_IDLE);
	queueState(XR_SESSION_STATE_READY);
	g_telemetry.start();
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtDestroySession(XrSession) {
	g_telemetry.stop();
	std::lock_guard lock(g_mutex);
	if (!g_session) return XR_ERROR_HANDLE_INVALID;
	const std::string stats = envString("OXRMC_NULLRT_STATS");
	if (!stats.empty())
		if (FILE* f = fopen(stats.c_str(), "w")) {
			fprintf(f, "frames=%d maxLayers=%d uploads=%d\n", g_session->frames, g_session->maxLayers, g_session->uploads);
			fclose(f);
		}
	g_session->device->Release();
	delete g_session;
	g_session = nullptr;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtBeginSession(XrSession, const XrSessionBeginInfo*) {
	std::lock_guard lock(g_mutex);
	if (!g_session) return XR_ERROR_HANDLE_INVALID;
	g_session->running = true;
	queueState(XR_SESSION_STATE_SYNCHRONIZED);
	queueState(XR_SESSION_STATE_VISIBLE);
	queueState(XR_SESSION_STATE_FOCUSED);
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtEndSession(XrSession) {
	std::lock_guard lock(g_mutex);
	if (g_session) g_session->running = false;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtPollEvent(XrInstance, XrEventDataBuffer* buffer) {
	std::lock_guard lock(g_mutex);
	if (g_events.empty()) return XR_EVENT_UNAVAILABLE;
	std::memcpy(buffer, &g_events.front(), sizeof(XrEventDataSessionStateChanged));
	g_events.pop_front();
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtEnumerateReferenceSpaces(XrSession, uint32_t capacity, uint32_t* count, XrReferenceSpaceType* types) {
	*count = 3;
	if (capacity == 0) return XR_SUCCESS;
	if (capacity < 3) return XR_ERROR_SIZE_INSUFFICIENT;
	types[0] = XR_REFERENCE_SPACE_TYPE_VIEW;
	types[1] = XR_REFERENCE_SPACE_TYPE_LOCAL;
	types[2] = XR_REFERENCE_SPACE_TYPE_STAGE;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtCreateReferenceSpace(XrSession, const XrReferenceSpaceCreateInfo* info, XrSpace* space) {
	SpaceKind kind;
	switch (info->referenceSpaceType) {
	case XR_REFERENCE_SPACE_TYPE_VIEW: kind = SpaceKind::View; break;
	case XR_REFERENCE_SPACE_TYPE_LOCAL: kind = SpaceKind::Local; break;
	case XR_REFERENCE_SPACE_TYPE_STAGE: kind = SpaceKind::Stage; break;
	default: return XR_ERROR_REFERENCE_SPACE_UNSUPPORTED;
	}
	*space = reinterpret_cast<XrSpace>(new Space{kind, toPose(info->poseInReferenceSpace)});
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtCreateActionSpace(XrSession, const XrActionSpaceCreateInfo*, XrSpace*) { return XR_ERROR_FEATURE_UNSUPPORTED; }
XrResult XRAPI_CALL rtDestroySpace(XrSpace space) {
	delete reinterpret_cast<Space*>(space);
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtLocateSpace(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* location) {
	Pose s, b;
	if (!stagePose(space, fromXr(time), s) || !stagePose(base, fromXr(time), b)) return XR_ERROR_HANDLE_INVALID;
	Pose pose = compose(inverse(b), s);
	pose.q = normalize(pose.q);
	location->pose = fromPose(pose);
	location->locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
	                          XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtLocateViews(XrSession, const XrViewLocateInfo* info, XrViewState* state, uint32_t capacity, uint32_t* count, XrView* views) {
	*count = 2;
	if (capacity == 0) return XR_SUCCESS;
	if (capacity < 2) return XR_ERROR_SIZE_INSUFFICIENT;
	Pose b;
	if (!stagePose(info->space, fromXr(info->displayTime), b)) return XR_ERROR_HANDLE_INVALID;
	for (int i = 0; i < 2; ++i) {
		Pose eye = compose(inverse(b), compose(headAt(fromXr(info->displayTime)), make(i ? 0.032 : -0.032, 0, 0, 0, 0, 0)));
		eye.q = normalize(eye.q);
		views[i].pose = fromPose(eye);
		views[i].fov = {-0.8f, 0.8f, 0.8f, -0.8f};
	}
	state->viewStateFlags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtEnumerateSwapchainFormats(XrSession, uint32_t capacity, uint32_t* count, int64_t* formats) {
	*count = 2;
	if (capacity == 0) return XR_SUCCESS;
	if (capacity < 2) return XR_ERROR_SIZE_INSUFFICIENT;
	formats[0] = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	formats[1] = DXGI_FORMAT_R8G8B8A8_UNORM;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtCreateSwapchain(XrSession, const XrSwapchainCreateInfo* info, XrSwapchain* swapchain) {
	std::lock_guard lock(g_mutex);
	if (!g_session) return XR_ERROR_HANDLE_INVALID;
	auto* chain = new Swapchain;
	chain->width = info->width;
	chain->height = info->height;
	const int count = (info->createFlags & XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT) ? 1 : 3;
	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = info->width;
	desc.Height = info->height;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = static_cast<DXGI_FORMAT>(info->format);
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	for (int i = 0; i < count; ++i) {
		ID3D11Texture2D* texture = nullptr;
		if (FAILED(g_session->device->CreateTexture2D(&desc, nullptr, &texture))) {
			for (ID3D11Texture2D* t : chain->images) t->Release();
			delete chain;
			return XR_ERROR_RUNTIME_FAILURE;
		}
		chain->images.push_back(texture);
	}
	*swapchain = reinterpret_cast<XrSwapchain>(chain);
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtDestroySwapchain(XrSwapchain swapchain) {
	auto* chain = reinterpret_cast<Swapchain*>(swapchain);
	for (ID3D11Texture2D* t : chain->images) t->Release();
	delete chain;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtEnumerateSwapchainImages(XrSwapchain swapchain, uint32_t capacity, uint32_t* count, XrSwapchainImageBaseHeader* images) {
	auto* chain = reinterpret_cast<Swapchain*>(swapchain);
	*count = static_cast<uint32_t>(chain->images.size());
	if (capacity == 0) return XR_SUCCESS;
	if (capacity < *count) return XR_ERROR_SIZE_INSUFFICIENT;
	auto* out = reinterpret_cast<XrSwapchainImageD3D11KHR*>(images);
	for (uint32_t i = 0; i < *count; ++i) out[i].texture = chain->images[i];
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtAcquireSwapchainImage(XrSwapchain swapchain, const XrSwapchainImageAcquireInfo*, uint32_t* index) {
	auto* chain = reinterpret_cast<Swapchain*>(swapchain);
	chain->acquired = chain->next;
	chain->next = (chain->next + 1) % static_cast<uint32_t>(chain->images.size());
	*index = chain->acquired;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtWaitSwapchainImage(XrSwapchain, const XrSwapchainImageWaitInfo*) { return XR_SUCCESS; }
XrResult XRAPI_CALL rtReleaseSwapchainImage(XrSwapchain swapchain, const XrSwapchainImageReleaseInfo*) {
	auto* chain = reinterpret_cast<Swapchain*>(swapchain);
	chain->lastReleased = chain->acquired;
	chain->everReleased = true;
	std::lock_guard lock(g_mutex);
	if (g_session) ++g_session->uploads;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtWaitFrame(XrSession, const XrFrameWaitInfo*, XrFrameState* state) {
	Sleep(11);
	state->predictedDisplayPeriod = 11'111'111;
	state->predictedDisplayTime = toXr(nowSec() + 0.020);
	state->shouldRender = XR_TRUE;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtBeginFrame(XrSession, const XrFrameBeginInfo*) { return XR_SUCCESS; }
XrResult XRAPI_CALL rtEndFrame(XrSession, const XrFrameEndInfo* info) {
	std::lock_guard lock(g_mutex);
	if (!g_session) return XR_ERROR_HANDLE_INVALID;
	Session& s = *g_session;
	++s.frames;
	if (static_cast<int>(info->layerCount) > s.maxLayers) s.maxLayers = static_cast<int>(info->layerCount);
	if (!s.dumped && s.frames >= 90) {
		const std::string path = envString("OXRMC_NULLRT_DUMP");
		const Swapchain* largest = nullptr;
		for (uint32_t i = 0; i < info->layerCount; ++i) {
			if (info->layers[i]->type != XR_TYPE_COMPOSITION_LAYER_QUAD) continue;
			const auto* chain = reinterpret_cast<const Swapchain*>(reinterpret_cast<const XrCompositionLayerQuad*>(info->layers[i])->subImage.swapchain);
			if (chain && chain->everReleased && (!largest || chain->width * chain->height > largest->width * largest->height)) largest = chain;
		}
		if (!path.empty() && largest) {
			dumpTexture(s, largest->images[largest->lastReleased], path);
			s.dumped = true;
		}
	}
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtQpcToTime(XrInstance, const LARGE_INTEGER* qpc, XrTime* time) {
	*time = toXr(static_cast<double>(qpc->QuadPart) * g_secondsPerTick);
	return XR_SUCCESS;
}
XrResult XRAPI_CALL rtTimeToQpc(XrInstance, XrTime time, LARGE_INTEGER* qpc) {
	qpc->QuadPart = static_cast<LONGLONG>(fromXr(time) / g_secondsPerTick);
	return XR_SUCCESS;
}

XrResult XRAPI_CALL rtGetInstanceProcAddr(XrInstance, const char* name, PFN_xrVoidFunction* function) {
	struct Entry {
		const char* name;
		PFN_xrVoidFunction fn;
	};
#define RT(n) {"xr" #n, reinterpret_cast<PFN_xrVoidFunction>(&rt##n)}
	static const Entry table[] = {
		RT(GetInstanceProcAddr), RT(EnumerateInstanceExtensionProperties), RT(CreateInstance), RT(DestroyInstance),
		RT(GetInstanceProperties), RT(ResultToString), RT(StructureTypeToString), RT(GetSystem), RT(GetSystemProperties),
		RT(EnumerateEnvironmentBlendModes), RT(GetD3D11GraphicsRequirementsKHR), RT(CreateSession), RT(DestroySession),
		RT(BeginSession), RT(EndSession), RT(PollEvent), RT(EnumerateReferenceSpaces), RT(CreateReferenceSpace),
		RT(CreateActionSpace), RT(DestroySpace), RT(LocateSpace), RT(LocateViews), RT(EnumerateSwapchainFormats),
		RT(CreateSwapchain), RT(DestroySwapchain), RT(EnumerateSwapchainImages), RT(AcquireSwapchainImage),
		RT(WaitSwapchainImage), RT(ReleaseSwapchainImage), RT(WaitFrame), RT(BeginFrame), RT(EndFrame),
		{"xrConvertWin32PerformanceCounterToTimeKHR", reinterpret_cast<PFN_xrVoidFunction>(&rtQpcToTime)},
		{"xrConvertTimeToWin32PerformanceCounterKHR", reinterpret_cast<PFN_xrVoidFunction>(&rtTimeToQpc)},
	};
#undef RT
	for (const Entry& e : table)
		if (std::strcmp(name, e.name) == 0) {
			*function = e.fn;
			return XR_SUCCESS;
		}
	*function = nullptr;
	return XR_ERROR_FUNCTION_UNSUPPORTED;
}

} // namespace

extern "C" __declspec(dllexport) XrResult XRAPI_CALL xrNegotiateLoaderRuntimeInterface(const XrNegotiateLoaderInfo* loaderInfo,
                                                                                         XrNegotiateRuntimeRequest* runtimeRequest) {
	if (!loaderInfo || !runtimeRequest || loaderInfo->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
	    runtimeRequest->structType != XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST)
		return XR_ERROR_INITIALIZATION_FAILED;
	runtimeRequest->runtimeInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
	runtimeRequest->runtimeApiVersion = XR_CURRENT_API_VERSION;
	runtimeRequest->getInstanceProcAddr = &rtGetInstanceProcAddr;
	return XR_SUCCESS;
}
