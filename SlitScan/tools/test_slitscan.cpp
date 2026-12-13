// Tests for P6 Overlay Slit, no Resolume and no window:
//
//   1. SlitMath, the CPU decisions (units, BPM, the map formulas, Curve and
//      Steps, the history ring, the chunk growth, the VRAM budget, the age
//      table with its warm-up clamp and its budget compression).
//   2. The REAL SlitScanPlugin class with its real shaders, run offscreen in a
//      CGL context the way Arena runs it: a host FBO bound, a padded input
//      texture (picture smaller than the hardware texture, read through
//      MaxUV), ProcessOpenGL once per frame, time driven by hand.
//
// The input ENCODES ITS FRAME NUMBER: R = 2n / 255, G = a top-to-bottom ramp,
// B = a left-to-right ramp. Because neighbouring frames are cross-faded, the
// output's R is exactly linear in the (fractional) age a pixel shows, so
// "which moment is this pixel from" is read straight off R; G and B prove the
// delayed frames are neither flipped nor shifted.
//
// Also: PNG snapshots of a moving, non-symmetric pattern to build/tests/, a
// thread stress of the setters, and the 1920x1080 GPU time and VRAM at the
// default settings. Run via tools/run_tests.sh.
#include "SlitMath.h"
#include "SlitScanPlugin.h"

#include <OpenGL/OpenGL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

static int failures = 0;
static int checks   = 0;

#define CHECK( cond )                                                     \
	do                                                                    \
	{                                                                     \
		++checks;                                                         \
		if( !( cond ) )                                                   \
		{                                                                 \
			std::printf( "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond ); \
			++failures;                                                   \
		}                                                                 \
	} while( 0 )

#define CHECK_NEAR( a, b, eps )                                                                        \
	do                                                                                                 \
	{                                                                                                  \
		++checks;                                                                                      \
		const double va_ = ( a ), vb_ = ( b );                                                         \
		if( !( std::fabs( va_ - vb_ ) <= ( eps ) ) )                                                   \
		{                                                                                              \
			std::printf( "FAIL %s:%d  %s = %.4f, expected %.4f\n", __FILE__, __LINE__, #a, va_, vb_ ); \
			++failures;                                                                                \
		}                                                                                              \
	} while( 0 )

// ---------------------------------------------------------------------------
// 1. SlitMath
// ---------------------------------------------------------------------------
static void TestMath()
{
	using namespace slit;

	// -- Units, BPM --
	CHECK( UnitFromIndex( 0 ) == Unit::Frames );
	CHECK( UnitFromIndex( 1 ) == Unit::Seconds );
	CHECK( UnitFromIndex( 2 ) == Unit::Beats );
	CHECK( UnitFromIndex( 9 ) == Unit::Seconds );
	CHECK( std::string( UnitLabel( Unit::Beats ) ) == "beats" );
	CHECK( std::string( UnitLabel( Unit::Seconds ) ) == "seconds" );
	CHECK( SanitizeBpm( 128.0f ) == 128.0f );
	CHECK( SanitizeBpm( 0.0f ) == kDefaultBpm );
	CHECK( SanitizeBpm( NAN ) == kDefaultBpm );
	CHECK( SanitizeBpm( 5000.0f ) == kMaxBpm );
	CHECK_NEAR( DelaySeconds( 2.0f, Unit::Beats, 120.0f, 60.0f ), 1.0, 1e-9 );
	CHECK_NEAR( DelaySeconds( 30.0f, Unit::Frames, 120.0f, 60.0f ), 0.5, 1e-9 );
	CHECK_NEAR( DelaySeconds( 1.5f, Unit::Seconds, 120.0f, 60.0f ), 1.5, 1e-9 );
	CHECK_NEAR( DelaySeconds( 1.0f, Unit::Beats, NAN, 60.0f ), 0.5, 1e-9 );// broken BPM -> 120
	CHECK( FramesNeeded( 0.0f, Unit::Seconds, 120.0f, 60.0f ) == 1 );
	CHECK( FramesNeeded( 12.0f, Unit::Frames, 120.0f, 60.0f ) == 13 );
	CHECK( FramesNeeded( 12.5f, Unit::Frames, 120.0f, 60.0f ) == 14 );
	CHECK( FramesNeeded( 1.0f, Unit::Seconds, 120.0f, 60.0f ) == 68 );// 60 * 1.1 + 2
	CHECK( FramesNeeded( -3.0f, Unit::Seconds, 120.0f, 60.0f ) == 1 );

	// -- The map: rows/columns hit 0 and 1 exactly at the first/last pixel --
	CHECK( MapFromIndex( 3 ) == Map::Angle );
	CHECK( MapFromIndex( 99 ) == Map::Rows );
	CHECK( RawFraction( Map::Rows, 5, 0, 160, 90, 0.5f, 0.5f, 0 ) == 0.0f );
	CHECK( RawFraction( Map::Rows, 5, 89, 160, 90, 0.5f, 0.5f, 0 ) == 1.0f );
	CHECK_NEAR( RawFraction( Map::Rows, 5, 44.5f, 160, 90, 0.5f, 0.5f, 0 ), 0.5, 1e-6 );
	CHECK( RawFraction( Map::Columns, 0, 40, 160, 90, 0.5f, 0.5f, 0 ) == 0.0f );
	CHECK( RawFraction( Map::Columns, 159, 40, 160, 90, 0.5f, 0.5f, 0 ) == 1.0f );
	CHECK( RawFraction( Map::Rows, 3, 3, 160, 1, 0.5f, 0.5f, 0 ) == 0.0f );// one-row picture: no divide by zero
	// Radius: the centre pixel ~0, the far corner ~1, normalised by the far
	// corner even with the centre off to one side.
	CHECK( RawFraction( Map::Radius, 79.5f, 44.5f, 160, 90, 0.5f, 0.5f, 0 ) < 1e-6 );
	CHECK( RawFraction( Map::Radius, 159, 89, 160, 90, 0.5f, 0.5f, 0 ) > 0.98f );
	CHECK( RawFraction( Map::Radius, 159, 89, 160, 90, 0.0f, 0.0f, 0 ) > 0.98f );
	CHECK( RawFraction( Map::Radius, 0, 0, 160, 90, 0.0f, 0.0f, 0 ) < 0.01f );
	// Angle: up 0, right 0.25, down 0.5, left 0.75 -- clockwise on screen.
	CHECK( RawFraction( Map::Angle, 79.5f, 10, 160, 90, 0.5f, 0.5f, 0 ) < 1e-6 );
	CHECK_NEAR( RawFraction( Map::Angle, 150, 44.5f, 160, 90, 0.5f, 0.5f, 0 ), 0.25, 1e-6 );
	CHECK_NEAR( RawFraction( Map::Angle, 79.5f, 80, 160, 90, 0.5f, 0.5f, 0 ), 0.5, 1e-6 );
	CHECK_NEAR( RawFraction( Map::Angle, 10, 44.5f, 160, 90, 0.5f, 0.5f, 0 ), 0.75, 1e-6 );
	CHECK_NEAR( RawFraction( Map::Luma, 0, 0, 160, 90, 0.5f, 0.5f, 0.3f ), 0.3, 1e-6 );
	CHECK( RawFraction( Map::Luma, 0, 0, 160, 90, 0.5f, 0.5f, 1.7f ) == 1.0f );

	// -- Reverse, Curve, Steps --
	CHECK_NEAR( ShapeFraction( 0.25f, false, 0.0f, 0.0f ), 0.25, 1e-6 );
	CHECK_NEAR( ShapeFraction( 0.25f, true, 0.0f, 0.0f ), 0.75, 1e-6 );
	CHECK_NEAR( CurveExponent( 0.0f ), 1.0, 1e-6 );
	CHECK_NEAR( CurveExponent( 1.0f ), 0.25, 1e-6 );
	CHECK_NEAR( CurveExponent( -1.0f ), 4.0, 1e-6 );
	CHECK_NEAR( ShapeFraction( 0.5f, false, 0.5f, 0.0f ), std::pow( 0.5, 0.5 ), 1e-6 );
	CHECK( ShapeFraction( 1.0f, false, 0.7f, 0.0f ) == 1.0f );// the ends never move
	CHECK( ShapeFraction( 0.0f, false, -0.7f, 0.0f ) == 0.0f );
	// 4 steps: bands 0, 1/3, 2/3, 1 -- first live, last full delay.
	CHECK( ShapeFraction( 0.1f, false, 0.0f, 4.0f ) == 0.0f );
	CHECK_NEAR( ShapeFraction( 0.3f, false, 0.0f, 4.0f ), 1.0 / 3.0, 1e-6 );
	CHECK_NEAR( ShapeFraction( 0.6f, false, 0.0f, 4.0f ), 2.0 / 3.0, 1e-6 );
	CHECK( ShapeFraction( 1.0f, false, 0.0f, 4.0f ) == 1.0f );
	CHECK_NEAR( ShapeFraction( 0.3f, false, 0.0f, 1.4f ), 0.3, 1e-6 );// < 2 = smooth
	CHECK_NEAR( ShapeFraction( 0.3f, false, 0.0f, 3.6f ), 1.0 / 3.0, 1e-6 );// rounds to 4

	// -- VRAM budget --
	CHECK( FrameBytes( 1920, 1080 ) == 1920ull * 1080ull * 4ull );
	CHECK( BudgetFrames( 1920, 1080, kVramBudgetBytes, 100000 ) == 129 );// 1 GiB / 7.9 MiB
	CHECK( BudgetFrames( 1440, 810, kVramBudgetBytes, 100000 ) == 230 );
	CHECK( BudgetFrames( 1920, 1080, kVramBudgetBytes, 50 ) == 50 );
	CHECK( BudgetFrames( 0, 1080, kVramBudgetBytes, 50 ) == 0 );
	int hw = 0, hh = 0;
	HistorySize( 1920, 1080, 75.0f, hw, hh );
	CHECK( hw == 1440 && hh == 810 );
	HistorySize( 1920, 1080, 2.0f, hw, hh );// below the minimum: 10 %
	CHECK( hw == 192 && hh == 108 );

	// -- Chunk growth: the first chunk is what is needed, then at least doubling --
	CHECK( NextChunkLayers( 0, 0, 68, 1000, 2048 ) == 68 );
	CHECK( NextChunkLayers( 1, 68, 70, 1000, 2048 ) == 68 );
	CHECK( NextChunkLayers( 1, 68, 68, 1000, 2048 ) == 0 );// enough
	CHECK( NextChunkLayers( 0, 0, 1, 1000, 2048 ) == 0 );  // no delay, no history
	CHECK( NextChunkLayers( 0, 0, 2, 1000, 2048 ) == 2 );
	CHECK( NextChunkLayers( 1, 2, 3, 1000, 2048 ) == kMinChunkLayers << 1 );
	CHECK( NextChunkLayers( 1, 900, 2000, 1000, 2048 ) == 100 );// the budget's room
	CHECK( NextChunkLayers( 1, 1000, 2000, 1000, 2048 ) == 0 );
	CHECK( NextChunkLayers( kMaxChunks, 10, 2000, 1000, 2048 ) == 0 );
	{
		// Delay raised one frame at a time all the way up: ten chunks must
		// reach the budget, never run out first.
		int chunks = 0, allocated = 0;
		for( int needed = 2; needed <= 4096; ++needed )
		{
			const int l = NextChunkLayers( chunks, allocated, needed, 4096, 2048 );
			if( l > 0 )
			{
				++chunks;
				allocated += l;
			}
		}
		CHECK( allocated == 4096 );
		CHECK( chunks <= kMaxChunks );
	}
	{
		std::vector< int > sizes = { 68, 68, 136 };
		int                c = -1, l = -1;
		CHECK( LocateSlot( 0, sizes, c, l ) && c == 0 && l == 0 );
		CHECK( LocateSlot( 70, sizes, c, l ) && c == 1 && l == 2 );
		CHECK( LocateSlot( 271, sizes, c, l ) && c == 2 && l == 135 );
		CHECK( !LocateSlot( 272, sizes, c, l ) );
		CHECK( !LocateSlot( -1, sizes, c, l ) );
	}

	// -- History: a ring when all slots exist up front --
	{
		History h;
		h.AddSlots( 0, 5 );
		bool ring = true;
		for( int n = 0; n < 23; ++n )
			ring = ring && h.Push( n ) == n % 5;
		CHECK( ring );
		CHECK( h.Size() == 5 );
		CHECK( h.AtAge( 0 ).time == 22.0 );
		CHECK( h.AtAge( 4 ).time == 18.0 );
		CHECK( h.AtAge( 99 ).time == 18.0 );// clamped to the oldest
		// Grown later: new slots are used before anything is recycled.
		h.AddSlots( 5, 3 );
		h.Push( 23 );
		CHECK( h.Size() == 6 && h.AtAge( 5 ).time == 18.0 );
		h.Clear();
		CHECK( h.Size() == 0 && h.Capacity() == 8 );
		CHECK( h.Push( 0 ) == 0 );
	}
	{
		// Fractional age by capture time; times newest first: 10, 9, 8, 6.
		History h;
		h.AddSlots( 0, 4 );
		for( double t : { 6.0, 8.0, 9.0, 10.0 } )
			h.Push( t );
		CHECK( h.FractionalAgeForTime( 10.5 ) == 0.0 );
		CHECK( h.FractionalAgeForTime( 10.0 ) == 0.0 );
		CHECK_NEAR( h.FractionalAgeForTime( 9.75 ), 0.25, 1e-12 );
		CHECK_NEAR( h.FractionalAgeForTime( 8.0 ), 2.0, 1e-12 );
		CHECK_NEAR( h.FractionalAgeForTime( 7.0 ), 2.5, 1e-12 );// half way across the 2 s gap
		CHECK( h.FractionalAgeForTime( 3.0 ) == 3.0 );// older than held: the oldest
		History empty;
		CHECK( empty.FractionalAgeForTime( 1.0 ) == 0.0 );
	}
	{
		// Migrate keeps the newest frames, renumbered.
		History h;
		h.AddSlots( 0, 6 );
		for( int n = 0; n < 9; ++n )
			h.Push( n );
		const auto copies = h.Migrate( 4 );
		CHECK( copies.size() == 4 );
		CHECK( h.Size() == 4 && h.Capacity() == 4 );
		CHECK( h.AtAge( 0 ).time == 8.0 && h.AtAge( 0 ).slot == 0 );
		CHECK( h.AtAge( 3 ).time == 5.0 && h.AtAge( 3 ).slot == 3 );
	}

	// -- CycleOrder: age -> slot is cycle[ (head - age) mod capacity ], and the
	//    cycle only changes with Generation(), over growth while full, growth
	//    while filling, clears and migrations --
	{
		History            h;
		unsigned           gen = ~0u;
		std::vector< int > cycle, pos;
		int                rebuilds = 0, verified = 0;
		bool               ok       = true;
		auto check = [ & ]() {
			if( h.Generation() != gen )
			{
				gen   = h.Generation();
				cycle = h.CycleOrder();
				pos.assign( static_cast< size_t >( h.Capacity() ), -1 );
				for( size_t p = 0; p < cycle.size(); ++p )
					pos[ static_cast< size_t >( cycle[ p ] ) ] = static_cast< int >( p );
				++rebuilds;
				ok = ok && static_cast< int >( cycle.size() ) == h.Capacity();
			}
			if( h.Size() == 0 )
				return;
			const int head = pos[ static_cast< size_t >( h.AtAge( 0 ).slot ) ];
			const int len  = h.Capacity();
			for( int i = 0; i < h.Size(); ++i )
				ok = ok && cycle[ static_cast< size_t >( ( head - i + len ) % len ) ] == h.AtAge( i ).slot;
			++verified;
		};
		double t = 0.0;
		auto   push = [ & ]( int n ) {
			for( int i = 0; i < n; ++i )
			{
				h.Push( t += 1.0 );
				check();
			}
		};
		h.AddSlots( 0, 3 );
		push( 5 );
		h.AddSlots( 3, 4 );// grown while full
		push( 11 );
		h.Clear();
		push( 2 );
		h.AddSlots( 7, 2 );// grown while still filling
		push( 14 );
		h.Migrate( 5 );
		push( 8 );
		h.Migrate( 12 );
		push( 20 );
		CHECK( ok );
		CHECK( rebuilds == 6 );// one per structural change, none per push
		CHECK( verified == 60 );
	}

	// -- The age table --
	{
		std::vector< float > t;
		History              h;
		h.AddSlots( 0, 20 );
		h.Push( 0.0 );
		FillAgeTable( t, 12.0f, Unit::Frames, 120.0f, 60.0f, h, 20, 0.0 );
		CHECK( static_cast< int >( t.size() ) == kAgeTableSize );
		CHECK( t.back() == 0.0f );// one frame held: everything live

		for( int n = 1; n < 20; ++n )
			h.Push( n / 60.0 );
		const double now = 19 / 60.0;
		FillAgeTable( t, 12.0f, Unit::Frames, 120.0f, 60.0f, h, 20, now );
		CHECK( t.front() == 0.0f );
		CHECK_NEAR( t.back(), 12.0, 1e-5 );
		CHECK_NEAR( t[ kAgeTableSize / 2 ], 12.0 * ( kAgeTableSize / 2 ) / ( kAgeTableSize - 1.0 ), 1e-4 );
		// Seconds by capture time: 0.1 s at 60 fps = 6 frames.
		FillAgeTable( t, 0.1f, Unit::Seconds, 120.0f, 60.0f, h, 20, now );
		CHECK_NEAR( t.back(), 6.0, 1e-4 );
		// Beats: 0.2 beat at 120 BPM = 0.1 s = 6 frames.
		FillAgeTable( t, 0.2f, Unit::Beats, 120.0f, 60.0f, h, 20, now );
		CHECK_NEAR( t.back(), 6.0, 1e-4 );

		// Warm-up: 5 frames held of 20, Delay 12 -> the deep end holds the oldest.
		History w;
		w.AddSlots( 0, 20 );
		for( int n = 0; n < 5; ++n )
			w.Push( n / 60.0 );
		FillAgeTable( t, 12.0f, Unit::Frames, 120.0f, 60.0f, w, 20, 4 / 60.0 );
		CHECK( t.back() == 4.0f );
		CHECK_NEAR( t[ 170 ], 12.0 * 170 / 1023.0, 1e-4 );// shallow part unaffected (1.99)

		// Capped: history FULL at 5 frames (capacity 5), Delay 12 -> the ramp
		// is compressed onto 0..4 instead of a flat band at the deep end.
		History c;
		c.AddSlots( 0, 5 );
		for( int n = 0; n < 9; ++n )
			c.Push( n / 60.0 );
		FillAgeTable( t, 12.0f, Unit::Frames, 120.0f, 60.0f, c, 5, 8 / 60.0 );
		CHECK_NEAR( t.back(), 4.0, 1e-5 );
		CHECK_NEAR( t[ 511 ], 4.0 * 511 / 1023.0, 1e-4 );
		FillAgeTable( t, 1.0f, Unit::Seconds, 120.0f, 60.0f, c, 5, 8 / 60.0 );
		CHECK_NEAR( t.back(), 4.0, 1e-4 );
		CHECK_NEAR( t[ 511 ], 4.0 * 511 / 1023.0, 1e-3 );
	}

	// -- Gap reset, fps --
	CHECK( !ShouldReset( -1.0, 5.0 ) );
	CHECK( !ShouldReset( 1.0, 1.016 ) );
	CHECK( ShouldReset( 1.0, 1.0 + kResetGapSeconds + 0.01 ) );
	CHECK( ShouldReset( 2.0, 1.0 ) );
	{
		FpsEstimator f;
		CHECK_NEAR( f.Fps(), 60.0, 1e-3 );
		for( int i = 0; i < 200; ++i )
			f.Tick( i / 30.0 );
		CHECK_NEAR( f.Fps(), 30.0, 0.01 );
		f.Tick( 200 / 30.0 + 5.0 );// a pause is not a frame rate
		CHECK_NEAR( f.Fps(), 30.0, 0.01 );
	}
}

// ---------------------------------------------------------------------------
// 2. The plugin, offscreen
// ---------------------------------------------------------------------------
namespace
{
// Parameter indices, as the panel shows them.
enum : unsigned int
{
	P_DELAY = 0,
	P_UNIT,
	P_MAP,
	P_REVERSE,
	P_CURVE,
	P_STEPS,
	P_CENTER_X,
	P_CENTER_Y,
	P_QUALITY,
	P_MIX
};

// Writes a PNG with stored (uncompressed) deflate blocks: stdlib only.
// Rows are top-down here (the caller flips GL's bottom-up rows).
void WritePng( const std::string& path, const std::vector< std::uint8_t >& topDownRgba, int w, int h )
{
	std::vector< std::uint8_t > raw;
	for( int y = 0; y < h; ++y )
	{
		raw.push_back( 0 );
		raw.insert( raw.end(), topDownRgba.begin() + y * w * 4, topDownRgba.begin() + ( y + 1 ) * w * 4 );
	}
	auto crc = []( const std::uint8_t* d, size_t n, std::uint32_t c = 0xffffffffu ) {
		for( size_t i = 0; i < n; ++i )
		{
			c ^= d[ i ];
			for( int k = 0; k < 8; ++k )
				c = ( c >> 1 ) ^ ( 0xedb88320u & ( 0u - ( c & 1u ) ) );
		}
		return c;
	};
	std::vector< std::uint8_t > z = { 0x78, 0x01 };
	std::uint32_t               a = 1, b = 0;
	for( std::uint8_t v : raw )
	{
		a = ( a + v ) % 65521;
		b = ( b + a ) % 65521;
	}
	for( size_t off = 0; off < raw.size(); off += 65535 )
	{
		const size_t n = std::min< size_t >( 65535, raw.size() - off );
		z.push_back( off + n == raw.size() ? 1 : 0 );
		z.push_back( n & 0xff );
		z.push_back( n >> 8 );
		z.push_back( ~n & 0xff );
		z.push_back( ( ~n >> 8 ) & 0xff );
		z.insert( z.end(), raw.begin() + off, raw.begin() + off + n );
	}
	const std::uint32_t adler = ( b << 16 ) | a;
	for( int s = 24; s >= 0; s -= 8 )
		z.push_back( ( adler >> s ) & 0xff );

	FILE* f = std::fopen( path.c_str(), "wb" );
	if( !f )
		return;
	auto be32 = [ & ]( std::uint32_t v ) {
		std::uint8_t q[ 4 ] = { std::uint8_t( v >> 24 ), std::uint8_t( v >> 16 ), std::uint8_t( v >> 8 ), std::uint8_t( v ) };
		std::fwrite( q, 1, 4, f );
	};
	auto chunk = [ & ]( const char* type, const std::vector< std::uint8_t >& data ) {
		be32( static_cast< std::uint32_t >( data.size() ) );
		std::vector< std::uint8_t > td( type, type + 4 );
		td.insert( td.end(), data.begin(), data.end() );
		std::fwrite( td.data(), 1, td.size(), f );
		be32( crc( td.data(), td.size() ) ^ 0xffffffffu );
	};
	const std::uint8_t sig[ 8 ] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
	std::fwrite( sig, 1, 8, f );
	std::vector< std::uint8_t > ihdr = { std::uint8_t( w >> 24 ), std::uint8_t( w >> 16 ), std::uint8_t( w >> 8 ), std::uint8_t( w ),
		                                 std::uint8_t( h >> 24 ), std::uint8_t( h >> 16 ), std::uint8_t( h >> 8 ), std::uint8_t( h ),
		                                 8, 6, 0, 0, 0 };
	chunk( "IHDR", ihdr );
	chunk( "IDAT", z );
	chunk( "IEND", {} );
	std::fclose( f );
}

CGLContextObj MakeContext()
{
	CGLPixelFormatAttribute attrs[] = {
		kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_GL4_Core,
		kCGLPFAAccelerated,
		kCGLPFAColorSize, (CGLPixelFormatAttribute)24,
		kCGLPFAAlphaSize, (CGLPixelFormatAttribute)8,
		(CGLPixelFormatAttribute)0
	};
	CGLPixelFormatObj pix;
	GLint             npix = 0;
	CGLContextObj     ctx  = nullptr;
	if( CGLChoosePixelFormat( attrs, &pix, &npix ) != kCGLNoError )
		return nullptr;
	if( CGLCreateContext( pix, nullptr, &ctx ) != kCGLNoError )
		ctx = nullptr;
	CGLDestroyPixelFormat( pix );
	return ctx;
}

// A picture is top-down RGBA8, premultiplied, like Arena's.
using Picture = std::vector< std::uint8_t >;

// Ujete vrstice loga (FFGLLog::SetLogCallback), za teste, ki preverjajo, da je
// tiha degradacija vsaj glasna.
std::vector< std::string > capturedLog;
void CaptureLog( char* line )
{
	capturedLog.push_back( line );
}
int LogLinesContaining( const char* text )
{
	int n = 0;
	for( const std::string& line : capturedLog )
		if( line.find( text ) != std::string::npos )
			++n;
	return n;
}

class Harness
{
public:
	// w x h picture in an hw x hh hardware texture.
	Harness( int w, int h, int hw, int hh ) :
		W( w ), H( h ), HW( hw ), HH( hh )
	{
	}

	bool Init()
	{
		glGenTextures( 1, &inputTex );
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		// The padding is MAGENTA: anything that samples past the picture shows.
		std::vector< std::uint8_t > pad( static_cast< size_t >( HW ) * HH * 4 );
		for( size_t i = 0; i < pad.size(); i += 4 )
		{
			pad[ i ]     = 255;
			pad[ i + 1 ] = 0;
			pad[ i + 2 ] = 255;
			pad[ i + 3 ] = 255;
		}
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, HW, HH, 0, GL_RGBA, GL_UNSIGNED_BYTE, pad.data() );

		glGenTextures( 1, &outTex );
		glBindTexture( GL_TEXTURE_2D, outTex );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glBindTexture( GL_TEXTURE_2D, 0 );

		glGenFramebuffers( 1, &hostFbo );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outTex, 0 );
		if( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE )
			return false;
		glViewport( 0, 0, W, H );

		plugin.SetClockForTests( [ this ] { return now; } );
		FFGLViewportStruct vp = { 0, 0, static_cast< FFUInt32 >( W ), static_cast< FFUInt32 >( H ) };
		return plugin.InitGL( &vp ) == FF_SUCCESS;
	}

	void Release()
	{
		plugin.DeInitGL();
		glDeleteFramebuffers( 1, &hostFbo );
		glDeleteTextures( 1, &inputTex );
		glDeleteTextures( 1, &outTex );
	}

	void Upload( const Picture& p, int w, int h )
	{
		// Picture rows are top-down, GL rows bottom-up.
		std::vector< std::uint8_t > bytes( static_cast< size_t >( w ) * h * 4 );
		for( int y = 0; y < h; ++y )
			std::copy( p.begin() + ( h - 1 - y ) * w * 4, p.begin() + ( h - y ) * w * 4, bytes.begin() + y * w * 4 );
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, bytes.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
	}

	// One host frame: advance time, bind the host FBO, call ProcessOpenGL.
	// w/h other than the harness's own simulate an input resize.
	bool Frame( const Picture& p, double dt, int w = -1, int h = -1, bool read = true )
	{
		if( w < 0 )
			w = W;
		if( h < 0 )
			h = H;
		now += dt;
		Upload( p, w, h );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, w, h );
		glClearColor( 1, 0, 1, 1 );
		glClear( GL_COLOR_BUFFER_BIT );
		// The host leaves blending ON (premultiplied over). Our captures must
		// not blend into recycled history layers, and the state must come
		// back as it was. The test frames are opaque, so the output pass
		// itself still lands exactly.
		glEnable( GL_BLEND );
		glBlendFunc( GL_ONE, GL_ONE_MINUS_SRC_ALPHA );

		FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( w ), static_cast< FFUInt32 >( h ), static_cast< FFUInt32 >( HW ), static_cast< FFUInt32 >( HH ), inputTex };
		FFGLTextureStruct*  list = &tex;
		ProcessOpenGLStruct gl   = { 1, &list, hostFbo };
		GLuint query = 0;
		if( measureGpu )
		{
			glFinish();
			glGenQueries( 1, &query );
			glBeginQuery( GL_TIME_ELAPSED, query );
		}
		const auto cpu0 = std::chrono::steady_clock::now();
		const bool ok   = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS;
		lastCpuMs       = std::chrono::duration< double, std::milli >( std::chrono::steady_clock::now() - cpu0 ).count();
		if( measureGpu )
		{
			glEndQuery( GL_TIME_ELAPSED );
			GLuint64 ns = 0;
			glGetQueryObjectui64v( query, GL_QUERY_RESULT, &ns );
			glDeleteQueries( 1, &query );
			lastGpuMs = static_cast< double >( ns ) / 1.0e6;
		}

		GLint fbo = -1, vpNow[ 4 ] = {};
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &fbo );
		glGetIntegerv( GL_VIEWPORT, vpNow );
		hostStateKept = hostStateKept && fbo == static_cast< GLint >( hostFbo ) && vpNow[ 2 ] == w && vpNow[ 3 ] == h && glIsEnabled( GL_BLEND );
		glDisable( GL_BLEND );
		glError       = glError || glGetError() != GL_NO_ERROR;
		allOk         = allOk && ok;

		if( read )
		{
			std::vector< std::uint8_t > gl8( static_cast< size_t >( W ) * H * 4 );
			glReadPixels( 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, gl8.data() );
			pixels.assign( gl8.size(), 0 );
			for( int y = 0; y < H; ++y )
				std::copy( gl8.begin() + ( H - 1 - y ) * W * 4, gl8.begin() + ( H - y ) * W * 4, pixels.begin() + y * W * 4 );
		}
		return ok;
	}

	// Picture coordinates: y = 0 at the top.
	int At( int x, int y, int channel ) const
	{
		return pixels[ static_cast< size_t >( y * W + x ) * 4 + channel ];
	}
	void Save( const std::string& name ) const
	{
		WritePng( std::string( TEST_OUT_DIR ) + "/" + name, pixels, W, H );
	}
	void Set( unsigned int index, float value )
	{
		plugin.SetFloatParameter( index, value );
	}

	const int                   W, H, HW, HH;
	SlitScanPlugin              plugin;
	Picture                     pixels;
	double                      now           = 100.0;
	bool                        hostStateKept = true;
	bool                        glError       = false;
	bool                        allOk         = true;
	bool                        measureGpu    = false;// GL_TIME_ELAPSED around ProcessOpenGL alone
	double                      lastGpuMs     = 0.0;
	double                      lastCpuMs     = 0.0;

private:
	GLuint inputTex = 0, outTex = 0, hostFbo = 0;
};

// ---- The frame-number picture ----
// R = 2n (n < 128), G = top-to-bottom ramp, B = left-to-right ramp, opaque.
constexpr int kW  = 160;
constexpr int kH  = 90;
constexpr int kHW = 256;
constexpr int kHH = 128;

std::uint8_t RampG( int y ) { return static_cast< std::uint8_t >( std::lround( 255.0 * y / ( kH - 1 ) ) ); }
std::uint8_t RampB( int x ) { return static_cast< std::uint8_t >( std::lround( 255.0 * x / ( kW - 1 ) ) ); }

Picture NumberFrame( int n )
{
	Picture p( kW * kH * 4 );
	for( int y = 0; y < kH; ++y )
		for( int x = 0; x < kW; ++x )
		{
			std::uint8_t* q = &p[ static_cast< size_t >( y * kW + x ) * 4 ];
			q[ 0 ]          = static_cast< std::uint8_t >( 2 * n );
			q[ 1 ]          = RampG( y );
			q[ 2 ]          = RampB( x );
			q[ 3 ]          = 255;
		}
	return p;
}

// The age a pixel shows, read off R: n_now - R / 2.
double AgeAt( const Harness& h, int x, int y, int nowFrame )
{
	return nowFrame - h.At( x, y, 0 ) / 2.0;
}

// Plays frames n = 0..count-1 of the number picture at `fps`, after a gap
// that flushes the history (so every scenario starts from nothing).
void PlayFresh( Harness& h, int count, double fps )
{
	h.Frame( NumberFrame( 0 ), 2.0, -1, -1, count == 1 );
	for( int n = 1; n < count; ++n )
		h.Frame( NumberFrame( n ), 1.0 / fps, -1, -1, n == count - 1 );
}

// Scores the whole picture against the expected age: slit::RawFraction ->
// ShapeFraction -> Delay (frames) clamped to `maxAge`. Returns the number of
// pixels off by more than `tolerance` frames; prints the worst.
int ScoreAges( const Harness& h, int nowFrame, slit::Map map, double delayFrames, bool reverse, float curve, float steps,
               float cx, float cy, double maxAge, double tolerance, const char* label )
{
	int    bad   = 0;
	double worst = 0.0;
	int    wx = 0, wy = 0;
	for( int y = 0; y < kH; ++y )
		for( int x = 0; x < kW; ++x )
		{
			float luma = 0.0f;
			if( map == slit::Map::Luma )
				luma = ( 0.2126f * 2 * nowFrame + 0.7152f * RampG( y ) + 0.0722f * RampB( x ) ) / 255.0f;
			const float  f        = slit::ShapeFraction( slit::RawFraction( map, x, y, kW, kH, cx, cy, luma ), reverse, curve, steps );
			const double expected = std::min( delayFrames * f, maxAge );
			const double err      = std::fabs( AgeAt( h, x, y, nowFrame ) - expected );
			if( err > tolerance )
				++bad;
			if( err > worst )
			{
				worst = err;
				wx    = x;
				wy    = y;
			}
		}
	if( bad > 0 )
		std::printf( "  %s: %d pixel(s) off, worst %.2f frames at (%d,%d)\n", label, bad, worst, wx, wy );
	return bad;
}

// G and B must be the input's own ramps everywhere: the delayed frames are
// neither flipped nor shifted. Returns the largest deviation in 8-bit levels.
int RampError( const Harness& h )
{
	int worst = 0;
	for( int y = 0; y < kH; ++y )
		for( int x = 0; x < kW; ++x )
		{
			worst = std::max( worst, std::abs( h.At( x, y, 1 ) - RampG( y ) ) );
			worst = std::max( worst, std::abs( h.At( x, y, 2 ) - RampB( x ) ) );
		}
	return worst;
}
}// namespace

static void TestPlugin()
{
	Harness h( kW, kH, kHW, kHH );
	if( !h.Init() )
	{
		std::printf( "FAIL could not init the plugin\n" );
		++failures;
		return;
	}
	using slit::Map;

	// -- Vsaka lokacija uniforme, shranjena ob InitGL, je veljavna (ni -1) --
	{
		int missing = 0;
		for( const auto& u : h.plugin.UniformLocationsForTests() )
			if( u.location < 0 )
			{
				std::printf( "  uniform %s: location -1\n", u.name );
				++missing;
			}
		CHECK( missing == 0 );
	}

	// -- Defaults are what the panel says --
	CHECK_NEAR( h.plugin.GetFloatParameter( P_DELAY ), 1.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_UNIT ), 1.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MAP ), 0.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_REVERSE ), 0.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_CURVE ), 0.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_STEPS ), 0.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_CENTER_X ), 50.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_CENTER_Y ), 50.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_QUALITY ), 75.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MIX ), 100.0, 1e-6 );

	// -- Setters clamp and never fail --
	CHECK( h.plugin.SetFloatParameter( 42, 1.0f ) == FF_SUCCESS );
	CHECK( h.plugin.SetTextParameter( 3, "x" ) == FF_SUCCESS );
	h.Set( P_DELAY, 99.0f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_DELAY ), 16.0, 1e-6 );
	h.Set( P_DELAY, NAN );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_DELAY ), 0.0, 1e-6 );
	h.Set( P_MAP, 7.0f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MAP ), 4.0, 1e-6 );
	h.Set( P_QUALITY, 0.0f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_QUALITY ), 10.0, 1e-6 );
	h.Set( P_MAP, 0.0f );

	// -- Delay 0 is a bit-exact passthrough and allocates nothing --
	h.Set( P_DELAY, 0.0f );
	h.Set( P_QUALITY, 100.0f );
	PlayFresh( h, 10, 60.0 );
	{
		const Picture in = NumberFrame( 9 );
		CHECK( h.pixels == in );
		CHECK( h.plugin.HistoryCapacity() == 0 );
	}

	// -- Frames, Delay 12, Rows: top row live, bottom row 12 frames old --
	h.Set( P_UNIT, 0.0f );
	h.Set( P_DELAY, 12.0f );
	PlayFresh( h, 40, 60.0 );
	CHECK_NEAR( AgeAt( h, 80, 0, 39 ), 0.0, 0.01 );
	CHECK_NEAR( AgeAt( h, 80, kH - 1, 39 ), 12.0, 0.01 );
	CHECK_NEAR( AgeAt( h, 80, 44, 39 ), 12.0 * 44 / 89.0, 0.5 );
	CHECK( ScoreAges( h, 39, Map::Rows, 12, false, 0, 0, 0.5f, 0.5f, 1e9, 0.5, "rows" ) == 0 );
	CHECK( RampError( h ) <= 1 );// not flipped, not shifted
	CHECK( h.plugin.HistoryCapacity() == 13 );
	{
		// A full history in Frames with nothing moving uploads NOTHING per
		// frame: the cycle table only on structure changes, the age table
		// only when its values change.
		const int cycles = h.plugin.cycleUploads, ages = h.plugin.ageUploads;
		for( int n = 40; n < 60; ++n )
			h.Frame( NumberFrame( n ), 1.0 / 60.0, -1, -1, n == 59 );
		CHECK( h.plugin.cycleUploads == cycles );
		CHECK( h.plugin.ageUploads == ages );
		CHECK( ScoreAges( h, 59, Map::Rows, 12, false, 0, 0, 0.5f, 0.5f, 1e9, 0.5, "rows, no uploads" ) == 0 );
	}
	{
		// Smooth: neighbouring rows never jump by a whole frame (12 frames
		// over 89 rows = 0.135 a row; without the cross-fade it would step by 1).
		double maxStep = 0.0;
		for( int y = 1; y < kH; ++y )
			maxStep = std::max( maxStep, std::fabs( AgeAt( h, 80, y, 39 ) - AgeAt( h, 80, y - 1, 39 ) ) );
		CHECK( maxStep <= 0.51 );
	}
	// Columns' worth of the same frame is identical across a row (Rows mode).
	CHECK( h.At( 0, 50, 0 ) == h.At( kW - 1, 50, 0 ) );

	// -- Warm-up: 6 frames in, the deep end HOLDS the oldest frame, never black --
	PlayFresh( h, 6, 60.0 );
	CHECK( ScoreAges( h, 5, Map::Rows, 12, false, 0, 0, 0.5f, 0.5f, 5.0, 0.5, "warm-up" ) == 0 );
	CHECK_NEAR( AgeAt( h, 80, kH - 1, 5 ), 5.0, 0.01 );// frame 0
	CHECK( h.At( 80, kH - 1, 3 ) == 255 );
	// And the very first frame after a flush is the clip, untouched.
	PlayFresh( h, 1, 60.0 );
	CHECK( h.pixels == NumberFrame( 0 ) );

	// -- Reverse: bottom live, top 12 old --
	h.Set( P_REVERSE, 1.0f );
	PlayFresh( h, 40, 60.0 );
	CHECK_NEAR( AgeAt( h, 80, kH - 1, 39 ), 0.0, 0.01 );
	CHECK_NEAR( AgeAt( h, 80, 0, 39 ), 12.0, 0.01 );
	CHECK( ScoreAges( h, 39, Map::Rows, 12, true, 0, 0, 0.5f, 0.5f, 1e9, 0.5, "reverse" ) == 0 );
	// Control: the scoring CAN fail -- the reversed frame scored as forward.
	CHECK( ScoreAges( h, 39, Map::Rows, 12, false, 0, 0, 0.5f, 0.5f, 1e9, 0.5, "control, expected to fail" ) > kW * kH / 2 );
	h.Set( P_REVERSE, 0.0f );

	// -- Columns --
	h.Set( P_MAP, 1.0f );
	PlayFresh( h, 40, 60.0 );
	CHECK_NEAR( AgeAt( h, 0, 30, 39 ), 0.0, 0.01 );
	CHECK_NEAR( AgeAt( h, kW - 1, 30, 39 ), 12.0, 0.01 );
	CHECK( ScoreAges( h, 39, Map::Columns, 12, false, 0, 0, 0.5f, 0.5f, 1e9, 0.5, "columns" ) == 0 );
	CHECK( RampError( h ) <= 1 );

	// -- Radius, centre moved off to the upper left (not symmetric) --
	h.Set( P_MAP, 2.0f );
	h.Set( P_CENTER_X, 25.0f );
	h.Set( P_CENTER_Y, 20.0f );// from the TOP
	PlayFresh( h, 40, 60.0 );
	CHECK( AgeAt( h, 40, 18, 39 ) < 0.3 );         // the centre pixel is live
	CHECK( AgeAt( h, kW - 1, kH - 1, 39 ) > 11.7 );// the far corner is the full delay
	CHECK( AgeAt( h, 40, 70, 39 ) > AgeAt( h, 40, 5, 39 ) );// below the centre is farther than above it
	CHECK( ScoreAges( h, 39, Map::Radius, 12, false, 0, 0, 0.25f, 0.20f, 1e9, 0.5, "radius" ) == 0 );

	// -- Angle around the same centre --
	h.Set( P_MAP, 3.0f );
	PlayFresh( h, 40, 60.0 );
	CHECK( ScoreAges( h, 39, Map::Angle, 12, false, 0, 0, 0.25f, 0.20f, 1e9, 0.5, "angle" ) <= 2 );// the seam straight up may differ by a pixel
	CHECK_NEAR( AgeAt( h, 120, 18, 39 ), 3.0, 0.5 );// right of the centre: a quarter turn
	h.Set( P_CENTER_X, 50.0f );
	h.Set( P_CENTER_Y, 50.0f );

	// -- Luma: the clip's own brightness picks the time --
	h.Set( P_MAP, 4.0f );
	PlayFresh( h, 40, 60.0 );
	CHECK( ScoreAges( h, 39, Map::Luma, 12, false, 0, 0, 0.5f, 0.5f, 1e9, 0.5, "luma" ) == 0 );
	CHECK( AgeAt( h, 0, 0, 39 ) < AgeAt( h, kW - 1, kH - 1, 39 ) );// darker corner is younger

	// -- Curve and Steps reshape the Rows ramp --
	h.Set( P_MAP, 0.0f );
	h.Set( P_CURVE, 0.6f );
	PlayFresh( h, 40, 60.0 );
	CHECK( ScoreAges( h, 39, Map::Rows, 12, false, 0.6f, 0, 0.5f, 0.5f, 1e9, 0.5, "curve" ) == 0 );
	CHECK( AgeAt( h, 80, 44, 39 ) > 7.0 );// a positive curve pushes the middle toward the full delay
	h.Set( P_CURVE, 0.0f );
	h.Set( P_STEPS, 4.0f );
	PlayFresh( h, 40, 60.0 );
	CHECK( ScoreAges( h, 39, Map::Rows, 12, false, 0, 4, 0.5f, 0.5f, 1e9, 0.5, "steps" ) == 0 );
	CHECK_NEAR( AgeAt( h, 80, 30, 39 ), 4.0, 0.01 );// band 2 of 4
	h.Save( "check_steps4.png" );
	h.Set( P_STEPS, 0.0f );

	// -- Seconds and Beats, looked up by capture time --
	h.Set( P_UNIT, 1.0f );
	h.Set( P_DELAY, 0.2f );// 12 frames at 60 fps
	PlayFresh( h, 40, 60.0 );
	CHECK( ScoreAges( h, 39, Map::Rows, 12, false, 0, 0, 0.5f, 0.5f, 1e9, 0.5, "seconds@60" ) == 0 );
	PlayFresh( h, 40, 30.0 );// 6 frames at 30 fps: the same TIME
	CHECK( ScoreAges( h, 39, Map::Rows, 6, false, 0, 0, 0.5f, 0.5f, 1e9, 0.5, "seconds@30" ) == 0 );
	h.Set( P_UNIT, 2.0f );
	h.Set( P_DELAY, 0.5f );
	h.plugin.SetBeatInfo( 150.0f, 0.0f );// half a beat at 150 BPM = 0.2 s = 12 frames
	PlayFresh( h, 40, 60.0 );
	CHECK( ScoreAges( h, 39, Map::Rows, 12, false, 0, 0, 0.5f, 0.5f, 1e9, 0.5, "beats@150" ) == 0 );
	h.plugin.SetBeatInfo( 75.0f, 0.0f );// 0.4 s = 24 frames
	PlayFresh( h, 60, 60.0 );
	CHECK( ScoreAges( h, 59, Map::Rows, 24, false, 0, 0, 0.5f, 0.5f, 1e9, 0.5, "beats@75" ) == 0 );
	h.plugin.SetBeatInfo( NAN, 0.0f );// broken BPM = 120: 0.25 s = 15 frames
	PlayFresh( h, 60, 60.0 );
	CHECK( ScoreAges( h, 59, Map::Rows, 15, false, 0, 0, 0.5f, 0.5f, 1e9, 0.5, "beats@NaN" ) == 0 );
	h.plugin.SetBeatInfo( 120.0f, 0.0f );

	// -- Mix: 0 is the input bit for bit, 50 is half way --
	h.Set( P_UNIT, 0.0f );
	h.Set( P_DELAY, 12.0f );
	h.Set( P_MIX, 0.0f );
	PlayFresh( h, 40, 60.0 );
	CHECK( h.pixels == NumberFrame( 39 ) );
	h.Set( P_MIX, 50.0f );
	h.Frame( NumberFrame( 40 ), 1.0 / 60.0 );
	CHECK_NEAR( AgeAt( h, 80, kH - 1, 40 ), 6.0, 0.6 );
	h.Set( P_MIX, 100.0f );

	// -- A gap flushes: the stale frames never come back --
	PlayFresh( h, 30, 60.0 );
	h.Frame( NumberFrame( 100 ), 2.0 );// two seconds later, a new clip
	CHECK( h.pixels == NumberFrame( 100 ) );
	h.Frame( NumberFrame( 101 ), 1.0 / 60.0 );
	CHECK_NEAR( AgeAt( h, 80, kH - 1, 101 ), 1.0, 0.01 );// holds frame 100, not frame 29
	// A short hitch (0.3 s) is not a gap: the history carries on.
	h.Frame( NumberFrame( 102 ), 0.3 );
	CHECK( h.plugin.HistoryFrames() == 3 );

	// -- Quality: the default 75 % stores 120x68; the ramps survive --
	h.Set( P_QUALITY, 75.0f );
	PlayFresh( h, 40, 60.0 );
	h.Frame( NumberFrame( 40 ), 0.3 );// let the debounced resize land
	PlayFresh( h, 40, 60.0 );
	CHECK( h.plugin.HistoryWidth() == 120 && h.plugin.HistoryHeight() == 68 );
	CHECK( ScoreAges( h, 39, Map::Rows, 12, false, 0, 0, 0.5f, 0.5f, 1e9, 0.75, "quality75" ) == 0 );
	CHECK( RampError( h ) <= 4 );
	CHECK( ScoreAges( h, 39, Map::Rows, 12, false, 0, 0, 0.5f, 0.5f, 1e9, 0.5, "quality75 (strict)" ) < kW * kH / 20 );

	// -- A Quality change keeps the history (migrated, debounced) --
	{
		const int held = h.plugin.HistoryFrames();
		h.Set( P_QUALITY, 50.0f );
		int n = 40;
		for( int i = 0; i < 10; ++i, ++n )// 0.167 s: not settled yet
			h.Frame( NumberFrame( n ), 1.0 / 60.0, -1, -1, false );
		CHECK( h.plugin.HistoryWidth() == 120 );
		for( int i = 0; i < 10; ++i, ++n )
			h.Frame( NumberFrame( n ), 1.0 / 60.0, -1, -1, i == 9 );
		CHECK( h.plugin.HistoryWidth() == 80 && h.plugin.HistoryHeight() == 45 );
		CHECK( h.plugin.HistoryFrames() == held );// kept, not flushed
		CHECK( ScoreAges( h, n - 1, Map::Rows, 12, false, 0, 0, 0.5f, 0.5f, 1e9, 1.0, "after quality change" ) == 0 );
	}
	h.Set( P_QUALITY, 100.0f );
	{
		// A Quality change gives back what a longer Delay once took: Delay 16
		// grows the history, Delay 6 alone frees nothing (animating Delay
		// must not churn), the next Quality change trims to 7 frames.
		h.Set( P_DELAY, 16.0f );
		PlayFresh( h, 40, 60.0 );
		const int grown = h.plugin.HistoryCapacity();
		CHECK( grown == 17 );
		h.Set( P_DELAY, 6.0f );
		for( int n = 40; n < 45; ++n )
			h.Frame( NumberFrame( n ), 1.0 / 60.0, -1, -1, false );
		CHECK( h.plugin.HistoryCapacity() == grown );
		h.Set( P_QUALITY, 90.0f );
		for( int n = 45; n < 70; ++n )// > 0.25 s: the change settles
			h.Frame( NumberFrame( n ), 1.0 / 60.0, -1, -1, n == 69 );
		CHECK( h.plugin.HistoryCapacity() == 7 );
		CHECK( h.plugin.HistoryWidth() == 144 );
		CHECK( ScoreAges( h, 69, Map::Rows, 6, false, 0, 0, 0.5f, 0.5f, 1e9, 1.0, "after trim" ) == 0 );
		h.Set( P_QUALITY, 100.0f );
		h.Set( P_DELAY, 12.0f );
		for( int n = 70; n < 90; ++n )
			h.Frame( NumberFrame( n ), 1.0 / 60.0, -1, -1, false );
	}

	// -- A different input size flushes (another picture, another aspect) --
	{
		PlayFresh( h, 30, 60.0 );
		h.Frame( NumberFrame( 30 ), 1.0 / 60.0, 120, 90 );
		CHECK( h.plugin.HistoryFrames() == 1 );
		CHECK( h.plugin.HistoryWidth() == 120 );
		PlayFresh( h, 5, 60.0 );// back to full size
	}

	// -- The padding is never sampled (it is magenta) --
	{
		int magenta = 0;
		for( int y = 0; y < kH; ++y )
			for( int x = 0; x < kW; ++x )
				if( h.At( x, y, 0 ) > 200 && h.At( x, y, 1 ) < 40 && h.At( x, y, 2 ) > 200 )
					++magenta;
		CHECK( magenta == 0 );
	}

	// -- Host state, GL errors, every frame succeeded --
	CHECK( h.hostStateKept );
	CHECK( !h.glError );
	CHECK( h.allOk );

	h.Release();
}

// ---- Neuspela alokacija zgodovine: glasno, in pri globini 0 tocno vhod ----
// macOS teksturni pomnilnik dodeli lenobno, zato GL_OUT_OF_MEMORY v praksi
// skoraj nikoli ne pride; testni kavelj ga izsili.
static void TestAllocationFailure()
{
	Harness f( kW, kH, kHW, kHH );
	if( !f.Init() )
	{
		std::printf( "FAIL could not init the plugin\n" );
		++failures;
		return;
	}
	capturedLog.clear();
	FFGLLog::SetLogCallback( CaptureLog );

	// Nobena alokacija ne uspe: globina 0, efekt neaktiven, izhod = vhod.
	f.plugin.failChunkAllocationsForTests = true;
	f.Set( P_UNIT, 0.0f );
	f.Set( P_DELAY, 12.0f );
	PlayFresh( f, 20, 60.0 );
	CHECK( f.plugin.AllocationFailedForTests() );
	CHECK( f.plugin.HistoryCapacity() == 0 );
	CHECK( f.pixels == NumberFrame( 19 ) );
	CHECK( LogLinesContaining( "INACTIVE" ) == 1 );// enkrat, ne vsak okvir
	CHECK( LogLinesContaining( "stays as deep as it is" ) == 0 );

	// Quality se premika (drsnik, LFO): nova vrednost vsak okvir, alokacija se
	// vedno ne uspe. Brez odloga bi vsak okvir poskusil in zapisal log.
	int n = 20;
	for( int i = 0; i < 60; ++i, ++n )
	{
		f.Set( P_QUALITY, 40.0f + static_cast< float >( i % 30 ) * 2.0f );
		f.Frame( NumberFrame( n ), 1.0 / 60.0, -1, -1, false );
	}
	CHECK( LogLinesContaining( "INACTIVE" ) == 1 );// med premikanjem noben poskus
	const int afterDrag = LogLinesContaining( "INACTIVE" );
	// Vrednost se umiri: tocno en poskus za to vrednost, potem mir.
	f.Set( P_QUALITY, 66.0f );
	for( int i = 0; i < 40; ++i, ++n )
		f.Frame( NumberFrame( n ), 1.0 / 60.0, -1, -1, i == 39 );
	CHECK( LogLinesContaining( "INACTIVE" ) == afterDrag + 1 );
	CHECK( f.plugin.HistoryCapacity() == 0 );
	CHECK( f.pixels == NumberFrame( n - 1 ) );

	// Alokacija spet deluje: sprememba Quality po odlogu poskusi znova, a sele
	// 2 s po drugem neuspehu (razmik med neuspelimi poskusi se podvaja).
	f.plugin.failChunkAllocationsForTests = false;
	f.Set( P_QUALITY, 50.0f );
	for( int i = 0; i < 20; ++i, ++n )
		f.Frame( NumberFrame( n ), 1.0 / 60.0, -1, -1, false );
	CHECK( f.plugin.AllocationFailedForTests() );// umirjeno, a razmik 2 s se ni minil
	CHECK( f.plugin.HistoryCapacity() == 0 );
	for( int i = 0; i < 100; ++i, ++n )
		f.Frame( NumberFrame( n ), 1.0 / 60.0, -1, -1, false );
	CHECK( !f.plugin.AllocationFailedForTests() );
	CHECK( f.plugin.HistoryCapacity() == 13 );
	int inactive = LogLinesContaining( "INACTIVE" );

	// Delna globina: daljsi Delay ne dobi novega kosa, log pove, koliko ostane.
	f.plugin.failChunkAllocationsForTests = true;
	f.Set( P_DELAY, 16.0f );
	for( int i = 0; i < 10; ++i, ++n )
		f.Frame( NumberFrame( n ), 1.0 / 60.0, -1, -1, false );
	CHECK( f.plugin.AllocationFailedForTests() );
	CHECK( f.plugin.HistoryCapacity() == 13 );
	CHECK( LogLinesContaining( "stays at 13 frame(s)" ) == 1 );
	CHECK( LogLinesContaining( "INACTIVE" ) == inactive );

	// ReplaceStorage: kosi so, Quality se spremeni, po odlogu nobena nova
	// alokacija ne uspe: globina 0, zapah, tocno en INACTIVE, izhod = vhod.
	f.Set( P_DELAY, 12.0f );
	f.Set( P_QUALITY, 80.0f );
	for( int i = 0; i < 30; ++i, ++n )// 0.5 s: cez odlog 0.25 s
		f.Frame( NumberFrame( n ), 1.0 / 60.0, -1, -1, i == 29 );
	CHECK( f.plugin.AllocationFailedForTests() );
	CHECK( f.plugin.HistoryCapacity() == 0 );
	CHECK( f.plugin.HistoryChunks() == 0 );
	CHECK( LogLinesContaining( "INACTIVE" ) == inactive + 1 );
	CHECK( f.pixels == NumberFrame( n - 1 ) );

	FFGLLog::SetLogCallback( nullptr );
	CHECK( f.allOk );
	CHECK( !f.glError );
	f.Release();
}

// ---- Odlog ponovnih poskusov po neuspeli alokaciji ----
// VRAM poln, Quality na stopnicastem LFO (nova umirjena vrednost vsake 0.5 s):
// brez odloga bi vsaka vrednost poskusila glTexImage3D in zapisala dve
// vrstici. Z odlogom so razmiki med poskusi vsaj 1, 2, 4 ... 60 s; nova
// velikost vhoda in uspeh odlog izbriseta.
static void TestAllocationBackoff()
{
	Harness f( kW, kH, kHW, kHH );
	if( !f.Init() )
	{
		std::printf( "FAIL could not init the plugin\n" );
		++failures;
		return;
	}
	capturedLog.clear();
	FFGLLog::SetLogCallback( CaptureLog );
	f.plugin.failChunkAllocationsForTests = true;
	f.Set( P_UNIT, 0.0f );
	f.Set( P_DELAY, 12.0f );

	const double dt = 1.0 / 30.0;
	int          n  = 0;
	std::vector< double > attempts;// cas vsakega poskusa (nova vrstica INACTIVE)
	int                   seen         = 0;
	bool                  onePerFrame  = true;// najvec en poskus na slicico
	// Ena slicica; zapise cas, ce je ta slicica poskusila alokacijo.
	auto step = [ & ]( double quality, int w = -1, int hh = -1 ) {
		f.Set( P_QUALITY, static_cast< float >( quality ) );
		f.Frame( NumberFrame( n++ ), dt, w, hh, false );
		const int now = LogLinesContaining( "INACTIVE" );
		if( now > seen )
			attempts.push_back( f.now );
		onePerFrame = onePerFrame && now <= seen + 1;
		seen        = now;
	};
	// Stopnicast LFO: 40 % in 70 % (64x36 in 112x63) izmenoma, vsak 0.5 s.
	auto lfo = [ & ]( double seconds, int w = -1, int hh = -1 ) {
		const double end = f.now + seconds;
		while( f.now < end )
			step( std::fmod( f.now, 1.0 ) < 0.5 ? 40.0 : 70.0, w, hh );
	};

	step( 40.0 );
	CHECK( attempts.size() == 1 );// prvi poskus takoj, neuspel
	lfo( 130.0 );
	// Razmiki: vsaj 1, 2, 4, 8, 16, 32, 60 s in ne dosti vec (vrednost mora
	// biti umirjena 0.25 s in drugacna od zadnje poskusene: do ~0.8 s zamika).
	const int count = static_cast< int >( attempts.size() );
	CHECK( count >= 7 && count <= 8 );// brez odloga bi jih bilo ~260
	double expected = 1.0;
	for( int k = 1; k < count; ++k )
	{
		const double gap = attempts[ static_cast< size_t >( k ) ] - attempts[ static_cast< size_t >( k - 1 ) ];
		CHECK( gap >= expected - 1e-6 );
		CHECK( gap <= expected + 1.0 );
		expected = std::min( expected * 2.0, 60.0 );
	}
	// Vsak poskus zapise natanko dve vrstici: GL napako in INACTIVE.
	CHECK( LogLinesContaining( "could not allocate" ) == count );
	CHECK( LogLinesContaining( "INACTIVE" ) == count );
	CHECK( LogLinesContaining( "retries after 60 s at the earliest" ) >= 1 );
	CHECK( f.plugin.HistoryCapacity() == 0 );

	// Nova velikost vhoda: takoj nov poskus, odlog spet od 1 s.
	attempts.clear();
	step( 40.0, 120, 68 );
	CHECK( attempts.size() == 1 );
	lfo( 2.5, 120, 68 );// tretji poskus bi bil sele 2 s za drugim
	CHECK( attempts.size() == 2 );// po 1 s, ne po 60 s
	if( attempts.size() == 2 )
		CHECK( attempts[ 1 ] - attempts[ 0 ] >= 1.0 - 1e-6 && attempts[ 1 ] - attempts[ 0 ] <= 2.0 );

	// Uspeh izbrise odlog: alokacija spet deluje (po razmiku 2 s), potem
	// Quality spremeni in ReplaceStorage ne uspe: naslednji poskus spet po 1 s.
	f.plugin.failChunkAllocationsForTests = false;
	lfo( 3.0, 120, 68 );
	for( int i = 0; i < 30; ++i )// ustali na eni vrednosti, kosi se dodajo
		step( 70.0, 120, 68 );
	CHECK( !f.plugin.AllocationFailedForTests() );
	CHECK( f.plugin.HistoryCapacity() > 0 );
	f.plugin.failChunkAllocationsForTests = true;
	attempts.clear();
	for( int i = 0; i < 15; ++i )// 0.5 s: cez odlog 0.25 s, ReplaceStorage ne uspe
		step( 40.0, 120, 68 );
	CHECK( attempts.size() == 1 );
	CHECK( f.plugin.HistoryCapacity() == 0 );
	lfo( 2.5, 120, 68 );// tretji poskus bi bil sele 2 s za drugim
	CHECK( attempts.size() == 2 );
	if( attempts.size() == 2 )
		CHECK( attempts[ 1 ] - attempts[ 0 ] >= 1.0 - 1e-6 && attempts[ 1 ] - attempts[ 0 ] <= 2.0 );

	CHECK( onePerFrame );
	FFGLLog::SetLogCallback( nullptr );
	CHECK( f.allOk );
	CHECK( !f.glError );
	f.Release();
}

// ---- Snapshots: a moving, NON-symmetric pattern, by eye ----
static void Snapshots()
{
	const int W = 480, H = 270;
	Harness   h( W, H, 512, 512 );
	if( !h.Init() )
	{
		std::printf( "FAIL snapshot harness\n" );
		++failures;
		return;
	}
	// A white bar sweeping left to right, an orange clock hand turning
	// clockwise around a point left of centre, a blue ball bouncing in the
	// lower right, a dark checker background brighter towards the top left.
	auto scene = [ & ]( int n ) {
		Picture      p( static_cast< size_t >( W ) * H * 4 );
		const double t   = n / 60.0;
		const double bar = std::fmod( t * 260.0, W + 40.0 ) - 20.0;
		const double ang = t * 2.2;
		const double hx = 150, hy = 120;
		const double bx = 360 + 70 * std::cos( t * 3.1 ), by = 200 - std::fabs( 60 * std::sin( t * 4.0 ) );
		for( int y = 0; y < H; ++y )
			for( int x = 0; x < W; ++x )
			{
				double r = 0.08, g = 0.08, b = 0.10;
				if( ( ( x / 30 ) + ( y / 30 ) ) % 2 == 0 )
				{
					const double k = 0.10 + 0.25 * ( 1.0 - ( x + y ) / double( W + H ) );
					r = g = b = k;
				}
				// hand: distance to the segment from the hub
				const double ux = std::sin( ang ), uy = -std::cos( ang );
				const double px = x - hx, py = y - hy;
				const double along = px * ux + py * uy;
				const double across = std::fabs( px * uy - py * ux );
				if( along > 0 && along < 110 && across < 5 )
				{
					r = 1.0;
					g = 0.55;
					b = 0.1;
				}
				if( std::fabs( x - bar ) < 8 )
					r = g = b = 1.0;
				if( ( x - bx ) * ( x - bx ) + ( y - by ) * ( y - by ) < 22 * 22 )
				{
					r = 0.2;
					g = 0.5;
					b = 1.0;
				}
				std::uint8_t* q = &p[ static_cast< size_t >( y * W + x ) * 4 ];
				q[ 0 ]          = static_cast< std::uint8_t >( std::lround( r * 255 ) );
				q[ 1 ]          = static_cast< std::uint8_t >( std::lround( g * 255 ) );
				q[ 2 ]          = static_cast< std::uint8_t >( std::lround( b * 255 ) );
				q[ 3 ]          = 255;
			}
		return p;
	};

	struct Shot
	{
		const char* file;
		float       map, reverse, curve, steps, cx, cy;
	};
	const Shot shots[] = {
		{ "0_input.png", 0, 0, 0, 0, 50, 50 },
		{ "1_rows.png", 0, 0, 0, 0, 50, 50 },
		{ "2_rows_reverse.png", 0, 1, 0, 0, 50, 50 },
		{ "3_columns.png", 1, 0, 0, 0, 50, 50 },
		{ "4_radius.png", 2, 0, 0, 0, 30, 45 },
		{ "5_angle.png", 3, 0, 0, 0, 30, 45 },
		{ "6_luma.png", 4, 0, 0, 0, 50, 50 },
		{ "7_rows_steps8.png", 0, 0, 0, 8, 50, 50 },
		{ "8_rows_curve.png", 0, 0, 0.8f, 0, 50, 50 },
	};
	h.Set( P_DELAY, 1.0f );// 1 s, the default
	h.Set( P_QUALITY, 100.0f );
	for( const Shot& s : shots )
	{
		h.Set( P_MIX, std::string( s.file ) == "0_input.png" ? 0.0f : 100.0f );
		h.Set( P_MAP, s.map );
		h.Set( P_REVERSE, s.reverse );
		h.Set( P_CURVE, s.curve );
		h.Set( P_STEPS, s.steps );
		h.Set( P_CENTER_X, s.cx );
		h.Set( P_CENTER_Y, s.cy );
		h.Frame( scene( 0 ), 2.0, -1, -1, false );
		for( int n = 1; n < 90; ++n )
			h.Frame( scene( n ), 1.0 / 60.0, -1, -1, n == 89 );
		h.Save( std::string( "snap_" ) + s.file );
	}
	CHECK( h.hostStateKept );
	CHECK( !h.glError );
	h.Release();
}

// ---- Setters from another thread while rendering (Delayer's crash) ----
static void ThreadStress()
{
	Harness h( kW, kH, kHW, kHH );
	if( !h.Init() )
	{
		++failures;
		return;
	}
	std::atomic< bool > stop{ false };
	std::atomic< int >  sets{ 0 };
	std::thread         host( [ & ] {
        int i = 0;
        while( !stop )
        {
            h.plugin.SetFloatParameter( P_QUALITY, ( i % 2 ) ? 30.0f : 90.0f );
            h.plugin.SetFloatParameter( P_UNIT, static_cast< float >( i % 3 ) );
            h.plugin.SetFloatParameter( P_DELAY, static_cast< float >( i % 7 ) );
            h.plugin.SetFloatParameter( P_MAP, static_cast< float >( i % 5 ) );
            ++i;
            sets += 4;
        }
    } );
	for( int n = 0; n < 400; ++n )
		h.Frame( NumberFrame( n % 128 ), n % 50 == 0 ? 0.3 : 1.0 / 60.0, -1, -1, false );
	stop = true;
	host.join();
	CHECK( h.allOk );
	CHECK( !h.glError );
	CHECK( sets > 1000 );
	std::printf( "  thread stress: 400 frames, %d setter calls from a second thread\n", sets.load() );
	h.Release();
}

// ---- GPU time per pass and VRAM at the user's composition sizes ----
namespace
{
struct PerfSetting
{
	const char* label;
	float       delay, quality, map, mix;
};

// The GPU is shared (other layers in Arena; other suites while testing), and
// contention only ever ADDS time, so the 10th percentile is the honest "what
// this effect costs" number; the median is printed next to it.
double Quantile( std::vector< double > v, double q )
{
	if( v.empty() )
		return 0.0;
	std::sort( v.begin(), v.end() );
	return v[ static_cast< size_t >( q * ( v.size() - 1 ) ) ];
}

void PerfAt( int w, int h, int hw, int hh )
{
	Harness hs( w, h, hw, hh );
	if( !hs.Init() )
	{
		++failures;
		return;
	}
	// Per-pixel noise: the worst case for Luma (neighbouring pixels read
	// different layers), irrelevant for the geometric maps.
	Picture p( static_cast< size_t >( w ) * h * 4 );
	std::uint32_t seed = 12345u;
	for( size_t i = 0; i < p.size(); i += 4 )
	{
		seed = seed * 1664525u + 1013904223u;
		p[ i ] = std::uint8_t( seed >> 24 );
		p[ i + 1 ] = std::uint8_t( seed >> 16 );
		p[ i + 2 ] = std::uint8_t( seed >> 8 );
		p[ i + 3 ] = 255;
	}
	const PerfSetting settings[] = {
		{ "default (Delay 1 s, Q 75, Rows)", 1.0f, 75.0f, 0.0f, 100.0f },
		{ "Q 100, Delay 4 s, Angle", 4.0f, 100.0f, 3.0f, 100.0f },
		{ "Q 100, Delay 4 s, Luma on noise", 4.0f, 100.0f, 4.0f, 100.0f },
		{ "Delay 0 (storage kept)", 0.0f, 75.0f, 0.0f, 100.0f },
		{ "Mix 0 (Delay 1 s)", 1.0f, 75.0f, 0.0f, 0.0f },
	};
	std::printf( "  %dx%d                       total p10 median  capture  tables  output   CPU     VRAM\n", w, h );
	for( const PerfSetting& s : settings )
	{
		hs.Set( P_DELAY, s.delay );
		hs.Set( P_QUALITY, s.quality );
		hs.Set( P_MAP, s.map );
		hs.Set( P_MIX, s.mix );
		hs.Frame( p, 0.3, -1, -1, false );// let a Quality change settle
		for( int n = 0; n < 300; ++n )// fill the history
			hs.Frame( p, 1.0 / 60.0, -1, -1, false );
		std::vector< double > total, cpu, pass[ 3 ];
		hs.measureGpu = true;
		for( int n = 0; n < 240; ++n )
		{
			hs.Frame( p, 1.0 / 60.0, -1, -1, false );
			total.push_back( hs.lastGpuMs );
			cpu.push_back( hs.lastCpuMs );
		}
		hs.measureGpu       = false;
		hs.plugin.timePasses = true;
		for( int n = 0; n < 240; ++n )
		{
			hs.Frame( p, 1.0 / 60.0, -1, -1, false );
			for( int k = 0; k < 3; ++k )
				pass[ k ].push_back( hs.plugin.passMs[ k ] );
			for( double& v : hs.plugin.passMs )
				v = 0.0;
		}
		hs.plugin.timePasses = false;
		// Apple's timer queries attribute almost nothing to a small separate
		// render pass, so the capture is measured as an A/B on the total.
		std::vector< double > noCapture;
		hs.plugin.skipCapture = true;
		hs.measureGpu         = true;
		for( int n = 0; n < 240; ++n )
		{
			hs.Frame( p, 1.0 / 60.0, -1, -1, false );
			noCapture.push_back( hs.lastGpuMs );
		}
		hs.measureGpu         = false;
		hs.plugin.skipCapture = false;
		std::printf( "    %-32s %6.3f %6.3f  %6.3f   %6.3f  %6.3f  %6.3f  %5.0f MB (%d frames)\n", s.label, Quantile( total, 0.1 ),
		             Quantile( total, 0.5 ), Quantile( total, 0.1 ) - Quantile( noCapture, 0.1 ), Quantile( pass[ 1 ], 0.1 ),
		             Quantile( pass[ 2 ], 0.1 ), Quantile( cpu, 0.5 ),
		             hs.plugin.HistoryBytes() / ( 1024.0 * 1024.0 ), hs.plugin.HistoryCapacity() );
	}
	CHECK( hs.allOk );
	CHECK( !hs.glError );
	CHECK( hs.hostStateKept );
	hs.Release();
}
}// namespace

static void Performance( int argc = 0, char** argv = nullptr )
{
	// `perf WxH ...`: samo meritve pri danih velikostih (npr. 3840x2160).
	bool sized = false;
	for( int i = 2; i < argc; ++i )
	{
		int w = 0, hgt = 0;
		if( std::sscanf( argv[ i ], "%dx%d", &w, &hgt ) == 2 && w > 0 && hgt > 0 )
		{
			int hw = 1, hh = 1;
			while( hw < w )
				hw *= 2;
			while( hh < hgt )
				hh *= 2;
			PerfAt( w, hgt, hw, hh );
			sized = true;
		}
	}
	if( sized )
		return;
	// The budget and the default depth, checked at 1080p.
	{
		Harness h( 1920, 1080, 2048, 2048 );
		if( !h.Init() )
		{
			++failures;
			return;
		}
		Picture p( 1920u * 1080u * 4u, 128 );
		for( int n = 0; n < 120; ++n )
			h.Frame( p, 1.0 / 60.0, -1, -1, false );
		CHECK( h.plugin.HistoryCapacity() == 68 );
		CHECK( h.plugin.HistoryBytes() < 400ull * 1024 * 1024 );
		h.Set( P_DELAY, 16.0f );
		h.Set( P_QUALITY, 100.0f );
		for( int n = 0; n < 30; ++n )
			h.Frame( p, n == 0 ? 0.3 : 1.0 / 60.0, -1, -1, false );
		std::printf( "  Delay 16 s at Quality 100, 1920x1080: capacity %d frames, %.0f MB (budget 1024 MB)\n",
		             h.plugin.HistoryCapacity(), h.plugin.HistoryBytes() / ( 1024.0 * 1024.0 ) );
		CHECK( h.plugin.HistoryCapacity() == 129 );
		CHECK( h.plugin.HistoryBytes() <= slit::kVramBudgetBytes );
		CHECK( !h.glError );
		CHECK( h.allOk );
		h.Release();
	}
	std::printf( "  GPU ms, GL_TIME_ELAPSED over 240 isolated frames (glFinish before each): total p10 and median; capture = p10 total minus p10 total without it; tables / output = per-pass p10 in a separate run. CPU = ProcessOpenGL wall-time median\n" );
	PerfAt( 1920, 1080, 2048, 2048 );
	PerfAt( 2048, 768, 2048, 1024 );
	PerfAt( 1536, 1024, 2048, 1024 );
}

// `test_slitscan perf` runs only the measurements (used for before/after
// comparisons of the render path); no argument runs everything.
int main( int argc, char** argv )
{
	const bool perfOnly = argc > 1 && std::string( argv[ 1 ] ) == "perf";
	if( !perfOnly )
		TestMath();

	CGLContextObj ctx = MakeContext();
	if( ctx == nullptr )
	{
		std::printf( "FAIL could not create a GL context\n" );
		return 1;
	}
	CGLSetCurrentContext( ctx );
	if( !perfOnly )
	{
		TestPlugin();
		TestAllocationFailure();
		TestAllocationBackoff();
		Snapshots();
		ThreadStress();
	}
	Performance( perfOnly ? argc : 0, argv );
	CGLSetCurrentContext( nullptr );
	CGLDestroyContext( ctx );

	std::printf( "SlitScan tests: %d checks, %d failure(s)\n", checks, failures );
	return failures == 0 ? 0 : 1;
}
