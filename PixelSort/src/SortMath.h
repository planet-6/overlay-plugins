#pragma once

#include <cstdint>

// Everything P6 Overlay Sort decides on the CPU, as free functions with no GL
// and no plugin state, so tools/test_pixelsort.cpp drives the exact code the
// plugin runs (Difference's DiffMath pattern). The per-line hash and the cell
// bounds are also written in GLSL (shaders/pixelsort_common.glsl); the two
// copies must agree bit for bit, and the test checks the GPU's spans against
// this one.
namespace sortmath
{
// ---- Time (Difference's DiffMath, same rules) ----
enum class Unit
{
	Frames  = 0,
	Seconds = 1,
	Beats   = 2,
};

Unit        UnitFromIndex( int index );// anything unknown -> Seconds (the default)
const char* UnitLabel( Unit unit );    // "frames" / "seconds" / "beats", for the Settle label

constexpr float kDefaultBpm = 120.0f;
constexpr float kMinBpm     = 1.0f;
constexpr float kMaxBpm     = 999.0f;
float           SanitizeBpm( float bpm );

// The longest frame step honoured: a hitch must not jump the sort ahead.
constexpr double kMaxFrameSeconds = 0.25;
// A longer gap between rendered frames means the layer was off (clip stopped,
// column switched): Progressive starts sorting again from the unsorted picture.
constexpr double kResetGapSeconds = 0.5;

double ClampFrameSeconds( double lastSeconds, double nowSeconds );
bool   ShouldReset( double lastSeconds, double nowSeconds );

// Fraction of one whole Settle that this frame covers. Frames ignore dt;
// Seconds and Beats use it, so the sort advances the same in time at any frame
// rate. settle <= 0 returns 1 (the whole sort in one frame).
double SettleFraction( double settle, Unit unit, double frameSeconds, float bpm );

// Odd-even transposition phases to run this frame. A span of n pixels is fully
// sorted after n phases, so a Settle sorts `phasesPerSettle` (= the cell
// length) phases. The fractional remainder is carried to the next frame, which
// is what keeps 30 fps and 60 fps on the same schedule. More than `cap` phases
// are not run (the GPU budget) and the excess is dropped rather than banked,
// so a slow frame cannot cause a burst later.
int PhasesThisFrame( double phasesPerSettle, double fraction, double& carry, int cap );

// ---- Geometry ----
// The sort runs in a "work space" whose rows are the lines being sorted: work
// pixel (u, v) is pixel u of line v, and +u is the sort direction. Picture
// centre P of work pixel (u, v):
//
//   P = PictureSize / 2 + ( u + 0.5 - centerU ) * dir + ( v + 0.5 - centerV ) * across
//
// in GL picture coordinates (y up). Angle is clockwise on screen from "right":
// 0 right, 90 down, 180 left, 270 up. At multiples of 90 degrees dir and
// across are exactly 0 / +-1, so the mapping is an exact integer permutation
// of the pixels (nothing resampled, nothing lost).
struct Geometry
{
	float dirX = 1.0f, dirY = 0.0f;      // along a line, GL picture space
	float acrossX = 0.0f, acrossY = 1.0f;// from one line to the next
	float centerU = 0.0f, centerV = 0.0f;// work-space centre (unpadded)
	int   workWidth  = 4;                // pixels per line, padded to a multiple of 4
	int   workHeight = 1;                // lines
	int   groups     = 1;                // workWidth / 4: the packed textures' width
	bool  axisAligned = true;
};

// Snaps an angle within kAxisSnapDegrees of a multiple of 90 onto it exactly.
constexpr float kAxisSnapDegrees = 0.01f;
Geometry        MakeGeometry( int pictureWidth, int pictureHeight, float angleDegrees );

// The packed textures are allocated once per picture size at the largest
// extent any angle needs (the diagonal), so turning Angle never reallocates.
int MaxWorkWidth( int pictureWidth, int pictureHeight ); // multiple of 4
int MaxWorkHeight( int pictureWidth, int pictureHeight );

// ---- Cells: the Length cap ----
// Every line is cut into cells of (about) Length pixels and a span never
// crosses a cell boundary. Cells are whole groups of 4 (the packed textures
// hold 4 pixels per texel), each line has its own random phase so the cuts do
// not line up into a visible seam, and Randomness shortens each line's cell
// by up to kLengthJitter of Length.
constexpr int   kMinCellLength   = 4;
constexpr int   kMaxCellLength   = 1024;
constexpr float kLengthJitter    = 0.75f;
constexpr float kThresholdJitter = 0.05f;// Randomness 100 % moves a line's band by +-0.05

int CellLength( float lengthPx );// rounded to a multiple of 4, clamped

std::uint32_t HashU( std::uint32_t x );
float         LineHash( int line, std::uint32_t salt );// [0, 1), 24 bits

// Bounds [start, end) of the cell holding pixel u of line v.
void CellBounds( int line, int u, int cellLength, float randomness, int workWidth, int& start, int& end );

// Per-line offset added to Low and High.
float ThresholdJitter( int line, float randomness );
}// namespace sortmath
