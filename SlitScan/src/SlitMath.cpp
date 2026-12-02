#include "SlitMath.h"

#include <algorithm>
#include <cmath>

namespace slit
{
namespace
{
constexpr double kPi = 3.14159265358979323846;

float SanitizeDelay( float delay )
{
	if( !std::isfinite( delay ) || delay < 0.0f )
		return 0.0f;
	return delay;
}

float Clamp01( float v )
{
	if( !std::isfinite( v ) )
		return 0.0f;
	return std::min( std::max( v, 0.0f ), 1.0f );
}
}// namespace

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

float SanitizeFps( float fps )
{
	if( !std::isfinite( fps ) || fps <= 0.0f )
		return kDefaultFps;
	return std::min( std::max( fps, kMinFps ), kMaxFps );
}

double DelaySeconds( float delay, Unit unit, float bpm, float fps )
{
	const double d = SanitizeDelay( delay );
	switch( unit )
	{
	case Unit::Frames:
		return d / SanitizeFps( fps );
	case Unit::Beats:
		return d * 60.0 / SanitizeBpm( bpm );
	case Unit::Seconds:
	default:
		return d;
	}
}

int FramesNeeded( float delay, Unit unit, float bpm, float fps )
{
	const float d = SanitizeDelay( delay );
	if( d <= 0.0f )
		return 1;// no delay: the current frame, drawn live, is all there is
	double frames;
	if( unit == Unit::Frames )
		frames = std::ceil( static_cast< double >( d ) ) + 1.0;
	else
		frames = std::ceil( DelaySeconds( d, unit, bpm, fps ) * SanitizeFps( fps ) * 1.1 ) + 2.0;
	// Anything past ~16 M frames is already far beyond any budget; the clamp
	// only keeps the int conversion defined.
	return static_cast< int >( std::min( frames, 16.0e6 ) );
}

Map MapFromIndex( int index )
{
	switch( index )
	{
	case 1:
		return Map::Columns;
	case 2:
		return Map::Radius;
	case 3:
		return Map::Angle;
	case 4:
		return Map::Luma;
	default:
		return Map::Rows;
	}
}

float RawFraction( Map map, float px, float py, int width, int height, float cx, float cy, float luma )
{
	const float w = static_cast< float >( std::max( width, 1 ) );
	const float h = static_cast< float >( std::max( height, 1 ) );
	switch( map )
	{
	case Map::Rows:
		return height > 1 ? Clamp01( py / ( h - 1.0f ) ) : 0.0f;
	case Map::Columns:
		return width > 1 ? Clamp01( px / ( w - 1.0f ) ) : 0.0f;
	case Map::Radius:
	case Map::Angle:
	{
		// Pixel centres, in pixels, so a circle stays a circle on a wide
		// picture.
		const float x  = px + 0.5f;
		const float y  = py + 0.5f;
		const float ox = Clamp01( cx ) * w;
		const float oy = Clamp01( cy ) * h;
		const float dx = x - ox;
		const float dy = y - oy;
		if( map == Map::Radius )
		{
			// Normalised by the farthest corner, so the whole picture spans
			// 0..1 wherever the centre is.
			const float fx   = std::max( ox, w - ox );
			const float fy   = std::max( oy, h - oy );
			const float reach = std::sqrt( fx * fx + fy * fy );
			return reach > 0.0f ? Clamp01( std::sqrt( dx * dx + dy * dy ) / reach ) : 0.0f;
		}
		// 0 straight up, growing clockwise on screen (y grows downwards here).
		double a = std::atan2( static_cast< double >( dx ), static_cast< double >( -dy ) );
		if( a < 0.0 )
			a += 2.0 * kPi;
		return Clamp01( static_cast< float >( a / ( 2.0 * kPi ) ) );
	}
	case Map::Luma:
		return Clamp01( luma );
	}
	return 0.0f;
}

float CurveExponent( float curve )
{
	const float c = std::isfinite( curve ) ? std::min( std::max( curve, -1.0f ), 1.0f ) : 0.0f;
	return std::pow( 4.0f, -c );
}

float ShapeFraction( float fraction, bool reverse, float curve, float steps )
{
	float f = Clamp01( fraction );
	if( reverse )
		f = 1.0f - f;
	f = std::pow( f, CurveExponent( curve ) );
	const int n = std::isfinite( steps ) ? static_cast< int >( std::lround( steps ) ) : 0;
	if( n >= 2 )
	{
		const float band = std::min( std::floor( f * static_cast< float >( n ) ), static_cast< float >( n - 1 ) );
		f                = band / static_cast< float >( n - 1 );
	}
	return f;
}

std::uint64_t FrameBytes( int width, int height )
{
	if( width <= 0 || height <= 0 )
		return 0;
	return static_cast< std::uint64_t >( width ) * static_cast< std::uint64_t >( height ) * kBytesPerPixel;
}

int BudgetFrames( int width, int height, std::uint64_t budgetBytes, int maxFramesTotal )
{
	const std::uint64_t perFrame = FrameBytes( width, height );
	if( perFrame == 0 || maxFramesTotal <= 0 )
		return 0;
	const std::uint64_t fit = budgetBytes / perFrame;
	return static_cast< int >( std::min< std::uint64_t >( fit, static_cast< std::uint64_t >( maxFramesTotal ) ) );
}

int NextChunkLayers( int chunkCount, int allocated, int needed, int budgetFrames, int maxLayersPerChunk )
{
	if( needed <= 1 || allocated >= needed || chunkCount >= kMaxChunks || maxLayersPerChunk <= 0 )
		return 0;
	const int room = budgetFrames - allocated;
	if( room <= 0 )
		return 0;
	long long size = std::max< long long >( needed - allocated, allocated );
	if( allocated > 0 )// the first chunk is just what is needed
		size = std::max< long long >( size, static_cast< long long >( kMinChunkLayers ) << chunkCount );
	size = std::max< long long >( size, 2 );
	size           = std::min< long long >( size, maxLayersPerChunk );
	size           = std::min< long long >( size, room );
	return static_cast< int >( size );
}

bool LocateSlot( int slot, const std::vector< int >& chunkSizes, int& chunk, int& layer )
{
	if( slot < 0 )
		return false;
	int start = 0;
	for( size_t c = 0; c < chunkSizes.size(); ++c )
	{
		if( slot < start + chunkSizes[ c ] )
		{
			chunk = static_cast< int >( c );
			layer = slot - start;
			return true;
		}
		start += chunkSizes[ c ];
	}
	return false;
}

void HistorySize( int pictureWidth, int pictureHeight, float qualityPercent, int& outWidth, int& outHeight )
{
	float q = std::isfinite( qualityPercent ) ? qualityPercent : 100.0f;
	q       = std::min( std::max( q, kMinQualityPercent ), 100.0f ) / 100.0f;
	outWidth  = std::max( 1, static_cast< int >( std::lround( std::max( pictureWidth, 0 ) * q ) ) );
	outHeight = std::max( 1, static_cast< int >( std::lround( std::max( pictureHeight, 0 ) * q ) ) );
}

bool ShouldReset( double lastSeconds, double nowSeconds )
{
	if( lastSeconds < 0.0 )
		return false;
	return nowSeconds < lastSeconds || nowSeconds - lastSeconds > kResetGapSeconds;
}

void FpsEstimator::Tick( double nowSeconds )
{
	if( last >= 0.0 )
	{
		const double dt = nowSeconds - last;
		if( dt > 0.0 && dt <= 1.0 )
			avgInterval = avgInterval * 0.9 + dt * 0.1;
	}
	last = nowSeconds;
}

float FpsEstimator::Fps() const
{
	return SanitizeFps( static_cast< float >( 1.0 / avgInterval ) );
}

void FpsEstimator::Reset()
{
	last        = -1.0;
	avgInterval = 1.0 / kDefaultFps;
}

void History::AddSlots( int first, int count )
{
	++generation;
	for( int i = 0; i < count; ++i )
		freeSlots.push_back( first + i );
	capacity += std::max( count, 0 );
}

int History::Push( double time )
{
	int slot;
	if( !freeSlots.empty() )
	{
		slot = freeSlots.front();
		freeSlots.pop_front();
	}
	else if( !entries.empty() )
	{
		slot = entries.back().slot;
		entries.pop_back();
	}
	else
	{
		return -1;
	}
	entries.push_front( Entry{ slot, time } );
	return slot;
}

void History::Clear()
{
	++generation;
	// Hand the slots back in ascending order so a cleared history refills
	// exactly like a fresh one.
	std::vector< int > all( freeSlots.begin(), freeSlots.end() );
	for( const Entry& e : entries )
		all.push_back( e.slot );
	std::sort( all.begin(), all.end() );
	entries.clear();
	freeSlots.assign( all.begin(), all.end() );
}

void History::Reset()
{
	++generation;
	entries.clear();
	freeSlots.clear();
	capacity = 0;
}

const History::Entry& History::AtAge( int age ) const
{
	const int clamped = std::min( std::max( age, 0 ), Size() - 1 );
	return entries[ static_cast< size_t >( clamped ) ];
}

double History::FractionalAgeForTime( double targetTime ) const
{
	if( entries.empty() || !std::isfinite( targetTime ) )
		return 0.0;
	if( targetTime >= entries.front().time )
		return 0.0;
	if( targetTime <= entries.back().time )
		return static_cast< double >( Size() - 1 );
	// entries are newest first, so times DEcrease with the index: find the
	// first entry not newer than the target; the one before it is newer.
	int lo = 0, hi = Size();
	while( lo < hi )
	{
		const int mid = ( lo + hi ) / 2;
		if( entries[ static_cast< size_t >( mid ) ].time > targetTime )
			lo = mid + 1;
		else
			hi = mid;
	}
	// lo >= 1 here: entries.front() is newer than the target.
	const double newer = entries[ static_cast< size_t >( lo - 1 ) ].time;
	const double older = entries[ static_cast< size_t >( lo ) ].time;
	const double span  = newer - older;
	const double t     = span > 0.0 ? ( newer - targetTime ) / span : 0.0;
	return static_cast< double >( lo - 1 ) + std::min( std::max( t, 0.0 ), 1.0 );
}

std::vector< std::pair< int, int > > History::Migrate( int newCapacity )
{
	++generation;
	std::vector< std::pair< int, int > > copies;
	const int keep = std::min( Size(), std::max( newCapacity, 0 ) );
	entries.resize( static_cast< size_t >( keep ) );
	for( int i = 0; i < keep; ++i )
	{
		Entry& e = entries[ static_cast< size_t >( i ) ];
		copies.emplace_back( e.slot, i );
		e.slot = i;
	}
	freeSlots.clear();
	for( int s = keep; s < newCapacity; ++s )
		freeSlots.push_back( s );
	capacity = std::max( newCapacity, 0 );
	return copies;
}

std::vector< int > History::CycleOrder() const
{
	std::vector< int > cycle;
	cycle.reserve( static_cast< size_t >( capacity ) );
	for( auto it = entries.rbegin(); it != entries.rend(); ++it )
		cycle.push_back( it->slot );
	cycle.insert( cycle.end(), freeSlots.begin(), freeSlots.end() );
	return cycle;
}

void FillAgeTable( std::vector< float >& out, float delay, Unit unit, float bpm, float fps, const History& history, int capacity, double now )
{
	out.assign( kAgeTableSize, 0.0f );
	const int size = history.Size();
	if( size <= 1 )
		return;// only the live frame: every pixel is live
	const double oldest  = static_cast< double >( size - 1 );
	double       d       = SanitizeDelay( delay );
	double       seconds = DelaySeconds( delay, unit, bpm, fps );
	if( size >= capacity )
	{
		// Full: nothing older is ever coming. Compress the ramp onto what is
		// held rather than clamp (see the header).
		d       = std::min( d, oldest );
		seconds = std::min( seconds, std::max( now - history.AtAge( size - 1 ).time, 0.0 ) );
	}
	for( int i = 0; i < kAgeTableSize; ++i )
	{
		const double f = static_cast< double >( i ) / static_cast< double >( kAgeTableSize - 1 );
		double       age;
		if( unit == Unit::Frames )
			age = d * f;
		else
			age = history.FractionalAgeForTime( now - seconds * f );
		out[ static_cast< size_t >( i ) ] = static_cast< float >( std::min( std::max( age, 0.0 ), oldest ) );
	}
}
}// namespace slit
