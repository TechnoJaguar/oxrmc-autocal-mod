#include "vr_overlay.h"

#include <QApplication>
#include <QEnterEvent>
#include <QMouseEvent>
#include <QPainter>

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <tlhelp32.h>

#include <cmath>
#include <cstring>

#include <openvr.h>

namespace ovrmc::wizard {
namespace {

constexpr double kPiD = 3.14159265358979323846;
// The floating panel and the headset pose used to place it / to compute the gaze are both in this
// universe. (Mixing universes would shift the panel by the chaperone calibration offset.)
constexpr vr::ETrackingUniverseOrigin kPanelUniverse = vr::TrackingUniverseStanding;
// The marker shows poses published by the DRIVER (Status.reference, autocal.cor, pivotWorld, hmd).
// Those are the poses the headset's driver submits to vrserver, i.e. the raw driver universe.
// ASSUMPTION (true for the lighthouse driver; UNVERIFIED for other headsets / when several drivers
// with different raw universes are mixed): TrackingUniverseRawAndUncalibrated is that space.
constexpr vr::ETrackingUniverseOrigin kMarkerUniverse = vr::TrackingUniverseRawAndUncalibrated;

constexpr float kAxisLength = 0.25f, kTrackerAxisLength = 0.18f, kLabelWidth = 0.12f;

double monotonicSeconds() { return static_cast<double>(GetTickCount64()) * 0.001; }

bool hmdPose(vr::HmdMatrix34_t& out) {
	vr::IVRSystem* system = vr::VRSystem();
	if (!system) return false;
	vr::TrackedDevicePose_t pose[1];
	system->GetDeviceToAbsoluteTrackingPose(kPanelUniverse, 0.0f, pose, 1);
	if (!pose[0].bPoseIsValid) return false;
	out = pose[0].mDeviceToAbsoluteTracking;
	return true;
}

vr::HmdMatrix34_t toVr(const Mat34& m) {
	vr::HmdMatrix34_t out;
	for (int r = 0; r < 3; ++r)
		for (int c = 0; c < 4; ++c) out.m[r][c] = m[static_cast<size_t>(r)][static_cast<size_t>(c)];
	return out;
}

bool differs(const Mat34& a, const Mat34& b) {
	for (size_t r = 0; r < 3; ++r)
		for (size_t c = 0; c < 4; ++c)
			if (std::fabs(a[r][c] - b[r][c]) > (c == 3 ? 0.0005f : 0.001f)) return true; // 0.5 mm / ~0.06 degrees
	return false;
}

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

} // namespace

QImage makeDashboardIcon() {
	QImage image(256, 256, QImage::Format_ARGB32);
	image.fill(Qt::transparent);
	QPainter p(&image);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(0x1c, 0x21, 0x29));
	p.drawRoundedRect(QRectF(8, 8, 240, 240), 48, 48);
	// a tilted "platform" over its pivot
	p.setPen(QPen(QColor(0x4d, 0xa3, 0xff), 18, Qt::SolidLine, Qt::RoundCap));
	p.drawLine(QPointF(56, 118), QPointF(200, 86));
	p.setPen(QPen(QColor(0xec, 0xee, 0xf1), 12, Qt::SolidLine, Qt::RoundCap));
	p.drawLine(QPointF(128, 104), QPointF(128, 178));
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(0xf2, 0xb8, 0x4b));
	p.drawEllipse(QPointF(128, 186), 20, 20);
	return image;
}

bool VrOverlay::steamVrRunning() {
	const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot == INVALID_HANDLE_VALUE) return false;
	PROCESSENTRY32W entry{};
	entry.dwSize = sizeof(entry);
	bool found = false;
	if (Process32FirstW(snapshot, &entry)) {
		do {
			if (_wcsicmp(entry.szExeFile, L"vrserver.exe") == 0) {
				found = true;
				break;
			}
		} while (Process32NextW(snapshot, &entry));
	}
	CloseHandle(snapshot);
	return found;
}

bool VrOverlay::init(int pixelWidth, int pixelHeight, bool dashboard, const QString& iconPath, std::string* error) {
	if (!steamVrRunning()) {
		if (error) *error = "SteamVR is not running";
		return false;
	}
	vr::EVRInitError initError = vr::VRInitError_None;
	vr::VR_Init(&initError, vr::VRApplication_Overlay);
	if (initError != vr::VRInitError_None) {
		if (error) *error = vr::VR_GetVRInitErrorAsEnglishDescription(initError);
		return false;
	}
	initialised_ = true;
	pixelWidth_ = pixelWidth;
	pixelHeight_ = pixelHeight;
	vr::IVROverlay* overlay = vr::VROverlay();
	if (!overlay) {
		if (error) *error = "IVROverlay is not available";
		shutdown();
		return false;
	}
	initGpu();
	if (!dashboard) return true;

	// ---- dashboard tab (UNVERIFIED in a headset). A failure here is not fatal: the floating panel still works.
	vr::VROverlayHandle_t main = vr::k_ulOverlayHandleInvalid, thumbnail = vr::k_ulOverlayHandleInvalid;
	const vr::EVROverlayError created = overlay->CreateDashboardOverlay("ovrmc.dashboard", "Motion Compensation", &main, &thumbnail);
	if (created != vr::VROverlayError_None) {
		if (error) *error = std::string("CreateDashboardOverlay failed: ") + overlay->GetOverlayErrorNameFromEnum(created);
		return true;
	}
	dashboard_ = main;
	thumbnail_ = thumbnail;
	overlay->SetOverlayWidthInMeters(main, kDashboardWidthMeters);
	overlay->SetOverlayInputMethod(main, vr::VROverlayInputMethod_Mouse);
	const vr::HmdVector2_t scale = {{static_cast<float>(pixelWidth), static_cast<float>(pixelHeight)}};
	overlay->SetOverlayMouseScale(main, &scale);
	if (thumbnail != vr::k_ulOverlayHandleInvalid && !iconPath.isEmpty()) {
		// SetOverlayFromFile wants an absolute path; forward slashes are accepted.
		const QByteArray path = iconPath.toUtf8();
		if (overlay->SetOverlayFromFile(thumbnail, path.constData()) != vr::VROverlayError_None) {
			QImage icon = makeDashboardIcon().convertToFormat(QImage::Format_RGBA8888);
			overlay->SetOverlayRaw(thumbnail, icon.bits(), static_cast<uint32_t>(icon.width()), static_cast<uint32_t>(icon.height()), 4);
		}
	}
	dashboardShown_ = overlay->IsOverlayVisible(main);
	return true;
}

void VrOverlay::shutdown() {
	if (initialised_ && vr::VROverlay()) {
		vr::IVROverlay* overlay = vr::VROverlay();
		for (MarkerOverlay& m : marker_)
			if (m.handle) overlay->DestroyOverlay(m.handle);
		if (floating_) overlay->DestroyOverlay(floating_);
		if (dashboard_) overlay->DestroyOverlay(dashboard_); // also removes the thumbnail
	}
	marker_.clear();
	releaseGpu();
	floating_ = dashboard_ = thumbnail_ = 0;
	floatingShown_ = dashboardShown_ = false;
	if (initialised_) vr::VR_Shutdown();
	initialised_ = false;
	placed_ = false;
}

void VrOverlay::setFloatingVisible(bool visible) {
	if (!initialised_ || visible == floatingShown_) return;
	vr::IVROverlay* overlay = vr::VROverlay();
	if (visible && !floating_) {
		vr::VROverlayHandle_t handle = vr::k_ulOverlayHandleInvalid;
		if (overlay->CreateOverlay("ovrmc.setup_wizard", "Motion Compensation Setup", &handle) != vr::VROverlayError_None) return;
		floating_ = handle;
		overlay->SetOverlayWidthInMeters(handle, kWidthMeters);
		overlay->SetOverlayInputMethod(handle, vr::VROverlayInputMethod_Mouse);
		const vr::HmdVector2_t scale = {{static_cast<float>(pixelWidth_), static_cast<float>(pixelHeight_)}};
		overlay->SetOverlayMouseScale(handle, &scale);
		// Not a dashboard overlay: ask for the laser pointer whenever the panel is visible.
		overlay->SetOverlayFlag(handle, vr::VROverlayFlags_MakeOverlaysInteractiveIfVisible, true);
		overlay->SetOverlayAlpha(handle, 1.0f);
	}
	if (!floating_) return;
	if (visible) {
		place(true);
		lastFloating_ = QImage(); // force a fresh upload
		floatingShown_ = overlay->ShowOverlay(floating_) == vr::VROverlayError_None;
	} else {
		overlay->HideOverlay(floating_);
		floatingShown_ = false;
		hover(nullptr);
	}
}

bool VrOverlay::place(bool force) {
	if (!floating_) return false;
	vr::HmdMatrix34_t head;
	if (!hmdPose(head)) return false;
	const double hx = head.m[0][3], hy = head.m[1][3], hz = head.m[2][3];
	// Heading = azimuth of the headset's forward vector (-Z, i.e. minus column 2). This is exact whatever
	// the head's pitch and roll. (Taking it from the right vector instead is off by atan(tan(roll) * sin(pitch)):
	// 1.7 degrees = 4 cm sideways at 1.3 m for 5 degrees of roll while looking 20 degrees down.)
	// For a rotation of `yaw` about +Y: forward = (-sin yaw, 0, -cos yaw), right = (cos yaw, 0, -sin yaw).
	double fx = -head.m[0][2], fz = -head.m[2][2];
	double flat = std::sqrt(fx * fx + fz * fz);
	double yaw;
	if (flat > 0.3) {
		yaw = std::atan2(-fx, -fz);
	} else { // looking almost straight up or down: fall back to the right vector
		const double rx = head.m[0][0], rz = head.m[2][0];
		if (std::sqrt(rx * rx + rz * rz) < 0.3) return false;
		yaw = std::atan2(-rz, rx);
	}
	fx = -std::sin(yaw);
	fz = -std::cos(yaw);

	if (!force && placed_) {
		const double dx = hx - headAtPlacement_[0], dy = hy - headAtPlacement_[1], dz = hz - headAtPlacement_[2];
		const double moved = std::sqrt(dx * dx + dy * dy + dz * dz);
		const double px = position_[0] - hx, pz = position_[2] - hz;
		const double distance = std::sqrt(px * px + pz * pz);
		const double cosAngle = distance > 1e-3 ? (px * fx + pz * fz) / distance : 1.0;
		if (moved < 0.25 && cosAngle > std::cos(25.0 * kPiD / 180.0)) return false; // still comfortably in view
	}

	yaw_ = yaw;
	position_[0] = hx + fx * kDistanceMeters;
	position_[1] = hy - 0.08; // slightly below eye level
	position_[2] = hz + fz * kDistanceMeters;
	headAtPlacement_[0] = hx;
	headAtPlacement_[1] = hy;
	headAtPlacement_[2] = hz;
	placed_ = true;

	const float c = static_cast<float>(std::cos(yaw)), s = static_cast<float>(std::sin(yaw));
	vr::HmdMatrix34_t m{};
	m.m[0][0] = c;  m.m[0][1] = 0; m.m[0][2] = s;  m.m[0][3] = static_cast<float>(position_[0]);
	m.m[1][0] = 0;  m.m[1][1] = 1; m.m[1][2] = 0;  m.m[1][3] = static_cast<float>(position_[1]);
	m.m[2][0] = -s; m.m[2][1] = 0; m.m[2][2] = c;  m.m[2][3] = static_cast<float>(position_[2]);
	// The panel's +Z (its visible side) now points back at the user, its +X to the user's right.
	return vr::VROverlay()->SetOverlayTransformAbsolute(floating_, kPanelUniverse, &m) == vr::VROverlayError_None;
}

void VrOverlay::upload(const QImage& image) {
	if (!initialised_ || image.isNull() || image.format() != QImage::Format_RGBA8888) return;
	vr::IVROverlay* overlay = vr::VROverlay();
	(void)overlay;
	if (floatingShown_ && image != lastFloating_) {
		lastFloating_ = image;
		uploadTo(floating_, floatingGpu_, lastFloating_);
	}
	if (dashboardShown_ && image != lastDashboard_) {
		lastDashboard_ = image;
		uploadTo(dashboard_, dashboardGpu_, lastDashboard_);
	}
}

void VrOverlay::initGpu() {
	// The texture has to live on the GPU the headset is connected to.
	int32_t adapterIndex = -1;
	if (vr::IVRSystem* system = vr::VRSystem()) system->GetDXGIOutputInfo(&adapterIndex);
	IDXGIAdapter1* adapter = nullptr;
	if (adapterIndex >= 0) {
		IDXGIFactory1* factory = nullptr;
		if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
			if (FAILED(factory->EnumAdapters1(static_cast<UINT>(adapterIndex), &adapter))) adapter = nullptr;
			factory->Release();
		}
	}
	const HRESULT hr = D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
	                                     D3D11_SDK_VERSION, &device_, nullptr, &context_);
	if (adapter) adapter->Release();
	if (FAILED(hr)) {
		device_ = nullptr;
		context_ = nullptr;
	}
}

void VrOverlay::releaseGpu() {
	for (GpuSurface* s : {&floatingGpu_, &dashboardGpu_}) {
		for (ID3D11Texture2D*& t : s->texture)
			if (t) {
				t->Release();
				t = nullptr;
			}
		s->width = s->height = 0;
	}
	if (context_) context_->Release();
	if (device_) device_->Release();
	context_ = nullptr;
	device_ = nullptr;
}

void VrOverlay::uploadTo(unsigned long long handle, GpuSurface& surface, const QImage& image) {
	vr::IVROverlay* overlay = vr::VROverlay();
	const UINT w = static_cast<UINT>(image.width()), h = static_cast<UINT>(image.height());
	if (device_ && (surface.width != image.width() || surface.height != image.height())) {
		for (ID3D11Texture2D*& t : surface.texture) {
			if (t) t->Release();
			t = nullptr;
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = w;
			desc.Height = h;
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; // byte order of QImage::Format_RGBA8888
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
			desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
			if (FAILED(device_->CreateTexture2D(&desc, nullptr, &t))) t = nullptr;
		}
		surface.width = image.width();
		surface.height = image.height();
	}
	ID3D11Texture2D* texture = device_ ? surface.texture[surface.next] : nullptr;
	if (texture) {
		// QImage rows of RGBA8888 are 4 * width bytes without padding.
		context_->UpdateSubresource(texture, 0, nullptr, image.constBits(), w * 4, 0);
		context_->Flush();
		vr::Texture_t tex{texture, vr::TextureType_DirectX, vr::ColorSpace_Auto};
		if (overlay->SetOverlayTexture(handle, &tex) == vr::VROverlayError_None) {
			surface.next ^= 1;
			return;
		}
		releaseGpu(); // SteamVR did not take it: use the raw path from now on
	}
	overlay->SetOverlayRaw(handle, const_cast<uchar*>(image.constBits()), w, h, 4);
}

void VrOverlay::hover(QWidget* widget) {
	if (widget == hoverWidget_) return;
	if (hoverWidget_) {
		hoverWidget_->setAttribute(Qt::WA_UnderMouse, false);
		QEvent leave(QEvent::Leave);
		QApplication::sendEvent(hoverWidget_, &leave);
		if (hoverWidget_) hoverWidget_->update();
	}
	hoverWidget_ = widget;
	if (widget) {
		widget->setAttribute(Qt::WA_UnderMouse, true);
		const QPointF centre = widget->rect().center();
		QEnterEvent enter(centre, centre, widget->mapToGlobal(centre));
		QApplication::sendEvent(widget, &enter);
		widget->update();
	}
}

void VrOverlay::sendMouse(QWidget* target, int type, const QPointF& position, bool leftDown) {
	QWidget* under = target->childAt(position.toPoint());
	if (!under) under = target;
	QWidget* receiver = under;
	const auto eventType = static_cast<QEvent::Type>(type);
	if (eventType == QEvent::MouseButtonPress) pressWidget_ = under;
	else if (pressWidget_) receiver = pressWidget_; // moves and the release go to the widget that was pressed
	hover(under);
	const QPointF local = receiver->mapFrom(target, position.toPoint());
	const Qt::MouseButton button = eventType == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
	QMouseEvent event(eventType, local, target->mapToGlobal(position), button, leftDown ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
	QApplication::sendEvent(receiver, &event);
	if (eventType == QEvent::MouseButtonRelease) pressWidget_ = nullptr;
}

void VrOverlay::handleEvent(QWidget* target, unsigned long long source, const void* data, Frame& frame) {
	const vr::VREvent_t& event = *static_cast<const vr::VREvent_t*>(data);
	switch (event.eventType) {
	case vr::VREvent_MouseMove:
	case vr::VREvent_MouseButtonDown:
	case vr::VREvent_MouseButtonUp: {
		// Overlay mouse coordinates have their origin at the bottom left; Qt's is at the top left.
		const QPointF position(event.data.mouse.x, pixelHeight_ - event.data.mouse.y);
		if (event.eventType == vr::VREvent_MouseMove) {
			sendMouse(target, QEvent::MouseMove, position, leftDown_);
		} else if (event.data.mouse.button == vr::VRMouseButton_Left) {
			leftDown_ = event.eventType == vr::VREvent_MouseButtonDown;
			sendMouse(target, leftDown_ ? QEvent::MouseButtonPress : QEvent::MouseButtonRelease, position, leftDown_);
		}
		break;
	}
	case vr::VREvent_FocusLeave: hover(nullptr); break;
	case vr::VREvent_OverlayShown:
		if (source == dashboard_) {
			dashboardShown_ = true;
			lastDashboard_ = QImage(); // upload afresh: the tab may never have had a picture yet
		}
		break;
	case vr::VREvent_OverlayHidden:
		if (source == dashboard_) {
			dashboardShown_ = false;
			hover(nullptr);
		}
		break;
	case vr::VREvent_Quit: frame.quit = true; break;
	default: break;
	}
}

VrOverlay::Frame VrOverlay::poll(QWidget* target) {
	Frame frame;
	if (!initialised_) return frame;
	vr::IVROverlay* overlay = vr::VROverlay();
	vr::VREvent_t event;

	if (vr::IVRSystem* system = vr::VRSystem()) {
		while (system->PollNextEvent(&event, sizeof(event))) {
			if (event.eventType == vr::VREvent_Quit) {
				system->AcknowledgeQuit_Exiting();
				frame.quit = true;
			} else if (event.eventType == vr::VREvent_DashboardDeactivated) {
				dashboardShown_ = false; // the whole dashboard was closed
			}
		}
	}
	if (dashboard_)
		while (overlay->PollNextOverlayEvent(dashboard_, &event, sizeof(event))) handleEvent(target, dashboard_, &event, frame);
	if (floating_)
		while (overlay->PollNextOverlayEvent(floating_, &event, sizeof(event))) handleEvent(target, floating_, &event, frame);

	// Shown / hidden events can be missed (e.g. the tab was already open when we started): resynchronise once a second.
	const double now = monotonicSeconds();
	if (dashboard_ && now - lastVisibilityCheck_ > 1.0) {
		lastVisibilityCheck_ = now;
		const bool visible = overlay->IsOverlayVisible(dashboard_);
		if (visible && !dashboardShown_) lastDashboard_ = QImage();
		dashboardShown_ = visible;
	}

	// Gaze: intersect the headset's forward ray with the floating panel.
	vr::HmdMatrix34_t head;
	if (floatingShown_ && placed_ && hmdPose(head)) {
		vr::VROverlayIntersectionParams_t params{};
		params.eOrigin = kPanelUniverse;
		params.vSource = {{head.m[0][3], head.m[1][3], head.m[2][3]}};
		params.vDirection = {{-head.m[0][2], -head.m[1][2], -head.m[2][2]}};
		vr::VROverlayIntersectionResults_t hit{};
		if (overlay->ComputeOverlayIntersection(floating_, &params, &hit)) {
			// Convert the 3D hit point into panel pixels with the transform we set ourselves (this avoids
			// depending on the UV origin convention): local = Ry(yaw)^T * (point - position).
			const double dx = hit.vPoint.v[0] - position_[0], dy = hit.vPoint.v[1] - position_[1], dz = hit.vPoint.v[2] - position_[2];
			const double c = std::cos(yaw_), s = std::sin(yaw_);
			const double localX = c * dx - s * dz;
			const double heightMeters = static_cast<double>(kWidthMeters) * pixelHeight_ / pixelWidth_;
			const double u = localX / kWidthMeters + 0.5, v = 0.5 - dy / heightMeters;
			if (u >= 0 && u <= 1 && v >= 0 && v <= 1) {
				frame.gazeValid = true;
				frame.gaze = QPointF(u * pixelWidth_, v * pixelHeight_);
			}
		}
	}
	return frame;
}

// ---------------------------------------------------------------- pivot marker (UNVERIFIED in a headset)

bool VrOverlay::createMarkerOverlays() {
	if (!marker_.empty()) return true;
	if (markerFailed_) return false;
	vr::IVROverlay* overlay = vr::VROverlay();
	const QColor reference[3] = {QColor(0xff, 0x40, 0x40), QColor(0x40, 0xe0, 0x60), QColor(0x40, 0x80, 0xff)}; // right, up, forward
	const QColor tracker[3] = {QColor(0x30, 0xe0, 0xe0), QColor(0xe0, 0x40, 0xe0), QColor(0xe0, 0xd0, 0x30)};
	auto create = [&](size_t index, const QImage& texture, float width) {
		const std::string key = "ovrmc.marker." + std::to_string(index);
		vr::VROverlayHandle_t handle = vr::k_ulOverlayHandleInvalid;
		if (overlay->CreateOverlay(key.c_str(), key.c_str(), &handle) != vr::VROverlayError_None) return false;
		MarkerOverlay m;
		m.handle = handle;
		marker_.push_back(m);
		overlay->SetOverlayWidthInMeters(handle, width);
		overlay->SetOverlayInputMethod(handle, vr::VROverlayInputMethod_None);
		QImage copy = texture;
		overlay->SetOverlayRaw(handle, copy.bits(), static_cast<uint32_t>(copy.width()), static_cast<uint32_t>(copy.height()), 4);
		return true;
	};
	bool ok = true;
	for (size_t i = 0; i < 6 && ok; ++i) ok = create(i, axisTexture(reference[kTriadQuads[i].axis]), kAxisLength);
	for (size_t i = 0; i < 6 && ok; ++i) ok = create(6 + i, axisTexture(tracker[kTriadQuads[i].axis]), kTrackerAxisLength);
	ok = ok && create(12, labelTexture(QColor(0xec, 0xee, 0xf1), QStringLiteral("reference")), kLabelWidth);
	ok = ok && create(13, labelTexture(QColor(0xf2, 0xc0, 0x30), QStringLiteral("pivot")), kLabelWidth);
	if (!ok) {
		for (MarkerOverlay& m : marker_) overlay->DestroyOverlay(m.handle);
		marker_.clear();
		markerFailed_ = true;
	}
	return ok;
}

void VrOverlay::putMarker(size_t index, bool show, const Mat34& transform) {
	MarkerOverlay& m = marker_[index];
	vr::IVROverlay* overlay = vr::VROverlay();
	if (show && (!m.shown || differs(transform, m.last))) {
		const vr::HmdMatrix34_t matrix = toVr(transform);
		overlay->SetOverlayTransformAbsolute(m.handle, kMarkerUniverse, &matrix);
		m.last = transform;
	}
	if (show != m.shown) {
		if (show) overlay->ShowOverlay(m.handle);
		else overlay->HideOverlay(m.handle);
		m.shown = show;
	}
}

void VrOverlay::setMarker(const MarkerState& state) {
	if (!initialised_) return;
	if (!state.show && marker_.empty()) return; // never needed so far: create nothing
	if (!createMarkerOverlays()) return;
	const bool reference = state.show && state.haveReference, tracker = state.show && state.haveTracker;
	for (size_t i = 0; i < 6; ++i) {
		const AxisQuad& quad = kTriadQuads[i];
		putMarker(i, reference, reference ? axisQuad(state.reference, quad.direction, quad.up, kAxisLength) : Mat34{});
		putMarker(6 + i, tracker, tracker ? axisQuad(state.tracker, quad.direction, quad.up, kTrackerAxisLength) : Mat34{});
	}
	// The reference label sits a little below its point so it does not hide the axes; labels face the user.
	putMarker(12, reference, reference ? billboard(state.reference.p + Vec3{0, -0.09, 0}, state.eye) : Mat34{});
	const bool pivot = state.show && state.havePivot;
	putMarker(13, pivot, pivot ? billboard(state.pivot, state.eye) : Mat34{});
}

} // namespace ovrmc::wizard
