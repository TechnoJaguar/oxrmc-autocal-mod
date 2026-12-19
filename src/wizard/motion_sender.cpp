#include "motion_sender.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cmath>
#include <mutex>
#include <thread>

#include "motion_packets.h"

namespace ovrmc::wizard {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kChannels = 3;            // 0 lateral / roll, 1 longitudinal / pitch, 2 heading / yaw
constexpr int kYawChannel = 2;
// Periods at normal speed; the slow mode stretches every time of the programme by the same factor.
constexpr double kPeriod[kChannels] = {4.0, 4.0, 4.0};         // s, a channel moved alone
constexpr double kPeriodCombined[kChannels] = {4.0, 3.0, 6.0}; // s, in the combined block (decorrelates the axes:
                                                               // 3, 4 and 2 whole periods in one block)
constexpr double kBlockMoves = 12.0;    // s of movement per block
constexpr double kBlockGap = 0.5;       // s at rest between blocks
constexpr double kRampDown = 1.2;       // s raised-cosine ramp to neutral on stop
constexpr double kNeutralTail = 0.5;    // s of neutral packets after the ramp
constexpr double kNoiseDeg = 0.1;       // rig amplitude below this counts as "no response"
constexpr double kFeedTimeout = 1.5;    // s without feed() before giving up
constexpr int kMissLimit = 3;           // evaluations (half a period each) without response before a channel is given up

double qpcSeconds() {
	static const double perTick = [] {
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		return 1.0 / static_cast<double>(f.QuadPart);
	}();
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return static_cast<double>(t.QuadPart) * perTick;
}

double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Windowed sine: `moves` seconds of sin(2 pi t / period), faded in and out over half a period.
double windowedSine(double t, double period, double moves) {
	if (t <= 0 || t >= moves) return 0;
	const double fade = period * 0.5;
	double env = 1.0;
	if (t < fade) env = 0.5 * (1.0 - std::cos(kPi * t / fade));
	else if (t > moves - fade) env = 0.5 * (1.0 - std::cos(kPi * (moves - t) / fade));
	return env * std::sin(2.0 * kPi * t / period);
}

// Rig feedback gathered between two evaluations. Rotational DOFs only (index 0..2 = yaw, roll, pitch).
struct Window {
	int n = 0;
	double mn[3]{}, mx[3]{}, sumR[3]{};
	double sumU[kChannels]{}, sumUR[kChannels][3]{};
	double cmdMn[kChannels]{}, cmdMx[kChannels]{};
	bool cmdInit = false;
};

} // namespace

struct MotionSender::Impl {
	mutable std::mutex mutex;
	std::thread thread;
	std::atomic<bool> stopRequested{false};
	std::atomic<bool> busy{false};
	SenderConfig config;
	SOCKET socket = INVALID_SOCKET;
	sockaddr_in address{};
	bool wsaStarted = false;

	// guarded by mutex
	SenderSnapshot snap;
	Window window;
	double curCmd[kChannels]{};  // command fraction per channel right now (scale * waveform * gate)
	double lastFeed = 0;         // QPC seconds
	bool haveBase = false;
	double base[3]{};
	bool overshoot = false;
	double targetDeg = 5.0;

	// learned response, kept across start() calls on the same protocol (thread-owned while running)
	double k[kChannels]{};       // rig degrees per unit command scale
	int dom[kChannels]{-1, -1, -1};
	bool learned = false;
	bool yawDead = false;        // the rig did not answer the yaw channel in an earlier run: do not try again
	SenderProtocol learnedFor = SenderProtocol::Dirt;

	void setState(SenderState state, const char* phase, const std::string* message = nullptr) {
		std::lock_guard lock(mutex);
		snap.state = state;
		snap.phase = phase;
		if (message) snap.message = *message;
	}

	void send(const VehicleState& c) {
		if (config.protocol == SenderProtocol::Dirt) {
			uint8_t packet[kDirtPacketSize];
			buildDirtPacket(c, packet);
			sendto(socket, reinterpret_cast<const char*>(packet), static_cast<int>(sizeof(packet)), 0,
			       reinterpret_cast<const sockaddr*>(&address), sizeof(address));
		} else {
			SrsPacket packet;
			buildSrsPacket(c, packet);
			sendto(socket, reinterpret_cast<const char*>(&packet), static_cast<int>(sizeof(packet)), 0,
			       reinterpret_cast<const sockaddr*>(&address), sizeof(address));
		}
	}

	void run();
};

void MotionSender::Impl::run() {
	HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /*HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
	const double rate = clampd(config.rateHz, 60.0, 1000.0);
	const double dt = 1.0 / rate;
	const double target = clampd(config.targetDeg, 2.0, 6.0);
	// Slow mode: every time of the programme is stretched, so the same angles are reached with half the
	// speed and a quarter of the acceleration. The amplitude control keeps its own (already gentle) pace.
	const double pace = 1.0 / clampd(config.speed, 0.25, 1.0);
	const double blockMoves = kBlockMoves * pace;
	// Absolute deadlines: the high-resolution timer takes us close, a short spin hits the deadline itself.
	auto sleepUntil = [timer](double when) {
		const double wait = when - qpcSeconds() - 0.0004;
		if (wait > 0) {
			LARGE_INTEGER due;
			due.QuadPart = -static_cast<LONGLONG>(wait * 1e7);
			if (timer && due.QuadPart < 0 && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 200);
			else Sleep(static_cast<DWORD>(wait * 1000.0));
		}
		while (qpcSeconds() < when) YieldProcessor();
	};
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
	VehicleModel vehicle;
	double lastTick = qpcSeconds();
	double scaleRate[kChannels]{}; // d(scale)/dt, itself smoothed so that the command is C1
	double fastDownUntil = -1;

	enum Block { kA = 0, kB = 1, kC = 2, kAll = 3 };
	double scale[kChannels], goal[kChannels];
	int misses[kChannels]{};
	bool dead[kChannels]{};
	bool responding[kChannels]{};
	bool known[kChannels]{};
	for (int c = 0; c < kChannels; ++c) {
		// A response measured in an earlier run on this rig (e.g. before the verification) lets this run
		// come up quicker: start from half and approach the remembered amplitude smoothly.
		known[c] = learned && k[c] > 0;
		scale[c] = known[c] ? clampd(0.5 * target / k[c], 0.02, kBlindScale) : kStartScale;
		goal[c] = known[c] ? clampd(target / k[c], 0.02, 1.0) : scale[c];
	}
	// The yaw channel is optional: most rigs have no yaw axis. It is tried once (after roll and pitch) and
	// dropped quietly when the rig does not answer on yaw.
	if (!config.yaw || yawDead) {
		dead[kYawChannel] = true;
		scale[kYawChannel] = goal[kYawChannel] = 0;
	}
	// The verification wants every axis moving from the start: begin with the combined block when the
	// rig's answer to roll and pitch is already known.
	Block block = config.combinedFirst && known[0] && known[1] ? kAll : kA;
	double blockStart = 0;
	int evalsDone = 0;
	bool stopping = false, failed = false;
	double gateTime = 0;
	std::string failure;
	const double t0 = qpcSeconds();
	double next = t0;
	uint64_t packets = 0;
	{
		std::lock_guard lock(mutex);
		lastFeed = t0;
	}

	auto resetWindow = [this] { window = Window{}; }; // call with the mutex held
	auto fail = [&](const std::string& why) {
		if (stopping) return;
		stopping = failed = true;
		failure = why;
	};

	// Evaluate the rig's answer to channel c over the window that just ended.
	auto evaluate = [&](const Window& w, int c, bool combined) {
		if (w.n < 4 || !w.cmdInit) return; // no feedback in this window: the feed watchdog deals with it
		const double cmdHalf = 0.5 * (w.cmdMx[c] - w.cmdMn[c]);
		double resp[3];
		int best = 0;
		for (int d = 0; d < 3; ++d) {
			resp[d] = 0.5 * (w.mx[d] - w.mn[d]);
			if (resp[d] > resp[best]) best = d;
		}
		// The yaw channel only counts when the rig answers on yaw itself: a profile that turns the car's slip
		// into some roll would otherwise be "calibrating yaw" with a second roll move.
		if (c == kYawChannel) best = 0;
		if (combined) {
			if (dom[c] < 0) return;
			best = dom[c];
		}
		if (resp[best] >= kNoiseDeg && cmdHalf > 1e-4) {
			const double kNew = resp[best] / cmdHalf;
			k[c] = k[c] > 0 ? 0.5 * k[c] + 0.5 * kNew : kNew;
			if (!combined) dom[c] = best;
			misses[c] = 0;
			responding[c] = true;

			learned = true;
			const double cov = w.sumUR[c][best] - w.sumU[c] * w.sumR[best] / w.n;
			goal[c] = clampd(target / k[c], 0.02, 1.0);

			std::lock_guard lock(mutex);
			snap.responding[c] = true;
			snap.inverted[c] = cov < 0;
			snap.respondingDof[c] = best + 3;
		} else if (!combined) {
			responding[c] = false;
			if (++misses[c] >= kMissLimit) {
				dead[c] = true;
				goal[c] = 0;
				if (c == kYawChannel) yawDead = true;
			} else {
				goal[c] = kBlindScale; // feel for a weak profile: keep rising (slew-limited) up to the blind cap
			}
			std::lock_guard lock(mutex);
			snap.responseDeg[c] = resp[best];
			snap.responding[c] = false;
			snap.gaveUp[c] = dead[c];
		}
	};
	// A block is possible when its channel has not been given up; the combined block needs roll and pitch.
	auto possible = [&](Block b) {
		return b == kAll ? (!dead[0] && !dead[1] && responding[0] && responding[1]) : !dead[b];
	};

	for (;;) {
		next += dt;
		sleepUntil(next);
		const double now = qpcSeconds();
		if (now > next + dt) next = now; // a tick was late: carry on from here, never send catch-up packets back-to-back
		const double t = now - t0;
		double tickLength = now - lastTick;
		lastTick = now;
		if (tickLength > 0.05) tickLength = 0.05; // the process was stalled: do not integrate a huge step

		if (stopRequested.load(std::memory_order_relaxed)) stopping = true;
		bool overshot = false;
		double sinceFeed = 0;
		{
			std::lock_guard lock(mutex);
			sinceFeed = now - lastFeed;
			overshot = overshoot;
			overshoot = false;
		}
		if (!stopping && sinceFeed > kFeedTimeout)
			fail("Lost contact with the driver while moving the rig, so the test moves were stopped.");
		if (overshot && !stopping) { // far beyond the target: come down faster, but still smoothly
			for (int c = 0; c < kChannels; ++c)
				if (goal[c] > scale[c] * 0.5) goal[c] = scale[c] * 0.5;
			fastDownUntil = t + 1.5;
		}

		// ---- programme
		double tb = t - blockStart;
		const double blockLength = blockMoves + kBlockGap;
		if (!stopping) {
			if (block != kAll) {
				const int c = block;
				// Every half period: the response is judged against the command range of the same window,
				// so any window with movement in it works.
				const double every = 0.5 * kPeriod[c] * pace;
				if (tb >= (evalsDone + 1) * every && evalsDone < static_cast<int>(blockMoves / every + 0.5)) {
					++evalsDone;
					Window w;
					{
						std::lock_guard lock(mutex);
						w = window;
						resetWindow();
					}
					evaluate(w, c, false);
				}
			}
			if (tb >= blockLength || (block != kAll && dead[block])) {
				if (block == kAll) {
					Window w;
					{
						std::lock_guard lock(mutex);
						w = window;
					}
					// Only when every moving channel answers on a DOF of its own can the answers be told apart.
					bool distinct = dom[0] != dom[1];
					if (!dead[kYawChannel] && (dom[kYawChannel] == dom[0] || dom[kYawChannel] == dom[1])) distinct = false;
					if (distinct)
						for (int c = 0; c < kChannels; ++c)
							if (!dead[c]) evaluate(w, c, true);
				}
				if (dead[0] && dead[1]) {
					fail(config.protocol == SenderProtocol::Dirt
					         ? "The rig did not respond to the test moves. In your motion software select \"DiRT Rally 2.0\" as the "
					           "active game, check that it listens for UDP telemetry on port " + std::to_string(ntohs(address.sin_port)) +
					           " and that motion output is switched on, then try again."
					         : "The rig did not respond to the test moves. Check that Sim Racing Studio is running, that its API "
					           "input (UDP port " + std::to_string(ntohs(address.sin_port)) + ") is enabled and that motion is switched on, "
					           "then try again.");
				} else {
					// roll -> pitch -> yaw -> all together -> roll ..., skipping what cannot be done
					const Block order[4] = {kB, kC, kAll, kA};
					Block nextBlock = order[block];
					for (int i = 0; i < 4 && !possible(nextBlock); ++i) nextBlock = order[nextBlock];
					block = nextBlock;
					blockStart = t;
					tb = 0;
					evalsDone = 0;
					std::lock_guard lock(mutex);
					resetWindow();
				}
			}
		}
		double u[kChannels] = {0, 0, 0};
		if (block == kAll) {
			for (int c = 0; c < kChannels; ++c)
				if (!dead[c]) u[c] = windowedSine(tb, kPeriodCombined[c] * pace, blockMoves);
		} else {
			u[block] = windowedSine(tb, kPeriod[block] * pace, blockMoves);
		}

		// ---- amplitude: a continuously slew-limited gain. It may rise by at most 15 % of itself per second
		// (never less than 0.06/s so that it gets going) and fall by 25 %/s (50 %/s after an overshoot); the
		// rate itself is low-pass filtered, so the gain has no kinks and the command stays C1.
		for (int c = 0; c < kChannels; ++c) {
			const double up = std::fmax(0.15 * scale[c], 0.06), down = (t < fastDownUntil ? 0.5 : 0.25) * std::fmax(scale[c], 0.05);
			const double wanted = clampd((goal[c] - scale[c]) / 0.7, -down, up);
			scaleRate[c] += (wanted - scaleRate[c]) * (1.0 - std::exp(-tickLength / 0.35));
			scale[c] = clampd(scale[c] + scaleRate[c] * tickLength, 0.0, 1.0);
		}

		// ---- master gate: 1 while running, raised-cosine to 0 when stopping
		double gate = 1.0;
		if (stopping) {
			gateTime += tickLength;
			gate = gateTime >= kRampDown ? 0.0 : 0.5 * (1.0 + std::cos(kPi * gateTime / kRampDown));
		}

		// One virtual vehicle: the accelerations and the heading are commanded, the body lean (kMaxCommandDeg at
		// kMaxCommandG) and every other field follow from its state.
		double cmd[kChannels];
		for (int c = 0; c < kChannels; ++c) cmd[c] = scale[c] * u[c] * gate;
		vehicle.step(tickLength, cmd[0] * kMaxCommandG, cmd[1] * kMaxCommandG, cmd[kYawChannel] * kMaxCommandYawDeg);
		send(vehicle.state());
		++packets;

		{
			std::lock_guard lock(mutex);
			Window& w = window;
			for (int c = 0; c < kChannels; ++c) {
				curCmd[c] = cmd[c];
				if (!w.cmdInit) w.cmdMn[c] = w.cmdMx[c] = cmd[c];
				if (cmd[c] < w.cmdMn[c]) w.cmdMn[c] = cmd[c];
				if (cmd[c] > w.cmdMx[c]) w.cmdMx[c] = cmd[c];
				snap.scale[c] = scale[c];
			}
			w.cmdInit = true;
			bool allSettled = !(dead[0] && dead[1]);
			for (int c = 0; c < kChannels; ++c) {
				// rig amplitude at the present command = measured response per unit command * command
				const double amplitude = k[c] * scale[c];
				if (responding[c] || known[c]) snap.responseDeg[c] = amplitude;
				const bool measured = responding[c] && (amplitude >= 0.8 * target || scale[c] >= 0.97);
				const bool remembered = known[c] && !dead[c] && scale[c] >= 0.9 * goal[c];
				// Roll and pitch decide when the ramp-up is over. Yaw is tried after them and, where a rig
				// has it, grows while the recording already runs.
				if (c != kYawChannel && !dead[c] && !measured && !remembered) allSettled = false;
			}
			snap.settled = allSettled && !stopping;
			snap.yawTried = dead[kYawChannel] || responding[kYawChannel] || known[kYawChannel];
			snap.yawAxis = !dead[kYawChannel] && (responding[kYawChannel] || known[kYawChannel]);
			snap.packets = packets;
			if (stopping) {
				snap.state = SenderState::Stopping;
				snap.phase = "returning to neutral";
			} else {
				snap.phase = block == kA ? "roll" : (block == kB ? "pitch" : (block == kC ? "yaw" : (dead[kYawChannel] ? "roll + pitch" : "roll + pitch + yaw")));
			}
		}
		if (stopping && gateTime >= kRampDown + kNeutralTail) break;
	}

	if (timer) CloseHandle(timer);
	{
		std::lock_guard lock(mutex);
		snap.state = failed ? SenderState::Failed : SenderState::Stopped;
		snap.phase = "";
		if (failed) snap.message = failure;
		for (double& c : curCmd) c = 0;
	}
	busy.store(false);
}

MotionSender::MotionSender() : impl_(std::make_unique<Impl>()) {}

MotionSender::~MotionSender() {
	requestStop();
	if (impl_->thread.joinable()) impl_->thread.join();
	if (impl_->socket != INVALID_SOCKET) closesocket(impl_->socket);
	if (impl_->wsaStarted) WSACleanup();
}

bool MotionSender::start(const SenderConfig& config, std::string* error) {
	Impl& s = *impl_;
	auto failWith = [error](const char* text) {
		if (error) *error = text;
		return false;
	};
	if (s.busy.load()) return failWith("The previous test moves are still ramping down.");
	if (s.thread.joinable()) s.thread.join();

	if (!s.wsaStarted) {
		WSADATA data;
		if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return failWith("Windows networking could not be started.");
		s.wsaStarted = true;
	}
	if (s.socket == INVALID_SOCKET) {
		s.socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
		if (s.socket == INVALID_SOCKET) return failWith("Could not create a UDP socket.");
	}
	s.config = config;
	s.address = sockaddr_in{};
	s.address.sin_family = AF_INET;
	const uint16_t port = config.port ? config.port : (config.protocol == SenderProtocol::Dirt ? kDirtDefaultPort : kSrsDefaultPort);
	s.address.sin_port = htons(port);
	if (inet_pton(AF_INET, config.host.c_str(), &s.address.sin_addr) != 1) return failWith("Invalid telemetry target address.");

	if (s.learned && s.learnedFor != config.protocol) {
		s.learned = false;
		s.yawDead = false;
		for (int c = 0; c < kChannels; ++c) {
			s.k[c] = 0;
			s.dom[c] = -1;
		}
	}
	s.learnedFor = config.protocol;
	{
		std::lock_guard lock(s.mutex);
		s.snap = SenderSnapshot{};
		s.snap.state = SenderState::Running;
		s.snap.phase = "roll";
		s.window = Window{};
		s.haveBase = false;
		s.overshoot = false;
		s.targetDeg = config.targetDeg < 2.0 ? 2.0 : (config.targetDeg > 6.0 ? 6.0 : config.targetDeg);
	}
	s.stopRequested.store(false);
	s.busy.store(true);
	s.thread = std::thread([&s] { s.run(); });
	return true;
}

void MotionSender::requestStop() { impl_->stopRequested.store(true); }

bool MotionSender::busy() const { return impl_->busy.load(); }

bool MotionSender::waitStopped(unsigned timeoutMs) {
	const double end = qpcSeconds() + timeoutMs / 1000.0;
	while (impl_->busy.load()) {
		if (qpcSeconds() >= end) return false;
		Sleep(10);
	}
	return true;
}

void MotionSender::feed(const double rig[6], double /*now*/) {
	Impl& s = *impl_;
	std::lock_guard lock(s.mutex);
	s.lastFeed = qpcSeconds();
	double r[3];
	for (int d = 0; d < 3; ++d) {
		r[d] = rig[3 + d];
		if (!std::isfinite(r[d])) return;
	}
	if (!s.haveBase) {
		s.haveBase = true;
		for (int d = 0; d < 3; ++d) s.base[d] = r[d];
	}
	Window& w = s.window;
	for (int d = 0; d < 3; ++d) {
		if (w.n == 0) w.mn[d] = w.mx[d] = r[d];
		if (r[d] < w.mn[d]) w.mn[d] = r[d];
		if (r[d] > w.mx[d]) w.mx[d] = r[d];
		w.sumR[d] += r[d];
		for (int c = 0; c < kChannels; ++c) w.sumUR[c][d] += s.curCmd[c] * r[d];
		// The rig is far beyond the target: back off at once instead of waiting for the period to end.
		if (std::fabs(r[d] - s.base[d]) > 2.0 * s.targetDeg + 1.5) s.overshoot = true;
	}
	for (int c = 0; c < kChannels; ++c) w.sumU[c] += s.curCmd[c];
	++w.n;
}

SenderSnapshot MotionSender::snapshot() const {
	std::lock_guard lock(impl_->mutex);
	return impl_->snap;
}

} // namespace ovrmc::wizard
