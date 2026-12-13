// Tests for P6 Overlay Mosh, no Resolume and no window:
//
//   1. MoshMath, the CPU decisions (units, BPM, reset, heal / bloom rates, the
//      refresh clock with and without Arena's bar phase).
//   2. The REAL DatamoshPlugin class with its real shaders, run offscreen in a
//      CGL context the way Arena runs it: a host FBO bound (blend left ON), a
//      padded input texture whose padding is filled with magenta, one
//      ProcessOpenGL per frame, time driven by hand.
//   3. GL_TIME_ELAPSED at 1920x1080 and 2048x768, against a one-pass baseline
//      measured in the same run (the GPU is shared).
//
// Writes PNG snapshots of a moving, non-symmetric textured picture to
// build/tests/ so the look can be checked by eye. Run via tools/run_tests.sh.
#include "DatamoshPlugin.h"
#include "MoshMath.h"

#include <OpenGL/OpenGL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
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

#define CHECK_NEAR( a, b, eps )                                                                       \
	do                                                                                                \
	{                                                                                                 \
		++checks;                                                                                     \
		const double va_ = ( a ), vb_ = ( b );                                                        \
		if( !( std::fabs( va_ - vb_ ) <= ( eps ) ) )                                                  \
		{                                                                                             \
			std::printf( "FAIL %s:%d  %s = %.4f, expected %.4f\n", __FILE__, __LINE__, #a, va_, vb_ ); \
			++failures;                                                                               \
		}                                                                                             \
	} while( 0 )

// Kar plugin pošlje v log gostitelja: test preveri, da so enkratna opozorila
// (npr. BPM) res zapisana.
static std::vector< std::string >& Logs()
{
	static std::vector< std::string > lines;
	return lines;
}
static void CaptureLog( char* line )
{
	Logs().push_back( line );
}
static bool Logged( const char* needle )
{
	for( const std::string& line : Logs() )
		if( line.find( needle ) != std::string::npos )
			return true;
	return false;
}

// ---------------------------------------------------------------------------
// 1. MoshMath
// ---------------------------------------------------------------------------
static void TestMath()
{
	using namespace moshmath;

	CHECK( UnitFromIndex( 0 ) == Unit::Frames );
	CHECK( UnitFromIndex( 1 ) == Unit::Seconds );
	CHECK( UnitFromIndex( 2 ) == Unit::Beats );
	CHECK( UnitFromIndex( 9 ) == Unit::Seconds );
	CHECK( std::strcmp( UnitLabel( Unit::Beats ), "beats" ) == 0 );

	CHECK( SanitizeBpm( 128.0f ) == 128.0f );
	CHECK( SanitizeBpm( 0.0f ) == kDefaultBpm );
	CHECK( SanitizeBpm( NAN ) == kDefaultBpm );
	CHECK( SanitizeBpm( -3.0f ) == kDefaultBpm );
	CHECK( SanitizeBpm( 5000.0f ) == kMaxBpm );

	CHECK( ClampFrameSeconds( -1.0, 5.0 ) == 0.0 );
	CHECK_NEAR( ClampFrameSeconds( 1.0, 1.02 ), 0.02, 1e-12 );
	CHECK( ClampFrameSeconds( 1.0, 3.0 ) == kMaxFrameSeconds );
	CHECK( ShouldReset( -1.0, 0.0 ) );
	CHECK( !ShouldReset( 1.0, 1.016 ) );
	CHECK( ShouldReset( 1.0, 1.6 ) );
	CHECK( ShouldReset( 2.0, 1.0 ) );

	CHECK_NEAR( UnitsThisFrame( Unit::Beats, 0.5, 120.0f ), 1.0, 1e-12 );
	CHECK_NEAR( UnitsThisFrame( Unit::Frames, 0.5, 120.0f ), 1.0, 1e-12 );

	// Heal: a block survives `heal` units with probability 1/e at any frame rate.
	for( double fps : { 24.0, 60.0, 144.0 } )
	{
		double survive = 1.0;
		const int n    = static_cast< int >( std::lround( 2.0 * fps ) );
		for( int i = 0; i < n; ++i )
			survive *= 1.0 - HealProbability( 2.0, Unit::Seconds, 1.0 / fps, 120.0f );
		CHECK_NEAR( survive, std::exp( -1.0 ), 1e-9 );
	}
	CHECK( HealProbability( 0.0, Unit::Seconds, 0.1, 120.0f ) == 0.0 );
	CHECK( HealProbability( NAN, Unit::Seconds, 0.1, 120.0f ) == 0.0 );
	CHECK_NEAR( HealProbability( 4.0, Unit::Beats, 0.1, 120.0f ), HealProbability( 2.0, Unit::Seconds, 0.1, 0.0f ), 1e-12 );

	// Bloom: 0 forgets, 1 holds exactly, in between the same per second at any fps.
	CHECK( BloomKeep( 0.0, 1.0 / 60.0 ) == 0.0 );
	CHECK( BloomKeep( 1.0, 1.0 / 60.0 ) == 1.0 );
	CHECK( BloomKeep( 1.0, 0.25 ) == 1.0 );
	CHECK_NEAR( std::pow( BloomKeep( 0.8, 1.0 / 30.0 ), 30.0 ), std::pow( BloomKeep( 0.8, 1.0 / 144.0 ), 144.0 ), 1e-9 );
	CHECK_NEAR( BloomKeep( 0.5, 1.0 / 60.0 ), 0.75, 1e-12 );

	CHECK( BlockSizeFromParam( 16.0f ) == 16 );
	CHECK( BlockSizeFromParam( 17.0f ) == 16 );
	CHECK( BlockSizeFromParam( 19.0f ) == 20 );
	CHECK( BlockSizeFromParam( 2.0f ) == 8 );
	CHECK( BlockSizeFromParam( 500.0f ) == 64 );
	CHECK( BlockSizeFromParam( NAN ) == 16 );

	// Refresh, free running: 2 s at 30 / 60 / 144 fps fires 5 times in 10 s,
	// the first at 2 s.
	for( double fps : { 30.0, 60.0, 144.0 } )
	{
		RefreshClock clock;
		int          fires = 0, firstAt = -1;
		const int    n     = static_cast< int >( std::lround( 10.0 * fps ) );
		for( int i = 1; i <= n; ++i )
		{
			if( clock.Advance( 2.0, Unit::Seconds, 1.0 / fps, 120.0f, 0.0f, false ) )
			{
				++fires;
				if( firstAt < 0 )
					firstAt = i;
			}
		}
		CHECK( fires == 5 );
		CHECK_NEAR( firstAt / fps, 2.0, 0.5 / fps );
	}
	{
		RefreshClock clock;// frames: every 10th frame
		int          fires = 0;
		for( int i = 1; i <= 100; ++i )
			fires += clock.Advance( 10.0, Unit::Frames, 0.1, 120.0f, 0.0f, false ) ? 1 : 0;
		CHECK( fires == 10 );
	}
	{
		RefreshClock clock;// beats without a phase: 4 beats at 120 BPM = 2 s
		int          fires = 0;
		for( int i = 1; i <= 600; ++i )
			fires += clock.Advance( 4.0, Unit::Beats, 1.0 / 60.0, 120.0f, 0.0f, false ) ? 1 : 0;
		CHECK( fires == 5 );
	}
	{
		RefreshClock clock;// refresh 0: never
		int          fires = 0;
		for( int i = 1; i <= 600; ++i )
			fires += clock.Advance( 0.0, Unit::Seconds, 1.0 / 60.0, 120.0f, 0.0f, false ) ? 1 : 0;
		CHECK( fires == 0 );
	}
	{
		// Restart (a manual I-frame) starts the free-running count again.
		RefreshClock clock;
		for( int i = 0; i < 90; ++i )
			clock.Advance( 2.0, Unit::Seconds, 1.0 / 60.0, 120.0f, 0.0f, false );
		clock.Restart();
		int firstAt = -1;
		for( int i = 1; i <= 200 && firstAt < 0; ++i )
			if( clock.Advance( 2.0, Unit::Seconds, 1.0 / 60.0, 120.0f, 0.0f, false ) )
				firstAt = i;
		CHECK( firstAt == 120 );
	}
	{
		// Beats on Arena's grid: at 120 BPM a bar is 2 s. Starting a third of
		// the way into a bar, Refresh 4 beats fires exactly on each downbeat
		// (the frame the phase wraps), Refresh 1 on every beat.
		RefreshClock four, one;
		int          fourFires = 0, oneFires = 0, firstFourAt = -1;
		double       phase     = 0.3;
		for( int i = 1; i <= 360; ++i )// 6 s at 60 fps
		{
			phase += ( 1.0 / 60.0 ) / 2.0;
			if( phase >= 1.0 )
				phase -= 1.0;
			if( four.Advance( 4.0, Unit::Beats, 1.0 / 60.0, 120.0f, static_cast< float >( phase ), true ) )
			{
				++fourFires;
				if( firstFourAt < 0 )
					firstFourAt = i;
			}
			oneFires += one.Advance( 1.0, Unit::Beats, 1.0 / 60.0, 120.0f, static_cast< float >( phase ), true ) ? 1 : 0;
		}
		CHECK( fourFires == 3 );        // downbeats at 1.4 s, 3.4 s, 5.4 s
		CHECK( firstFourAt == 84 );     // (1 - 0.3) * 2 s * 60 fps = 84
		CHECK( oneFires == 12 );        // every 0.5 s
	}
	{
		// Switching Unit restarts the count: 50 frames counted in Frames must not
		// fire at once as "50 seconds" when the unit becomes Seconds.
		RefreshClock clock;
		for( int i = 0; i < 50; ++i )
			clock.Advance( 100.0, Unit::Frames, 1.0 / 60.0, 120.0f, 0.0f, false );
		CHECK( !clock.Advance( 2.0, Unit::Seconds, 1.0 / 60.0, 120.0f, 0.0f, false ) );
	}
	{
		// A phase jumping backwards (resync) fires nothing.
		RefreshClock clock;
		clock.Advance( 1.0, Unit::Beats, 1.0 / 60.0, 120.0f, 0.6f, true );
		CHECK( !clock.Advance( 1.0, Unit::Beats, 1.0 / 60.0, 120.0f, 0.55f, true ) );
	}

	// Bar phase is trusted only once it moves, and dropped when it stops.
	{
		BarPhaseTracker t;
		for( int i = 0; i < 10; ++i )
			t.Update( 0.0f, 1.0 / 60.0 );
		CHECK( !t.Live() );
		t.Update( 0.01f, 1.0 / 60.0 );
		CHECK( t.Live() );
		for( int i = 0; i < 70; ++i )
			t.Update( 0.01f, 1.0 / 60.0 );
		CHECK( !t.Live() );
	}
}

// ---------------------------------------------------------------------------
// 2. The plugin, offscreen
// ---------------------------------------------------------------------------
namespace
{
constexpr int kW  = 320;// the picture
constexpr int kH  = 180;
constexpr int kHW = 512;// the padded texture it lives in, like Arena's
constexpr int kHH = 256;

struct Rgba
{
	float r, g, b, a;
};

// A picture, rows top-down (y = 0 at the top), straight (not premultiplied).
struct Picture
{
	int                 w = kW, h = kH;
	std::vector< Rgba > px = std::vector< Rgba >( kW * kH, Rgba{ 0.3f, 0.3f, 0.3f, 1.0f } );
	Rgba&               At( int x, int y ) { return px[ y * w + x ]; }
};

std::uint32_t HashU( int x, int y, int seed )
{
	std::uint32_t h = static_cast< std::uint32_t >( x ) * 374761393u + static_cast< std::uint32_t >( y ) * 668265263u + static_cast< std::uint32_t >( seed ) * 2147483647u;
	h               = ( h ^ ( h >> 13 ) ) * 1274126177u;
	return h ^ ( h >> 16 );
}
float Hash01( int x, int y, int seed )
{
	return static_cast< float >( HashU( x, y, seed ) & 0xffffff ) / 16777216.0f;
}
float ValueNoise( float x, float y, int seed )
{
	const float fx = std::floor( x ), fy = std::floor( y );
	const int   ix = static_cast< int >( fx ), iy = static_cast< int >( fy );
	float       tx = x - fx, ty = y - fy;
	tx             = tx * tx * ( 3.0f - 2.0f * tx );
	ty             = ty * ty * ( 3.0f - 2.0f * ty );
	const float a = Hash01( ix, iy, seed ), b = Hash01( ix + 1, iy, seed );
	const float c = Hash01( ix, iy + 1, seed ), d = Hash01( ix + 1, iy + 1, seed );
	return ( a + ( b - a ) * tx ) + ( ( c + ( d - c ) * tx ) - ( a + ( b - a ) * tx ) ) * ty;
}

// A colourful, non-symmetric "photo": soft colour fields, mid detail, and a
// few hard shapes, a continuous function of (x, y) so any shift is exact.
Rgba Scene( float x, float y, int seed )
{
	const float n1 = ValueNoise( x / 40.0f, y / 40.0f, seed );
	const float n2 = ValueNoise( x / 11.0f, y / 11.0f, seed + 7 );
	const float n3 = ValueNoise( x / 4.0f, y / 4.0f, seed + 13 );
	Rgba        c;
	c.r = 0.15f + 0.6f * n1 + 0.25f * n3;
	c.g = 0.1f + 0.5f * n2 + 0.2f * ( 1.0f - n1 ) + 0.1f * n3;
	c.b = 0.2f + 0.5f * ( 1.0f - n2 ) * n1 + 0.15f * n3 + 0.15f * ( x / 320.0f );
	c.a = 1.0f;
	// A sun, a bar, and a slanted stripe: no symmetry anywhere.
	const float dx = x - ( 70.0f + seed * 13.0f ), dy = y - 50.0f;
	if( dx * dx + dy * dy < 400.0f )
		c = { 0.95f, 0.85f, 0.2f + 0.3f * n3, 1.0f };
	if( x > 180.0f && x < 300.0f && y > 120.0f && y < 140.0f )
		c = { 0.1f + 0.2f * n3, 0.2f, 0.85f, 1.0f };
	if( std::fabs( ( x - 2.0f * y ) - 40.0f - seed * 9.0f ) < 6.0f )
		c = { 0.9f, 0.2f + 0.2f * n2, 0.3f, 1.0f };
	auto clamp01 = []( float v ) { return std::min( std::max( v, 0.0f ), 1.0f ); };
	return { clamp01( c.r ), clamp01( c.g ), clamp01( c.b ), 1.0f };
}

// The scene shifted by (sx, sy) picture px (content moves right / down).
Picture Shifted( float sx, float sy, int seed )
{
	Picture p;
	for( int y = 0; y < kH; ++y )
		for( int x = 0; x < kW; ++x )
			p.At( x, y ) = Scene( x + 0.5f - sx, y + 0.5f - sy, seed );
	return p;
}

// A textured object (a second scene seen through a 48 x 48 window) over a
// still background.
Picture WithObject( const Picture& background, int ox, int oy, int seed )
{
	Picture p = background;
	for( int y = 0; y < 48; ++y )
		for( int x = 0; x < 48; ++x )
			if( ox + x >= 0 && oy + y >= 0 && ox + x < kW && oy + y < kH )
			{
				Rgba c                 = Scene( x * 3.0f + 0.5f, y * 3.0f + 0.5f, seed );
				c.r                    = 0.2f + 0.8f * c.r;// brighter than the background
				p.At( ox + x, oy + y ) = c;
			}
	return p;
}

// Writes a PNG with stored (uncompressed) deflate blocks: stdlib only.
void WritePng( const std::string& path, const std::vector< std::uint8_t >& rgba, int w, int h, bool bottomUp )
{
	std::vector< std::uint8_t > raw;
	for( int r = 0; r < h; ++r )
	{
		const int y = bottomUp ? h - 1 - r : r;
		raw.push_back( 0 );
		raw.insert( raw.end(), rgba.begin() + y * w * 4, rgba.begin() + ( y + 1 ) * w * 4 );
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

// Parameter indices, as the panel shows them.
enum : unsigned int
{
	P_IFRAME = 0,
	P_REFRESH,
	P_HEAL,
	P_UNIT,
	P_AMOUNT,
	P_BLOOM,
	P_BLEED,
	P_THRESHOLD,
	P_BLOCK_SIZE,
	P_MOTION,
	P_MIX
};

class Harness
{
public:
	bool Init()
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
		if( CGLChoosePixelFormat( attrs, &pix, &npix ) != kCGLNoError || CGLCreateContext( pix, nullptr, &ctx ) != kCGLNoError )
			return false;
		CGLDestroyPixelFormat( pix );
		CGLSetCurrentContext( ctx );

		// The padding is magenta: if any tap ever reads it, it shows.
		std::vector< std::uint8_t > magenta( kHW * kHH * 4 );
		for( int i = 0; i < kHW * kHH; ++i )
		{
			magenta[ i * 4 + 0 ] = 255;
			magenta[ i * 4 + 1 ] = 0;
			magenta[ i * 4 + 2 ] = 255;
			magenta[ i * 4 + 3 ] = 255;
		}
		glGenTextures( 1, &inputTex );
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, kHW, kHH, 0, GL_RGBA, GL_UNSIGNED_BYTE, magenta.data() );

		glGenTextures( 1, &outTex );
		glBindTexture( GL_TEXTURE_2D, outTex );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glBindTexture( GL_TEXTURE_2D, 0 );

		glGenFramebuffers( 1, &hostFbo );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outTex, 0 );
		if( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE )
			return false;
		glViewport( 0, 0, kW, kH );

		plugin.SetClockForTests( [ this ] { return now; } );
		FFGLViewportStruct vp = { 0, 0, kW, kH };
		return plugin.InitGL( &vp ) == FF_SUCCESS;
	}

	// Premultiplied bytes, GL row order, exactly what is uploaded: the
	// reference for "the clean input".
	static std::vector< std::uint8_t > Bytes( const Picture& p )
	{
		std::vector< std::uint8_t > bytes( p.w * p.h * 4 );
		for( int i = 0; i < p.w * p.h; ++i )
		{
			const Rgba& c      = p.px[ ( p.h - 1 - i / p.w ) * p.w + i % p.w ];
			bytes[ i * 4 + 0 ] = std::uint8_t( std::lround( c.r * c.a * 255.0f ) );
			bytes[ i * 4 + 1 ] = std::uint8_t( std::lround( c.g * c.a * 255.0f ) );
			bytes[ i * 4 + 2 ] = std::uint8_t( std::lround( c.b * c.a * 255.0f ) );
			bytes[ i * 4 + 3 ] = std::uint8_t( std::lround( c.a * 255.0f ) );
		}
		return bytes;
	}

	// One host frame: advance time, bind the host FBO (blend ON, as a host
	// may leave it), call ProcessOpenGL, read the result back.
	bool Frame( const Picture& p, double dt )
	{
		now += dt;
		input = Bytes( p );
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, p.w, p.h, GL_RGBA, GL_UNSIGNED_BYTE, input.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );

		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, p.w, p.h );
		glDisable( GL_BLEND );
		glClearColor( 0, 1, 0, 1 );// green: anything not drawn shows up
		glClear( GL_COLOR_BUFFER_BIT );
		glEnable( GL_BLEND );
		glBlendFunc( GL_ONE, GL_ZERO );// on, but a plain overwrite: the output is still exact

		FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( p.w ), static_cast< FFUInt32 >( p.h ), kHW, kHH, inputTex };
		FFGLTextureStruct*  list = &tex;
		ProcessOpenGLStruct gl   = { 1, &list, hostFbo };
		const bool          ok   = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS;

		GLint fbo = -1, vpNow[ 4 ] = {};
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &fbo );
		glGetIntegerv( GL_VIEWPORT, vpNow );
		hostStateKept = hostStateKept && fbo == static_cast< GLint >( hostFbo ) && vpNow[ 2 ] == p.w && vpNow[ 3 ] == p.h && glIsEnabled( GL_BLEND );
		const GLenum error = glGetError();
		if( error != GL_NO_ERROR )
		{
			std::printf( "  GL error 0x%x\n", error );
			glError = true;
		}

		width  = p.w;
		height = p.h;
		pixels.assign( p.w * p.h * 4, 0 );
		glReadPixels( 0, 0, p.w, p.h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
		return ok;
	}

	// A host frame whose input texture is 16-bit (an Arena 16 bpc composition):
	// `values` are premultiplied RGBA floats in GL row order. The 8-bit texture
	// comes back with the next RestoreInput().
	bool FrameDeep( GLint format, const std::vector< float >& values, double dt )
	{
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexImage2D( GL_TEXTURE_2D, 0, format, kHW, kHH, 0, GL_RGBA, GL_FLOAT, nullptr );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, kW, kH, GL_RGBA, GL_FLOAT, values.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
		now += dt;
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, kW, kH );
		FFGLTextureStruct   tex  = { kW, kH, kHW, kHH, inputTex };
		FFGLTextureStruct*  list = &tex;
		ProcessOpenGLStruct gl   = { 1, &list, hostFbo };
		const bool          ok   = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS;
		pixels.assign( kW * kH * 4, 0 );
		glReadPixels( 0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
		width  = kW;
		height = kH;
		return ok;
	}
	void RestoreInput()
	{
		std::vector< std::uint8_t > magenta( kHW * kHH * 4, 255 );
		for( int i = 0; i < kHW * kHH; ++i )
			magenta[ i * 4 + 1 ] = 0;
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, kHW, kHH, 0, GL_RGBA, GL_UNSIGNED_BYTE, magenta.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
	}

	// Picture coordinates are top-down (y = 0 at the top), GL rows bottom-up.
	float Out( int x, int y, int c ) const { return pixels[ ( ( height - 1 - y ) * width + x ) * 4 + c ] / 255.0f; }
	float In( int x, int y, int c ) const { return input[ ( ( height - 1 - y ) * width + x ) * 4 + c ] / 255.0f; }

	// Mean absolute difference (0..1) between output and some reference
	// picture's bytes, over a box in picture coordinates.
	double MeanDiff( const std::vector< std::uint8_t >& ref, int x0, int y0, int w, int h ) const
	{
		double sum = 0.0;
		for( int y = y0; y < y0 + h; ++y )
			for( int x = x0; x < x0 + w; ++x )
				for( int c = 0; c < 3; ++c )
				{
					const int i = ( ( height - 1 - y ) * width + x ) * 4 + c;
					sum += std::fabs( pixels[ i ] - ref[ i ] ) / 255.0;
				}
		return sum / ( w * h * 3.0 );
	}
	double MeanDiffInput() const { return MeanDiff( input, 0, 0, width, height ); }
	int    MaxDiffInput() const
	{
		int m = 0;
		for( size_t i = 0; i < pixels.size(); ++i )
			m = std::max( m, std::abs( int( pixels[ i ] ) - int( input[ i ] ) ) );
		return m;
	}
	bool AnyMagenta() const
	{
		for( size_t i = 0; i < pixels.size(); i += 4 )
			if( pixels[ i ] > 240 && pixels[ i + 1 ] < 20 && pixels[ i + 2 ] > 240 )
				return true;
		return false;
	}

	// The plugin's per-block estimate: x, y (px per frame, GL: y up), error.
	std::vector< float > Info()
	{
		const int            bw = plugin.BlocksXForTests(), bh = plugin.BlocksYForTests();
		std::vector< float > v( bw * bh * 4 );
		glBindTexture( GL_TEXTURE_2D, plugin.InfoTextureForTests() );
		glGetTexImage( GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, v.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
		return v;
	}

	void Save( const std::string& name ) const
	{
		WritePng( std::string( TEST_OUT_DIR ) + "/" + name, pixels, width, height, true );
	}
	void Set( unsigned int index, float value ) { plugin.SetFloatParameter( index, value ); }
	void Press()
	{
		plugin.SetFloatParameter( P_IFRAME, 1.0f );
		plugin.SetFloatParameter( P_IFRAME, 0.0f );
	}
	// Back to the defaults, then a clean first frame.
	void Defaults()
	{
		Set( P_REFRESH, 2.0f );
		Set( P_HEAL, 0.0f );
		Set( P_UNIT, 1.0f );
		Set( P_AMOUNT, 100.0f );
		Set( P_BLOOM, 0.0f );
		Set( P_BLEED, 30.0f );
		Set( P_THRESHOLD, 0.12f );
		Set( P_BLOCK_SIZE, 16.0f );
		Set( P_MOTION, 0.0f );
		Set( P_MIX, 100.0f );
		plugin.SetBeatInfo( 120.0f, 0.0f );
	}

	DatamoshPlugin              plugin;
	std::vector< std::uint8_t > pixels, input;
	int                         width = kW, height = kH;
	double                      now           = 100.0;
	bool                        hostStateKept = true;
	bool                        glError       = false;

private:
	CGLContextObj ctx      = nullptr;
	GLuint        inputTex = 0, outTex = 0, hostFbo = 0;
};

float ParamDefault( DatamoshPlugin& p, unsigned int index )
{
	FFMixed d = p.GetParamDefault( index );
	float   f;
	std::memcpy( &f, &d.UIntValue, sizeof( f ) );
	return f;
}
}// namespace

static void TestParameters( Harness& h )
{
	DatamoshPlugin& p = h.plugin;
	CHECK( p.GetParamType( P_IFRAME ) == FF_TYPE_EVENT );
	CHECK( p.GetParamType( P_UNIT ) == FF_TYPE_OPTION );
	CHECK( p.GetParamType( P_MOTION ) == FF_TYPE_OPTION );
	CHECK( p.GetParamType( P_BLOCK_SIZE ) == FF_TYPE_STANDARD );// a slider, not a stepper
	CHECK( p.GetParamType( P_MIX ) == FF_TYPE_STANDARD );
	CHECK_NEAR( ParamDefault( p, P_REFRESH ), 2.0, 1e-6 );
	CHECK_NEAR( ParamDefault( p, P_AMOUNT ), 100.0, 1e-6 );
	CHECK_NEAR( ParamDefault( p, P_BLEED ), 30.0, 1e-6 );
	CHECK_NEAR( ParamDefault( p, P_BLOCK_SIZE ), 16.0, 1e-6 );
	CHECK_NEAR( ParamDefault( p, P_THRESHOLD ), 0.12, 1e-6 );
	CHECK_NEAR( ParamDefault( p, P_MIX ), 100.0, 1e-6 );
	CHECK_NEAR( p.GetFloatParameter( P_UNIT ), 1.0, 1e-6 );
	CHECK_NEAR( p.GetFloatParameter( P_HEAL ), 0.0, 1e-6 );
	CHECK_NEAR( p.GetFloatParameter( P_BLOOM ), 0.0, 1e-6 );
	CHECK( p.GetParamDisplayName( P_REFRESH ) == "Refresh (seconds)" );
	CHECK( p.GetParamDisplayName( P_HEAL ) == "Heal (seconds)" );
	h.Set( P_UNIT, 2.0f );
	CHECK( p.GetParamDisplayName( P_REFRESH ) == "Refresh (beats)" );
	CHECK( p.GetParamDisplayName( P_HEAL ) == "Heal (beats)" );
	h.Set( P_UNIT, 0.0f );
	CHECK( p.GetParamDisplayName( P_REFRESH ) == "Refresh (frames)" );
	h.Set( P_UNIT, 1.0f );

	// Clamping, NaN keeps the old value, unknown indices never fail.
	h.Set( P_AMOUNT, 1000.0f );
	CHECK_NEAR( p.GetFloatParameter( P_AMOUNT ), 200.0, 1e-6 );
	h.Set( P_AMOUNT, NAN );
	CHECK_NEAR( p.GetFloatParameter( P_AMOUNT ), 200.0, 1e-6 );
	h.Set( P_AMOUNT, 100.0f );
	h.Set( P_THRESHOLD, -1.0f );
	CHECK_NEAR( p.GetFloatParameter( P_THRESHOLD ), 0.0, 1e-6 );
	h.Set( P_THRESHOLD, 0.12f );
	h.Set( P_UNIT, 7.0f );
	CHECK_NEAR( p.GetFloatParameter( P_UNIT ), 2.0, 1e-6 );
	h.Set( P_UNIT, 1.0f );
	CHECK( p.SetFloatParameter( 42, 1.0f ) == FF_SUCCESS );
	CHECK( p.SetTextParameter( 3, "x" ) == FF_SUCCESS );
	CHECK( p.GetFloatParameter( P_IFRAME ) == 0.0f );
}

// The estimate recovers a known translation of a textured picture.
static void TestMotionEstimate( Harness& h, const double dt )
{
	struct Case
	{
		float sx, sy;
	};
	// Picture shifts (x right, y down); the plugin reports GL (y up).
	for( Case c : { Case{ 8.0f, -4.0f }, Case{ -12.0f, 6.0f }, Case{ 6.0f, 3.0f }, Case{ 22.0f, -14.0f } } )
	{
		h.Frame( Shifted( 0.0f, 0.0f, 1 ), 3.0 );// a gap: clean start
		h.Frame( Shifted( c.sx, c.sy, 1 ), dt );
		const std::vector< float > info = h.Info();
		const int                  bw = h.plugin.BlocksXForTests(), bh = h.plugin.BlocksYForTests();
		// Interior blocks only: at the edges content enters that the last frame
		// never had.
		int    n = 0, close = 0;
		double sumErr = 0.0;
		std::vector< double > errors;
		const int marginX = 1 + static_cast< int >( std::ceil( std::fabs( c.sx ) / 16.0f ) );
		const int marginY = 1 + static_cast< int >( std::ceil( std::fabs( c.sy ) / 16.0f ) );
		for( int by = marginY; by < bh - marginY; ++by )
			for( int bx = marginX; bx < bw - marginX; ++bx )
			{
				const float* v   = &info[ ( by * bw + bx ) * 4 ];
				const double err = std::hypot( v[ 0 ] - c.sx, v[ 1 ] - ( -c.sy ) );
				sumErr += err;
				errors.push_back( err );
				close += err <= 1.5 ? 1 : 0;
				++n;
			}
		const double meanErr = sumErr / n;
		std::sort( errors.begin(), errors.end() );
		const double median = errors[ errors.size() / 2 ];
		std::printf( "  motion (%+.0f, %+.0f) px: median error %.2f px (mean %.2f), %d of %d blocks within 1.5 px\n", c.sx, c.sy, median, meanErr, close, n );
		// Flat blocks (the sun, the bar) have no true answer; the median and the
		// share within 1.5 px are what the look depends on. The 26 px case is
		// past what one 60 fps frame of a VJ clip usually moves.
		const bool large = std::hypot( c.sx, c.sy ) > 16.0;
		CHECK( median < 0.75 );
		CHECK( close >= n * ( large ? 85 : 90 ) / 100 );
	}

	// A still frame: every vector is exactly 0.
	h.Frame( Shifted( 0.0f, 0.0f, 1 ), 3.0 );
	h.Frame( Shifted( 0.0f, 0.0f, 1 ), dt );
	const std::vector< float > info = h.Info();
	float                      maxV = 0.0f;
	for( size_t i = 0; i < info.size(); i += 4 )
		maxV = std::max( maxV, std::max( std::fabs( info[ i ] ), std::fabs( info[ i + 1 ] ) ) );
	CHECK( maxV == 0.0f );
}

static void TestPlugin()
{
	Harness h;
	if( !h.Init() )
	{
		std::printf( "FAIL could not create a GL context / init the plugin\n" );
		++failures;
		return;
	}
	const double dt = 1.0 / 60.0;

	TestParameters( h );

	// -- The first frame is a clean I-frame --
	const Picture a = Shifted( 0.0f, 0.0f, 1 );
	CHECK( h.Frame( a, dt ) );
	CHECK( h.MaxDiffInput() <= 1 );
	h.Save( "0_clip.png" );

	TestMotionEstimate( h, dt );

	// -- A still clip stays put: 600 frames (10 s, five auto I-frames), with
	//    +-1/255 sensor noise on every frame, no drift and no blow-up --
	{
		h.Defaults();
		h.Frame( a, 3.0 );
		double worst = 0.0;
		for( int i = 0; i < 600; ++i )
		{
			Picture noisy = a;
			for( size_t k = 0; k < noisy.px.size(); ++k )
			{
				const float n = ( Hash01( static_cast< int >( k ), i, 99 ) - 0.5f ) * ( 2.0f / 255.0f );
				noisy.px[ k ].r += n;
				noisy.px[ k ].g -= n;
			}
			h.Frame( noisy, dt );
			worst = std::max( worst, h.MeanDiffInput() );
		}
		std::printf( "  still clip, 600 noisy frames: worst mean difference %.5f\n", worst );
		CHECK( worst < 0.003 );
		CHECK( h.MaxDiffInput() <= 4 );
		// The same with no I-frames at all and every block-healing off: still nothing moves.
		h.Set( P_REFRESH, 0.0f );
		h.Frame( a, 3.0 );
		for( int i = 0; i < 300; ++i )
			h.Frame( a, dt );
		CHECK( h.MaxDiffInput() <= 1 );
		h.Defaults();
	}

	// -- A still 16-bit clip stays put too: the history is relative to the 8-bit
	//    clip copy, so a difference taken from the full-precision input grew by
	//    the rounding error on every frame (0.16 max after 120 frames) --
	for( const GLint format : { GL_RGBA16, GL_RGBA16F } )
	{
		h.Defaults();
		h.Set( P_REFRESH, 0.0f );
		std::vector< float > deep( kW * kH * 4, 1.0f );
		for( int i = 0; i < kW * kH; ++i )
			for( int c = 0; c < 3; ++c )
				deep[ i * 4 + c ] = 0.2f + 0.6f * ( i % kW + 0.37f * ( i / kW ) * ( c + 1 ) / kH ) / kW;
		h.FrameDeep( format, deep, 3.0 );
		for( int i = 0; i < 300; ++i )
			h.FrameDeep( format, deep, dt );
		int worst = 0;
		for( size_t k = 0; k < deep.size(); ++k )
			worst = std::max( worst, std::abs( int( h.pixels[ k ] ) - int( std::lround( deep[ k ] * 255.0f ) ) ) );
		std::printf( "  still %s clip, 300 frames without an I-frame: worst difference %d / 255\n", format == GL_RGBA16 ? "16-bit" : "half float", worst );
		CHECK( worst <= 1 );
	}
	h.RestoreInput();
	h.Defaults();

	// -- Bloom holds the clip's real speed when the clip is slower than the host:
	//    a pan at 120 px/s as a 60, 30, 25 and 15 fps clip in a 60 fps host, then
	//    held still. What Bloom 100 pushes on afterwards must not depend on the
	//    clip's frame rate (it ran 2x at 30 fps, 4x at 15). --
	for( const double fps : { 60.0, 30.0, 25.0, 15.0 } )
	{
		h.Defaults();
		h.Set( P_REFRESH, 0.0f );
		h.Set( P_BLEED, 0.0f );
		h.Set( P_THRESHOLD, 0.2f );
		h.Set( P_BLOOM, 100.0f );
		Picture                     clipFrame = Shifted( 0.0f, 0.0f, 1 );
		int                         last      = 0;
		std::vector< std::uint8_t > atStop;
		h.Frame( clipFrame, 3.0 );
		for( int i = 1; i < 41; ++i )
		{
			const int k = i < 31 ? static_cast< int >( i / 60.0 * fps + 1e-6 ) : last;
			if( k != last )
			{
				last      = k;
				clipFrame = Shifted( static_cast< float >( k / fps * 120.0 ), 0.0f, 1 );
			}
			h.Frame( clipFrame, dt );
			if( i == 30 )
				atStop = h.pixels;
		}
		// The shift that best explains the picture 10 frames later by the one at the stop.
		double bestSum = 1e18;
		int    best    = -1;
		for( int d = 0; d <= 90; ++d )
		{
			double sum = 0.0;
			for( int y = 40; y < 140; y += 2 )
				for( int x = 170; x < 270; ++x )
					sum += std::abs( int( h.pixels[ ( y * kW + x ) * 4 ] ) - int( atStop[ ( y * kW + x - d ) * 4 ] ) );
			if( sum < bestSum )
			{
				bestSum = sum;
				best    = d;
			}
		}
		std::printf( "  Bloom 100, %2.0f fps clip in a 60 fps host: pushed on %d px in 10 frames (true 20)\n", fps, best );
		CHECK( best >= 17 && best <= 23 );
	}
	h.Defaults();

	// -- A cut is the deleted I-frame: the old picture stays, the new scene's
	//    motion drags it. Background: still; object: moving +4 px per frame. --
	const Picture sceneA = Shifted( 0.0f, 0.0f, 1 );
	const Picture bgB    = Shifted( 0.0f, 0.0f, 5 );
	const std::vector< std::uint8_t > bytesA = Harness::Bytes( sceneA );
	{
		h.Defaults();
		h.Set( P_REFRESH, 0.0f );
		h.Set( P_BLEED, 0.0f );
		h.Set( P_THRESHOLD, 0.2f );// no intra blocks: pure motion
		h.Frame( sceneA, 3.0 );    // clean A
		CHECK( h.MaxDiffInput() <= 1 );
		h.Frame( WithObject( bgB, 64, 64, 3 ), dt );// the cut
		CHECK( h.MeanDiff( bytesA, 0, 0, kW, kH ) < 0.002 );// still A
		h.Save( "1_cut_kept.png" );
		const int steps = 10;
		for( int i = 1; i <= steps; ++i )
			h.Frame( WithObject( bgB, 64 + 4 * i, 64, 3 ), dt );
		h.Save( "2_object_drags_old_picture.png" );
		// Background, far from the object: still A, not B.
		const double bgDiffA = h.MeanDiff( bytesA, 200, 0, 120, 60 );
		const double bgDiffB = h.MeanDiff( h.input, 200, 0, 120, 60 );
		std::printf( "  after the cut: background vs A %.4f, vs B %.4f\n", bgDiffA, bgDiffB );
		CHECK( bgDiffA < 0.003 );
		CHECK( bgDiffB > 0.05 );
		// Inside the object: A's pixels from where the object started, carried
		// 40 px to the right. Compare the moved interior (16 px in from the
		// object's edges) against A shifted by 40 px.
		double sumMoved = 0.0, sumStill = 0.0;
		int    count    = 0;
		for( int y = 80; y < 96; ++y )
			for( int x = 64 + 40 + 16; x < 64 + 40 + 32; ++x )
				for( int c = 0; c < 3; ++c )
				{
					const int iA = ( ( kH - 1 - y ) * kW + ( x - 40 ) ) * 4 + c;// A, 40 px to the left
					const int iS = ( ( kH - 1 - y ) * kW + x ) * 4 + c;          // A, same place
					const int iO = ( ( kH - 1 - y ) * kW + x ) * 4 + c;
					sumMoved += std::fabs( h.pixels[ iO ] - bytesA[ iA ] ) / 255.0;
					sumStill += std::fabs( h.pixels[ iO ] - bytesA[ iS ] ) / 255.0;
					++count;
				}
		std::printf( "  object interior vs A moved 40 px %.4f, vs A in place %.4f\n", sumMoved / count, sumStill / count );
		CHECK( sumMoved / count < 0.01 );
		CHECK( sumStill / count > 0.03 );

		// -- Amount 0: nothing is pushed; with Bleed 0 the picture holds exactly --
		h.Set( P_AMOUNT, 0.0f );
		h.Frame( sceneA, 3.0 );
		h.Frame( WithObject( bgB, 64, 64, 3 ), dt );
		for( int i = 1; i <= 10; ++i )
			h.Frame( WithObject( bgB, 64 + 4 * i, 64, 3 ), dt );
		CHECK( h.MeanDiff( bytesA, 0, 0, kW, kH ) < 0.002 );
		h.Set( P_AMOUNT, 100.0f );

		// -- The I-Frame button restores the clean input on the next frame,
		//    once per press (the release does not fire again) --
		const int before = h.plugin.IFramesForTests();
		h.Press();
		h.Frame( WithObject( bgB, 64 + 44, 64, 3 ), dt );
		CHECK( h.MaxDiffInput() <= 1 );
		CHECK( h.plugin.IFramesForTests() == before + 1 );
		h.Frame( WithObject( bgB, 64 + 48, 64, 3 ), dt );
		CHECK( h.plugin.IFramesForTests() == before + 1 );
		h.Save( "3_iframe_clean.png" );
	}

	// -- Cut detection at the defaults (Bleed 30, Threshold 0.12): still kept --
	{
		h.Defaults();
		h.Frame( sceneA, 3.0 );
		h.Frame( WithObject( bgB, 64, 64, 3 ), dt );
		CHECK( h.MeanDiff( bytesA, 0, 0, kW, kH ) < 0.002 );
		// A few frames on, B's change shows only as Bleed's ghost: closer to A than to B.
		for( int i = 1; i <= 5; ++i )
			h.Frame( WithObject( bgB, 64 + 4 * i, 64, 3 ), dt );
		CHECK( h.MeanDiff( bytesA, 200, 0, 120, 60 ) < h.MeanDiff( h.input, 200, 0, 120, 60 ) );
	}

	// -- Threshold: blocks motion cannot explain (the object's leading edge,
	//    over a still A) are refreshed from the clip as intra blocks --
	{
		h.Defaults();
		h.Set( P_REFRESH, 0.0f );
		h.Set( P_THRESHOLD, 0.0f );
		h.Set( P_BLEED, 0.0f );
		const Picture bgA = sceneA;
		h.Frame( WithObject( bgA, 64, 64, 3 ), 3.0 );
		for( int i = 1; i <= 10; ++i )
			h.Frame( WithObject( bgA, 64 + 4 * i, 64, 3 ), dt );
		const double lowThreshold = h.MeanDiffInput();
		h.Set( P_THRESHOLD, 0.2f );
		h.Frame( WithObject( bgA, 64, 64, 3 ), 3.0 );
		for( int i = 1; i <= 10; ++i )
			h.Frame( WithObject( bgA, 64 + 4 * i, 64, 3 ), dt );
		const double noIntra = h.MeanDiffInput();
		std::printf( "  moving object over still background, difference to the clip: Threshold 0 %.4f, off %.4f\n", lowThreshold, noIntra );
		CHECK( lowThreshold < noIntra * 0.5 );
	}

	// -- Heal: with Heal 0.1 s every block is back to the clip a second later --
	{
		h.Defaults();
		h.Set( P_REFRESH, 0.0f );
		h.Set( P_HEAL, 0.1f );
		h.Frame( sceneA, 3.0 );
		h.Frame( bgB, dt );// a cut: A is kept
		CHECK( h.MeanDiffInput() > 0.05 );
		for( int i = 0; i < 60; ++i )
			h.Frame( bgB, dt );
		CHECK( h.MeanDiffInput() < 0.002 );
	}

	// -- Bloom: remembered vectors keep pushing after the motion stops --
	{
		auto stillChange = [ & ]( float bloomValue ) {
			h.Defaults();
			h.Set( P_REFRESH, 0.0f );
			h.Set( P_THRESHOLD, 0.2f );
			h.Set( P_BLEED, 0.0f );
			h.Set( P_BLOOM, bloomValue );
			h.Frame( WithObject( sceneA, 40, 64, 3 ), 3.0 );
			for( int i = 1; i <= 20; ++i )
				h.Frame( WithObject( sceneA, 40 + 4 * i, 64, 3 ), dt );
			// The clip now stands still: how much does the output still move?
			h.Frame( WithObject( sceneA, 120, 64, 3 ), dt );
			const std::vector< std::uint8_t > before = h.pixels;
			for( int i = 0; i < 10; ++i )
				h.Frame( WithObject( sceneA, 120, 64, 3 ), dt );
			return h.MeanDiff( before, 0, 0, kW, kH );
		};
		const double noBloom = stillChange( 0.0f );
		const double bloom   = stillChange( 95.0f );
		std::printf( "  output change over 10 still frames after motion: Bloom 0 %.5f, Bloom 95 %.5f\n", noBloom, bloom );
		CHECK( noBloom < 1e-4 );
		CHECK( bloom > 0.002 );
	}

	// -- Auto I-frames: Refresh 0.5 s at 60 and 30 fps, 2 beats at 120 BPM,
	//    10 frames, and on Arena's beat grid --
	{
		auto countIFrames = [ & ]( float refreshValue, int unitValue, double frameDt, double seconds, const std::function< void( int ) >& perFrame ) {
			h.Defaults();
			h.Set( P_UNIT, static_cast< float >( unitValue ) );
			h.Set( P_REFRESH, refreshValue );
			h.Frame( sceneA, 3.0 );// reset (counts one; excluded below)
			const int start = h.plugin.IFramesForTests();
			const int n     = static_cast< int >( std::lround( seconds / frameDt ) );
			for( int i = 1; i <= n; ++i )
			{
				if( perFrame )
					perFrame( i );
				h.Frame( WithObject( bgB, 64 + ( i % 20 ), 64, 3 ), frameDt );
			}
			return h.plugin.IFramesForTests() - start;
		};
		CHECK( countIFrames( 0.5f, 1, 1.0 / 60.0, 3.0, nullptr ) == 6 );
		CHECK( countIFrames( 0.5f, 1, 1.0 / 30.0, 3.0, nullptr ) == 6 );
		CHECK( countIFrames( 2.0f, 2, 1.0 / 60.0, 3.0, nullptr ) == 3 );// 2 beats at 120 BPM = 1 s
		CHECK( countIFrames( 10.0f, 0, 1.0 / 60.0, 1.0, nullptr ) == 6 );// 60 frames / 10
		// Bar phase live: 4 beats at 120 BPM, phase starting at 0.75 -> the
		// first downbeat after 0.5 s, then every 2 s: 2 in 3 s.
		int fires = countIFrames( 4.0f, 2, 1.0 / 60.0, 3.0, [ & ]( int i ) {
			const double phase = std::fmod( 0.75 + i * ( 1.0 / 60.0 ) / 2.0, 1.0 );
			h.plugin.SetBeatInfo( 120.0f, static_cast< float >( phase ) );
		} );
		CHECK( fires == 2 );

		// The auto I-frame restores the clean input: moshed before, clean on it.
		h.Defaults();
		h.Set( P_REFRESH, 0.25f );
		h.Frame( sceneA, 3.0 );
		h.Frame( bgB, dt );// cut: A kept
		CHECK( h.MeanDiffInput() > 0.05 );
		int frames = 1;
		while( h.MeanDiffInput() > 0.002 && frames < 30 )
		{
			h.Frame( bgB, dt );
			++frames;
		}
		CHECK( frames == 15 );// 0.25 s at 60 fps
		CHECK( h.MaxDiffInput() <= 1 );
	}

	// -- Mix 0 is the untouched input, bit for bit; back at 100 it starts clean --
	{
		h.Defaults();
		h.Frame( sceneA, 3.0 );
		h.Frame( bgB, dt );
		h.Set( P_MIX, 0.0f );
		h.Frame( WithObject( bgB, 70, 64, 3 ), dt );
		CHECK( h.pixels == h.input );
		h.Set( P_MIX, 100.0f );
		h.Frame( WithObject( bgB, 74, 64, 3 ), dt );
		CHECK( h.MaxDiffInput() <= 1 );
		// Mix 50 is half way between the clip and the mosh.
		h.Frame( sceneA, dt );// cut: B kept
		h.Set( P_MIX, 50.0f );
		h.Frame( sceneA, dt );
		const double half = h.MeanDiffInput();
		h.Set( P_MIX, 100.0f );
		h.Frame( sceneA, dt );
		const double full = h.MeanDiffInput();
		CHECK_NEAR( half, full * 0.5, full * 0.1 );
	}

	// -- Smooth mode carries the object too, and stays finite --
	{
		h.Defaults();
		h.Set( P_MOTION, 1.0f );
		h.Set( P_REFRESH, 0.0f );
		h.Set( P_BLEED, 0.0f );
		h.Set( P_THRESHOLD, 0.2f );
		h.Frame( sceneA, 3.0 );
		h.Frame( WithObject( bgB, 64, 64, 3 ), dt );
		for( int i = 1; i <= 10; ++i )
			h.Frame( WithObject( bgB, 64 + 4 * i, 64, 3 ), dt );
		h.Save( "4_smooth.png" );
		double sumMoved = 0.0;
		int    count    = 0;
		for( int y = 80; y < 96; ++y )
			for( int x = 120; x < 136; ++x )
				for( int c = 0; c < 3; ++c )
				{
					sumMoved += std::fabs( h.pixels[ ( ( kH - 1 - y ) * kW + x ) * 4 + c ] - bytesA[ ( ( kH - 1 - y ) * kW + x - 40 ) * 4 + c ] ) / 255.0;
					++count;
				}
		CHECK( sumMoved / count < 0.04 );
	}

	// -- Every block size runs and still recovers a translation --
	for( float b : { 8.0f, 32.0f, 64.0f } )
	{
		h.Defaults();
		h.Set( P_BLOCK_SIZE, b );
		h.Frame( Shifted( 0.0f, 0.0f, 1 ), 3.0 );
		h.Frame( Shifted( 8.0f, -4.0f, 1 ), dt );
		const std::vector< float > info = h.Info();
		const int                  bw = h.plugin.BlocksXForTests(), bh = h.plugin.BlocksYForTests();
		const float*               v  = &info[ ( ( bh / 2 ) * bw + bw / 2 ) * 4 ];
		CHECK_NEAR( v[ 0 ], 8.0, 1.5 );
		CHECK_NEAR( v[ 1 ], 4.0, 1.5 );
	}
	h.Defaults();

	// -- No padding bleed: magenta padding never shows, even at Amount 200
	//    with motion pushing the picture out of the edges --
	{
		h.Set( P_AMOUNT, 200.0f );
		h.Set( P_MOTION, 1.0f );
		bool magenta = false;
		h.Frame( Shifted( 0.0f, 0.0f, 1 ), 3.0 );
		for( int i = 1; i <= 30; ++i )
		{
			h.Frame( Shifted( 5.0f * i, -3.0f * i, 1 ), dt );
			magenta = magenta || h.AnyMagenta();
		}
		CHECK( !magenta );
		h.Defaults();
	}

	// -- A gap restarts clean; a resize is survived and starts clean --
	{
		h.Frame( sceneA, 3.0 );
		h.Frame( bgB, dt );
		CHECK( h.MeanDiffInput() > 0.05 );
		h.Frame( bgB, 2.0 );
		CHECK( h.MaxDiffInput() <= 1 );
		Picture small;
		small.w  = 256;
		small.h  = 144;
		small.px = std::vector< Rgba >( 256 * 144 );
		for( int y = 0; y < 144; ++y )
			for( int x = 0; x < 256; ++x )
				small.px[ y * 256 + x ] = Scene( x + 0.5f, y + 0.5f, 2 );
		h.Frame( sceneA, dt );
		CHECK( h.Frame( small, dt ) );
		CHECK( h.MaxDiffInput() <= 1 );
		h.Frame( small, dt );
		CHECK( h.MaxDiffInput() <= 1 );
		CHECK( h.Frame( sceneA, dt ) );
		CHECK( h.MaxDiffInput() <= 1 );
	}

	// -- Host state, GL errors --
	CHECK( h.hostStateKept );
	CHECK( !h.glError );

	// -- Snapshots for the eye: a camera pan with a moving object, I-frame on
	//    scene A, a cut into scene B, then the mosh at the defaults --
	{
		h.Defaults();
		h.Set( P_REFRESH, 0.0f );
		h.Frame( sceneA, 3.0 );
		h.Save( "5_seq_00_iframe.png" );
		for( int i = 1; i <= 60; ++i )
		{
			// Scene B pans left 3 px a frame, the object crosses down-right.
			Picture b = Shifted( -3.0f * i, 0.0f, 5 );
			b         = WithObject( b, 20 + 4 * i, 20 + i, 3 );
			h.Frame( b, dt );
			if( i == 1 || i == 10 || i == 30 || i == 60 )
			{
				char name[ 64 ];
				std::snprintf( name, sizeof( name ), "5_seq_%02d.png", i );
				h.Save( name );
			}
			if( i == 30 )
			{
				std::vector< std::uint8_t > clipNow = h.input;
				WritePng( std::string( TEST_OUT_DIR ) + "/5_seq_30_clip.png", clipNow, kW, kH, true );
			}
		}
		// The same on one continuous clip (no cut): it melts into its own motion.
		h.Defaults();
		h.Set( P_REFRESH, 0.0f );
		for( int i = 0; i <= 60; ++i )
		{
			Picture b = Shifted( -3.0f * i, 1.0f * i, 1 );
			b         = WithObject( b, 20 + 4 * i, 30 + i, 3 );
			h.Frame( b, i == 0 ? 3.0 : dt );
			if( i == 20 || i == 60 )
			{
				char name[ 64 ];
				std::snprintf( name, sizeof( name ), "6_self_%02d.png", i );
				h.Save( name );
			}
		}
		// Bloom 90 + Amount 150 on the same clip.
		h.Defaults();
		h.Set( P_REFRESH, 0.0f );
		h.Set( P_BLOOM, 90.0f );
		h.Set( P_AMOUNT, 150.0f );
		for( int i = 0; i <= 40; ++i )
		{
			Picture b = Shifted( -3.0f * i, 1.0f * i, 1 );
			b         = WithObject( b, 20 + 4 * i, 30 + i, 3 );
			h.Frame( b, i == 0 ? 3.0 : dt );
		}
		h.Save( "7_bloom.png" );
	}
	CHECK( !h.glError );

	h.plugin.DeInitGL();
}

// ---------------------------------------------------------------------------
// 3. GPU time
// BPM ne sme tiho ostati na privzetih 120: plugin enkrat zapiše, če Beats teče
// brez SetBeatInfo, in enkrat, ko prava vrednost pride.
static void TestBpmLog()
{
	Harness h;
	if( !h.Init() )
	{
		std::printf( "FAIL could not init the plugin (BPM log)\n" );
		++failures;
		return;
	}
	Logs().clear();
	const Picture still;
	h.Frame( still, 1.0 / 60.0 );
	CHECK( !Logged( "has sent no BPM" ) );// Seconds: no reason to complain
	h.Set( P_UNIT, 2.0f );
	for( int i = 0; i < 130; ++i )
		h.Frame( still, 1.0 / 60.0 );
	CHECK( Logged( "Unit is Beats but the host has sent no BPM" ) );
	CHECK( !Logged( "from the host (used as" ) );
	h.plugin.SetBeatInfo( 128.0f, 0.0f );
	h.Frame( still, 1.0 / 60.0 );
	CHECK( Logged( "bpm 128.00 from the host (used as 128.0)" ) );
	h.plugin.DeInitGL();
}

// ---------------------------------------------------------------------------
// One ProcessOpenGL at a show resolution, timed with GL_TIME_ELAPSED around
// ISOLATED frames (glFinish before and after: a query that also spans the CPU
// side of the next frame comes out 2-3x high -- Displace's trap). The GPU is
// shared with whatever else is running, so the baseline (Mix 0: one copy
// pass) is measured interleaved with the real thing, in the same run.
static void Bench( int width, int height )
{
	const int hw = width + 64, hh = height + 64;// padded like Arena's
	GLuint    input = 0, out = 0, fbo = 0, query = 0;
	std::vector< std::uint8_t > texels[ 2 ];
	for( int k = 0; k < 2; ++k )
	{
		texels[ k ].resize( static_cast< size_t >( hw ) * hh * 4 );
		for( int y = 0; y < hh; ++y )
			for( int x = 0; x < hw; ++x )
			{
				const float v = ValueNoise( ( x + 6.0f * k ) / 9.0f, y / 9.0f, 3 );
				std::uint8_t* t = &texels[ k ][ ( static_cast< size_t >( y ) * hw + x ) * 4 ];
				t[ 0 ] = std::uint8_t( v * 255 );
				t[ 1 ] = std::uint8_t( ( 1.0f - v ) * 200 );
				t[ 2 ] = std::uint8_t( 90 );
				t[ 3 ] = 255;
			}
	}
	glGenTextures( 1, &input );
	glBindTexture( GL_TEXTURE_2D, input );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, hw, hh, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels[ 0 ].data() );
	glGenTextures( 1, &out );
	glBindTexture( GL_TEXTURE_2D, out );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glGenFramebuffers( 1, &fbo );
	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out, 0 );
	glViewport( 0, 0, width, height );
	glGenQueries( 1, &query );

	DatamoshPlugin plugin;
	double         now = 0.0;
	plugin.SetClockForTests( [ & ] { return now; } );
	FFGLViewportStruct vp = { 0, 0, static_cast< FFUInt32 >( width ), static_cast< FFUInt32 >( height ) };
	CHECK( plugin.InitGL( &vp ) == FF_SUCCESS );
	plugin.SetFloatParameter( P_REFRESH, 0.0f );// no I-frames in the measured frames: the full path

	FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( width ), static_cast< FFUInt32 >( height ),
                              static_cast< FFUInt32 >( hw ), static_cast< FFUInt32 >( hh ), input };
	FFGLTextureStruct*  list = &tex;
	ProcessOpenGLStruct gl   = { 1, &list, fbo };

	struct Setup
	{
		const char* label;
		float       mix, block, motion;
	};
	const Setup setups[] = {
		{ "Mix 0 (one copy pass, the baseline)", 0.0f, 16.0f, 0.0f },
		{ "defaults (16 px blocks)", 100.0f, 16.0f, 0.0f },
		{ "8 px blocks", 100.0f, 8.0f, 0.0f },
		{ "64 px blocks, Smooth", 100.0f, 64.0f, 1.0f },
	};
	constexpr int         kSetups = 4;
	std::vector< double > ms[ kSetups ];
	int                   processFailures = 0;
	for( int round = 0; round < 40; ++round )
	{
		for( int s = 0; s < kSetups; ++s )
		{
			plugin.SetFloatParameter( P_MIX, setups[ s ].mix );
			plugin.SetFloatParameter( P_BLOCK_SIZE, setups[ s ].block );
			plugin.SetFloatParameter( P_MOTION, setups[ s ].motion );
			for( int i = 0; i < 6; ++i )
			{
				now += 1.0 / 60.0;
				// Alternate two shifted pictures so the search does real work
				// (it costs the same either way; this keeps it honest).
				glBindTexture( GL_TEXTURE_2D, input );
				glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, hw, hh, GL_RGBA, GL_UNSIGNED_BYTE, texels[ ( round * 6 + i ) & 1 ].data() );
				glBindTexture( GL_TEXTURE_2D, 0 );
				glFinish();
				glBeginQuery( GL_TIME_ELAPSED, query );
				if( plugin.ProcessOpenGL( &gl ) != FF_SUCCESS )
					++processFailures;
				glEndQuery( GL_TIME_ELAPSED );
				glFinish();
				GLuint64 ns = 0;
				glGetQueryObjectui64v( query, GL_QUERY_RESULT, &ns );
				if( i >= 2 )// the first frames after a switch may reallocate / reset
					ms[ s ].push_back( ns / 1e6 );
			}
		}
	}
	for( int s = 0; s < kSetups; ++s )
	{
		std::sort( ms[ s ].begin(), ms[ s ].end() );
		std::printf( "  GPU %4dx%-4d %-38s p10 %.3f ms  median %.3f ms\n", width, height, setups[ s ].label,
		             ms[ s ][ ms[ s ].size() / 10 ], ms[ s ][ ms[ s ].size() / 2 ] );
	}

	// Dokaz, da je vsaka postavitev res delala: izhod proti vhodu zadnje
	// sličice (Mix 0 mora biti točna kopija, ostale ne smejo biti).
	{
		std::vector< std::uint8_t > outPx( static_cast< size_t >( width ) * height * 4 );
		for( int s = 0; s < kSetups; ++s )
		{
			plugin.SetFloatParameter( P_MIX, setups[ s ].mix );
			plugin.SetFloatParameter( P_BLOCK_SIZE, setups[ s ].block );
			plugin.SetFloatParameter( P_MOTION, setups[ s ].motion );
			int last = 0;
			for( int i = 0; i < 6; ++i )
			{
				now += 1.0 / 60.0;
				last = i & 1;
				glBindTexture( GL_TEXTURE_2D, input );
				glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, hw, hh, GL_RGBA, GL_UNSIGNED_BYTE, texels[ last ].data() );
				glBindTexture( GL_TEXTURE_2D, 0 );
				if( plugin.ProcessOpenGL( &gl ) != FF_SUCCESS )
					++processFailures;
			}
			glBindFramebuffer( GL_FRAMEBUFFER, fbo );
			glPixelStorei( GL_PACK_ALIGNMENT, 1 );
			glReadPixels( 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, outPx.data() );
			glPixelStorei( GL_PACK_ALIGNMENT, 4 );
			size_t differing = 0;
			for( int y = 0; y < height; ++y )
				for( int x = 0; x < width; ++x )
				{
					const std::uint8_t* o = &outPx[ ( static_cast< size_t >( y ) * width + x ) * 4 ];
					const std::uint8_t* t = &texels[ last ][ ( static_cast< size_t >( y ) * hw + x ) * 4 ];
					if( o[ 0 ] != t[ 0 ] || o[ 1 ] != t[ 1 ] || o[ 2 ] != t[ 2 ] )
						++differing;
				}
			std::printf( "  GPU %4dx%-4d %-38s %zu px differ from the input\n", width, height, setups[ s ].label, differing );
			if( setups[ s ].mix > 0.0f )
				CHECK( differing > 0 );
			else
				CHECK( differing == 0 );
		}
	}

	// Where the defaults' time goes, per pass (isolated frames, medians).
	{
		plugin.SetFloatParameter( P_MIX, 100.0f );
		plugin.SetFloatParameter( P_BLOCK_SIZE, 16.0f );
		plugin.SetFloatParameter( P_MOTION, 0.0f );
		plugin.EnableProfiling( true );
		std::vector< double > pass[ DatamoshPlugin::kPassCount ];
		for( int i = 0; i < 80; ++i )
		{
			now += 1.0 / 60.0;
			glBindTexture( GL_TEXTURE_2D, input );
			glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, hw, hh, GL_RGBA, GL_UNSIGNED_BYTE, texels[ i & 1 ].data() );
			glBindTexture( GL_TEXTURE_2D, 0 );
			glFinish();
			if( plugin.ProcessOpenGL( &gl ) != FF_SUCCESS )
				++processFailures;
			glFinish();
			if( i >= 5 )
				for( int k = 0; k < DatamoshPlugin::kPassCount; ++k )
					pass[ k ].push_back( plugin.PassMilliseconds( k ) );
		}
		plugin.EnableProfiling( false );
		const char* names[] = { "luma", "motion", "cut", "mosh", "output" };
		std::printf( "  GPU %4dx%-4d per pass (median):", width, height );
		for( int k = 0; k < DatamoshPlugin::kPassCount; ++k )
		{
			std::sort( pass[ k ].begin(), pass[ k ].end() );
			std::printf( " %s %.3f", names[ k ], pass[ k ][ pass[ k ].size() / 2 ] );
		}
		std::printf( " ms\n" );
	}
	CHECK( processFailures == 0 );

	plugin.DeInitGL();
	glDeleteQueries( 1, &query );
	glDeleteFramebuffers( 1, &fbo );
	glDeleteTextures( 1, &out );
	glDeleteTextures( 1, &input );
}

int main()
{
	FFGLLog::SetLogCallback( CaptureLog );
	TestMath();
	TestPlugin();
	TestBpmLog();
	if( failures == 0 || getenv( "DATAMOSH_BENCH" ) )
	{
		Bench( 1920, 1080 );
		Bench( 2048, 768 );
		Bench( 3840, 2160 );// 4K: kaj se ne skalira lepo s številom pikslov
	}
	std::printf( "Datamosh tests: %d checks, %d failure(s)\n", checks, failures );
	return failures == 0 ? 0 : 1;
}
