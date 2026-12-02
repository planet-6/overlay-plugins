#pragma once

// Everything Luma Lines decides on the CPU, as free functions with no GL and
// no plugin state, so tools/test_lumalines.cpp drives the exact code the
// plugin runs (Difference's DiffMath pattern).
//
// Project() is the CPU twin of Project() in shaders/lumalines_lines.vert. The
// plugin never calls it per vertex -- the GPU does that -- but the tests use it
// to say where a line *should* land at a given Tilt / Rotate / Zoom and then
// measure where the shader actually drew it. Change one, change the other.
namespace linemath
{
// Lines is a slider (FF_TYPE_STANDARD, stored as a float so the host's slider
// never snaps); it is rounded here, where it is used.
constexpr float kMinLines = 8.0f;
constexpr float kMaxLines = 480.0f;
int             RowCount( float lines );

// Vertices along each line: one every two output pixels. Finer buys nothing
// (the luma under a line is box-filtered over that width anyway); coarser
// shows as straight facets on a steep edge at 4K.
constexpr int kMinSamples = 16;
constexpr int kMaxSamples = 1024;
int           SampleCount( int viewportWidth );

// The camera. Vertical field of view of a plain 36 degree lens: enough
// perspective that a tilted raster visibly recedes, little enough that it is
// still "a slight perspective" and not a fish-eye. The camera distance is
// chosen so that at Tilt 0 / Zoom 100 the raster exactly fills the frame.
constexpr float kFovDegrees = 36.0f;
float           FocalLength();// 1 / tan( fov / 2 )

// Where the raster tilts about, in plane units (-1 = bottom edge, 0 = centre,
// +1 = top). Below centre so that tilting back pushes the top of the picture
// away and up the frame keeps its bottom on screen, the way a terrain seen
// from above reads -- see CLAUDE.md "Pivot".
constexpr float kPivot = -0.5f;

struct Camera
{
	float aspect    = 16.0f / 9.0f;// viewport width / height
	float tiltDeg   = 0.0f;        // raster leans back about the X axis
	float rotateDeg = 0.0f;        // then turns about the vertical axis
	float zoom      = 1.0f;        // screen-space scale about the centre
	float liftFrac  = 0.0f;        // Height / 100: a white pixel lifts this fraction of the frame height
};

// A point of the raster: u across (0 = left), v up (0 = bottom), lift 0..1
// (the luma under it, or its inverse). Returns window pixels with y measured
// from the BOTTOM (GL convention) and w, the perspective divisor.
struct ScreenPoint
{
	float x = 0.0f, y = 0.0f, w = 1.0f;
};
ScreenPoint Project( float u, float v, float lift, const Camera& camera, int viewportWidth, int viewportHeight );

// Row r of `rows`, as v (bottom = 0). Rows sit at band centres, so with no
// lift and no tilt line r is at (r + 0.5) / rows of the frame height.
float RowV( int row, int rows );

// Rec. 709 luma -- HD video's own weights, on premultiplied colour, so a
// transparent pixel has no luma and lifts nothing.
float Luma( float r, float g, float b );

// Resolume's colour picker hands over hue / saturation / brightness 0..1.
void HsbToRgb( float h, float s, float v, float& r, float& g, float& b );
}// namespace linemath
