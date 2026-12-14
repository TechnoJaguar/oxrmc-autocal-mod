// Everything the wizard / companion shows inside VR, with plain OpenVR overlays:
//  - the DASHBOARD tab (CreateDashboardOverlay): icon in the dashboard's bottom bar, the widget is
//    rendered into it and operated with the dashboard's laser
//  - the FLOATING panel: a world-space overlay in front of the user, used while the wizard runs
//    (laser mouse + gaze point for the hands-free dwell "click")
//  - the pivot MARKER: axis triads / labels as small world-fixed overlays
//
// STATUS: the floating panel (creation, placement, SetOverlayRaw, laser mouse, gaze) worked in a
// real headset. The dashboard tab and the marker could not be run during development and are
// written against openvr.h (1.14.15) only - see the comments marked UNVERIFIED.
#pragma once
#include <QImage>
#include <QPointF>
#include <QPointer>
#include <QString>
#include <QWidget>

#include <string>
#include <vector>

#include "headset_surface.h"
#include "marker_math.h"

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;
struct ID3D11Query;

namespace ovrmc::wizard {

class VrOverlay final : public HeadsetSurface {
public:
	static constexpr float kWidthMeters = 1.2f;     // floating panel
	static constexpr float kDistanceMeters = 1.3f;
	static constexpr float kDashboardWidthMeters = 2.5f;

	~VrOverlay() override { shutdown(); }

	// True if vrserver.exe is running. init() is only attempted then, so the wizard never starts SteamVR.
	static bool steamVrRunning();

	// VR_Init(VRApplication_Overlay). With `dashboard` the dashboard tab is registered (thumbnail from the
	// PNG at iconPath). pixelWidth/Height: size of the widget.
	bool init(int pixelWidth, int pixelHeight, bool dashboard, const QString& iconPath, std::string* error);
	void shutdown() override;
	bool active() const { return initialised_; }

	// Floating panel: created on first use, placed in front of the user when shown.
	void setFloatingVisible(bool visible) override;
	bool floatingVisible() const override { return floatingShown_; }
	bool dashboardVisible() const override { return dashboardShown_; }       // our tab is open in the dashboard
	bool anySurfaceVisible() const override { return floatingShown_ || dashboardShown_; }

	// Places the floating panel 1.3 m in front of where the headset looks now (heading only, upright).
	// With force = false it is only moved if the user has moved or turned well away from it.
	bool place(bool force) override;
	// Uploads the image (RGBA8888) to every visible surface whose content differs.
	void upload(const QImage& image) override;

	// Pumps events of both surfaces into `target` (mouse) and computes the gaze point.
	Frame poll(QWidget* target) override;

	// Pivot marker. Call at <= 30 Hz; overlays are created on first use and only touched when something changed.
	void setMarker(const MarkerState& state) override;

private:
	struct MarkerOverlay {
		unsigned long long handle = 0;
		bool shown = false;
		Mat34 last{};
	};
	void sendMouse(QWidget* target, int type, const QPointF& position, bool leftDown);
	void hover(QWidget* widget);
	void handleEvent(QWidget* target, unsigned long long source, const void* event, Frame& frame);
	bool createMarkerOverlays();
	void putMarker(size_t index, bool show, const Mat34& transform);

	// The panel picture goes to SteamVR as a D3D11 texture of ours (SetOverlayTexture): one per surface, rewritten
	// in place and handed over once the GPU has written it. SetOverlayRaw, which makes SteamVR re-create the texture
	// on every update, flickered heavily at the wizard's ~30 uploads a second; two textures used in turn (rc5) still
	// flickered. SetOverlayRaw stays as the fallback if D3D11 is unavailable, limited to 4 pictures a second.
	// Which way is in use is written to wizard.log in the settings folder. (Only texture[0] is used.)
	struct GpuSurface {
		ID3D11Texture2D* texture[2]{};
		int next = 0, width = 0, height = 0;
	};
	void initGpu();
	void releaseGpu();
	void uploadTo(unsigned long long handle, GpuSurface& surface, const QImage& image);
	ID3D11Device* device_ = nullptr;
	ID3D11DeviceContext* context_ = nullptr;
	GpuSurface floatingGpu_, dashboardGpu_;
	ID3D11Query* sync_ = nullptr;         // tells when a texture write has reached the GPU
	bool gpuLogged_ = false;
	unsigned gpuUploads_ = 0, rawUploads_ = 0;
	unsigned long long lastUploadReport_ = 0, lastRawUpload_ = 0;
	QImage pendingRaw_;                   // raw path: the newest picture not shown yet (rate limit)

	bool initialised_ = false;
	int pixelWidth_ = 0, pixelHeight_ = 0;

	unsigned long long dashboard_ = 0, thumbnail_ = 0;
	bool dashboardShown_ = false;
	double lastVisibilityCheck_ = 0;

	unsigned long long floating_ = 0;
	bool floatingShown_ = false;
	bool placed_ = false;
	double yaw_ = 0;            // radians about +Y
	double position_[3]{};
	double headAtPlacement_[3]{};

	QImage lastFloating_, lastDashboard_;
	QPointer<QWidget> hoverWidget_, pressWidget_;
	bool leftDown_ = false;

	std::vector<MarkerOverlay> marker_; // 0-5 reference triad, 6-11 tracker triad, 12 reference label, 13 pivot label
	bool markerFailed_ = false;
};

// Draws the icon for the dashboard's bottom bar.
QImage makeDashboardIcon();

} // namespace ovrmc::wizard
