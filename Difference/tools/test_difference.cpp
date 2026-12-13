// Tests for P6 Overlay Diff, no Resolume and no window:
//
//   1. DiffMath, the CPU decisions (decay per frame, units, BPM, reset).
//   2. The REAL DifferencePlugin class with its real shaders, run offscreen in
//      a CGL context the way Arena runs it: a host FBO bound, a padded input
//      texture, ProcessOpenGL once per frame, time driven by hand.
//
// Writes PNG snapshots of a moving test pattern to build/tests/ so the look can
// be checked by eye. Run via tools/run_tests.sh.
#include "DiffMath.h"
#include "DifferencePlugin.h"

#include <OpenGL/OpenGL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

#define CHECK_NEAR( a, b, eps )                                                                   \
	do                                                                                            \
	{                                                                                             \
		++checks;                                                                                 \
		const double va_ = ( a ), vb_ = ( b );                                                    \
		if( !( std::fabs( va_ - vb_ ) <= ( eps ) ) )                                              \
		{                                                                                         \
			std::printf( "FAIL %s:%d  %s = %.4f, expected %.4f\n", __FILE__, __LINE__, #a, va_, vb_ ); \
			++failures;                                                                           \
		}                                                                                         \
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
// 1. DiffMath
// ---------------------------------------------------------------------------
static void TestMath()
{
	using namespace diffmath;

	CHECK( UnitFromIndex( 0 ) == Unit::Frames );
	CHECK( UnitFromIndex( 1 ) == Unit::Seconds );
	CHECK( UnitFromIndex( 2 ) == Unit::Beats );
	CHECK( UnitFromIndex( 7 ) == Unit::Seconds );
	CHECK( UnitFromIndex( -1 ) == Unit::Seconds );

	CHECK( SanitizeBpm( 128.0f ) == 128.0f );
	CHECK( SanitizeBpm( 0.0f ) == kDefaultBpm );
	CHECK( SanitizeBpm( -5.0f ) == kDefaultBpm );
	CHECK( SanitizeBpm( NAN ) == kDefaultBpm );
	CHECK( SanitizeBpm( 5000.0f ) == kMaxBpm );

	// Decay 0 = no trail.
	CHECK( DecayFactor( 0.0, Unit::Seconds, 1.0 / 60.0, 120.0f ) == 0.0 );
	CHECK( DecayFactor( -1.0, Unit::Frames, 1.0 / 60.0, 120.0f ) == 0.0 );

	// After exactly `decay` worth of frames, the product is kFadeFloor -- at
	// any frame rate.
	for( double fps : { 24.0, 30.0, 60.0, 144.0 } )
	{
		const double dt   = 1.0 / fps;
		const int    n    = static_cast< int >( std::lround( 2.0 * fps ) );// 2 seconds
		double       left = 1.0;
		for( int i = 0; i < n; ++i )
			left *= DecayFactor( 2.0, Unit::Seconds, dt, 120.0f );
		CHECK_NEAR( left, kFadeFloor, 1e-9 );
	}
	// Frames ignore dt.
	{
		double left = 1.0;
		for( int i = 0; i < 10; ++i )
			left *= DecayFactor( 10.0, Unit::Frames, 0.123, 120.0f );
		CHECK_NEAR( left, kFadeFloor, 1e-9 );
	}
	// Beats: 4 beats at 120 BPM = 2 s; at 60 BPM = 4 s.
	CHECK_NEAR( DecayFactor( 4.0, Unit::Beats, 0.1, 120.0f ), DecayFactor( 2.0, Unit::Seconds, 0.1, 0.0f ), 1e-12 );
	CHECK_NEAR( DecayFactor( 4.0, Unit::Beats, 0.1, 60.0f ), DecayFactor( 4.0, Unit::Seconds, 0.1, 0.0f ), 1e-12 );
	// A broken BPM falls back to 120.
	CHECK_NEAR( DecayFactor( 4.0, Unit::Beats, 0.1, NAN ), DecayFactor( 4.0, Unit::Beats, 0.1, 120.0f ), 1e-12 );

	// Frame step clamping and reset.
	CHECK( ClampFrameSeconds( -1.0, 5.0 ) == 0.0 );
	CHECK_NEAR( ClampFrameSeconds( 1.0, 1.02 ), 0.02, 1e-12 );
	CHECK( ClampFrameSeconds( 1.0, 0.5 ) == 0.0 );
	CHECK( ClampFrameSeconds( 1.0, 3.0 ) == kMaxFrameSeconds );
	CHECK( ShouldReset( -1.0, 0.0 ) );
	CHECK( !ShouldReset( 1.0, 1.016 ) );
	CHECK( ShouldReset( 1.0, 1.0 + kResetGapSeconds + 0.01 ) );
	CHECK( ShouldReset( 2.0, 1.0 ) );
}

// ---------------------------------------------------------------------------
// 2. The plugin, offscreen
// ---------------------------------------------------------------------------
namespace
{
constexpr int kW  = 160;// the picture
constexpr int kH  = 90;
constexpr int kHW = 256;// the padded texture it lives in, like Arena's
constexpr int kHH = 128;

struct Rgba
{
	float r, g, b, a;
};

struct Picture
{
	std::vector< Rgba > px = std::vector< Rgba >( kW * kH, Rgba{ 0.3f, 0.3f, 0.3f, 1.0f } );
	void                Rect( int x0, int y0, int w, int h, Rgba c )
	{
		for( int y = y0; y < y0 + h; ++y )
			for( int x = x0; x < x0 + w; ++x )
				if( x >= 0 && y >= 0 && x < kW && y < kH )
					px[ y * kW + x ] = c;
	}
};

// Writes a PNG with stored (uncompressed) deflate blocks: stdlib only.
void WritePng( const std::string& path, const std::vector< std::uint8_t >& rgba, int w, int h )
{
	std::vector< std::uint8_t > raw;
	for( int y = h - 1; y >= 0; --y )// GL rows are bottom-up
	{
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

		glGenTextures( 1, &inputTex );
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, kHW, kHH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );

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

	void Upload( const Picture& p )
	{
		// Picture rows are top-down, GL rows bottom-up: GL row i is picture row
		// kH-1-i, so At() and Rect() agree about where y = 0 is.
		std::vector< std::uint8_t > bytes( kW * kH * 4 );
		for( int i = 0; i < kW * kH; ++i )
		{
			const Rgba& c     = p.px[ ( kH - 1 - i / kW ) * kW + i % kW ];
			bytes[ i * 4 + 0 ] = std::uint8_t( std::lround( c.r * c.a * 255.0f ) );// premultiplied, like Arena
			bytes[ i * 4 + 1 ] = std::uint8_t( std::lround( c.g * c.a * 255.0f ) );
			bytes[ i * 4 + 2 ] = std::uint8_t( std::lround( c.b * c.a * 255.0f ) );
			bytes[ i * 4 + 3 ] = std::uint8_t( std::lround( c.a * 255.0f ) );
		}
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, bytes.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
	}

	// One host frame: advance time, bind the host FBO, call ProcessOpenGL.
	bool Frame( const Picture& p, double dt )
	{
		now += dt;
		Upload( p );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, kW, kH );
		glClearColor( 1, 0, 1, 1 );// magenta: anything not drawn shows up
		glClear( GL_COLOR_BUFFER_BIT );

		FFGLTextureStruct  tex  = { kW, kH, kHW, kHH, inputTex };
		FFGLTextureStruct* list = &tex;
		ProcessOpenGLStruct gl  = { 1, &list, hostFbo };
		const bool          ok  = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS;

		GLint fbo = -1, vpNow[ 4 ] = {};
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &fbo );
		glGetIntegerv( GL_VIEWPORT, vpNow );
		hostStateKept = hostStateKept && fbo == static_cast< GLint >( hostFbo ) && vpNow[ 2 ] == kW && vpNow[ 3 ] == kH;
		glError       = glError || glGetError() != GL_NO_ERROR;

		pixels.assign( kW * kH * 4, 0 );
		glReadPixels( 0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
		return ok;
	}

	// Picture coordinates are top-down (y = 0 at the top), GL rows bottom-up.
	float At( int x, int y, int channel ) const
	{
		return pixels[ ( ( kH - 1 - y ) * kW + x ) * 4 + channel ] / 255.0f;
	}
	float Max( int x, int y ) const
	{
		return std::max( At( x, y, 0 ), std::max( At( x, y, 1 ), At( x, y, 2 ) ) );
	}
	// Brightest channel anywhere in a box.
	float MaxIn( int x0, int y0, int w, int h ) const
	{
		float m = 0.0f;
		for( int y = y0; y < y0 + h; ++y )
			for( int x = x0; x < x0 + w; ++x )
				m = std::max( m, Max( x, y ) );
		return m;
	}
	void Save( const std::string& name ) const
	{
		WritePng( std::string( TEST_OUT_DIR ) + "/" + name, pixels, kW, kH );
	}
	void Set( unsigned int index, float value )
	{
		plugin.SetFloatParameter( index, value );
	}

	DifferencePlugin            plugin;
	std::vector< std::uint8_t > pixels;
	double                      now           = 100.0;
	bool                        hostStateKept = true;
	bool                        glError       = false;

private:
	CGLContextObj ctx      = nullptr;
	GLuint        inputTex = 0, outTex = 0, hostFbo = 0;
};

// Parameter indices, as the panel shows them.
enum : unsigned int
{
	P_THRESHOLD = 0,
	P_GAIN,
	P_SOFTNESS,
	P_DECAY,
	P_UNIT,
	P_OUTPUT,
	P_MIX
};

Picture SquareAt( int x )
{
	Picture p;
	p.Rect( x, 30, 20, 20, { 1.0f, 1.0f, 1.0f, 1.0f } );
	return p;
}
}// namespace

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

	// -- Defaults are what the panel says --
	CHECK_NEAR( h.plugin.GetFloatParameter( P_THRESHOLD ), 0.04, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_GAIN ), 3.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_DECAY ), 0.5, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_UNIT ), 1.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MIX ), 100.0, 1e-6 );

	// -- A still picture is black (Clip), opaque, and nothing is undrawn --
	const Picture still = SquareAt( 20 );
	for( int i = 0; i < 10; ++i )
		CHECK( h.Frame( still, dt ) );
	CHECK( h.MaxIn( 0, 0, kW, kH ) < 0.01f );
	CHECK_NEAR( h.At( 5, 5, 3 ), 1.0, 0.01 );// alpha kept
	h.Save( "1_still.png" );

	// -- Move the square: the new position lights up white, far away stays black --
	CHECK( h.Frame( SquareAt( 50 ), dt ) );
	h.Save( "2_moved.png" );
	CHECK( h.Max( 65, 40 ) > 0.95f );        // inside the new square, outside the old one
	CHECK( h.MaxIn( 120, 0, 40, kH ) < 0.01f );// nothing moved over here
	CHECK( h.MaxIn( 0, 0, kW, 25 ) < 0.01f ); // nor above it
	// The old position: the clip there is now grey background (0.3), shown
	// because it moved -- Clip mode shows the clip, not the difference.
	CHECK_NEAR( h.At( 25, 40, 0 ), 0.3, 0.03 );

	// -- Decay 0.5 s: half way the trail is at 10 %, at the end at 1 % --
	// Mask mode reads the trail itself.
	h.Set( P_OUTPUT, 2.0f );
	const Picture parked = SquareAt( 50 );
	int           frames = 0;
	for( ; frames < 15; ++frames )// 0.25 s of nothing moving
		h.Frame( parked, dt );
	CHECK_NEAR( h.Max( 65, 40 ), 0.1, 0.012 );
	for( ; frames < 30; ++frames )
		h.Frame( parked, dt );
	CHECK_NEAR( h.Max( 65, 40 ), 0.01, 0.006 );
	h.Save( "3_faded.png" );

	// -- The same decay at 30 fps is the same in time --
	h.Frame( SquareAt( 20 ), 1.0 / 30.0 );
	for( int i = 0; i < 8; ++i )// 0.267 s
		h.Frame( SquareAt( 20 ), 1.0 / 30.0 );
	const float at30 = h.Max( 25, 40 );
	CHECK_NEAR( at30, std::pow( 0.01, 0.2667 / 0.5 ), 0.015 );

	// -- Beats: Decay 1 beat at 60 BPM = 1 s; 0.5 s in, 10 % --
	h.Set( P_UNIT, 2.0f );
	h.Set( P_DECAY, 1.0f );
	h.plugin.SetBeatInfo( 60.0f, 0.0f );
	h.Frame( SquareAt( 50 ), dt );
	for( int i = 0; i < 30; ++i )
		h.Frame( SquareAt( 50 ), dt );
	CHECK_NEAR( h.Max( 25, 40 ), 0.1, 0.015 );// where the square left from
	h.plugin.SetBeatInfo( 120.0f, 0.0f );

	// -- Decay 0: only this frame's movement --
	h.Set( P_DECAY, 0.0f );
	h.Frame( SquareAt( 20 ), dt );
	CHECK( h.Max( 25, 40 ) > 0.95f );
	h.Frame( SquareAt( 20 ), dt );
	CHECK( h.MaxIn( 0, 0, kW, kH ) < 0.01f );

	// -- Threshold: a change of 0.03 is noise at 0.04, movement at 0.01 --
	Picture a, b;
	b.Rect( 0, 0, kW, kH, { 0.33f, 0.33f, 0.33f, 1.0f } );
	h.Set( P_SOFTNESS, 0.0f );
	h.Frame( a, dt );
	h.Frame( b, dt );
	CHECK( h.MaxIn( 0, 0, kW, kH ) < 0.01f );
	h.Set( P_THRESHOLD, 0.01f );
	h.Frame( a, dt );
	CHECK_NEAR( h.Max( 80, 45 ), ( 0.03 - 0.01 ) * 3.0, 0.02 );// (|d| - threshold) * gain
	h.Set( P_THRESHOLD, 0.04f );

	// -- Softness wipes out single-pixel noise but keeps a real edge --
	Picture speck = a;
	speck.Rect( 80, 45, 1, 1, { 0.42f, 0.42f, 0.42f, 1.0f } );// one pixel, +0.12
	h.Set( P_SOFTNESS, 0.0f );
	h.Frame( a, dt );
	h.Frame( speck, dt );
	CHECK( h.Max( 80, 45 ) > 0.2f );// sharp: the speck is "movement"
	h.Set( P_SOFTNESS, 2.0f );
	h.Frame( a, dt );
	h.Frame( speck, dt );
	CHECK( h.MaxIn( 75, 40, 10, 10 ) < 0.02f );// soft: averaged under the threshold
	h.Frame( SquareAt( 20 ), dt );
	h.Frame( SquareAt( 50 ), dt );
	CHECK( h.Max( 65, 40 ) > 0.95f );// a real moving square still shows

	// -- Difference output is the coloured difference --
	h.Set( P_OUTPUT, 1.0f );
	h.Set( P_SOFTNESS, 0.0f );
	Picture red = a;
	red.Rect( 0, 0, kW, kH, { 0.8f, 0.3f, 0.3f, 1.0f } );
	h.Frame( a, dt );
	h.Frame( red, dt );
	CHECK( h.At( 80, 45, 0 ) > 0.95f );// (0.5 - 0.04) * 3 clamps to 1
	CHECK( h.At( 80, 45, 1 ) < 0.01f );
	CHECK( h.At( 80, 45, 2 ) < 0.01f );

	// -- Sled le v obliki, ki jo izhod potrebuje: barvna za Difference,
	// enokanalna (R16F) za Clip in Mask; ob menjavi se nadaljuje --
	CHECK( h.plugin.TrailIsRgbForTests() );
	CHECK( !h.plugin.RetiredTrailHeldForTests() );
	{
		auto redAt = []( int x ) {
			Picture p;
			p.Rect( x, 30, 20, 20, { 1.0f, 0.0f, 0.0f, 1.0f } );
			return p;
		};
		const double keep1 = std::pow( 0.01, dt / 0.5 );// ena sličica pri Decay 0.5 s
		h.Set( P_DECAY, 0.5f );
		h.Set( P_UNIT, 1.0f );// sekunde (prejšnji testi so pustili Beats)
		h.Set( P_OUTPUT, 2.0f );
		h.Frame( redAt( 20 ), dt );
		h.Frame( redAt( 50 ), dt );
		CHECK( !h.plugin.TrailIsRgbForTests() );
		CHECK( !h.plugin.RetiredTrailHeldForTests() );
		CHECK( h.Max( 25, 40 ) > 0.95f );// staro mesto: rdeča -> siva je gibanje
		for( int i = 0; i < 5; ++i )
			h.Frame( redAt( 50 ), dt );
		const float faded = h.Max( 25, 40 );
		CHECK( faded > 0.3f && faded < 0.9f );
		// Mask -> Difference: sled se nadaljuje kot siva enake jakosti (barvna
		// bi bila ( 1, 0.78, 0.78 ) * jakost), ne izgine.
		h.Set( P_OUTPUT, 1.0f );
		h.Frame( redAt( 50 ), dt );
		CHECK( h.plugin.TrailIsRgbForTests() );
		CHECK( !h.plugin.RetiredTrailHeldForTests() );
		const float r = h.At( 25, 40, 0 );
		CHECK_NEAR( h.At( 25, 40, 1 ), r, 1.0 / 255.0 );
		CHECK_NEAR( h.At( 25, 40, 2 ), r, 1.0 / 255.0 );
		CHECK_NEAR( r, faded * keep1, 0.01 );
		// Difference -> Mask: najmočnejši kanal barvne sledi, točno naprej.
		h.Set( P_OUTPUT, 2.0f );
		h.Frame( redAt( 50 ), dt );
		CHECK( !h.plugin.TrailIsRgbForTests() );
		CHECK( !h.plugin.RetiredTrailHeldForTests() );
		CHECK_NEAR( h.Max( 25, 40 ), r * keep1, 0.01 );
		// Clip <-> Mask ne menja oblike.
		h.Set( P_OUTPUT, 0.0f );
		h.Frame( redAt( 50 ), dt );
		CHECK( !h.plugin.TrailIsRgbForTests() );
		// Menjava, ki ne dobi pomnilnika (kot ob polnem VRAM): sled ostane
		// enokanalna, izhod Difference jo pokaže sivo (nikoli smeti),
		// opozorilo enkrat, brez ponovnega poskusa vsako sličico.
		h.Frame( redAt( 20 ), dt );
		h.Frame( redAt( 50 ), dt );
		Logs().clear();
		h.plugin.FailTrailAllocationForTests( true );
		h.Set( P_OUTPUT, 1.0f );
		h.Frame( redAt( 50 ), dt );
		CHECK( !h.plugin.TrailIsRgbForTests() );
		CHECK( !h.plugin.RetiredTrailHeldForTests() );
		const float grey = h.At( 25, 40, 0 );
		CHECK( grey > 0.5f );// sled je še tu
		CHECK_NEAR( h.At( 25, 40, 1 ), grey, 1.0 / 255.0 );
		CHECK_NEAR( h.At( 25, 40, 2 ), grey, 1.0 / 255.0 );
		for( int i = 0; i < 3; ++i )
			h.Frame( redAt( 50 ), dt );
		int warnings = 0;
		for( const std::string& line : Logs() )
			warnings += line.find( "WARNING could not allocate the colour trail" ) != std::string::npos;
		CHECK( warnings == 1 );
		// Pomnilnik spet na voljo: nov poskus šele ob naslednji menjavi izhoda.
		h.plugin.FailTrailAllocationForTests( false );
		h.Frame( redAt( 50 ), dt );
		CHECK( !h.plugin.TrailIsRgbForTests() );
		h.Set( P_OUTPUT, 2.0f );
		h.Frame( redAt( 50 ), dt );
		h.Set( P_OUTPUT, 1.0f );
		h.Frame( redAt( 50 ), dt );
		CHECK( h.plugin.TrailIsRgbForTests() );
		CHECK( !h.glError );
		h.Set( P_OUTPUT, 1.0f );
		h.Set( P_DECAY, 0.0f );
		h.Set( P_UNIT, 2.0f );
	}

	// -- Mix 0 is the untouched input --
	h.Set( P_MIX, 0.0f );
	h.Set( P_OUTPUT, 0.0f );
	h.Frame( SquareAt( 50 ), dt );
	CHECK_NEAR( h.At( 65, 40, 0 ), 1.0, 0.01 );
	CHECK_NEAR( h.At( 5, 5, 0 ), 0.3, 0.01 );
	h.Set( P_MIX, 100.0f );

	// -- After a gap (layer stopped), the stale frame is not "movement" --
	h.Set( P_DECAY, 0.5f );
	h.Set( P_UNIT, 1.0f );
	h.Frame( SquareAt( 20 ), dt );
	h.Frame( SquareAt( 50 ), dt );
	CHECK( h.Max( 65, 40 ) > 0.95f );
	h.Frame( SquareAt( 100 ), 2.0 );// two seconds later, somewhere else
	CHECK( h.MaxIn( 0, 0, kW, kH ) < 0.01f );

	// -- Host state, GL errors --
	CHECK( h.hostStateKept );
	CHECK( !h.glError );

	// -- A snapshot strip for the eye: a square crossing the frame --
	h.Set( P_DECAY, 0.3f );
	for( int x = 0; x <= 140; x += 4 )
		h.Frame( SquareAt( x ), dt );
	h.Save( "4_trail_clip.png" );
	h.Set( P_OUTPUT, 2.0f );
	for( int x = 0; x <= 140; x += 4 )
		h.Frame( SquareAt( x ), dt );
	h.Save( "5_trail_mask.png" );

	h.plugin.DeInitGL();
}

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
	const Picture still = SquareAt( 20 );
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

// GPU time of one ProcessOpenGL at a show resolution, measured with
// GL_TIME_ELAPSED around each frame (median of many), on the GL context
// TestPlugin left current. The time is not a pass/fail check (printed for
// CLAUDE.md), but that the plugin really ran is: InitGL and every
// ProcessOpenGL must succeed, and the output must differ from the input
// (Mix 0: must equal it).
static void Bench( int width, int height, float softness, const char* label, float mix = 100.0f )
{
	const int hw = width + 64, hh = height + 64;// padded like Arena's
	GLuint    input = 0, out = 0, fbo = 0, query = 0;
	// Mirna barvna slika: na črnem vhodu bi bil črn izhod enak vhodu in
	// primerjava spodaj ne bi ničesar dokazala.
	std::vector< std::uint8_t > inPx( static_cast< size_t >( hw ) * hh * 4, 0 );
	for( int y = 0; y < height; ++y )
		for( int x = 0; x < width; ++x )
		{
			std::uint8_t* p = &inPx[ ( static_cast< size_t >( y ) * hw + x ) * 4 ];
			p[ 0 ] = static_cast< std::uint8_t >( 40 + 200 * x / width );
			p[ 1 ] = static_cast< std::uint8_t >( 40 + 200 * y / height );
			p[ 2 ] = 128;
			p[ 3 ] = 255;
		}
	glGenTextures( 1, &input );
	glBindTexture( GL_TEXTURE_2D, input );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, hw, hh, 0, GL_RGBA, GL_UNSIGNED_BYTE, inPx.data() );
	glGenTextures( 1, &out );
	glBindTexture( GL_TEXTURE_2D, out );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glGenFramebuffers( 1, &fbo );
	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out, 0 );
	glViewport( 0, 0, width, height );
	glGenQueries( 1, &query );

	DifferencePlugin plugin;
	double           now = 0.0;
	plugin.SetClockForTests( [ & ] { return now; } );
	FFGLViewportStruct vp = { 0, 0, static_cast< FFUInt32 >( width ), static_cast< FFUInt32 >( height ) };
	CHECK( plugin.InitGL( &vp ) == FF_SUCCESS );
	plugin.SetFloatParameter( 2, softness );
	plugin.SetFloatParameter( 6, mix );

	FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( width ), static_cast< FFUInt32 >( height ),
                              static_cast< FFUInt32 >( hw ), static_cast< FFUInt32 >( hh ), input };
	FFGLTextureStruct*  list = &tex;
	ProcessOpenGLStruct gl   = { 1, &list, fbo };
	std::vector< double > ms;
	int                   processFailures = 0;
	for( int i = 0; i < 300; ++i )
	{
		now += 1.0 / 60.0;
		glBeginQuery( GL_TIME_ELAPSED, query );
		if( plugin.ProcessOpenGL( &gl ) != FF_SUCCESS )
			++processFailures;
		glEndQuery( GL_TIME_ELAPSED );
		GLuint64 ns = 0;
		glGetQueryObjectui64v( query, GL_QUERY_RESULT, &ns );
		if( i >= 20 )
			ms.push_back( ns / 1e6 );
	}
	std::sort( ms.begin(), ms.end() );
	CHECK( processFailures == 0 );

	// Izhod proti vhodu: dokaz, da je plugin res delal (Mix 0: da je kopija).
	std::vector< std::uint8_t > outPx( static_cast< size_t >( width ) * height * 4 );
	glPixelStorei( GL_PACK_ALIGNMENT, 1 );
	glReadPixels( 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, outPx.data() );
	glPixelStorei( GL_PACK_ALIGNMENT, 4 );
	size_t differing = 0;
	for( int y = 0; y < height; ++y )
		for( int x = 0; x < width; ++x )
		{
			const std::uint8_t* o = &outPx[ ( static_cast< size_t >( y ) * width + x ) * 4 ];
			const std::uint8_t* p = &inPx[ ( static_cast< size_t >( y ) * hw + x ) * 4 ];
			if( std::abs( o[ 0 ] - p[ 0 ] ) > 1 || std::abs( o[ 1 ] - p[ 1 ] ) > 1 || std::abs( o[ 2 ] - p[ 2 ] ) > 1 )
				++differing;
		}
	if( mix > 0.0f )
		CHECK( differing > 0 );
	else
		CHECK( differing == 0 );
	std::printf( "  GPU %-34s %4dx%-4d %.3f ms/frame (median), %zu px differ from the input\n", label, width, height, ms[ ms.size() / 2 ], differing );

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
	Bench( 1920, 1080, 1.0f, "defaults (Softness 1)" );
	Bench( 2048, 768, 1.0f, "defaults (Softness 1)" );
	Bench( 1920, 1080, 0.0f, "Softness 0" );
	Bench( 1920, 1080, 8.0f, "Softness 8" );
	Bench( 1920, 1080, 1.0f, "Mix 0 (bypass: one copy pass)", 0.0f );
	Bench( 3840, 2160, 1.0f, "defaults (Softness 1)" );// še 4K
	Bench( 3840, 2160, 1.0f, "Mix 0 (bypass: one copy pass)", 0.0f );
	std::printf( "Difference tests: %d checks, %d failure(s)\n", checks, failures );
	return failures == 0 ? 0 : 1;
}
