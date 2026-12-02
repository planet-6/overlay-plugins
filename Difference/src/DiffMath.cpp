#include "DiffMath.h"

#include <algorithm>
#include <cmath>

namespace diffmath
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
}// namespace diffmath
