#include "engine.h"

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>

#include "../core/virtual_tracker.h"

namespace ovrmc::screen {

namespace {

double secondsNow() {
	static const double freq = [] {
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		return static_cast<double>(f.QuadPart);
	}();
	LARGE_INTEGER c;
	QueryPerformanceCounter(&c);
	return static_cast<double>(c.QuadPart) / freq;
}

// Reader for a privately named mapping in the FlyPT layout (tests).
class MappingReader {
public:
	explicit MappingReader(std::wstring name) : name_(std::move(name)) {}
	~MappingReader() { close(); }
	bool read(Dof& out) {
		if (!view_) {
			handle_ = OpenFileMappingW(FILE_MAP_READ, FALSE, name_.c_str());
			if (!handle_) return false;
			view_ = MapViewOfFile(handle_, FILE_MAP_READ, 0, 0, 0);
			if (!view_) {
				close();
				return false;
			}
		}
		double v[6];
		std::memcpy(v, view_, sizeof(v));
		for (double x : v)
			if (!std::isfinite(x)) return false;
		for (size_t i = 0; i < 6; ++i) out[i] = v[i];
		return true;
	}
	void close() {
		if (view_) UnmapViewOfFile(view_);
		if (handle_) CloseHandle(handle_);
		view_ = nullptr;
		handle_ = nullptr;
	}

private:
	std::wstring name_;
	HANDLE handle_ = nullptr;
	const void* view_ = nullptr;
};

bool mappingExists(TrackerType type) {
	const wchar_t* name = VirtualTracker::mappingName(type);
	if (!name) return false;
	const HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
	if (!h) return false;
	CloseHandle(h);
	return true;
}

TrackerType toTracker(SourceType s) {
	switch (s) {
	case SourceType::Yaw: return TrackerType::Yaw;
	case SourceType::Srs: return TrackerType::Srs;
	case SourceType::FlyPt: return TrackerType::FlyPt;
	case SourceType::RotoVr: return TrackerType::RotoVr;
	default: return TrackerType::Physical;
	}
}

} // namespace

struct Engine::Impl {
	EngineOptions opt;
	mutable std::mutex mtx;
	std::thread thread;
	std::atomic<bool> quit{false};
	std::atomic<double> rateHz{250.0}; // ticks per second: the profile's update rate
	std::atomic<bool> idle{false};     // see Engine::setIdle
	bool threadRunning = false;

	// configuration (guarded by mtx)
	Profile profile;
	TrackerSettings mainTracker;
	Model model;
	TelemetryConditioner conditioner;
	bool enabled = true;

	// telemetry
	std::unique_ptr<VirtualTracker> tracker;
	std::unique_ptr<MappingReader> privateReader;
	TrackerType sourceType = TrackerType::Physical;
	double lastProbe = -1e9;
	Dof lastDof{};
	bool haveDof = false;

	// outputs
	bool outputsRunning = false;
	GameTable gameTable;
	bool gameListNamed = false; // a game list was looked for (the profile's, or the user's downloaded one)
	FreeTrackOutput ft;
	DummyProcess dummy;
	std::unique_ptr<VjoyBackend> ownedVjoy;
	std::unique_ptr<VjoyOutput> vjoy;
	UdpOutput udp;
	OutputStatus stFt, stTir, stVjoy, stUdp;

	// test signal
	bool testActive = false;
	TestSignal test;
	double testStart = 0;

	EngineSnapshot snap;
	double lastTick = 0;
	double rateAvg = 0;

	TrackerType resolveSource(double now) {
		if (!opt.telemetryMapping.empty()) return opt.telemetryMappingType;
		const SourceType st = profile.source.type;
		if (st != SourceType::Auto && st != SourceType::Main) return toTracker(st);
		if (mainTracker.type != TrackerType::Physical) return mainTracker.type;
		if (st == SourceType::Main) return TrackerType::Physical;
		// Auto without a telemetry type in the main ini: first live mapping (probe at most 2x / s).
		if (sourceType != TrackerType::Physical && tracker && tracker->connected()) return sourceType;
		if (now - lastProbe < 0.5) return sourceType;
		lastProbe = now;
		for (TrackerType t : {TrackerType::FlyPt, TrackerType::Srs, TrackerType::Yaw, TrackerType::RotoVr})
			if (mappingExists(t)) return t;
		return sourceType; // keep the last one (shown as disconnected)
	}

	bool readTelemetry(double now, Dof& out) {
		const TrackerType type = resolveSource(now);
		if (type != sourceType) {
			sourceType = type;
			tracker.reset();
			conditioner.reset();
		}
		if (type == TrackerType::Physical) return false;
		if (!opt.telemetryMapping.empty()) {
			if (!privateReader) privateReader = std::make_unique<MappingReader>(opt.telemetryMapping);
			return privateReader->read(out);
		}
		if (!tracker) tracker = std::make_unique<VirtualTracker>(type, 1.0);
		return tracker->read(out, now);
	}

	void applyProfileLocked() {
		const double r = profile.updateRate > 0 ? profile.updateRate : opt.rateHz;
		rateHz.store(std::clamp(r > 1 ? r : 250.0, kMinUpdateRate, kMaxUpdateRate), std::memory_order_relaxed);
		model.configure(profile);
		conditioner.configure(profile.source.gain, profile.source.latency);
	}

	void openOutputsLocked() {
		const OutputSettings& o = profile.outputs;
		stFt = stTir = stVjoy = stUdp = OutputStatus{};
		std::string err;

		if (o.freetrack || o.trackir) {
			// No key list comes with the program. The user may name one of their own; otherwise games are served key-free.
			// Read anew every time the outputs open: the profile's own list, else the one the user fetched.
			{
				gameTable.clear();
				std::filesystem::path list = opt.userGameList;
				if (!o.gameList.empty()) list = std::filesystem::path(std::u8string(o.gameList.begin(), o.gameList.end()));
				std::error_code ec;
				gameListNamed = !o.gameList.empty() || (!list.empty() && std::filesystem::exists(list, ec));
				if (gameListNamed) gameTable.load(list);
			}
			ft.setGameTable(&gameTable);
			if (ft.open(opt.ftNames, &err)) {
				if (o.freetrack) stFt = {OutputState::Active, "shared memory " + opt.ftNames.mapping};
				if (o.trackir) {
					stTir = {OutputState::Active, !gameListNamed ? "key-free (no game list)"
					                              : gameTable.loaded() ? "your game list is loaded (" + std::to_string(gameTable.size()) + " games)"
					                                                   : "your game list could not be read; key-free"};
					if (o.trackirProcess && !opt.dryOutputs) {
						std::string derr;
						if (!dummy.start(opt.appDir / L"TrackIR.exe", &derr)) stTir.message += "; " + derr;
					}
				}
			} else {
				if (o.freetrack) stFt = {OutputState::Error, err};
				if (o.trackir) stTir = {OutputState::Error, err};
			}
		}
		if (o.vjoy) {
			if (opt.dryOutputs && !opt.vjoyBackend) {
				stVjoy = {OutputState::Error, "not acquired (dry run)"};
			} else {
				VjoyBackend* backend = opt.vjoyBackend;
				err.clear();
				if (!backend) {
					if (!ownedVjoy) ownedVjoy = loadVjoy(&err);
					backend = ownedVjoy.get();
				}
				vjoy = std::make_unique<VjoyOutput>(backend);
				if (backend && vjoy->open(o, &err)) {
					stVjoy = {OutputState::Active, "device " + std::to_string(o.vjoyDevice)};
				} else {
					stVjoy = {OutputState::Error, err.empty() ? "vJoy is not installed" : err};
					vjoy.reset();
				}
			}
		}
		if (o.udp) {
			if (opt.dryOutputs) {
				stUdp = {OutputState::Error, "not sent (dry run)"};
			} else if (udp.open(o.udpHost, o.udpPort, &err)) {
				stUdp = {OutputState::Active, o.udpHost + ":" + std::to_string(o.udpPort)};
			} else {
				stUdp = {OutputState::Error, err};
			}
		}
		outputsRunning = true;
	}

	void closeOutputsLocked() {
		ft.close();
		dummy.stop();
		if (vjoy) vjoy->close();
		vjoy.reset();
		udp.close();
		stFt = stTir = stVjoy = stUdp = OutputStatus{};
		outputsRunning = false;
	}

	void tick(double now) {
		std::lock_guard lock(mtx);
		const double nominal = 1.0 / rateHz.load(std::memory_order_relaxed);
		double dt = lastTick > 0 ? now - lastTick : nominal;
		if (dt <= 0) dt = nominal;
		lastTick = now;
		const double inst = 1.0 / dt;
		rateAvg = rateAvg > 0 ? rateAvg + 0.02 * (inst - rateAvg) : inst;

		Dof raw{};
		const bool connected = readTelemetry(now, raw);
		Dof dof = lastDof;
		if (connected) {
			Dof conditioned;
			if (conditioner.push(raw, now, conditioned)) {
				dof = conditioned;
				haveDof = true;
			}
		}
		if (!haveDof) dof = Dof{};
		lastDof = dof;

		// test signal
		double testValue = 0, countdown = 0;
		bool outputTest = false;
		if (testActive) {
			bool finished = false;
			testValue = test.value(now - testStart, &countdown, &finished);
			if (finished) {
				testActive = false;
			} else if (test.target == TestSignal::Target::Rig) {
				dof = Dof{};
				if (test.axis >= 0 && test.axis < kDofCount) dof[static_cast<size_t>(test.axis)] = testValue;
			} else {
				outputTest = true;
			}
		}

		// A synthetic rig needs some sign convention even when no telemetry source is selected.
		const TrackerType modelType = sourceType != TrackerType::Physical ? sourceType : TrackerType::FlyPt;
		const ModelOutput mo = model.step(modelType, dof, dt);

		Axes sent{};
		if (outputTest) {
			if (test.axis >= 0 && test.axis < 6) sent[static_cast<size_t>(test.axis)] = testValue;
		} else if (enabled) {
			sent = mo.output;
		}

		if (outputsRunning) {
			if (ft.isOpen()) ft.write(sent, enabled && !outputTest ? mo.physical : sent);
			if (vjoy) vjoy->write(sent);
			if (udp.isOpen()) udp.write(sent);
		}

		snap.telemetryConnected = connected;
		snap.sourceType = sourceType;
		snap.rawDof = raw;
		snap.dof = dof;
		snap.model = mo;
		snap.sent = sent;
		snap.outputsRunning = outputsRunning;
		snap.enabled = enabled;
		snap.freetrack = stFt;
		snap.trackir = stTir;
		snap.vjoy = stVjoy;
		snap.udp = stUdp;
		snap.gameId = ft.gameId();
		snap.gameName = ft.gameName();
		snap.gameTableLoaded = gameTable.loaded();
		snap.testActive = testActive;
		snap.testCountdown = testActive ? countdown : 0;
		snap.testValue = testActive ? testValue : 0;
		snap.tickRate = rateAvg;
		++snap.ticks;
	}

	void run() {
		const MMRESULT mm = timeBeginPeriod(1);
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
		// High-resolution waitable timer where available (Windows 10 1803+), Sleep(1) otherwise.
		HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /*CREATE_WAITABLE_TIMER_HIGH_RESOLUTION*/,
		                                      TIMER_ALL_ACCESS);
		double next = secondsNow();
		while (!quit.load(std::memory_order_relaxed)) {
			double now = secondsNow();
			tick(now);
			// follows profile changes; with nothing to feed and nobody watching, the slowest rate is enough
			next += 1.0 / (idle.load(std::memory_order_relaxed) ? kMinUpdateRate : rateHz.load(std::memory_order_relaxed));
			if (next > now + 0.05) next = now;                       // rate raised a lot: no long wait
			now = secondsNow();
			if (next < now - 0.1) next = now; // fell far behind (suspend, debugger): do not burst
			const double wait = next - now;
			if (wait > 0) {
				if (timer) {
					LARGE_INTEGER due;
					due.QuadPart = -static_cast<LONGLONG>(wait * 1e7);
					if (due.QuadPart < 0 && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
						WaitForSingleObject(timer, 100);
				} else {
					Sleep(static_cast<DWORD>(wait * 1000.0));
				}
			}
		}
		if (timer) CloseHandle(timer);
		if (mm == TIMERR_NOERROR) timeEndPeriod(1);
	}
};

Engine::Engine(EngineOptions options) : impl_(std::make_unique<Impl>()) {
	impl_->opt = std::move(options);
	impl_->applyProfileLocked();
}

Engine::~Engine() {
	stop();
	std::lock_guard lock(impl_->mtx);
	impl_->closeOutputsLocked();
}

void Engine::start() {
	Impl& s = *impl_;
	if (s.threadRunning) return;
	s.quit = false;
	s.threadRunning = true;
	s.thread = std::thread([&s] { s.run(); });
}

void Engine::stop() {
	Impl& s = *impl_;
	if (!s.threadRunning) return;
	s.quit = true;
	if (s.thread.joinable()) s.thread.join();
	s.threadRunning = false;
}

void Engine::setProfile(const Profile& profile) {
	Impl& s = *impl_;
	std::lock_guard lock(s.mtx);
	const bool outputsChanged = !(profile.outputs == s.profile.outputs);
	s.profile = profile;
	s.applyProfileLocked();
	if (s.outputsRunning && outputsChanged) {
		s.closeOutputsLocked();
		s.openOutputsLocked();
	}
}

void Engine::setMainTracker(const TrackerSettings& tracker) {
	std::lock_guard lock(impl_->mtx);
	impl_->mainTracker = tracker;
}

void Engine::startOutputs() {
	std::lock_guard lock(impl_->mtx);
	if (impl_->outputsRunning) return;
	impl_->openOutputsLocked();
	impl_->snap.outputsRunning = true;
	impl_->snap.freetrack = impl_->stFt;
	impl_->snap.trackir = impl_->stTir;
	impl_->snap.vjoy = impl_->stVjoy;
	impl_->snap.udp = impl_->stUdp;
}

void Engine::stopOutputs() {
	std::lock_guard lock(impl_->mtx);
	impl_->closeOutputsLocked();
	impl_->snap.outputsRunning = false;
	impl_->snap.freetrack = impl_->snap.trackir = impl_->snap.vjoy = impl_->snap.udp = OutputStatus{};
}

void Engine::setIdle(bool idle) { impl_->idle.store(idle, std::memory_order_relaxed); }

bool Engine::outputsRunning() const {
	std::lock_guard lock(impl_->mtx);
	return impl_->outputsRunning;
}

void Engine::setEnabled(bool enabled) {
	std::lock_guard lock(impl_->mtx);
	impl_->enabled = enabled;
	impl_->snap.enabled = enabled;
}

bool Engine::enabled() const {
	std::lock_guard lock(impl_->mtx);
	return impl_->enabled;
}

void Engine::centre() {
	std::lock_guard lock(impl_->mtx);
	impl_->model.centre();
}

void Engine::clearCentre() {
	std::lock_guard lock(impl_->mtx);
	impl_->model.clearCentre();
}

void Engine::startTest(const TestSignal& signal) {
	std::lock_guard lock(impl_->mtx);
	impl_->test = signal;
	impl_->testStart = secondsNow();
	impl_->testActive = true;
}

void Engine::stopTest() {
	std::lock_guard lock(impl_->mtx);
	impl_->testActive = false;
}

EngineSnapshot Engine::snapshot() const {
	std::lock_guard lock(impl_->mtx);
	return impl_->snap;
}

} // namespace ovrmc::screen
