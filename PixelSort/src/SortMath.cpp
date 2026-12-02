#include "SortMath.h"

#include <algorithm>
#include <cmath>

namespace sortmath
{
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
	if( lastSeconds < 0.0 )
		return 0.0;
	return std::min( std::max( nowSeconds - lastSeconds, 0.0 ), kMaxFrameSeconds );
}

bool ShouldReset( double lastSeconds, double nowSeconds )
{
	return lastSeconds < 0.0 || nowSeconds < lastSeconds || nowSeconds - lastSeconds > kResetGapSeconds;
}

double SettleFraction( double settle, Unit unit, double frameSeconds, float bpm )
{
	if( !std::isfinite( settle ) || settle <= 0.0 )
		return 1.0;
	double fraction = 0.0;
	switch( unit )
	{
	case Unit::Frames:
		fraction = 1.0 / settle;
		break;
	case Unit::Seconds:
		fraction = frameSeconds / settle;
		break;
	case Unit::Beats:
		fraction = frameSeconds / ( settle * 60.0 / static_cast< double >( SanitizeBpm( bpm ) ) );
		break;
	}
	if( !std::isfinite( fraction ) || fraction < 0.0 )
		return 0.0;
	return fraction;
}

int PhasesThisFrame( double phasesPerSettle, double fraction, double& carry, int cap )
{
	if( !std::isfinite( carry ) || carry < 0.0 )
		carry = 0.0;
	if( !std::isfinite( phasesPerSettle ) || !std::isfinite( fraction ) || phasesPerSettle <= 0.0 || fraction <= 0.0 )
		return 0;
	carry += phasesPerSettle * fraction;
	// The tiny epsilon keeps an exact schedule exact: 60 frames of 1/60 s at
	// 128 phases per second must add up to 128, not 127.99999.
	const double whole = std::floor( carry + 1e-9 );
	carry              = std::max( carry - whole, 0.0 );
	if( whole > static_cast< double >( cap ) )
	{
		carry = 0.0;
		return cap;
	}
	return static_cast< int >( whole );
}

Geometry MakeGeometry( int pictureWidth, int pictureHeight, float angleDegrees )
{
	Geometry g;
	const double w = std::max( pictureWidth, 1 );
	const double h = std::max( pictureHeight, 1 );

	double a = std::isfinite( angleDegrees ) ? std::fmod( static_cast< double >( angleDegrees ), 360.0 ) : 0.0;
	if( a < 0.0 )
		a += 360.0;
	const double nearest = std::round( a / 90.0 ) * 90.0;
	double       c = 1.0, s = 0.0;
	g.axisAligned = std::fabs( a - nearest ) <= kAxisSnapDegrees;
	if( g.axisAligned )
	{
		// Exact 0 / +-1: cos( 90 deg ) in floating point is 6e-17, which would
		// turn the integer permutation into a resampling.
		static const double kCos[ 4 ] = { 1.0, 0.0, -1.0, 0.0 };
		static const double kSin[ 4 ] = { 0.0, 1.0, 0.0, -1.0 };
		const int           quarter   = ( static_cast< int >( nearest / 90.0 ) ) % 4;
		c                             = kCos[ quarter ];
		s                             = kSin[ quarter ];
	}
	else
	{
		const double r = a * 3.14159265358979323846 / 180.0;
		c              = std::cos( r );
		s              = std::sin( r );
	}
	// Screen angles are clockwise with y down; GL picture space has y up.
	g.dirX    = static_cast< float >( c );
	g.dirY    = static_cast< float >( -s );
	g.acrossX = static_cast< float >( s );
	g.acrossY = static_cast< float >( c );

	const double lineLength = w * std::fabs( c ) + h * std::fabs( s );
	const double lineCount  = w * std::fabs( s ) + h * std::fabs( c );
	g.centerU               = static_cast< float >( lineLength * 0.5 );
	g.centerV               = static_cast< float >( lineCount * 0.5 );
	const int length        = std::max( 1, static_cast< int >( std::ceil( lineLength - 1e-3 ) ) );
	g.groups                = ( length + 3 ) / 4;
	g.workWidth             = g.groups * 4;
	g.workHeight            = std::max( 1, static_cast< int >( std::ceil( lineCount - 1e-3 ) ) );
	g.groups                = std::min( g.groups, MaxWorkWidth( pictureWidth, pictureHeight ) / 4 );
	g.workWidth             = g.groups * 4;
	g.workHeight            = std::min( g.workHeight, MaxWorkHeight( pictureWidth, pictureHeight ) );
	return g;
}

int MaxWorkWidth( int pictureWidth, int pictureHeight )
{
	const double diagonal = std::hypot( std::max( pictureWidth, 1 ), std::max( pictureHeight, 1 ) );
	return ( static_cast< int >( std::ceil( diagonal ) ) + 3 ) / 4 * 4 + 4;
}

int MaxWorkHeight( int pictureWidth, int pictureHeight )
{
	const double diagonal = std::hypot( std::max( pictureWidth, 1 ), std::max( pictureHeight, 1 ) );
	return static_cast< int >( std::ceil( diagonal ) ) + 1;
}

int CellLength( float lengthPx )
{
	if( !std::isfinite( lengthPx ) )
		return kMaxCellLength;
	const int rounded = static_cast< int >( std::lround( lengthPx / 4.0f ) ) * 4;
	return std::min( std::max( rounded, kMinCellLength ), kMaxCellLength );
}

// "lowbias32" (Chris Wellons' hash-prospector), the same in GLSL. Public domain.
std::uint32_t HashU( std::uint32_t x )
{
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	return x;
}

float LineHash( int line, std::uint32_t salt )
{
	return static_cast< float >( HashU( static_cast< std::uint32_t >( line ) * 4u + salt ) >> 8 ) * ( 1.0f / 16777216.0f );
}

void CellBounds( int line, int u, int cellLength, float randomness, int workWidth, int& start, int& end )
{
	const float h1     = LineHash( line, 0u );
	const float h2     = LineHash( line, 1u );
	const float scale  = 1.0f - kLengthJitter * randomness * h1;
	const int   groups = std::max( 1, static_cast< int >( std::floor( static_cast< float >( cellLength / 4 ) * scale + 0.5f ) ) );
	const int   length = groups * 4;
	const int   phase  = 4 * static_cast< int >( std::floor( h2 * static_cast< float >( groups ) ) );
	const int   k      = u >= phase ? ( u - phase ) / length : -1;
	start              = std::max( phase + k * length, 0 );
	end                = std::min( phase + ( k + 1 ) * length, workWidth );
}

float ThresholdJitter( int line, float randomness )
{
	return randomness * kThresholdJitter * ( 2.0f * LineHash( line, 2u ) - 1.0f );
}
}// namespace sortmath
