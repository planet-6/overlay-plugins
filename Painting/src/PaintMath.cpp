#include "PaintMath.h"

#include <algorithm>
#include <cmath>

namespace paintmath
{
Quality QualityFromIndex( int index )
{
	switch( index )
	{
	case 0:
		return Quality::Full;
	case 2:
		return Quality::Quarter;
	default:
		return Quality::Half;
	}
}

int QualityDivisor( Quality quality )
{
	switch( quality )
	{
	case Quality::Full:
		return 1;
	case Quality::Quarter:
		return 4;
	case Quality::Half:
		break;
	}
	return 2;
}

int WorkSize( int fullSize, int divisor )
{
	if( fullSize <= 0 )
		return 0;
	divisor = std::max( divisor, 1 );
	return std::max( 1, ( fullSize + divisor - 1 ) / divisor );
}

float TapStep( float radiusWork )
{
	if( !std::isfinite( radiusWork ) || radiusWork <= kMaxStepsPerRadius )
		return 1.0f;
	return radiusWork / kMaxStepsPerRadius;
}

int SourceLevel( float step )
{
	if( !std::isfinite( step ) || step < 2.0f )
		return 0;
	return std::min( kMaxSourceLevel, static_cast< int >( std::floor( std::log2( step ) ) ) );
}

int FlowDivisor( int divisor )
{
	divisor = std::max( divisor, 1 );
	return std::max( divisor, std::min( 2 * divisor, 4 ) );
}

float FlowSigma( float radiusOutput, int divisor )
{
	if( !std::isfinite( radiusOutput ) || radiusOutput < 0.0f )
		radiusOutput = 0.0f;
	const float sigmaOutput = 2.0f + 0.3f * radiusOutput;
	return std::max( 0.75f, sigmaOutput / static_cast< float >( std::max( divisor, 1 ) ) );
}

int BlurTaps( float sigma )
{
	if( !std::isfinite( sigma ) || sigma <= 0.0f )
		return 0;
	return std::min( kMaxBlurTaps, static_cast< int >( std::ceil( 2.5f * sigma ) ) );
}
}// namespace paintmath
