// Game-telemetry packets the wizard's MotionSender emits to make motion software move the rig, and
// the matching decoders used by the rig simulator / demo backend. Header-only, no dependencies.
//
//  - DiRT Rally 2.0 "extradata=3" UDP packet: 66 little-endian float32 (264 bytes), default port 20777.
//  - Sim Racing Studio API packet: natively aligned struct (236 bytes), default port 33001.
// The sign conventions of both are NOT verified against the real games; the sender runs a closed
// loop on the rig pose the motion software publishes, so only "some response" is required.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ovrmc::wizard {

constexpr uint16_t kDirtDefaultPort = 20777;
constexpr uint16_t kSrsDefaultPort = 33001;
constexpr size_t kDirtPacketSize = 264;
constexpr size_t kSrsPacketSize = 236;

// What the sender wants the "car" to do at one instant.
struct MotionCommand {
	double time = 0;          // seconds since the sender started (monotonic, always increasing)
	double rollDeg = 0;       // car body roll
	double pitchDeg = 0;      // car body pitch
	double yawDeg = 0;        // car heading relative to its direction of travel (slip angle)
	double lateralG = 0;
	double longitudinalG = 0;
	bool fromSrs = false;     // decoders: which protocol the command came from
};

// Byte offsets of the DiRT Rally 2.0 fields that are filled in.
namespace dirt {
constexpr size_t kTotalTime = 0, kLapTime = 4, kLapDistance = 8, kTotalDistance = 12;
constexpr size_t kPosX = 16, kPosY = 20, kPosZ = 24, kSpeed = 28;
constexpr size_t kVelX = 32, kVelY = 36, kVelZ = 40;
constexpr size_t kRollX = 44, kRollY = 48, kRollZ = 52;    // car's lateral unit vector
constexpr size_t kPitchX = 56, kPitchY = 60, kPitchZ = 64; // car's forward unit vector
constexpr size_t kWheelSpeed = 100;                        // 4 floats
constexpr size_t kThrottle = 116, kSteer = 120, kBrake = 124, kClutch = 128, kGear = 132;
constexpr size_t kLateralG = 136, kLongitudinalG = 140, kCurrentLap = 144, kRpm = 148;
constexpr size_t kTotalLaps = 240, kTrackLength = 244, kLastLapTime = 248;
constexpr size_t kMaxRpm = 252, kIdleRpm = 256, kMaxGears = 260;
} // namespace dirt

inline void putFloat(uint8_t* packet, size_t offset, double value) {
	const float f = static_cast<float>(value);
	std::memcpy(packet + offset, &f, sizeof(f)); // x64 Windows is little-endian
}
inline double getFloat(const uint8_t* packet, size_t offset) {
	float f;
	std::memcpy(&f, packet + offset, sizeof(f));
	return f;
}

// One smooth virtual vehicle; every packet field is derived from this single state so that motion
// software differentiating one field against another (acceleration from velocity deltas, speed
// from position deltas, ...) sees no inconsistency, which would show up as jerk on the rig.
//
// World frame: Y up, the car travels along +Z; lateral axis +X. The car is pushed sideways /
// lengthways by the commanded accelerations (it slides, it does not steer) and its body leans in
// proportion to them (a roll / pitch gradient, like a real car on its suspension). For the yaw test
// the body turns about the vertical axis while the car keeps travelling the same way: it slides at
// a slip angle, like a car on ice. That needs no sideways acceleration, so yaw stays independent of roll.
// ASSUMPTION (unverified against the game): DiRT Rally 2.0's lateral / longitudinal g fields are the
// kinematic acceleration along the car's lateral / forward axes in g, WITHOUT a gravity component.
struct VehicleState {
	double time = 0;           // s, strictly increasing by the real tick length
	double pos[3]{};           // m, world
	double vel[3]{0, 0, 20.0}; // m/s, world = d(pos)/dt
	double acc[3]{};           // m/s^2, world = d(vel)/dt
	double rollDeg = 0, pitchDeg = 0;
	double yawDeg = 0;         // heading of the body about the vertical axis (0 = along +Z)
	double lateralVelocity = 0;// m/s, vel along the car's level lateral axis (the slip)
	double lat[3]{1, 0, 0};    // car's lateral unit vector ("roll vector")
	double fwd[3]{0, 0, 1};    // car's forward unit vector ("pitch vector")
	double lateralG = 0, longitudinalG = 0; // acc projected on lat / fwd, in g
	double speed = 20.0;       // |vel|
	double distance = 0;       // integral of speed
};

class VehicleModel {
public:
	static constexpr double kGravity = 9.80665;
	static constexpr double kCruise = 20.0;      // m/s
	static constexpr double kLeak = 0.2;         // 1/s: pulls the velocity back to cruise so that it cannot drift away
	static constexpr double kBodyDegPerG = 16.0; // body lean per g (8 degrees at the 0.5 g command ceiling)
	static constexpr double kMaxBodyDeg = 9.5;

	const VehicleState& state() const { return s_; }

	// Advances by dt seconds under the commanded accelerations (in g, along the car's own level axes) and
	// the commanded heading (degrees). The commands must be smooth.
	void step(double dt, double lateralCommandG, double longitudinalCommandG, double yawCommandDeg = 0.0) {
		if (!(dt > 0)) return;
		VehicleState& s = s_;
		const double kDeg = 3.14159265358979323846 / 180.0;
		const double cy = std::cos(yawCommandDeg * kDeg), sy = std::sin(yawCommandDeg * kDeg);
		const double lat0[3] = {cy, 0.0, -sy}, fwd0[3] = {sy, 0.0, cy}; // the car's level lateral / forward axes
		const double ax = (lateralCommandG * lat0[0] + longitudinalCommandG * fwd0[0]) * kGravity - kLeak * s.vel[0];
		const double az = (lateralCommandG * lat0[2] + longitudinalCommandG * fwd0[2]) * kGravity - kLeak * (s.vel[2] - kCruise);
		// constant acceleration over the tick: position and velocity stay exactly consistent
		s.pos[0] += s.vel[0] * dt + 0.5 * ax * dt * dt;
		s.pos[2] += s.vel[2] * dt + 0.5 * az * dt * dt;
		const double speedBefore = s.speed;
		s.vel[0] += ax * dt;
		s.vel[2] += az * dt;
		s.acc[0] = ax;
		s.acc[1] = 0;
		s.acc[2] = az;
		s.speed = std::sqrt(s.vel[0] * s.vel[0] + s.vel[2] * s.vel[2]);
		s.distance += 0.5 * (speedBefore + s.speed) * dt;
		s.time += dt;

		auto lean = [](double g) {
			const double deg = kBodyDegPerG * g;
			return deg > kMaxBodyDeg ? kMaxBodyDeg : (deg < -kMaxBodyDeg ? -kMaxBodyDeg : deg);
		};
		s.rollDeg = lean((ax * lat0[0] + az * lat0[2]) / kGravity);
		s.pitchDeg = lean((ax * fwd0[0] + az * fwd0[2]) / kGravity);
		s.yawDeg = yawCommandDeg;
		s.lateralVelocity = s.vel[0] * lat0[0] + s.vel[2] * lat0[2];
		const double roll = s.rollDeg * kDeg, pitch = s.pitchDeg * kDeg;
		// pitch about the lateral axis, then roll about the forward axis, then the heading about the vertical:
		// orthonormal by construction
		const double up[3] = {0.0, std::cos(pitch), -std::sin(pitch)};
		const double fwdLevel[3] = {0.0, std::sin(pitch), std::cos(pitch)};
		const double latLevel[3] = {std::cos(roll), up[1] * std::sin(roll), up[2] * std::sin(roll)};
		s.fwd[0] = fwdLevel[0] * cy + fwdLevel[2] * sy;
		s.fwd[1] = fwdLevel[1];
		s.fwd[2] = -fwdLevel[0] * sy + fwdLevel[2] * cy;
		s.lat[0] = latLevel[0] * cy + latLevel[2] * sy;
		s.lat[1] = latLevel[1];
		s.lat[2] = -latLevel[0] * sy + latLevel[2] * cy;
		s.lateralG = (s.acc[0] * s.lat[0] + s.acc[2] * s.lat[2]) / kGravity;
		s.longitudinalG = (s.acc[0] * s.fwd[0] + s.acc[2] * s.fwd[2]) / kGravity;
	}

private:
	VehicleState s_;
};

inline void buildDirtPacket(const VehicleState& c, uint8_t out[kDirtPacketSize]) {
	std::memset(out, 0, kDirtPacketSize);
	putFloat(out, dirt::kTotalTime, c.time);
	putFloat(out, dirt::kLapTime, c.time);
	putFloat(out, dirt::kLapDistance, c.distance);
	putFloat(out, dirt::kTotalDistance, c.distance);
	putFloat(out, dirt::kPosX, c.pos[0]);
	putFloat(out, dirt::kPosY, c.pos[1]);
	putFloat(out, dirt::kPosZ, c.pos[2]);
	putFloat(out, dirt::kSpeed, c.speed);
	putFloat(out, dirt::kVelX, c.vel[0]);
	putFloat(out, dirt::kVelY, c.vel[1]);
	putFloat(out, dirt::kVelZ, c.vel[2]);
	putFloat(out, dirt::kRollX, c.lat[0]);
	putFloat(out, dirt::kRollY, c.lat[1]);
	putFloat(out, dirt::kRollZ, c.lat[2]);
	putFloat(out, dirt::kPitchX, c.fwd[0]);
	putFloat(out, dirt::kPitchY, c.fwd[1]);
	putFloat(out, dirt::kPitchZ, c.fwd[2]);
	// suspension position / velocity stay 0 (a flat road); wheels turn with the car
	for (size_t i = 0; i < 4; ++i) putFloat(out, dirt::kWheelSpeed + 4 * i, c.speed);
	putFloat(out, dirt::kThrottle, 0.3);
	putFloat(out, dirt::kGear, 3.0);
	putFloat(out, dirt::kLateralG, c.lateralG);
	putFloat(out, dirt::kLongitudinalG, c.longitudinalG);
	putFloat(out, dirt::kCurrentLap, 0.0);
	putFloat(out, dirt::kRpm, 300.0);        // rpm / 10, steady
	putFloat(out, dirt::kTotalLaps, 1.0);
	putFloat(out, dirt::kTrackLength, 100000.0);
	putFloat(out, dirt::kMaxRpm, 700.0);
	putFloat(out, dirt::kIdleRpm, 100.0);
	putFloat(out, dirt::kMaxGears, 6.0);
}

inline bool parseDirtPacket(const uint8_t* data, size_t size, MotionCommand& out) {
	if (size != kDirtPacketSize) return false;
	const double kRad = 180.0 / 3.14159265358979323846;
	out = MotionCommand{};
	out.time = getFloat(data, dirt::kTotalTime);
	out.lateralG = getFloat(data, dirt::kLateralG);
	out.longitudinalG = getFloat(data, dirt::kLongitudinalG);
	const double latY = getFloat(data, dirt::kRollY), fwdY = getFloat(data, dirt::kPitchY);
	out.pitchDeg = std::asin(fwdY > 1 ? 1 : (fwdY < -1 ? -1 : fwdY)) * kRad;
	const double cp = std::cos(out.pitchDeg / kRad);
	const double sr = cp > 1e-6 ? latY / cp : 0.0;
	out.rollDeg = std::asin(sr > 1 ? 1 : (sr < -1 ? -1 : sr)) * kRad;
	out.yawDeg = std::atan2(getFloat(data, dirt::kPitchX), getFloat(data, dirt::kPitchZ)) * kRad;
	return std::isfinite(out.time) && std::isfinite(out.lateralG) && std::isfinite(out.longitudinalG);
}

// Python struct format "3sI50s50s50sfffifffffffffffIIII" with native alignment.
struct SrsPacket {
	char apiMode[3];
	uint32_t version;
	char game[50];
	char vehicleName[50];
	char location[50];
	float speed, rpm, maxRpm;
	int32_t gear;
	float pitch, roll, yaw;         // degrees
	float lateralVelocity;
	float lateralAcceleration, verticalAcceleration, longitudinalAcceleration;
	float suspensionTravel[4];
	uint32_t wheelTerrain[4];
};
static_assert(sizeof(SrsPacket) == kSrsPacketSize, "SRS API packet layout");
static_assert(offsetof(SrsPacket, speed) == 160 && offsetof(SrsPacket, pitch) == 176, "SRS API packet layout");

inline void buildSrsPacket(const VehicleState& c, SrsPacket& p) {
	std::memset(&p, 0, sizeof(p));
	std::memcpy(p.apiMode, "api", 3);
	p.version = 102;
	std::strncpy(p.game, "OVRMC Setup Wizard", sizeof(p.game) - 1);
	std::strncpy(p.vehicleName, "Calibration", sizeof(p.vehicleName) - 1);
	std::strncpy(p.location, "Test moves", sizeof(p.location) - 1);
	p.speed = static_cast<float>(c.speed);
	p.lateralVelocity = static_cast<float>(c.lateralVelocity);
	p.rpm = 3000.0f;
	p.maxRpm = 7000.0f;
	p.gear = 3;
	p.pitch = static_cast<float>(c.pitchDeg);
	p.roll = static_cast<float>(c.rollDeg);
	p.yaw = static_cast<float>(c.yawDeg);
	// same single state as the angles: lean = body gradient * these accelerations (units assumed: g, m/s; unverified)
	p.lateralAcceleration = static_cast<float>(c.lateralG);
	p.longitudinalAcceleration = static_cast<float>(c.longitudinalG);
}

inline bool parseSrsPacket(const uint8_t* data, size_t size, MotionCommand& out) {
	if (size != kSrsPacketSize) return false;
	SrsPacket p;
	std::memcpy(&p, data, sizeof(p));
	if (std::memcmp(p.apiMode, "api", 3) != 0) return false;
	out = MotionCommand{};
	out.fromSrs = true;
	out.rollDeg = p.roll;
	out.pitchDeg = p.pitch;
	out.yawDeg = p.yaw;
	out.lateralG = p.lateralAcceleration;
	out.longitudinalG = p.longitudinalAcceleration;
	return std::isfinite(out.rollDeg) && std::isfinite(out.pitchDeg) && std::isfinite(out.yawDeg);
}

} // namespace ovrmc::wizard
