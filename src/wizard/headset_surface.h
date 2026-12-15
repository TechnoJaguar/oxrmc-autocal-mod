// What the wizard needs from "inside the headset", whichever API puts it there:
//   VrOverlay (vr_overlay.h)  - SteamVR overlays, for the SteamVR driver
//   XrOverlay (xr_overlay.h)  - an OpenXR session of our own, for the OpenXR layer
#pragma once
#include <QImage>
#include <QPointF>
#include <QWidget>

#include "marker_math.h"

namespace ovrmc::wizard {

struct MarkerState {
	bool show = false;
	bool haveReference = false;
	Pose reference;     // axis triad (red right, green up, blue forward)
	bool havePivot = false;
	Vec3 pivot;         // yellow "pivot" label
	bool haveTracker = false;
	Pose tracker;       // second triad (cyan / magenta / yellow): where the rig is now
	Vec3 eye;           // raw headset position: labels turn towards it
};

class HeadsetSurface {
public:
	struct Frame {
		bool quit = false;      // the VR system is shutting down
		bool gazeValid = false; // the headset's forward ray hits the floating panel
		QPointF gaze;           // widget pixels
	};

	virtual ~HeadsetSurface() = default;
	virtual void shutdown() = 0;
	virtual void setFloatingVisible(bool visible) = 0;
	virtual bool floatingVisible() const = 0;
	virtual bool dashboardVisible() const = 0;
	virtual bool anySurfaceVisible() const = 0;
	// True while a visible surface has no picture yet: the caller uploads one even if the page did not change.
	virtual bool needsUpload() const = 0;
	// Places the floating panel in front of where the headset looks now (heading only, upright).
	// With force = false it is only moved if the user has moved or turned well away from it.
	virtual bool place(bool force) = 0;
	// Shows the image (RGBA8888) on every visible surface.
	virtual void upload(const QImage& image) = 0;
	// Pumps input into `target` and reports the gaze point.
	virtual Frame poll(QWidget* target) = 0;
	virtual void setMarker(const MarkerState& state) = 0;
};

} // namespace ovrmc::wizard
