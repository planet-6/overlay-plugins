#include "FilmMath.h"

#include <algorithm>
#include <cmath>

namespace filmmath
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

double DecayFactor( double decay, Unit unit, double frameSeconds, float bpm )
{
	if( !std::isfinite( decay ) || decay <= 0.0 )
		return 0.0;

	// Fraction of the whole decay this frame covers.
	double fraction = 0.0;
	switch( unit )
	{
	case Unit::Frames:
		fraction = 1.0 / decay;
		break;
	case Unit::Seconds:
		fraction = frameSeconds / decay;
		break;
	case Unit::Beats:
		fraction = frameSeconds / ( decay * 60.0 / static_cast< double >( SanitizeBpm( bpm ) ) );
		break;
	}
	if( !std::isfinite( fraction ) || fraction < 0.0 )
		fraction = 0.0;
	// kFadeFloor ^ fraction: after `decay` units the product of every frame's
	// factor is exactly kFadeFloor, whatever the frame rate was on the way.
	return std::pow( kFadeFloor, fraction );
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

std::uint32_t GrainSeed( double seconds )
{
	if( !std::isfinite( seconds ) || seconds < 0.0 )
		return 0u;
	// fmod keeps the double -> integer conversion defined for any uptime.
	const double frames = std::floor( std::fmod( seconds * kGrainRateHz, 4294967296.0 ) );
	return static_cast< std::uint32_t >( frames );
}

float GrainSigma( float grainPercent )
{
	if( !std::isfinite( grainPercent ) )
		return 0.0f;
	return std::min( std::max( grainPercent, 0.0f ), 100.0f ) / 100.0f * kGrainSigmaAtFull;
}

int LevelSize( int fullSize, int level )
{
	const int divisor = 1 << ( level + 1 );
	return std::max( 1, ( fullSize + divisor - 1 ) / divisor );
}

int LevelCount( int width, int height )
{
	if( width <= 0 || height <= 0 )
		return 0;
	int levels = 0;
	while( levels < kMaxLevels && std::min( LevelSize( width, levels ), LevelSize( height, levels ) ) >= kMinLevelSize )
		++levels;
	// Even a tiny picture gets one level, so the glow never reads an
	// unallocated texture.
	return std::max( levels, 1 );
}

float SpreadFromSize( float sizePercent )
{
	if( !std::isfinite( sizePercent ) )
		sizePercent = 50.0f;
	const float t = std::min( std::max( sizePercent, 0.0f ), 100.0f ) / 100.0f;
	return kSpreadMin + ( kSpreadMax - kSpreadMin ) * t;
}

float PyramidNormalisation( float spread, int levels )
{
	double sum    = 0.0;
	double weight = 1.0;
	for( int i = 0; i < std::max( levels, 1 ); ++i )
	{
		sum += weight;
		weight *= spread;
	}
	return static_cast< float >( 1.0 / sum );
}

Rgb HalationTint( float huePercent )
{
	if( !std::isfinite( huePercent ) )
		huePercent = 35.0f;
	const float t = std::min( std::max( huePercent, 0.0f ), 100.0f ) / 100.0f;
	// Deep red (a touch of green so it is not a pure LED red) to warm orange.
	const Rgb red    = { 1.0f, 0.10f, 0.03f };
	const Rgb orange = { 1.0f, 0.50f, 0.12f };
	return { red.r + ( orange.r - red.r ) * t, red.g + ( orange.g - red.g ) * t, red.b + ( orange.b - red.b ) * t };
}
}// namespace filmmath
