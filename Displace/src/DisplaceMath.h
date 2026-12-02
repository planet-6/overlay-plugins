#pragma once

// Everything Displace decides on the CPU, as free functions with no GL and no
// plugin state, so tools/test_displace.cpp drives the exact code the plugin
// runs (Difference's DiffMath pattern).
namespace displacemath
{
enum class Unit
{
	Frames  = 0,
	Seconds = 1,
	Beats   = 2,
};

Unit        UnitFromIndex( int index );// anything unknown -> Seconds (the default)
const char* UnitLabel( Unit unit );    // "frames" / "seconds" / "beats", for the Period and Smear labels

// Resolume sends its BPM through FF_SET_BEATINFO; a host that never calls it
// leaves the SDK's own value, and a NaN / 0 / negative BPM must not turn into
// an infinite or negative period.
constexpr float kDefaultBpm = 120.0f;
constexpr float kMinBpm     = 1.0f;
constexpr float kMaxBpm     = 999.0f;
float           SanitizeBpm( float bpm );

// The longest frame step the clock will honour. A hitch (a stalled frame, a
// clip being dragged) must not jump the flow or wipe the smear in one go.
constexpr double kMaxFrameSeconds = 0.25;

// A gap longer than this between two rendered frames means the layer was off
// (clip stopped, column switched): the smear history belongs to another
// picture and would flash in for a moment.
constexpr double kResetGapSeconds = 0.5;

// Seconds since the last frame, clamped to 0..kMaxFrameSeconds.
double ClampFrameSeconds( double lastSeconds, double nowSeconds );

// True when the history must be thrown away before this frame: first frame
// ever (lastSeconds < 0), a clock that went backwards, or a gap longer than
// kResetGapSeconds.
bool ShouldReset( double lastSeconds, double nowSeconds );

// The fraction of `span` (frames / seconds / beats) that this frame covers.
// Frames ignore dt (one frame is one frame); Seconds and Beats use it, which is
// what makes every time parameter frame-rate independent. span <= 0 -> 0.
double SpanFraction( double span, Unit unit, double frameSeconds, float bpm );

// ---- The flow clock ----
//
// The noise is a 3D field sliced along z, and z is our own phase: one Period
// moves it by exactly one lattice cell, which is about one full change of the
// pattern. The phase is ACCUMULATED (phase += frame / Period), never computed
// as time / Period, so dragging Period or switching Unit changes the speed from
// here on without jumping the picture.
//
// The noise lattice repeats every kPhaseWrap cells in every axis, so the phase
// (and the drift offset, in the same lattice units) is wrapped there with no
// visible seam -- a float that grows for hours would otherwise lose the
// precision the noise needs and start to step.
constexpr double kPhaseWrap = 256.0;
double           WrapPhase( double phase );// into [0, kPhaseWrap)

// Noise lattice cells per Scale-width. Gradient noise changes sign about
// twice per cell and its curl has eddies about half a cell across, so with
// one cell per Scale the swirls came out a third of the size the panel
// promised. Two Scale-widths per cell makes one swirl about Scale pixels.
// The shader has the same number (kCellsPerScale); the drift offset is kept
// in cells so it wraps with the lattice.
constexpr double kCellsPerScale = 0.5;

// Phase advance for this frame. period <= 0 freezes the flow (0).
double PhaseStep( double period, Unit unit, double frameSeconds, float bpm );

// ---- Smear (feedback) ----
//
// Smear is "time for a smear to fade to 1 %": after `smear` units with the
// picture held still the history is down to kFadeFloor of where it started,
// the same rule as Difference's Decay, so it is the same length in time at any
// frame rate.
constexpr double kFadeFloor = 0.01;

// Per-frame weight of the history. smear <= 0 means no feedback at all (0).
double SmearKeep( double smear, Unit unit, double frameSeconds, float bpm );

// Per-frame advection step, as a fraction of the displacement field. The
// history is moved by field * AdvectGain each frame. ln( 1 / kFadeFloor ) times
// the frame's fraction of Smear makes the expected distance a smear travels
// before it fades equal to the field itself (mean age = Smear / ln 100), so
// Amount means "how far the picture moves" with or without Smear. 0 when off.
double AdvectGain( double smear, Unit unit, double frameSeconds, float bpm );
}// namespace displacemath
