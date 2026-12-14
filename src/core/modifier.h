// Parts of this file are a port of source code of OpenXR-MotionCompensation
// (https://github.com/BuzzteeBear/OpenXR-MotionCompensation), Copyright (c) 2022 Sebastian Veith, published under
// the GNU LGPL 2.1 and used here under the GNU GPL 3 as that licence permits. See THIRD-PARTY-NOTICES.md.
// Pose modifier: port of OXRMC modifier.cpp. Internal to ovrmc_core.
#pragma once
#include "../shared/math.h"
#include "../shared/settings.h"

namespace ovrmc {

// Tracker stage: scales the movement of `cur` relative to `ref` (rotation as Euler angles,
// translation per axis), both expressed in the forward frame (rotation `fwd`).
// Factors in DofIndex order. Returns `cur` unchanged when all factors are 1.
Pose modifyTrackerPose(const Pose& cur, const Pose& ref, const Quat& fwd, const Dof& factor);

// HMD stage: rescales the correction `delta` as it applies to the uncompensated HMD pose.
Pose modifyHmdDelta(const Pose& delta, const Pose& hmdWorld, const Quat& fwd, const Dof& factor);

inline bool modifierScalesRotation(const Dof& f) { return f[kYaw] != 1.0 || f[kRoll] != 1.0 || f[kPitch] != 1.0; }
inline bool modifierScalesTranslation(const Dof& f) { return f[kSway] != 1.0 || f[kSurge] != 1.0 || f[kHeave] != 1.0; }

} // namespace ovrmc
