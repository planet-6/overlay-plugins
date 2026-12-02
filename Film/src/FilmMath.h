#pragma once

#include <cstdint>

// Everything Film decides on the CPU, as free functions with no GL and no
// plugin state, so tools/test_film.cpp drives the exact code the plugin runs
// (Difference's DiffMath pattern).
namespace filmmath
{
// ---------------------------------------------------------------------------
// Time: the Trails unit, BPM, frame step, gap reset (copied from DiffMath)
// ---------------------------------------------------------------------------
enum class Unit
{
	Frames  = 0,
	Seconds = 1,
	Beats   = 2,
};

Unit        UnitFromIndex( int index );// anything unknown -> Seconds (the default)
const char* UnitLabel( Unit unit );    // "frames" / "seconds" / "beats", for the Trails label

// Resolume sends its BPM through FF_SET_BEATINFO; a host that never calls it
// leaves the SDK's own value, and a NaN / 0 / negative BPM must not turn into
// an infinite or negative trail.
constexpr float kDefaultBpm = 120.0f;
constexpr float kMinBpm     = 1.0f;
constexpr float kMaxBpm     = 999.0f;
float           SanitizeBpm( float bpm );

// A trail counts as gone once it is down to 1 % of where it started: 2.5/255,
// below what an LED wall shows as anything but black. "Trails = 0.5 seconds"
// therefore means "a highlight's afterimage is invisible half a second after
// the highlight moved on".
constexpr double kFadeFloor = 0.01;

// The longest frame step the decay will honour. A hitch must not wipe the
// whole trail in one go.
constexpr double kMaxFrameSeconds = 0.25;

// A gap longer than this between two rendered frames means the layer was off
// (clip stopped, column switched): the stored trail belongs to another moment
// and would flash an afterimage of a picture that is no longer there.
constexpr double kResetGapSeconds = 0.5;

// Per-frame multiplier for the stored trail, so it falls to kFadeFloor after
// `decay` units. decay <= 0 means no trail (0). Frames ignore dt; Seconds and
// Beats use it, which keeps the trail the same length in time at any fps.
double DecayFactor( double decay, Unit unit, double frameSeconds, float bpm );

// Seconds since the last frame, clamped to 0..kMaxFrameSeconds.
double ClampFrameSeconds( double lastSeconds, double nowSeconds );

// True when the history must be thrown away before this frame: first frame
// ever (lastSeconds < 0), a clock that went backwards, or a gap longer than
// kResetGapSeconds.
bool ShouldReset( double lastSeconds, double nowSeconds );

// ---------------------------------------------------------------------------
// Grain
// ---------------------------------------------------------------------------

// Film grain is a new pattern per exposed frame, and film runs at 24. Tying
// the pattern to the clock at 24 Hz (not to the host's frame count) keeps the
// grain the same texture at 30, 60 or 144 fps: at 60 fps every pattern is
// shown for two or three frames, which reads as film rather than as the
// fizzing per-frame video noise a 60 Hz pattern gives.
constexpr double kGrainRateHz = 24.0;

// Which grain pattern is showing at `seconds`. Wraps rather than overflows;
// the shader only hashes it.
std::uint32_t GrainSeed( double seconds );

// Standard deviation of the grain at Grain = 100 %, in mid-tones, as a
// fraction of full scale. 0.12 is already coarse 16 mm; the default 30 %
// (0.036) is a fine 35 mm stock.
constexpr float kGrainSigmaAtFull = 0.12f;
float           GrainSigma( float grainPercent );

// ---------------------------------------------------------------------------
// Glow and halation: one shared blur pyramid
// ---------------------------------------------------------------------------

// Levels in the downsample chain for a picture of this size. Level 0 is half
// resolution, each next one half again; the chain stops before a level would
// be smaller than kMinLevelSize pixels on its short side, and at kMaxLevels.
// The coarsest level decides the widest glow, so the glow's size is a fraction
// of the picture, not a pixel count: it looks the same at 720p and at 4K.
constexpr int kMaxLevels    = 7;
constexpr int kMinLevelSize = 8;
int           LevelCount( int width, int height );
// Size of level `level` (0 = half resolution), rounded up so no pixel is lost.
int LevelSize( int fullSize, int level );

// Size (0..100 %) -> how much each coarser level adds on top of the finer one
// in the upsample, s. The glow is sum_k s^k * level_k: small s keeps only the
// fine levels (a tight halo), s near 1 weighs the coarse levels equally (a
// wide haze).
constexpr float kSpreadMin = 0.50f;
constexpr float kSpreadMax = 1.25f;
float           SpreadFromSize( float sizePercent );

// 1 / sum_{k < levels} s^k: divides the pyramid sum back to "the brightness of
// a flat highlight", so changing the size spreads the light rather than also
// turning it up.
float PyramidNormalisation( float spread, int levels );

// Halation hue (0 = deep red, 100 = orange) -> tint, linear-ish RGB with red
// at 1. Real halation is red where it is faint and orange close to the source
// (the green layer catches only the strongest scatter, Dehancer's write-up).
struct Rgb
{
	float r, g, b;
};
Rgb HalationTint( float huePercent );

// How strong the glow and halation are at 100 %. Halation only shows the
// fall-off band outside a highlight (the blurred source minus the source
// itself), which is weaker than a flat bloom, so it gets more gain.
constexpr float kGlowGainAtFull     = 2.0f;
constexpr float kHalationGainAtFull = 2.5f;

// Soft knee of the highlight Threshold, in luminance: a pixel starts to count
// as highlight at Threshold - kKnee and fully at Threshold + kKnee, so
// animating Threshold never pops.
constexpr float kKnee = 0.1f;
}// namespace filmmath
