#pragma once

#include <cstdint>
#include <vector>

// Everything Luma Heat decides on the CPU, as free functions with no GL and no
// plugin state, so tools/test_lumaheat.cpp drives the exact code the plugin
// runs (Difference's DiffMath pattern; the time half is a copy of DiffMath).
namespace heatmath
{
// ---------------------------------------------------------------------------
// Palettes
// ---------------------------------------------------------------------------

// Index = the Palette option's value. APPEND ONLY (src/PaletteStops.inc is
// generated in this order by tools/make_palettes.py): a saved composition
// stores the index, so inserting a palette would recolour every saved show.
enum Palette
{
	kIronbow   = 0,
	kRainbow   = 1,
	kRainbowHC = 2,
	kWhiteHot  = 3,
	kBlackHot  = 4,
	kArctic    = 5,
	kLava      = 6,
	kGlowbow   = 7,
	kInferno   = 8,
	kMagma     = 9,
};

// Measured tables are dense, so they interpolate in plain sRGB bytes and
// rebuild exactly. The hand-built ones (Arctic, Lava) have a few far-apart
// stops; between those, OKLab keeps the lightness even and a blue-to-gold step
// passes through a clean neutral instead of a dark, muddy sRGB midpoint.
enum class Space
{
	Srgb,
	Oklab,
};

struct Stop
{
	float position;// 0..1
	float r, g, b; // 0..255, sRGB-encoded
};

struct PaletteDef
{
	const char*         name;
	Space               space;
	std::vector< Stop > stops;
};

const std::vector< PaletteDef >& Palettes();
int                              PaletteCount();
const char*                      PaletteName( int index );// anything unknown -> Ironbow's name

// The palette's colour at t (0 = cold, 1 = hot), 0..255 sRGB. t is clamped.
void EvaluatePalette( int index, float t, float rgbOut[ 3 ] );

// Width of one palette row in the lookup texture. 256 matches an 8-bit input
// step for step; the shader filters linearly between texels, so a 16-bit
// blurred luminance still lands between two of them smoothly.
constexpr int kPaletteWidth = 256;

// The whole lookup texture, RGBA8, one row per palette in option order,
// kPaletteWidth x PaletteCount(). Texel i of a row is the colour at i / 255.
std::vector< std::uint8_t > BuildPaletteTexture();

// ---------------------------------------------------------------------------
// Levels: which brightness is "cold" and which is "hot"
// ---------------------------------------------------------------------------

// t = clamp( ( luma - low ) / ( high - low ), 0, 1 ) ^ ( 1 / gamma )
//
// The same formula is in shaders/lumaheat_output.frag; the test renders a grey
// ramp and compares the two. High below Low is legal and inverts the mapping
// (a quick Black-Hot of any palette); High == Low becomes a hard threshold.
// Gamma > 1 lifts the middle (more of the picture reads hot), < 1 pushes it
// down so only the brightest parts glow.
float HeatFromLuma( float luma, float low, float high, float gamma );

// The smallest |high - low| the mapping divides by.
constexpr float kMinLevelSpan = 1e-4f;

// ---------------------------------------------------------------------------
// Time: the Heat Decay of the motion boost (a copy of Difference's DiffMath)
// ---------------------------------------------------------------------------

enum class Unit
{
	Frames  = 0,
	Seconds = 1,
	Beats   = 2,
};

Unit        UnitFromIndex( int index );// anything unknown -> Seconds (the default)
const char* UnitLabel( Unit unit );    // "frames" / "seconds" / "beats", for the Heat Decay label

// Resolume sends its BPM through FF_SET_BEATINFO; a host that never calls it
// leaves the SDK's own value, and a NaN / 0 / negative BPM must not turn into
// an infinite or negative decay.
constexpr float kDefaultBpm = 120.0f;
constexpr float kMinBpm     = 1.0f;
constexpr float kMaxBpm     = 999.0f;
float           SanitizeBpm( float bpm );

// Motion heat counts as gone once it is down to 1 % of where it started.
// "Heat Decay = 2 seconds" therefore means "a part that stopped moving has
// cooled to its plain brightness two seconds later".
constexpr double kFadeFloor = 0.01;

// The longest frame step the decay will honour: a hitch must not cool the
// whole picture in one go.
constexpr double kMaxFrameSeconds = 0.25;

// A gap longer than this between two rendered frames means the layer was off;
// the stored previous frame is stale and differencing against it would heat
// the whole picture as "movement".
constexpr double kResetGapSeconds = 0.5;

// Per-frame multiplier for the stored motion heat, so it falls to kFadeFloor
// after `decay` units; decay <= 0 -> 0 (only this frame's movement). Frames
// ignore dt; Seconds and Beats use it, so the fade is the same length in time
// at any frame rate.
double DecayFactor( double decay, Unit unit, double frameSeconds, float bpm );

// Seconds since the last frame, clamped to 0..kMaxFrameSeconds.
double ClampFrameSeconds( double lastSeconds, double nowSeconds );

// First frame ever, a clock that went backwards, or a gap > kResetGapSeconds.
bool ShouldReset( double lastSeconds, double nowSeconds );
}// namespace heatmath
