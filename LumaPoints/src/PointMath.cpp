#include "PointMath.h"

#include <algorithm>
#include <cmath>

namespace pointmath
{
namespace
{
constexpr double kPi  = 3.14159265358979323846;
constexpr float  kPiF = 3.14159265358979f;
}// namespace

int ColumnCount( float density )
{
	if( !std::isfinite( density ) )
		density = kMinDensity;
	density = std::min( std::max( density, kMinDensity ), kMaxDensity );
	return static_cast< int >( std::lround( density ) );
}

int RowCount( int columns, int viewportWidth, int viewportHeight )
{
	if( viewportWidth <= 0 || viewportHeight <= 0 )
		return 1;
	const double rows = static_cast< double >( columns ) * viewportHeight / viewportWidth;
	return std::min( std::max( static_cast< int >( std::lround( rows ) ), 1 ), kMaxRows );
}

float CellCentre( int index, int count )
{
	return ( static_cast< float >( index ) + 0.5f ) / static_cast< float >( std::max( count, 1 ) );
}

float FocalLength( float fovDegrees )
{
	if( !std::isfinite( fovDegrees ) )
		fovDegrees = 40.0f;
	fovDegrees = std::min( std::max( fovDegrees, kMinFov ), kMaxFov );
	return 1.0f / std::tan( fovDegrees * 0.5f * kPiF / 180.0f );
}

ScreenPoint Project( float u, float v, float drive, const Camera& camera, int viewportWidth, int viewportHeight )
{
	// Plane units: x spans +-aspect, y spans +-1, z points at the camera, which
	// looks down -z from z = focal. At Depth 0 / Zoom 1 the plane fills the frame.
	const float focal = FocalLength( camera.fovDeg );
	const float tilt  = camera.tiltDeg * kPiF / 180.0f;
	const float yaw   = camera.rotateDeg * kPiF / 180.0f;

	const float x = ( u - 0.5f ) * 2.0f * camera.aspect;
	const float y = ( v - 0.5f ) * 2.0f;
	const float z = drive * camera.depthFrac * 2.0f;// a fraction of the frame HEIGHT (2 units)

	// Rotate about the vertical axis first, then tilt: the camera orbits the
	// cloud's centre, elevation last, like a turntable seen from above.
	const float x1 = x * std::cos( yaw ) + z * std::sin( yaw );
	const float z1 = -x * std::sin( yaw ) + z * std::cos( yaw );
	const float y2 = y * std::cos( tilt ) + z1 * std::sin( tilt );
	const float z2 = -y * std::sin( tilt ) + z1 * std::cos( tilt );

	ScreenPoint p;
	p.w       = focal - z2;
	p.visible = p.w > kNearFraction * focal;
	const float w = std::max( p.w, kNearFraction * focal );
	p.scale       = focal / w * camera.zoom;
	p.x           = ( x1 * focal / camera.aspect * camera.zoom / w * 0.5f + 0.5f ) * static_cast< float >( viewportWidth );
	p.y           = ( y2 * focal * camera.zoom / w * 0.5f + 0.5f ) * static_cast< float >( viewportHeight );
	return p;
}

DrawOrder FarFirst( float tiltDeg, float rotateDeg, float aspect )
{
	// How the view-space z (bigger = nearer) changes across the grid, from
	// Project(): d z2 / d u and d z2 / d v at drive 0.
	const float tilt = tiltDeg * kPiF / 180.0f;
	const float yaw  = rotateDeg * kPiF / 180.0f;
	const float dzdu = -std::sin( yaw ) * std::cos( tilt ) * 2.0f * aspect;
	const float dzdv = -std::sin( tilt ) * 2.0f;

	DrawOrder order;
	// Walk the axis along which depth changes most as the OUTER loop: rows of
	// points at one depth are then drawn together, farthest row first.
	order.columnsMajor = std::fabs( dzdu ) > std::fabs( dzdv );
	order.flipX        = dzdu < 0.0f;// right side farther: start at the right
	order.flipY        = dzdv < 0.0f;// top farther: start at the top
	return order;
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

float SizeFactor( float drive, float sizeByBrightness01 )
{
	drive              = std::min( std::max( drive, 0.0f ), 1.0f );
	sizeByBrightness01 = std::min( std::max( sizeByBrightness01, 0.0f ), 1.0f );
	return 1.0f + ( std::sqrt( drive ) - 1.0f ) * sizeByBrightness01;
}

Unit UnitFromIndex( int index )
{
	switch( index )
	{
	case 0:
		return Unit::Frames;
	case 2:
		return Unit::Beats;
	default:
		return Unit::Seconds;
	}
}

const char* UnitLabel( Unit unit )
{
	switch( unit )
	{
	case Unit::Frames:
		return "frames";
	case Unit::Beats:
		return "beats";
	case Unit::Seconds:
		break;
	}
	return "seconds";
}

float SanitizeBpm( float bpm )
{
	if( !std::isfinite( bpm ) || bpm <= 0.0f )
		return kDefaultBpm;
	return std::min( std::max( bpm, kMinBpm ), kMaxBpm );
}

double ClampFrameSeconds( double lastSeconds, double nowSeconds )
{
	if( lastSeconds < 0.0 || !std::isfinite( nowSeconds ) )
		return 0.0;
	return std::min( std::max( nowSeconds - lastSeconds, 0.0 ), kMaxFrameSeconds );
}

double PhaseStep( double period, Unit unit, double frameSeconds, float bpm )
{
	if( !std::isfinite( period ) || period <= 0.0 )
		return 0.0;
	double fraction = 0.0;
	switch( unit )
	{
	case Unit::Frames:
		fraction = 1.0 / period;
		break;
	case Unit::Seconds:
		fraction = frameSeconds / period;
		break;
	case Unit::Beats:
		fraction = frameSeconds / ( period * 60.0 / static_cast< double >( SanitizeBpm( bpm ) ) );
		break;
	}
	if( !std::isfinite( fraction ) || fraction < 0.0 )
		return 0.0;
	return fraction;
}

double WrapPhase( double phase )
{
	if( !std::isfinite( phase ) )
		return 0.0;
	double wrapped = phase - std::floor( phase );
	return wrapped >= 1.0 ? 0.0 : wrapped;
}

Orbit OrbitFromIndex( int index )
{
	switch( index )
	{
	case 0:
		return Orbit::Off;
	case 2:
		return Orbit::Spin;
	default:
		return Orbit::Swing;
	}
}

void OrbitAngles( Orbit orbit, double phase, float rangeDeg, float& tiltDeg, float& rotateDeg )
{
	const double a = 2.0 * kPi * phase;
	switch( orbit )
	{
	case Orbit::Off:
		break;
	case Orbit::Swing:
		// A figure eight through the static view: at phase 0 and 0.5 the
		// camera is exactly where Tilt / Rotate put it, so switching Orbit on
		// starts from the picture already on screen.
		rotateDeg += rangeDeg * static_cast< float >( std::sin( a ) );
		tiltDeg += rangeDeg / 3.0f * static_cast< float >( std::sin( 2.0 * a ) );
		break;
	case Orbit::Spin:
		rotateDeg += static_cast< float >( 360.0 * phase );
		break;
	}
}
}// namespace pointmath
