#pragma once

// Everything P6 Overlay Point decides on the CPU, as free functions with no GL
// and no plugin state, so tools/test_lumapoints.cpp drives the exact code the
// plugin runs (Difference's DiffMath / LumaLines' LineMath pattern).
//
// Project() is the CPU twin of Project() in shaders/lumapoints_points.vert.
// The plugin never calls it per point -- the GPU does that -- but the tests use
// it to say where a point *should* land at a given Depth / Tilt / Rotate / Zoom
// / FOV and then measure where the shader actually drew it. Change one, change
// the other.
namespace pointmath
{
// ---- The grid ----

// Density is a slider (FF_TYPE_STANDARD, stored as a float so the host's slider
// never snaps): points across the frame, rounded here, where it is used.
constexpr float kMinDensity = 16.0f;
constexpr float kMaxDensity = 480.0f;
int             ColumnCount( float density );

// Rows follow the output's aspect so the cells are square: 200 across a
// 1920 x 1080 frame is 200 x 113 points, 9.6 px apart both ways.
constexpr int kMaxRows = 1024;
int           RowCount( int columns, int viewportWidth, int viewportHeight );

// Point (col, row) sits at the centre of its cell: u = (col + 0.5) / cols,
// v = (row + 0.5) / rows, v measured from the BOTTOM (GL convention).
float CellCentre( int index, int count );

// ---- The camera ----

// The camera always sits at the distance where the flat picture (Depth 0)
// exactly fills the frame at Zoom 100, whatever the field of view. FOV
// therefore changes only how strongly depth reads (a wide lens exaggerates
// it), never how big the picture is -- a dolly zoom, so dragging it never
// throws the cloud off screen.
constexpr float kMinFov = 10.0f;
constexpr float kMaxFov = 90.0f;
float           FocalLength( float fovDegrees );// 1 / tan( fov / 2 ) = camera distance in plane units

// A point closer to the camera than this fraction of the camera distance is
// dropped: it would cover the whole frame (and at 0 divide by zero).
constexpr float kNearFraction = 0.08f;

struct Camera
{
	float aspect    = 16.0f / 9.0f;// viewport width / height
	float fovDeg    = 40.0f;
	float tiltDeg   = 0.0f;        // the cloud leans back about the X axis (top away)
	float rotateDeg = 0.0f;        // turn about the vertical axis, applied BEFORE tilt
	float zoom      = 1.0f;        // screen-space scale about the centre
	float depthFrac = 0.0f;        // Depth / 100: a white point comes this fraction of the frame height toward the camera
};

// A point of the cloud: u across (0 = left), v up (0 = bottom), drive 0..1 (the
// luma under it, or its inverse). Returns window pixels with y measured from
// the BOTTOM, w (distance from the camera along its axis) and the size factor
// (how much bigger than at the picture's own plane the point is drawn).
struct ScreenPoint
{
	float x = 0.0f, y = 0.0f, w = 1.0f, scale = 1.0f;
	bool  visible = true;
};
ScreenPoint Project( float u, float v, float drive, const Camera& camera, int viewportWidth, int viewportHeight );

// The order the GPU walks the grid in, so that for Blend = Solid the farthest
// points are drawn first (the depth test does the rest, this keeps the
// anti-aliased rims of near points from cutting holes in far ones). Derived
// from which way the plane faces after Rotate and Tilt; see CLAUDE.md "Solid".
struct DrawOrder
{
	bool columnsMajor = false;// walk column by column instead of row by row
	bool flipX        = false;// start at the right
	bool flipY        = false;// start at the top
};
DrawOrder FarFirst( float tiltDeg, float rotateDeg, float aspect );

// ---- Colour ----

// Rec. 709 luma -- HD video's own weights, on premultiplied colour, so a
// transparent pixel has no luma and pushes nothing.
float Luma( float r, float g, float b );

// Resolume's colour picker hands over hue / saturation / brightness 0..1.
void HsbToRgb( float h, float s, float v, float& r, float& g, float& b );

// Size by Brightness: a point's diameter is Point Size * SizeFactor. sqrt so
// the AREA (what the eye reads as brightness of a dot) follows the luma.
float SizeFactor( float drive, float sizeByBrightness01 );

// ---- Time: the auto-orbit clock ----

enum class Unit
{
	Frames  = 0,
	Seconds = 1,
	Beats   = 2,
};
Unit        UnitFromIndex( int index );// anything unknown -> Seconds (the default)
const char* UnitLabel( Unit unit );    // "frames" / "seconds" / "beats", for the Orbit Period label

// Resolume sends its BPM through FF_SET_BEATINFO; a host that never calls it
// leaves the SDK's own value, and a NaN / 0 / negative BPM must not turn into
// an infinite or negative orbit speed.
constexpr float kDefaultBpm = 120.0f;
constexpr float kMinBpm     = 1.0f;
constexpr float kMaxBpm     = 999.0f;
float           SanitizeBpm( float bpm );

// The longest frame step the clock honours: a hitch (a stalled frame, a layer
// switched back on after a minute) must not fling the camera half a turn.
constexpr double kMaxFrameSeconds = 0.25;
double           ClampFrameSeconds( double lastSeconds, double nowSeconds );// 0 on the first frame

// Fraction of one Orbit Period this frame covers. period <= 0 freezes (0).
// Frames ignore frameSeconds; Seconds and Beats use it, which keeps the orbit
// the same speed in time at 30, 60 or 144 fps.
double PhaseStep( double period, Unit unit, double frameSeconds, float bpm );
double WrapPhase( double phase );// into [0, 1)

// The orbit itself, from the accumulated phase. ACCUMULATED (phase += step)
// rather than time / period, so dragging the period or switching the Unit
// changes the speed from that frame on and never jumps the camera.
enum class Orbit
{
	Off   = 0,
	Swing = 1,// a figure eight: Range left and right, a third of Range up and down
	Spin  = 2,// a full turn about the vertical axis per period
};
Orbit OrbitFromIndex( int index );
void  OrbitAngles( Orbit orbit, double phase, float rangeDeg, float& tiltDeg, float& rotateDeg );
}// namespace pointmath
