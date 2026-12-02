#include "MoshMath.h"

#include <algorithm>
#include <cmath>

namespace moshmath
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

double UnitsThisFrame( Unit unit, double frameSeconds, float bpm )
{
	switch( unit )
	{
	case Unit::Frames:
		return 1.0;
	case Unit::Beats:
		return frameSeconds * static_cast< double >( SanitizeBpm( bpm ) ) / 60.0;
	case Unit::Seconds:
		break;
	}
	return frameSeconds;
}

double HealProbability( double heal, Unit unit, double frameSeconds, float bpm )
{
	if( !std::isfinite( heal ) || heal <= 0.0 )
		return 0.0;
	const double units = UnitsThisFrame( unit, frameSeconds, bpm );
	// A memoryless refresh: the chance a block survives `heal` units is 1/e,
	// and the product of every frame's survival is the same at any frame rate.
	return 1.0 - std::exp( -units / heal );
}

double BloomKeep( double bloom, double frameSeconds )
{
	if( !std::isfinite( bloom ) || bloom <= 0.0 )
		return 0.0;
	if( bloom >= 1.0 )
		return 1.0;
	const double per60 = 1.0 - ( 1.0 - bloom ) * ( 1.0 - bloom );
	return std::pow( per60, frameSeconds * 60.0 );
}

int BlockSizeFromParam( float value )
{
	if( !std::isfinite( value ) )
		return 16;
	const int rounded = static_cast< int >( std::lround( value / 4.0f ) ) * 4;
	return std::min( std::max( rounded, 8 ), 64 );
}

bool BarPhaseTracker::Update( float barPhase, double frameSeconds )
{
	if( !std::isfinite( barPhase ) )
	{
		live = false;
		return live;
	}
	if( lastPhase >= 0.0f && std::fabs( barPhase - lastPhase ) > 1e-6f )
	{
		live     = true;
		stillFor = 0.0;
	}
	else
	{
		// Unchanged for a whole second: at any tempo above 15 BPM a live
		// phase moves further than that, so the host is not sending it (or
		// the transport is stopped).
		stillFor += frameSeconds;
		if( stillFor > 1.0 )
			live = false;
	}
	lastPhase = barPhase;
	return live;
}

void BarPhaseTracker::Reset()
{
	lastPhase = -1.0f;
	stillFor  = 0.0;
	live      = false;
}

void RefreshClock::Restart()
{
	sinceIFrame = 0.0;
}

bool RefreshClock::Advance( double refresh, Unit unit, double frameSeconds, float bpm, float barPhase, bool barPhaseLive )
{
	if( static_cast< int >( unit ) != lastUnit )
	{
		sinceIFrame = 0.0;
		lastUnit    = static_cast< int >( unit );
	}
	const bool useGrid = unit == Unit::Beats && barPhaseLive && std::isfinite( barPhase );
	if( !useGrid )
		gridValid = false;

	if( !std::isfinite( refresh ) || refresh <= 0.0 )
	{
		sinceIFrame = 0.0;
		if( useGrid )
		{
			lastPhase = barPhase;
			gridValid = false;
		}
		return false;
	}

	if( useGrid )
	{
		const double phase = std::min( std::max( static_cast< double >( barPhase ), 0.0 ), 1.0 );
		if( !gridValid )
		{
			// First frame on the grid: only remember where we are. Firing here
			// would put an I-frame wherever the user switched to Beats.
			barCount  = 0.0;
			lastPhase = static_cast< float >( phase );
			gridValid = true;
			return false;
		}
		double before = ( barCount + lastPhase ) * kBeatsPerBar;
		// A wrap (phase falling by more than half a bar) is the next bar.
		if( phase + 0.5 < lastPhase )
			barCount += 1.0;
		double after = ( barCount + phase ) * kBeatsPerBar;
		if( after < before )// a jump backwards (resync, tap): follow it, fire nothing
			before = after;
		lastPhase = static_cast< float >( phase );
		return std::floor( after / refresh + 1e-9 ) > std::floor( before / refresh + 1e-9 );
	}

	sinceIFrame += UnitsThisFrame( unit, frameSeconds, bpm );
	// The 1e-9 makes "exactly at refresh" count, so 120 frames of 1/60 s fire
	// at 2 s and not one frame late through rounding.
	if( sinceIFrame + 1e-9 < refresh )
		return false;
	sinceIFrame -= refresh;
	// Refresh dragged far down: do not fire a burst of catch-up I-frames.
	if( sinceIFrame >= refresh )
		sinceIFrame = 0.0;
	return true;
}
}// namespace moshmath
