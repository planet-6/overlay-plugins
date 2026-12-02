#include "DisplaceMath.h"

#include <algorithm>
#include <cmath>

namespace displacemath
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

double SpanFraction( double span, Unit unit, double frameSeconds, float bpm )
{
	if( !std::isfinite( span ) || span <= 0.0 )
		return 0.0;

	double fraction = 0.0;
	switch( unit )
	{
	case Unit::Frames:
		fraction = 1.0 / span;
		break;
	case Unit::Seconds:
		fraction = frameSeconds / span;
		break;
	case Unit::Beats:
		fraction = frameSeconds / ( span * 60.0 / static_cast< double >( SanitizeBpm( bpm ) ) );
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
	double wrapped = std::fmod( phase, kPhaseWrap );
	if( wrapped < 0.0 )
		wrapped += kPhaseWrap;
	// fmod of a value just below a negative multiple can land on kPhaseWrap
	// itself after the += above; [0, kPhaseWrap) is the contract.
	return wrapped >= kPhaseWrap ? 0.0 : wrapped;
}

double PhaseStep( double period, Unit unit, double frameSeconds, float bpm )
{
	return SpanFraction( period, unit, frameSeconds, bpm );
}

double SmearKeep( double smear, Unit unit, double frameSeconds, float bpm )
{
	if( !std::isfinite( smear ) || smear <= 0.0 )
		return 0.0;
	// kFadeFloor ^ fraction: after `smear` units the product of every frame's
	// factor is exactly kFadeFloor, whatever the frame rate was on the way.
	return std::pow( kFadeFloor, SpanFraction( smear, unit, frameSeconds, bpm ) );
}

double AdvectGain( double smear, Unit unit, double frameSeconds, float bpm )
{
	if( !std::isfinite( smear ) || smear <= 0.0 )
		return 0.0;
	return std::log( 1.0 / kFadeFloor ) * SpanFraction( smear, unit, frameSeconds, bpm );
}
}// namespace displacemath
