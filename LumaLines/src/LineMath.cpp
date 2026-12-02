#include "LineMath.h"

#include <algorithm>
#include <cmath>

namespace linemath
{
namespace
{
constexpr float kPi = 3.14159265358979f;
}

int RowCount( float lines )
{
	if( !std::isfinite( lines ) )
		lines = kMinLines;
	lines = std::min( std::max( lines, kMinLines ), kMaxLines );
	return static_cast< int >( std::lround( lines ) );
}

int SampleCount( int viewportWidth )
{
	return std::min( std::max( viewportWidth / 2, kMinSamples ), kMaxSamples );
}

float FocalLength()
{
	return 1.0f / std::tan( kFovDegrees * 0.5f * kPi / 180.0f );
}

float RowV( int row, int rows )
{
	return ( static_cast< float >( row ) + 0.5f ) / static_cast< float >( std::max( rows, 1 ) );
}

ScreenPoint Project( float u, float v, float lift, const Camera& camera, int viewportWidth, int viewportHeight )
{
	// Plane units: x spans +-aspect, y spans +-1, the camera looks down -z
	// from z = focal, so at Tilt 0 the plane exactly fills the frame.
	const float focal = FocalLength();
	const float tilt  = camera.tiltDeg * kPi / 180.0f;
	const float yaw   = camera.rotateDeg * kPi / 180.0f;

	const float x = ( u - 0.5f ) * 2.0f * camera.aspect;
	const float y = ( v - 0.5f ) * 2.0f - kPivot;

	// Tilt: the top leans away (negative z) about the pivot row.
	float       y1 = y * std::cos( tilt ) + kPivot;
	const float z1 = -y * std::sin( tilt );

	// Rotate about the vertical axis.
	const float x2 = x * std::cos( yaw ) + z1 * std::sin( yaw );
	const float z2 = -x * std::sin( yaw ) + z1 * std::cos( yaw );

	// Lift straight up the view, AFTER the raster is placed: a lifted point
	// keeps its depth, so it lands exactly above its base on screen and
	// shrinks with distance like everything else.
	y1 += lift * camera.liftFrac * 2.0f;

	const float w = std::max( focal - z2, 0.05f * focal );
	ScreenPoint p;
	p.w = w;
	p.x = ( x2 * focal / camera.aspect * camera.zoom / w * 0.5f + 0.5f ) * static_cast< float >( viewportWidth );
	p.y = ( y1 * focal * camera.zoom / w * 0.5f + 0.5f ) * static_cast< float >( viewportHeight );
	return p;
}

float Luma( float r, float g, float b )
{
	return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

void HsbToRgb( float h, float s, float v, float& r, float& g, float& b )
{
	h = h - std::floor( h );
	s = std::min( std::max( s, 0.0f ), 1.0f );
	v = std::min( std::max( v, 0.0f ), 1.0f );
	const float h6 = h * 6.0f;
	const int   i  = static_cast< int >( std::floor( h6 ) ) % 6;
	const float f  = h6 - std::floor( h6 );
	const float p  = v * ( 1.0f - s );
	const float q  = v * ( 1.0f - s * f );
	const float t  = v * ( 1.0f - s * ( 1.0f - f ) );
	switch( i )
	{
	case 0: r = v, g = t, b = p; break;
	case 1: r = q, g = v, b = p; break;
	case 2: r = p, g = v, b = t; break;
	case 3: r = p, g = q, b = v; break;
	case 4: r = t, g = p, b = v; break;
	default: r = v, g = p, b = q; break;
	}
}
}// namespace linemath
