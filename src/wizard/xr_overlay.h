// The wizard inside the headset through OpenXR (--openxr), for runtimes other than SteamVR.
//
// There is no overlay API in OpenXR, so the wizard is an OpenXR application of its own here: one
// session, no 3D scene, only quad layers - the wizard panel and the pivot marker's arrows and labels.
// The motion-compensation layer (src/xrlayer) is loaded into this very process by the OpenXR loader
// and does the measuring; the wizard talks to it over the usual control channel.
//
//   panel    : in a world space the layer compensates, so it stays put in the cockpit once
//              compensation is on (like everything else in a game)
//   markers  : in a space marked "raw" at the layer (OxrmcAutocal_SetSpaceRaw): they show where
//              things really are
//   input    : gaze dwell (and keyboard / mouse on the desktop window)
//
// All OpenXR and D3D11 work happens on one thread of its own, because xrWaitFrame blocks. That thread
// also keeps trying to get a session, so the headset may be switched on after the wizard was started.
//
// STATUS: written against the OpenXR 1.0 specification. Run in real headsets with SteamVR as the OpenXR runtime
// (Bigscreen Beyond, Shiftall MeganeX Neo); with other runtimes only against the tests' null runtime.
#pragma once
#include <memory>
#include <string>

#include "headset_surface.h"

namespace ovrmc::wizard {

class XrOverlay final : public HeadsetSurface {
public:
	static constexpr float kWidthMeters = 1.2f;
	static constexpr float kDistanceMeters = 1.3f;

	XrOverlay();
	~XrOverlay() override;

	// Starts the session thread. pixelWidth/Height: size of the widget.
	bool init(int pixelWidth, int pixelHeight, std::string* error);
	void shutdown() override;
	// A session is up (the headset and its runtime were found).
	bool sessionRunning() const;
	// Why there is no session yet, for the log ("" while there is one).
	std::string lastError() const;

	void setFloatingVisible(bool visible) override;
	bool floatingVisible() const override;
	bool dashboardVisible() const override { return false; }
	bool anySurfaceVisible() const override { return floatingVisible(); }
	bool place(bool force) override;
	bool needsUpload() const override;
	void upload(const QImage& image) override;
	Frame poll(QWidget* target) override;
	void setMarker(const MarkerState& state) override;

private:
	struct Impl;
	std::unique_ptr<Impl> d_;
};

} // namespace ovrmc::wizard
