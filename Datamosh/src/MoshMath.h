#pragma once

// Everything P6 Overlay Mosh decides on the CPU, as free functions and one small
// clock with no GL and no plugin state, so tools/test_datamosh.cpp drives the
// exact code the plugin runs (Delayer's DelayMath pattern, Difference's DiffMath).
namespace moshmath
{
enum class Unit
{
	Frames  = 0,
	Seconds = 1,
	Beats   = 2,
};

Unit        UnitFromIndex( int index );// anything unknown -> Seconds (the default)
const char* UnitLabel( Unit unit );    // "frames" / "seconds" / "beats", for the slider labels

// Resolume sends its BPM through FF_SET_BEATINFO; a host that never calls it
// leaves the SDK's own value, and a NaN / 0 / negative BPM must not turn into
// an infinite or negative interval.
constexpr float kDefaultBpm = 120.0f;
constexpr float kMinBpm     = 1.0f;
constexpr float kMaxBpm     = 999.0f;
float           SanitizeBpm( float bpm );

// The longest frame step honoured. A hitch must not fire several I-frames or
// throw the bloom memory away in one go.
constexpr double kMaxFrameSeconds = 0.25;

// A gap longer than this between two rendered frames means the layer was off
// (clip stopped, column switched): the previous frame is stale, the motion
// estimate against it would be garbage, so the history restarts (an I-frame).
constexpr double kResetGapSeconds = 0.5;

// Seconds since the last frame, clamped to 0..kMaxFrameSeconds.
double ClampFrameSeconds( double lastSeconds, double nowSeconds );

// True when the history must be thrown away before this frame: first frame
// ever (lastSeconds < 0), a clock that went backwards, or a gap.
bool ShouldReset( double lastSeconds, double nowSeconds );

// How much of `unit` this frame covers: 1 frame, frameSeconds, or beats at bpm.
double UnitsThisFrame( Unit unit, double frameSeconds, float bpm );

// Per-frame probability that one block heals (is refreshed from the clip on
// its own), so that a block's mean time in the mosh is `heal` units whatever
// the frame rate. heal <= 0 means never (0).
double HealProbability( double heal, Unit unit, double frameSeconds, float bpm );

// Bloom 0..1 -> per-frame weight of the remembered motion field. Bloom 1 is
// exactly 1: the vectors are held, the P-frame duplicated forever (the
// "bloom" of real datamoshing). Below that the memory fades with a time
// constant that grows sharply towards the top of the slider (keep per 1/60 s
// = 1 - (1 - bloom)^2), the same in time at 30, 60 or 144 fps.
double BloomKeep( double bloom, double frameSeconds );

// Block Size slider (px, real units) -> the block edge actually used: a
// multiple of 4 so a block is a whole number of quarter-resolution texels,
// clamped to 8..64.
int BlockSizeFromParam( float value );

// The host's bar phase (0..1 over one bar, from SetBeatInfo) is only trusted
// once it has been seen moving. A host that never sends it leaves the SDK's 0;
// a stopped transport holds it still -- both fall back to counting BPM time.
class BarPhaseTracker
{
public:
	// Call once per frame with the latest barPhase. Returns true while it is live.
	bool Update( float barPhase, double frameSeconds );
	bool Live() const { return live; }
	void Reset();

private:
	float  lastPhase   = -1.0f;
	double stillFor    = 0.0;
	bool   live        = false;
};

// When to fire an automatic I-frame.
//
//   Frames / Seconds, and Beats without a live bar phase: a counter of units
//   since the last I-frame (manual ones included), firing every `refresh`.
//   Beats with a live bar phase: on Arena's beat grid -- whenever the bar
//   position crosses a multiple of `refresh` beats (4 = every downbeat,
//   1 = every beat), assuming 4 beats to the bar.
//
// refresh <= 0: never.
class RefreshClock
{
public:
	static constexpr double kBeatsPerBar = 4.0;

	bool Advance( double refresh, Unit unit, double frameSeconds, float bpm, float barPhase, bool barPhaseLive );
	void Restart();// after any I-frame: the free-running counter starts again from 0

private:
	double sinceIFrame = 0.0;
	int    lastUnit    = -1;   // a Unit switch restarts the count: 50 frames are not 50 seconds
	double barCount    = 0.0;  // bars counted from the phase wraps
	float  lastPhase   = -1.0f;
	bool   gridValid   = false;// lastPhase / barCount hold a position
};
}// namespace moshmath
