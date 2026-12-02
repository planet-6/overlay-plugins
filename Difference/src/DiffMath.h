#pragma once

// Everything Difference decides on the CPU, as free functions with no GL and
// no plugin state, so tools/test_difference.cpp drives the exact code the
// plugin runs (Delayer's DelayMath pattern).
namespace diffmath
{
enum class Unit
{
	Frames  = 0,
	Seconds = 1,
	Beats   = 2,
};

Unit        UnitFromIndex( int index );// anything unknown -> Seconds (the default)
const char* UnitLabel( Unit unit );    // "frames" / "seconds" / "beats", for the Decay label

// Resolume sends its BPM through FF_SET_BEATINFO; a host that never calls it
// leaves the SDK's own value, and a NaN / 0 / negative BPM must not turn into
// an infinite or negative trail.
constexpr float kDefaultBpm = 120.0f;
constexpr float kMinBpm     = 1.0f;
constexpr float kMaxBpm     = 999.0f;
float           SanitizeBpm( float bpm );

// A trail counts as gone once it is down to 1 % of where it started: 2.5/255,
// below what an LED wall shows as anything but black. "Decay = 2 seconds"
// therefore means "a moving edge is invisible two seconds after it stopped".
constexpr double kFadeFloor = 0.01;

// The longest frame step the decay will honour. A hitch (a stalled frame, a
// clip being dragged) must not wipe the whole trail in one go.
constexpr double kMaxFrameSeconds = 0.25;

// A gap longer than this between two rendered frames means the layer was off
// (clip stopped, column switched): the stored previous frame is stale and
// differencing against it would flash the whole picture as "movement".
constexpr double kResetGapSeconds = 0.5;

// Per-frame multiplier for the stored trail, so it falls to kFadeFloor after
// `decay` units. decay <= 0 means no trail at all (0): only this frame's
// movement shows. Frames ignore dt; Seconds and Beats use it, which keeps the
// trail the same length in time at 30, 60 or 144 fps.
double DecayFactor( double decay, Unit unit, double frameSeconds, float bpm );

// Seconds since the last frame, clamped to 0..kMaxFrameSeconds.
double ClampFrameSeconds( double lastSeconds, double nowSeconds );

// True when the history must be thrown away before this frame: first frame
// ever (lastSeconds < 0), a clock that went backwards, or a gap longer than
// kResetGapSeconds.
bool ShouldReset( double lastSeconds, double nowSeconds );
}// namespace diffmath
