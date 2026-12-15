#include "xr_overlay.h"

#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include <windows.h>
#include <unknwn.h>
#include <d3d11.h>
#include <dxgi.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <QColor>
#include <QPainter>

#include <atomic>
#include <cmath>
#include <mutex>
#include <thread>
#include <vector>

namespace ovrmc::wizard {
namespace {

constexpr float kAxisLength = 0.25f, kTrackerAxisLength = 0.18f, kLabelWidth = 0.12f;
constexpr wchar_t kLayerModule[] = L"XR_APILAYER_NOVENDOR_oxrmc_autocal.dll";

QImage axisTexture(const QColor& colour) {
	QImage image(128, 8, QImage::Format_RGBA8888);
	image.fill(colour);
	return image;
}

QImage labelTexture(const QColor& colour, const QString& text) {
	QImage image(192, 192, QImage::Format_RGBA8888);
	image.fill(Qt::transparent);
	QPainter p(&image);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(QPen(colour, 12));
	p.setBrush(QColor(0, 0, 0, 120));
	p.drawEllipse(QRectF(10, 10, 172, 172));
	p.setPen(QPen(colour, 6));
	p.drawLine(QPointF(96, 22), QPointF(96, 60));
	p.drawLine(QPointF(96, 132), QPointF(96, 170));
	p.drawLine(QPointF(22, 96), QPointF(44, 96));
	p.drawLine(QPointF(148, 96), QPointF(170, 96));
	QFont font(QStringLiteral("Segoe UI"));
	font.setPixelSize(30);
	font.setBold(true);
	p.setFont(font);
	p.setPen(Qt::white);
	p.drawText(QRect(0, 66, 192, 60), Qt::AlignCenter, text);
	return image;
}

XrPosef toXr(const Pose& pose) {
	XrPosef out;
	out.position = {static_cast<float>(pose.p.x), static_cast<float>(pose.p.y), static_cast<float>(pose.p.z)};
	out.orientation = {static_cast<float>(pose.q.x), static_cast<float>(pose.q.y), static_cast<float>(pose.q.z), static_cast<float>(pose.q.w)};
	return out;
}

Pose fromXr(const XrPosef& pose) {
	return {{pose.position.x, pose.position.y, pose.position.z},
	        normalize(Quat{pose.orientation.w, pose.orientation.x, pose.orientation.y, pose.orientation.z})};
}

// Mat34 (columns: the quad's X, Y, Z axes and its centre) -> pose.
Pose fromMat34(const Mat34& m) {
	const double r00 = m[0][0], r01 = m[0][1], r02 = m[0][2];
	const double r10 = m[1][0], r11 = m[1][1], r12 = m[1][2];
	const double r20 = m[2][0], r21 = m[2][1], r22 = m[2][2];
	Quat q;
	const double trace = r00 + r11 + r22;
	if (trace > 0) {
		const double s = std::sqrt(trace + 1.0) * 2;
		q = {0.25 * s, (r21 - r12) / s, (r02 - r20) / s, (r10 - r01) / s};
	} else if (r00 > r11 && r00 > r22) {
		const double s = std::sqrt(1.0 + r00 - r11 - r22) * 2;
		q = {(r21 - r12) / s, 0.25 * s, (r01 + r10) / s, (r02 + r20) / s};
	} else if (r11 > r22) {
		const double s = std::sqrt(1.0 + r11 - r00 - r22) * 2;
		q = {(r02 - r20) / s, (r01 + r10) / s, 0.25 * s, (r12 + r21) / s};
	} else {
		const double s = std::sqrt(1.0 + r22 - r00 - r11) * 2;
		q = {(r10 - r01) / s, (r02 + r20) / s, (r12 + r21) / s, 0.25 * s};
	}
	return {{m[0][3], m[1][3], m[2][3]}, normalize(q)};
}

template <typename T>
void release(T*& p) {
	if (p) p->Release();
	p = nullptr;
}

struct Swapchain {
	XrSwapchain handle = XR_NULL_HANDLE;
	int width = 0, height = 0;
	std::vector<ID3D11Texture2D*> images;
	bool filled = false;
};

} // namespace

struct XrOverlay::Impl {
	int pixelWidth = 0, pixelHeight = 0;
	std::thread thread;
	std::atomic<bool> stop{false};
	bool started = false;

	// ---- shared with the UI thread ----
	mutable std::mutex mutex;
	QImage image;
	bool imageDirty = false;
	bool visible = false;
	int placeRequest = 0; // 1: only if the user moved away, 2: always
	MarkerState marker;
	bool running = false;
	bool quit = false;
	bool gazeValid = false;
	QPointF gaze;
	std::string error;

	// ---- session thread only ----
	XrInstance instance = XR_NULL_HANDLE;
	XrSession session = XR_NULL_HANDLE;
	XrSpace viewSpace = XR_NULL_HANDLE, worldSpace = XR_NULL_HANDLE, rawSpace = XR_NULL_HANDLE;
	XrEnvironmentBlendMode blendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
	bool sessionRunning = false;
	ID3D11Device* device = nullptr;
	ID3D11DeviceContext* context = nullptr;
	int64_t format = 0;
	Swapchain panel;
	std::vector<Swapchain> markerChains; // 0-2 reference colours, 3-5 tracker colours, 6 reference label, 7 pivot label
	bool markerFailed = false;
	// The picture on the panel and how many of the swapchain's images still hold an older one. A runtime hands
	// the images out in turn; any image that is not the newest shows an OLD picture whenever the compositor
	// reaches for it (seen in a headset as flicker). So every new picture is written into every image, one a frame.
	QImage current;
	size_t stale = 0;
	bool placed = false;
	Pose panelPose;
	Vec3 headAtPlacement;

	void setError(const std::string& text) {
		std::lock_guard lock(mutex);
		error = text;
	}

	bool check(XrResult result, const char* what) {
		if (XR_SUCCEEDED(result)) return true;
		char text[160];
		char name[XR_MAX_RESULT_STRING_SIZE] = "";
		if (instance == XR_NULL_HANDLE || XR_FAILED(xrResultToString(instance, result, name))) snprintf(name, sizeof(name), "%d", static_cast<int>(result));
		snprintf(text, sizeof(text), "%s failed: %s", what, name);
		setError(text);
		return false;
	}

	bool createSwapchain(Swapchain& chain, int width, int height, bool isStatic) {
		XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
		info.createFlags = isStatic ? XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT : 0;
		info.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
		info.format = format;
		info.sampleCount = 1;
		info.width = static_cast<uint32_t>(width);
		info.height = static_cast<uint32_t>(height);
		info.faceCount = 1;
		info.arraySize = 1;
		info.mipCount = 1;
		if (!check(xrCreateSwapchain(session, &info, &chain.handle), "xrCreateSwapchain")) return false;
		uint32_t count = 0;
		xrEnumerateSwapchainImages(chain.handle, 0, &count, nullptr);
		std::vector<XrSwapchainImageD3D11KHR> images(count, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
		if (count == 0 || !check(xrEnumerateSwapchainImages(chain.handle, count, &count, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())),
		                         "xrEnumerateSwapchainImages"))
			return false;
		for (const auto& i : images) chain.images.push_back(i.texture);
		chain.width = width;
		chain.height = height;
		return true;
	}

	bool fill(Swapchain& chain, const QImage& source) {
		if (chain.handle == XR_NULL_HANDLE) return false;
		const QImage pixels = source.format() == QImage::Format_RGBA8888 ? source : source.convertToFormat(QImage::Format_RGBA8888);
		if (pixels.width() != chain.width || pixels.height() != chain.height) return false;
		uint32_t index = 0;
		XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
		if (XR_FAILED(xrAcquireSwapchainImage(chain.handle, &acquire, &index))) return false;
		XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
		wait.timeout = 1'000'000'000;
		const bool waited = XR_UNQUALIFIED_SUCCESS(xrWaitSwapchainImage(chain.handle, &wait));
		if (waited && index < chain.images.size()) {
			context->UpdateSubresource(chain.images[index], 0, nullptr, pixels.constBits(), static_cast<UINT>(pixels.bytesPerLine()), 0);
			// Send the write to the GPU before the image is released: the compositor reads it from another device.
			// (No waiting for it to finish: that cost 8 ms a frame, and every image gets the newest picture anyway.)
			context->Flush();
		}
		XrSwapchainImageReleaseInfo done{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
		xrReleaseSwapchainImage(chain.handle, &done);
		if (waited) chain.filled = true;
		return waited;
	}

	bool createSession() {
		// ---- instance
		XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
		strcpy_s(create.applicationInfo.applicationName, "OXRMC AutoCal Setup");
		create.applicationInfo.applicationVersion = 1;
		strcpy_s(create.applicationInfo.engineName, "ovrmc-wizard");
		create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
		const char* extensions[] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
		create.enabledExtensionCount = 1;
		create.enabledExtensionNames = extensions;
		const XrResult created = xrCreateInstance(&create, &instance);
		if (XR_FAILED(created)) {
			instance = XR_NULL_HANDLE;
			setError(created == XR_ERROR_RUNTIME_UNAVAILABLE ? "no OpenXR runtime is active" : "the OpenXR runtime could not be started");
			return false;
		}
		// ---- system (fails while the headset is off)
		XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
		systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
		XrSystemId system = XR_NULL_SYSTEM_ID;
		if (XR_FAILED(xrGetSystem(instance, &systemInfo, &system))) {
			setError("no headset found - switch it on and start its software");
			return false;
		}
		// ---- graphics
		PFN_xrGetD3D11GraphicsRequirementsKHR getRequirements = nullptr;
		if (!check(xrGetInstanceProcAddr(instance, "xrGetD3D11GraphicsRequirementsKHR", reinterpret_cast<PFN_xrVoidFunction*>(&getRequirements)),
		           "xrGetD3D11GraphicsRequirementsKHR"))
			return false;
		XrGraphicsRequirementsD3D11KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
		if (!check(getRequirements(instance, system, &requirements), "graphics requirements")) return false;
		IDXGIFactory1* factory = nullptr;
		IDXGIAdapter1* adapter = nullptr;
		if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
			for (UINT i = 0;; ++i) {
				IDXGIAdapter1* candidate = nullptr;
				if (factory->EnumAdapters1(i, &candidate) != S_OK) break;
				DXGI_ADAPTER_DESC1 desc{};
				candidate->GetDesc1(&desc);
				if (std::memcmp(&desc.AdapterLuid, &requirements.adapterLuid, sizeof(LUID)) == 0) {
					adapter = candidate;
					break;
				}
				candidate->Release();
			}
		}
		const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
		const D3D_DRIVER_TYPE driver = adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE;
		D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
		HRESULT hr = D3D11CreateDevice(adapter, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 4, D3D11_SDK_VERSION, &device, &level, &context);
		if (hr == E_INVALIDARG) // a system that does not know 11.1
			hr = D3D11CreateDevice(adapter, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels + 1, 3, D3D11_SDK_VERSION, &device, &level, &context);
		if (adapter) adapter->Release();
		if (factory) factory->Release();
		if (FAILED(hr) || !device || !context || level < requirements.minFeatureLevel) {
			setError("Direct3D 11 could not be started on the headset's graphics adapter");
			return false;
		}
		// ---- session
		XrGraphicsBindingD3D11KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
		binding.device = device;
		XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO};
		sessionInfo.next = &binding;
		sessionInfo.systemId = system;
		if (!check(xrCreateSession(instance, &sessionInfo, &session), "xrCreateSession")) {
			session = XR_NULL_HANDLE;
			return false;
		}
		uint32_t count = 0;
		XrEnvironmentBlendMode modes[8];
		if (XR_SUCCEEDED(xrEnumerateEnvironmentBlendModes(instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 8, &count, modes)) && count > 0)
			blendMode = modes[0];

		// ---- spaces: the same choice as the layer makes (STAGE, else LOCAL), so its poses are ours
		XrReferenceSpaceType base = XR_REFERENCE_SPACE_TYPE_LOCAL;
		XrReferenceSpaceType types[32];
		if (XR_SUCCEEDED(xrEnumerateReferenceSpaces(session, 32, &count, types)))
			for (uint32_t i = 0; i < count && i < 32; ++i)
				if (types[i] == XR_REFERENCE_SPACE_TYPE_STAGE) base = XR_REFERENCE_SPACE_TYPE_STAGE;
		XrReferenceSpaceCreateInfo spaceInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
		spaceInfo.poseInReferenceSpace.orientation.w = 1.0f;
		spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
		if (!check(xrCreateReferenceSpace(session, &spaceInfo, &viewSpace), "view space")) return false;
		spaceInfo.referenceSpaceType = base;
		if (XR_FAILED(xrCreateReferenceSpace(session, &spaceInfo, &worldSpace))) {
			spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
			if (!check(xrCreateReferenceSpace(session, &spaceInfo, &worldSpace), "world space")) return false;
		}
		if (!check(xrCreateReferenceSpace(session, &spaceInfo, &rawSpace), "marker space")) return false;
		// Ask the motion-compensation layer (loaded into this process by the OpenXR loader) to leave the
		// marker space alone. Without the layer there is nothing to leave alone.
		if (const HMODULE layer = GetModuleHandleW(kLayerModule))
			if (const auto setRaw = reinterpret_cast<int (*)(XrSpace)>(GetProcAddress(layer, "OxrmcAutocal_SetSpaceRaw"))) setRaw(rawSpace);

		// ---- swapchain format: 8-bit RGBA, sRGB if there is one (the widget's pixels are sRGB)
		xrEnumerateSwapchainFormats(session, 0, &count, nullptr);
		std::vector<int64_t> formats(count);
		if (count == 0 || !check(xrEnumerateSwapchainFormats(session, count, &count, formats.data()), "swapchain formats")) return false;
		format = 0;
		for (const int64_t wanted : {static_cast<int64_t>(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB), static_cast<int64_t>(DXGI_FORMAT_R8G8B8A8_UNORM)}) {
			for (const int64_t f : formats)
				if (f == wanted && format == 0) format = f;
		}
		if (format == 0) {
			setError("the runtime offers no 8-bit RGBA swapchain format");
			return false;
		}
		if (!createSwapchain(panel, pixelWidth, pixelHeight, false)) return false;
		setError("");
		return true;
	}

	void destroySwapchain(Swapchain& chain) {
		if (chain.handle != XR_NULL_HANDLE) xrDestroySwapchain(chain.handle);
		chain = Swapchain{};
	}

	void destroyAll() {
		if (session != XR_NULL_HANDLE) {
			destroySwapchain(panel);
			for (Swapchain& chain : markerChains) destroySwapchain(chain);
			markerChains.clear();
			for (XrSpace* space : {&viewSpace, &worldSpace, &rawSpace}) {
				if (*space != XR_NULL_HANDLE) xrDestroySpace(*space);
				*space = XR_NULL_HANDLE;
			}
			xrDestroySession(session);
		}
		session = XR_NULL_HANDLE;
		panel = Swapchain{};
		if (instance != XR_NULL_HANDLE) xrDestroyInstance(instance);
		instance = XR_NULL_HANDLE;
		release(context);
		release(device);
		current = QImage();
		stale = 0;
		sessionRunning = false;
		placed = false;
		markerFailed = false;
		std::lock_guard lock(mutex);
		running = false;
		gazeValid = false;
		imageDirty = !image.isNull(); // a new session needs the picture again
	}

	void pollEvents() {
		XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
		while (xrPollEvent(instance, &event) == XR_SUCCESS) {
			if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
				const auto* changed = reinterpret_cast<const XrEventDataSessionStateChanged*>(&event);
				if (changed->session == session) {
					switch (changed->state) {
					case XR_SESSION_STATE_READY: {
						XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
						begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
						sessionRunning = XR_SUCCEEDED(xrBeginSession(session, &begin));
						break;
					}
					case XR_SESSION_STATE_STOPPING:
						xrEndSession(session);
						sessionRunning = false;
						break;
					case XR_SESSION_STATE_EXITING:
					case XR_SESSION_STATE_LOSS_PENDING: {
						sessionRunning = false;
						std::lock_guard lock(mutex);
						quit = true;
						break;
					}
					default: break;
					}
				}
			} else if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
				sessionRunning = false;
				std::lock_guard lock(mutex);
				quit = true;
			}
			event = {XR_TYPE_EVENT_DATA_BUFFER};
		}
		std::lock_guard lock(mutex);
		running = sessionRunning;
	}

	// Puts the panel in front of where the headset looks (heading only, upright), like the SteamVR overlay.
	void placePanel(const Pose& head, bool force) {
		const Vec3 forward = rotate(head.q, {0, 0, -1});
		double yaw;
		if (std::sqrt(forward.x * forward.x + forward.z * forward.z) > 0.3) {
			yaw = std::atan2(-forward.x, -forward.z);
		} else { // looking almost straight up or down: use the right vector
			const Vec3 right = rotate(head.q, {1, 0, 0});
			if (std::sqrt(right.x * right.x + right.z * right.z) < 0.3) return;
			yaw = std::atan2(-right.z, right.x);
		}
		const double fx = -std::sin(yaw), fz = -std::cos(yaw);
		if (!force && placed) {
			const double moved = length(head.p - headAtPlacement);
			const double px = panelPose.p.x - head.p.x, pz = panelPose.p.z - head.p.z;
			const double distance = std::sqrt(px * px + pz * pz);
			const double cosAngle = distance > 1e-3 ? (px * fx + pz * fz) / distance : 1.0;
			if (moved < 0.25 && cosAngle > std::cos(25.0 * kDegToRad)) return; // still comfortably in view
		}
		panelPose.p = {head.p.x + fx * kDistanceMeters, head.p.y - 0.08, head.p.z + fz * kDistanceMeters};
		panelPose.q = fromAxisAngle({0, 1, 0}, yaw); // +Z (the visible side) back at the user, +X to their right
		headAtPlacement = head.p;
		placed = true;
	}

	bool createMarkerChains() {
		if (!markerChains.empty()) return true;
		if (markerFailed) return false;
		const QColor colours[6] = {QColor(0xff, 0x40, 0x40), QColor(0x40, 0xe0, 0x60), QColor(0x40, 0x80, 0xff),  // reference: right, up, forward
		                           QColor(0x30, 0xe0, 0xe0), QColor(0xe0, 0x40, 0xe0), QColor(0xe0, 0xd0, 0x30)}; // rig now
		std::vector<QImage> textures;
		for (const QColor& c : colours) textures.push_back(axisTexture(c));
		textures.push_back(labelTexture(QColor(0xec, 0xee, 0xf1), QStringLiteral("reference")));
		textures.push_back(labelTexture(QColor(0xf2, 0xc0, 0x30), QStringLiteral("pivot")));
		markerChains.resize(textures.size());
		bool ok = true;
		for (size_t i = 0; i < textures.size() && ok; ++i)
			ok = createSwapchain(markerChains[i], textures[i].width(), textures[i].height(), true) && fill(markerChains[i], textures[i]);
		if (!ok) {
			for (Swapchain& chain : markerChains) destroySwapchain(chain);
			markerChains.clear();
			markerFailed = true;
		}
		return ok;
	}

	static XrCompositionLayerQuad quad(XrSpace space, const Swapchain& chain, const Pose& pose, float width, bool alpha) {
		XrCompositionLayerQuad layer{XR_TYPE_COMPOSITION_LAYER_QUAD};
		layer.layerFlags = alpha ? (XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT | XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT) : 0;
		layer.space = space;
		layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
		layer.subImage.swapchain = chain.handle;
		layer.subImage.imageRect = {{0, 0}, {chain.width, chain.height}};
		layer.subImage.imageArrayIndex = 0;
		layer.pose = toXr(pose);
		layer.size = {width, width * static_cast<float>(chain.height) / static_cast<float>(chain.width)};
		return layer;
	}

	void frame() {
		XrFrameState state{XR_TYPE_FRAME_STATE};
		if (XR_FAILED(xrWaitFrame(session, nullptr, &state))) {
			Sleep(20);
			return;
		}
		if (XR_FAILED(xrBeginFrame(session, nullptr))) return;

		QImage picture;
		bool show;
		int request;
		MarkerState mark;
		{
			std::lock_guard lock(mutex);
			if (imageDirty) picture = image;
			imageDirty = false;
			show = visible;
			request = placeRequest;
			placeRequest = 0;
			mark = marker;
		}

		// Where the headset is in the panel's space: for the placement and the gaze point.
		Pose head;
		bool haveHead = false;
		XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
		constexpr XrSpaceLocationFlags valid = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
		if (XR_SUCCEEDED(xrLocateSpace(viewSpace, worldSpace, state.predictedDisplayTime, &location)) && (location.locationFlags & valid) == valid) {
			head = fromXr(location.pose);
			haveHead = true;
		}
		if (haveHead && show && (request != 0 || !placed)) placePanel(head, request == 2 || !placed);
		else if (request != 0) {
			std::lock_guard lock(mutex);
			if (placeRequest < request) placeRequest = request; // no head pose yet: keep the wish
		}
		if (!picture.isNull()) {
			current = picture;
			stale = panel.images.size();
		}
		if (stale > 0 && !current.isNull() && fill(panel, current)) --stale;

		std::vector<XrCompositionLayerQuad> quads;
		quads.reserve(16);
		// (Also when the runtime says shouldRender = false: dropping the layers for single frames would blink.)
		{
			if (show && placed && panel.filled) quads.push_back(quad(worldSpace, panel, panelPose, kWidthMeters, false));
			if (mark.show && createMarkerChains()) {
				const bool reference = mark.haveReference, tracker = mark.haveTracker;
				for (size_t i = 0; i < 6; ++i) {
					const AxisQuad& axis = kTriadQuads[i];
					if (reference)
						quads.push_back(quad(rawSpace, markerChains[static_cast<size_t>(axis.axis)],
						                     fromMat34(axisQuad(mark.reference, axis.direction, axis.up, kAxisLength)), kAxisLength, false));
					if (tracker)
						quads.push_back(quad(rawSpace, markerChains[3 + static_cast<size_t>(axis.axis)],
						                     fromMat34(axisQuad(mark.tracker, axis.direction, axis.up, kTrackerAxisLength)), kTrackerAxisLength, false));
				}
				// The reference label sits a little below its point so it does not hide the axes; labels face the user.
				if (reference)
					quads.push_back(quad(rawSpace, markerChains[6], fromMat34(billboard(mark.reference.p + Vec3{0, -0.09, 0}, mark.eye)), kLabelWidth, true));
				if (mark.havePivot) quads.push_back(quad(rawSpace, markerChains[7], fromMat34(billboard(mark.pivot, mark.eye)), kLabelWidth, true));
			}
		}
		std::vector<const XrCompositionLayerBaseHeader*> layers;
		for (const XrCompositionLayerQuad& q : quads) layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&q));
		XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
		end.displayTime = state.predictedDisplayTime;
		end.environmentBlendMode = blendMode;
		end.layerCount = static_cast<uint32_t>(layers.size());
		end.layers = layers.empty() ? nullptr : layers.data();
		xrEndFrame(session, &end);

		// Gaze: the headset's forward ray against the panel.
		bool hit = false;
		QPointF point;
		if (haveHead && show && placed) {
			const Vec3 direction = rotate(head.q, {0, 0, -1});
			const Vec3 normal = rotate(panelPose.q, {0, 0, 1});
			const double facing = dot(direction, normal);
			if (facing < -1e-6) {
				const double t = dot(panelPose.p - head.p, normal) / facing;
				if (t > 0) {
					const Vec3 local = rotate(conj(panelPose.q), head.p + direction * t - panelPose.p);
					const double heightMeters = static_cast<double>(kWidthMeters) * pixelHeight / pixelWidth;
					const double u = local.x / kWidthMeters + 0.5, v = 0.5 - local.y / heightMeters;
					if (u >= 0 && u <= 1 && v >= 0 && v <= 1) {
						hit = true;
						point = QPointF(u * pixelWidth, v * pixelHeight);
					}
				}
			}
		}
		std::lock_guard lock(mutex);
		gazeValid = hit;
		gaze = point;
	}

	void run() {
		SetThreadDescription(GetCurrentThread(), L"OXRMC wizard session");
		while (!stop.load()) {
			if (session == XR_NULL_HANDLE) {
				if (!createSession()) {
					destroyAll();
					for (int i = 0; i < 20 && !stop.load(); ++i) Sleep(100); // the headset may be switched on later
					continue;
				}
			}
			pollEvents();
			{
				std::lock_guard lock(mutex);
				if (quit) break;
			}
			if (!sessionRunning) {
				Sleep(50);
				continue;
			}
			frame();
		}
		destroyAll();
	}
};

XrOverlay::XrOverlay() : d_(std::make_unique<Impl>()) {}
XrOverlay::~XrOverlay() { shutdown(); }

bool XrOverlay::init(int pixelWidth, int pixelHeight, std::string* error) {
	if (d_->started) return true;
	if (pixelWidth <= 0 || pixelHeight <= 0) {
		if (error) *error = "invalid panel size";
		return false;
	}
	d_->pixelWidth = pixelWidth;
	d_->pixelHeight = pixelHeight;
	d_->stop = false;
	d_->started = true;
	d_->thread = std::thread([impl = d_.get()] {
		try {
			impl->run();
		} catch (...) {
			impl->setError("the OpenXR session thread stopped unexpectedly");
		}
	});
	return true;
}

void XrOverlay::shutdown() {
	if (!d_->started) return;
	d_->stop = true;
	if (d_->thread.joinable()) d_->thread.join();
	d_->started = false;
}

bool XrOverlay::sessionRunning() const {
	std::lock_guard lock(d_->mutex);
	return d_->running;
}

std::string XrOverlay::lastError() const {
	std::lock_guard lock(d_->mutex);
	return d_->error;
}

void XrOverlay::setFloatingVisible(bool visible) {
	std::lock_guard lock(d_->mutex);
	if (visible && !d_->visible) d_->placeRequest = 2; // appears in front of the user
	d_->visible = visible;
}

bool XrOverlay::floatingVisible() const {
	std::lock_guard lock(d_->mutex);
	return d_->visible;
}

bool XrOverlay::place(bool force) {
	std::lock_guard lock(d_->mutex);
	const int request = force ? 2 : 1;
	if (d_->placeRequest < request) d_->placeRequest = request;
	return true;
}

bool XrOverlay::needsUpload() const {
	std::lock_guard lock(d_->mutex);
	return d_->image.isNull();
}

void XrOverlay::upload(const QImage& image) {
	QImage copy = image.convertToFormat(QImage::Format_RGBA8888);
	copy.detach();
	std::lock_guard lock(d_->mutex);
	d_->image = std::move(copy);
	d_->imageDirty = true;
}

HeadsetSurface::Frame XrOverlay::poll(QWidget*) {
	Frame frame;
	std::lock_guard lock(d_->mutex);
	frame.quit = d_->quit;
	frame.gazeValid = d_->gazeValid;
	frame.gaze = d_->gaze;
	return frame;
}

void XrOverlay::setMarker(const MarkerState& state) {
	std::lock_guard lock(d_->mutex);
	d_->marker = state;
}

} // namespace ovrmc::wizard
