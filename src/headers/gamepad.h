#pragma once

namespace mod::directinput {

/// Poll the first non-XInput DirectInput8 controller's left stick (X/Y in [-1.0f, 1.0f], +Y = Up).
/// Returns true when the game window is focused and stick deflection is non-zero (0 deadzone).
bool PollLeftStick(float& outX, float& outY);

/// Same as `PollLeftStick`, but clamps diagonal vector magnitude to the unit circle (`|v| <= 1`).
bool PollLeftStickClamped(float& outX, float& outY);

} // namespace mod::directinput
