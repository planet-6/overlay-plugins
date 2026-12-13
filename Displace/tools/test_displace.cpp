// Tests for P6 Overlay Fluid, no Resolume and no window:
//
//   1. DisplaceMath, the CPU decisions (units, BPM, phase, smear, reset).
//   2. The REAL DisplacePlugin class with its real shaders, run offscreen in a
//      CGL context the way Arena runs it: a host FBO bound, a padded input
//      texture (picture smaller than the hardware texture, read via MaxUV),
//      ProcessOpenGL once per frame, time driven by hand.
//
// Displacement is MEASURED, not eyeballed: a "coordinate picture" whose red
// and green channels are the pixel's own x and y (a linear ramp survives
// bilinear filtering exactly) comes back holding the coordinate each output
// pixel was sampled from, so output - position is the displacement in pixels.
//
// Writes PNG snapshots of a non-symmetric test picture to build/tests/ and
// times the plugin at 1920x1080. Run via tools/run_tests.sh.
#include "DisplaceMath.h"
#include "DisplacePlugin.h"

#include <OpenGL/OpenGL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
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
			std::printf( "FAIL %s:%d  %s = %.5f, expected %.5f\n", __FILE__, __LINE__, #a, va_, vb_ ); \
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
// 1. DisplaceMath
// ---------------------------------------------------------------------------
static void TestMath()
{
	using namespace displacemath;

	CHECK( UnitFromIndex( 0 ) == Unit::Frames );
	CHECK( UnitFromIndex( 1 ) == Unit::Seconds );
	CHECK( UnitFromIndex( 2 ) == Unit::Beats );
	CHECK( UnitFromIndex( 9 ) == Unit::Seconds );
	CHECK( std::strcmp( UnitLabel( Unit::Beats ), "beats" ) == 0 );

	CHECK( SanitizeBpm( 128.0f ) == 128.0f );
	CHECK( SanitizeBpm( 0.0f ) == kDefaultBpm );
	CHECK( SanitizeBpm( NAN ) == kDefaultBpm );
	CHECK( SanitizeBpm( INFINITY ) == kDefaultBpm );
	CHECK( SanitizeBpm( 5000.0f ) == kMaxBpm );

	// Period 0 freezes; a period of P seconds advances one cell per P seconds
	// at any frame rate.
	CHECK( PhaseStep( 0.0, Unit::Seconds, 1.0 / 60.0, 120.0f ) == 0.0 );
	CHECK( PhaseStep( NAN, Unit::Seconds, 1.0 / 60.0, 120.0f ) == 0.0 );
	for( double fps : { 24.0, 30.0, 60.0, 144.0 } )
	{
		double p = 0.0;
		for( int i = 0; i < static_cast< int >( std::lround( 3.0 * fps ) ); ++i )
			p += PhaseStep( 2.0, Unit::Seconds, 1.0 / fps, 120.0f );
		CHECK_NEAR( p, 1.5, 1e-9 );
	}
	// Frames ignore dt; Beats follow the BPM.
	CHECK_NEAR( PhaseStep( 10.0, Unit::Frames, 0.3, 120.0f ), 0.1, 1e-12 );
	CHECK_NEAR( PhaseStep( 4.0, Unit::Beats, 0.1, 120.0f ), PhaseStep( 2.0, Unit::Seconds, 0.1, 0.0f ), 1e-12 );
	CHECK_NEAR( PhaseStep( 4.0, Unit::Beats, 0.1, 60.0f ), PhaseStep( 4.0, Unit::Seconds, 0.1, 0.0f ), 1e-12 );
	CHECK_NEAR( PhaseStep( 4.0, Unit::Beats, 0.1, NAN ), PhaseStep( 4.0, Unit::Beats, 0.1, 120.0f ), 1e-12 );

	// Phase wrap: into [0, 256), periodic.
	CHECK_NEAR( WrapPhase( 257.5 ), 1.5, 1e-12 );
	CHECK_NEAR( WrapPhase( -0.5 ), 255.5, 1e-12 );
	CHECK( WrapPhase( NAN ) == 0.0 );
	CHECK( WrapPhase( -1e-20 ) < kPhaseWrap );

	// Smear: after `smear` worth of frames the history is at 1 %.
	CHECK( SmearKeep( 0.0, Unit::Seconds, 1.0 / 60.0, 120.0f ) == 0.0 );
	CHECK( AdvectGain( 0.0, Unit::Seconds, 1.0 / 60.0, 120.0f ) == 0.0 );
	for( double fps : { 24.0, 60.0, 144.0 } )
	{
		double left = 1.0, gain = 0.0;
		for( int i = 0; i < static_cast< int >( std::lround( 2.0 * fps ) ); ++i )
		{
			left *= SmearKeep( 2.0, Unit::Seconds, 1.0 / fps, 120.0f );
			gain += AdvectGain( 2.0, Unit::Seconds, 1.0 / fps, 120.0f );
		}
		CHECK_NEAR( left, kFadeFloor, 1e-9 );
		CHECK_NEAR( gain, std::log( 100.0 ), 1e-9 );// ln 100 field-lengths over one Smear
	}
	CHECK_NEAR( SmearKeep( 2.0, Unit::Beats, 0.1, 120.0f ), SmearKeep( 1.0, Unit::Seconds, 0.1, 0.0f ), 1e-12 );

	// Frame step clamping and reset (Difference's rules).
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
// Parameter indices, as the panel shows them.
enum : unsigned int
{
	P_SOURCE = 0,
	P_AMOUNT,
	P_SCALE,
	P_DETAIL,
	P_ANGLE,
	P_PERIOD,
	P_SMEAR,
	P_UNIT,
	P_DRIFT,
	P_DIRECTION,
	P_EDGE,
	P_MIX
};

struct Rgba
{
	float r, g, b, a;
};

// A picture in GL orientation: row 0 is the BOTTOM of the frame, as in the
// textures (and as Arena shows them), so pixel (x, y) here is texel (x, y).
struct Picture
{
	int                 w = 0, h = 0;
	std::vector< Rgba > px;
	Picture( int width, int height, Rgba fill = { 0.3f, 0.3f, 0.3f, 1.0f } ) :
		w( width ), h( height ), px( width * height, fill ) {}
	Rgba& At( int x, int y ) { return px[ y * w + x ]; }
	void  Rect( int x0, int y0, int rw, int rh, Rgba c )
	{
		for( int y = y0; y < y0 + rh; ++y )
			for( int x = x0; x < x0 + rw; ++x )
				if( x >= 0 && y >= 0 && x < w && y < h )
					At( x, y ) = c;
	}
	void Disc( float cx, float cy, float r, Rgba c )
	{
		for( int y = 0; y < h; ++y )
			for( int x = 0; x < w; ++x )
				if( ( x + 0.5f - cx ) * ( x + 0.5f - cx ) + ( y + 0.5f - cy ) * ( y + 0.5f - cy ) <= r * r )
					At( x, y ) = c;
	}
};

// R = x, G = y of the pixel centre, normalised: the sampled coordinate comes
// back in the output. Bilinear interpolation of a linear ramp is exact.
Picture CoordinatePicture( int w, int h )
{
	Picture p( w, h );
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
			p.At( x, y ) = { ( x + 0.5f ) / w, ( y + 0.5f ) / h, 0.0f, 1.0f };
	return p;
}

// 5x7 block letters, top row first, for the snapshot picture.
const char* Glyph( char c )
{
	switch( c )
	{
	case 'P': return "11110100011000111110100001000010000";
	case '6': return "00110010001000011110100011000101110";
	case 'D': return "11100100101000110001100011001011100";
	case 'I': return "01110001000010000100001000010001110";
	case 'S': return "01111100001000001110000010000111110";
	case 'L': return "10000100001000010000100001000011111";
	case 'A': return "01110100011000111111100011000110001";
	case 'C': return "01110100011000010000100001000101110";
	case 'E': return "11111100001000011110100001000011111";
	default: return "00000000000000000000000000000000000";
	}
}

// The look-test picture: a diagonal colour gradient, a grid, block text and a
// disc, none of it symmetric, so any mirror or offset shows.
Picture TestPicture( int w, int h )
{
	Picture p( w, h );
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
		{
			const float u = static_cast< float >( x ) / w, v = static_cast< float >( y ) / h;
			p.At( x, y )  = { 0.15f + 0.7f * u, 0.2f + 0.5f * v * ( 1.0f - u ), 0.55f - 0.4f * u * v, 1.0f };
		}
	const int cell = std::max( 8, w / 24 );
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
			if( x % cell < std::max( 1, w / 480 ) + 1 || y % cell < std::max( 1, w / 480 ) + 1 )
				p.At( x, y ) = { 0.95f, 0.95f, 0.9f, 1.0f };
	p.Disc( w * 0.72f, h * 0.38f, h * 0.16f, { 1.0f, 0.75f, 0.1f, 1.0f } );
	const char* text  = "P6 DISPLACE";
	const int   s     = std::max( 2, w / 110 );
	const int   left  = w / 14;
	const int   top   = h - h / 6;// GL y: near the top of the frame
	for( int i = 0; text[ i ]; ++i )
	{
		const char* g = Glyph( text[ i ] );
		for( int r = 0; r < 7; ++r )
			for( int c = 0; c < 5; ++c )
				if( g[ r * 5 + c ] == '1' )
					p.Rect( left + ( i * 6 + c ) * s, top - ( r + 1 ) * s, s, s, { 0.05f, 0.05f, 0.1f, 1.0f } );
	}
	return p;
}

// Writes a PNG with stored (uncompressed) deflate blocks: stdlib only.
// Copied from Difference's harness.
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

CGLContextObj gContext = nullptr;

bool MakeContext()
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
	if( CGLChoosePixelFormat( attrs, &pix, &npix ) != kCGLNoError || CGLCreateContext( pix, nullptr, &gContext ) != kCGLNoError )
		return false;
	CGLDestroyPixelFormat( pix );
	CGLSetCurrentContext( gContext );
	return true;
}

// One host: a padded input texture, a host FBO, the plugin. `format` is the
// GL internal format of both the input and the host's output texture --
// GL_RGBA8 like a default Arena composition, GL_RGBA32F for measuring.
class Harness
{
public:
	Harness( int width, int height, int hwWidth, int hwHeight, GLint format ) :
		w( width ), h( height ), hw( hwWidth ), hh( hwHeight ), fmt( format ) {}
	~Harness()
	{
		if( plugin )
			plugin->DeInitGL();
		glDeleteTextures( 1, &inputTex );
		glDeleteTextures( 1, &outTex );
		glDeleteFramebuffers( 1, &hostFbo );
	}

	bool Init()
	{
		glGenTextures( 1, &inputTex );
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexImage2D( GL_TEXTURE_2D, 0, fmt, hw, hh, 0, GL_RGBA, GL_FLOAT, nullptr );

		glGenTextures( 1, &outTex );
		glBindTexture( GL_TEXTURE_2D, outTex );
		glTexImage2D( GL_TEXTURE_2D, 0, fmt, w, h, 0, GL_RGBA, GL_FLOAT, nullptr );
		glBindTexture( GL_TEXTURE_2D, 0 );

		glGenFramebuffers( 1, &hostFbo );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outTex, 0 );
		if( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE )
			return false;
		glViewport( 0, 0, w, h );
		return NewPlugin();
	}

	// A fresh instance: its own clock starts at phase 0, so two instances run
	// for the same amount of "Period" must produce the same picture.
	bool NewPlugin()
	{
		if( plugin )
			plugin->DeInitGL();
		plugin.reset( new DisplacePlugin() );
		plugin->SetClockForTests( [ this ] { return now; } );
		FFGLViewportStruct vp = { 0, 0, static_cast< FFUInt32 >( w ), static_cast< FFUInt32 >( h ) };
		return plugin->InitGL( &vp ) == FF_SUCCESS;
	}

	// The padding (everything of the hardware texture outside the picture)
	// holds `padding`: a value no correct output can contain, so any sample
	// that strays into it shows.
	void Upload( const Picture& p, Rgba padding = { 1.0f, 0.0f, 1.0f, 1.0f } )
	{
		std::vector< float > all( hw * hh * 4 );
		for( int i = 0; i < hw * hh; ++i )
		{
			all[ i * 4 + 0 ] = padding.r;
			all[ i * 4 + 1 ] = padding.g;
			all[ i * 4 + 2 ] = padding.b;
			all[ i * 4 + 3 ] = padding.a;
		}
		for( int y = 0; y < h; ++y )
			for( int x = 0; x < w; ++x )
			{
				const Rgba& c = p.px[ y * w + x ];
				float*      d = &all[ ( y * hw + x ) * 4 ];
				d[ 0 ] = c.r * c.a;// premultiplied, like Arena
				d[ 1 ] = c.g * c.a;
				d[ 2 ] = c.b * c.a;
				d[ 3 ] = c.a;
			}
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, hw, hh, GL_RGBA, GL_FLOAT, all.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
		// What the texture really holds inside the picture (8-bit rounding
		// included), for the bit-exact checks.
		inputReadback.assign( w * h * 4, 0.0f );
		std::vector< float > full( hw * hh * 4 );
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glGetTexImage( GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, full.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
		for( int y = 0; y < h; ++y )
			std::memcpy( &inputReadback[ y * w * 4 ], &full[ y * hw * 4 ], w * 4 * sizeof( float ) );
	}

	// One host frame: advance time, bind the host FBO, call ProcessOpenGL.
	bool Frame( double dt, bool readBack = true )
	{
		now += dt;
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, w, h );
		glClearColor( 0, 1, 0, 1 );// green: anything not drawn shows up
		glClear( GL_COLOR_BUFFER_BIT );
		glEnable( GL_BLEND );// a host may leave blending on; it must stay on
		glBlendFunc( GL_ONE, GL_ZERO );

		FFGLTextureStruct  tex  = { static_cast< FFUInt32 >( w ), static_cast< FFUInt32 >( h ),
                                    static_cast< FFUInt32 >( hw ), static_cast< FFUInt32 >( hh ), inputTex };
		FFGLTextureStruct* list = &tex;
		ProcessOpenGLStruct gl  = { 1, &list, hostFbo };
		// A ring of queries read kRing frames late, so the GPU never idles
		// waiting for us (see the plugin's profiling note).
		const int slot = totalFrame % kRing;
		if( timeTotal )
		{
			if( totalQueries[ slot ] == 0 )
				glGenQueries( 1, &totalQueries[ slot ] );
			else if( totalPending[ slot ] )
				CollectTotal( slot );
			glBeginQuery( GL_TIME_ELAPSED, totalQueries[ slot ] );
		}
		const bool ok = plugin->ProcessOpenGL( &gl ) == FF_SUCCESS;
		if( timeTotal )
		{
			glEndQuery( GL_TIME_ELAPSED );
			totalPending[ slot ] = true;
			++totalFrame;
		}

		GLint fbo = -1, vpNow[ 4 ] = {};
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &fbo );
		glGetIntegerv( GL_VIEWPORT, vpNow );
		hostStateKept = hostStateKept && fbo == static_cast< GLint >( hostFbo ) && vpNow[ 2 ] == w && vpNow[ 3 ] == h && glIsEnabled( GL_BLEND );
		glDisable( GL_BLEND );
		glError = glError || glGetError() != GL_NO_ERROR;

		if( readBack )
		{
			pixels.assign( w * h * 4, 0.0f );
			glReadPixels( 0, 0, w, h, GL_RGBA, GL_FLOAT, pixels.data() );
		}
		return ok;
	}
	void Run( int frames, double dt )
	{
		for( int i = 0; i < frames; ++i )
			Frame( dt, i == frames - 1 );
	}

	float At( int x, int y, int c ) const { return pixels[ ( y * w + x ) * 4 + c ]; }
	float Luma( int x, int y ) const { return 0.2126f * At( x, y, 0 ) + 0.7152f * At( x, y, 1 ) + 0.0722f * At( x, y, 2 ); }
	// For the coordinate picture: where this output pixel was sampled from,
	// minus where it is, in pixels.
	double Dx( int x, int y ) const { return At( x, y, 0 ) * w - ( x + 0.5 ); }
	double Dy( int x, int y ) const { return At( x, y, 1 ) * h - ( y + 0.5 ); }

	void Save( const std::string& name ) const
	{
		std::vector< std::uint8_t > bytes( w * h * 4 );
		for( size_t i = 0; i < bytes.size(); ++i )
			bytes[ i ] = static_cast< std::uint8_t >( std::lround( std::min( std::max( pixels[ i ], 0.0f ), 1.0f ) * 255.0f ) );
		WritePng( std::string( TEST_OUT_DIR ) + "/" + name, bytes, w, h );
	}
	void Set( unsigned int index, float value ) { plugin->SetFloatParameter( index, value ); }

	int                             w, h, hw, hh;
	GLint                           fmt;
	std::unique_ptr< DisplacePlugin > plugin;
	std::vector< float >            pixels;
	std::vector< float >            inputReadback;
	double                          now           = 100.0;
	bool                            hostStateKept = true;
	bool                            glError       = false;
	bool                            timeTotal     = false;// GL_TIME_ELAPSED around the whole ProcessOpenGL
	static constexpr int            kRing         = 8;
	GLuint                          totalQueries[ kRing ] = {};
	bool                            totalPending[ kRing ] = {};
	int                             totalFrame    = 0;
	std::vector< double >           totals;
	void CollectTotal( int slot )
	{
		GLuint64 ns = 0;
		glGetQueryObjectui64v( totalQueries[ slot ], GL_QUERY_RESULT, &ns );
		totals.push_back( static_cast< double >( ns ) * 1e-6 );
		totalPending[ slot ] = false;
	}
	std::vector< double > TakeTotals()
	{
		glFinish();
		for( int i = 0; i < kRing; ++i )
			if( totalPending[ i ] )
				CollectTotal( i );
		std::vector< double > out;
		out.swap( totals );
		return out;
	}

private:
	GLuint inputTex = 0, outTex = 0, hostFbo = 0;
};

// Displacement statistics over the interior (a margin keeps edge folding out).
struct FieldStats
{
	double rms = 0.0, max = 0.0, mean = 0.0;
};
FieldStats Stats( const Harness& h, int margin )
{
	FieldStats s;
	double     sum2 = 0.0, sum = 0.0;
	int        n    = 0;
	for( int y = margin; y < h.h - margin; ++y )
		for( int x = margin; x < h.w - margin; ++x )
		{
			const double d = std::hypot( h.Dx( x, y ), h.Dy( x, y ) );
			sum2 += d * d;
			sum += d;
			s.max = std::max( s.max, d );
			++n;
		}
	s.rms  = std::sqrt( sum2 / n );
	s.mean = sum / n;
	return s;
}

// Largest per-pixel change of the displacement between two snapshots, px.
double MaxFieldChange( const Harness& h, const std::vector< float >& before, int margin )
{
	double m = 0.0;
	for( int y = margin; y < h.h - margin; ++y )
		for( int x = margin; x < h.w - margin; ++x )
		{
			const int    i  = ( y * h.w + x ) * 4;
			const double dx = ( h.pixels[ i ] - before[ i ] ) * h.w;
			const double dy = ( h.pixels[ i + 1 ] - before[ i + 1 ] ) * h.h;
			m               = std::max( m, std::hypot( dx, dy ) );
		}
	return m;
}

double MaxAbsDiff( const std::vector< float >& a, const std::vector< float >& b )
{
	double m = 0.0;
	for( size_t i = 0; i < a.size() && i < b.size(); ++i )
		m = std::max( m, static_cast< double >( std::fabs( a[ i ] - b[ i ] ) ) );
	return m;
}

double MeanAbsDiff( const std::vector< float >& a, const std::vector< float >& b )
{
	double s = 0.0;
	for( size_t i = 0; i < a.size() && i < b.size(); ++i )
		s += std::fabs( a[ i ] - b[ i ] );
	return s / static_cast< double >( a.size() );
}

void Defaults( Harness& h )
{
	h.Set( P_SOURCE, 0 );
	h.Set( P_AMOUNT, 24 );
	h.Set( P_SCALE, 320 );
	h.Set( P_DETAIL, 1.5f );
	h.Set( P_ANGLE, 90 );
	h.Set( P_PERIOD, 4 );
	h.Set( P_SMEAR, 0 );
	h.Set( P_UNIT, 1 );
	h.Set( P_DRIFT, 0 );
	h.Set( P_DIRECTION, 270 );
	h.Set( P_EDGE, 0 );
	h.Set( P_MIX, 100 );
}

constexpr int    kW  = 400;// the measuring picture
constexpr int    kH  = 225;
constexpr int    kHW = 512;// the padded texture it lives in, like Arena's
constexpr int    kHH = 256;
constexpr double kDt = 1.0 / 60.0;
}// namespace

// -- Parameters: defaults, labels, clamping, failure-proof setters --
static void TestParameters()
{
	DisplacePlugin p;
	CHECK_NEAR( p.GetFloatParameter( P_SOURCE ), 0, 1e-6 );
	CHECK_NEAR( p.GetFloatParameter( P_AMOUNT ), 24, 1e-6 );
	CHECK_NEAR( p.GetFloatParameter( P_SCALE ), 320, 1e-6 );
	CHECK_NEAR( p.GetFloatParameter( P_DETAIL ), 1.5, 1e-6 );
	CHECK_NEAR( p.GetFloatParameter( P_ANGLE ), 90, 1e-6 );
	CHECK_NEAR( p.GetFloatParameter( P_PERIOD ), 4, 1e-6 );
	CHECK_NEAR( p.GetFloatParameter( P_SMEAR ), 0, 1e-6 );
	CHECK_NEAR( p.GetFloatParameter( P_UNIT ), 1, 1e-6 );
	CHECK_NEAR( p.GetFloatParameter( P_EDGE ), 0, 1e-6 );
	CHECK_NEAR( p.GetFloatParameter( P_MIX ), 100, 1e-6 );
	// The declared default is what the host shows and echoes back: it must be
	// the real value, past SetParamInfo's 0..1 clamp.
	{ FFMixed d = p.GetParamDefault( P_AMOUNT ); float f; std::memcpy( &f, &d.UIntValue, sizeof( f ) ); CHECK_NEAR( f, 24, 1e-6 ); }
	{ FFMixed d = p.GetParamDefault( P_SCALE ); float f; std::memcpy( &f, &d.UIntValue, sizeof( f ) ); CHECK_NEAR( f, 320, 1e-6 ); }
	CHECK( p.GetParamType( P_DETAIL ) == FF_TYPE_STANDARD );// a slider, not a stepper
	CHECK( p.GetParamType( P_UNIT ) == FF_TYPE_OPTION );
	CHECK( p.GetParamDisplayName( P_PERIOD ) == "Period (seconds)" );
	CHECK( p.GetParamDisplayName( P_SMEAR ) == "Smear (seconds)" );
	p.SetFloatParameter( P_UNIT, 2 );
	CHECK( p.GetParamDisplayName( P_PERIOD ) == "Period (beats)" );
	CHECK( p.GetParamDisplayName( P_SMEAR ) == "Smear (beats)" );
	p.SetFloatParameter( P_UNIT, 0 );
	CHECK( p.GetParamDisplayName( P_PERIOD ) == "Period (frames)" );

	CHECK( p.SetFloatParameter( P_AMOUNT, 5000 ) == FF_SUCCESS );
	CHECK_NEAR( p.GetFloatParameter( P_AMOUNT ), 200, 1e-6 );
	CHECK( p.SetFloatParameter( P_AMOUNT, NAN ) == FF_SUCCESS );
	CHECK_NEAR( p.GetFloatParameter( P_AMOUNT ), 200, 1e-6 );// NaN keeps the old value
	CHECK( p.SetFloatParameter( P_SCALE, 1 ) == FF_SUCCESS );
	CHECK_NEAR( p.GetFloatParameter( P_SCALE ), 16, 1e-6 );
	CHECK( p.SetFloatParameter( P_SOURCE, 7 ) == FF_SUCCESS );
	CHECK_NEAR( p.GetFloatParameter( P_SOURCE ), 1, 1e-6 );
	CHECK( p.SetFloatParameter( 99, 1 ) == FF_SUCCESS );
	CHECK( p.SetTextParameter( 3, "x" ) == FF_SUCCESS );
}

static void TestNoise()
{
	Harness h( kW, kH, kHW, kHH, GL_RGBA32F );
	if( !h.Init() )
	{
		std::printf( "FAIL could not init the plugin (measuring harness)\n" );
		++failures;
		return;
	}
	h.Upload( CoordinatePicture( kW, kH ), { 50.0f, 50.0f, 50.0f, 50.0f } );

	// -- Amount 0 is the input exactly (float input, float output) --
	Defaults( h );
	h.Set( P_AMOUNT, 0 );
	h.Run( 3, kDt );
	CHECK( MaxAbsDiff( h.pixels, h.inputReadback ) == 0.0 );

	// -- Displacement magnitude: RMS 0.4 * Amount, never past Amount --
	// Small Scale so the 400x225 picture holds many features; several phases.
	Defaults( h );
	h.Set( P_SCALE, 40 );
	h.Set( P_PERIOD, 1 );
	double rmsSum = 0.0, maxAll = 0.0;
	for( int k = 0; k < 4; ++k )
	{
		h.Set( P_AMOUNT, 20 );
		h.Run( 20, kDt );
		const FieldStats s = Stats( h, 24 );
		rmsSum += s.rms;
		maxAll = std::max( maxAll, s.max );
	}
	const double rmsRatio = rmsSum / 4.0 / 20.0;
	std::printf( "  noise: RMS displacement %.3f x Amount, max %.2f px at Amount 20\n", rmsRatio, maxAll );
	CHECK_NEAR( rmsRatio, 0.4, 0.06 );
	CHECK( maxAll <= 20.0 + 0.05 );
	CHECK( maxAll > 15.0 );// the cap is reached somewhere: the slider's number is real
	// It is linear in Amount.
	h.Set( P_PERIOD, 0 );// frozen
	h.Set( P_AMOUNT, 10 );
	h.Run( 1, kDt );
	const FieldStats a10 = Stats( h, 24 );
	h.Set( P_AMOUNT, 5 );
	h.Run( 1, kDt );
	const FieldStats a5 = Stats( h, 24 );
	CHECK_NEAR( a10.rms / a5.rms, 2.0, 0.05 );

	// -- Scale: the field is twice as smooth at twice the Scale --
	auto roughness = [ & ]() {
		double s = 0.0;
		int    n = 0;
		for( int y = 30; y < kH - 30; ++y )
			for( int x = 30; x < kW - 34; ++x )
			{
				s += std::hypot( h.Dx( x + 4, y ) - h.Dx( x, y ), h.Dy( x + 4, y ) - h.Dy( x, y ) );
				++n;
			}
		return s / n;
	};
	h.Set( P_AMOUNT, 10 );
	h.Set( P_SCALE, 40 );
	h.Run( 1, kDt );
	const double rough40 = roughness();
	h.Set( P_SCALE, 80 );
	h.Run( 1, kDt );
	const double rough80 = roughness();
	std::printf( "  noise: mean |d(x+4) - d(x)| %.3f px at Scale 40, %.3f at Scale 80\n", rough40, rough80 );
	CHECK( rough40 / rough80 > 1.5 && rough40 / rough80 < 3.0 );

	// -- Detail is continuous: 2.0 and 2.01 nearly equal, 3 is different --
	h.Set( P_SCALE, 80 );
	h.Set( P_DETAIL, 2.0f );
	h.Run( 1, kDt );
	const std::vector< float > d20 = h.pixels;
	h.Set( P_DETAIL, 2.01f );
	h.Run( 1, kDt );
	CHECK( MaxFieldChange( h, d20, 12 ) < 0.2 );
	h.Set( P_DETAIL, 3.0f );
	h.Run( 1, kDt );
	CHECK( MaxFieldChange( h, d20, 12 ) > 1.0 );

	// -- Curl (Angle 90) is divergence-free, gradient (Angle 0) is not --
	// Divergence of the displacement, px/px, mean |div| over the interior.
	auto meanDivergence = [ & ]() {
		double s = 0.0;
		int    n = 0;
		for( int y = 20; y < kH - 20; ++y )
			for( int x = 20; x < kW - 20; ++x )
			{
				s += std::fabs( ( h.Dx( x + 2, y ) - h.Dx( x - 2, y ) ) / 4.0 + ( h.Dy( x, y + 2 ) - h.Dy( x, y - 2 ) ) / 4.0 );
				++n;
			}
		return s / n;
	};
	h.Set( P_DETAIL, 1.0f );
	h.Set( P_ANGLE, 90 );
	h.Run( 1, kDt );
	const double divCurl = meanDivergence();
	h.Set( P_ANGLE, 0 );
	h.Run( 1, kDt );
	const double divGrad = meanDivergence();
	std::printf( "  noise: mean |divergence| %.4f (curl) vs %.4f (gradient)\n", divCurl, divGrad );
	CHECK( divCurl < 0.25 * divGrad );

	// -- Smooth over time: at the defaults, one 60 fps frame moves the field
	//    by well under a pixel, but it does move --
	Defaults( h );
	h.Run( 10, kDt );
	std::vector< float > prev = h.pixels, prev2;
	double               worst = 0.0, least = 1e9, jerk = 0.0;
	for( int i = 0; i < 30; ++i )
	{
		h.Run( 1, kDt );
		const double c = MaxFieldChange( h, prev, 30 );
		worst          = std::max( worst, c );
		least          = std::min( least, c );
		if( !prev2.empty() )
		{
			// Second difference: d(t+1) - 2 d(t) + d(t-1). Liquid motion is
			// smooth in time, so this is tiny next to the first difference;
			// jitter would make them comparable.
			for( int y = 30; y < kH - 30; ++y )
				for( int x = 30; x < kW - 30; ++x )
				{
					const int i4 = ( y * kW + x ) * 4;
					jerk = std::max( jerk, std::hypot( ( h.pixels[ i4 ] - 2.0 * prev[ i4 ] + prev2[ i4 ] ) * kW,
					                                   ( h.pixels[ i4 + 1 ] - 2.0 * prev[ i4 + 1 ] + prev2[ i4 + 1 ] ) * kH ) );
				}
		}
		prev2 = prev;
		prev  = h.pixels;
	}
	std::printf( "  noise: per-frame field change at defaults, max %.3f px, min %.3f px, max 2nd difference %.4f px\n", worst, least, jerk );
	CHECK( worst < 0.05 * 24 );// under 5 % of Amount per 60 fps frame
	CHECK( least > 0.005 );    // ...but it does flow
	CHECK( jerk < 0.1 * worst );

	// -- Changing Period changes the speed from here on, without a jump --
	h.Set( P_PERIOD, 1 );
	prev = h.pixels;
	h.Run( 1, kDt );
	const double atSwitch = MaxFieldChange( h, prev, 30 );
	prev                  = h.pixels;
	h.Run( 1, kDt );
	const double after = MaxFieldChange( h, prev, 30 );
	std::printf( "  noise: change at the Period switch %.3f px, next frame %.3f px\n", atSwitch, after );
	CHECK( atSwitch < 2.0 * after + 0.05 );

	// -- Speed scales exactly: the same number of Periods = the same picture --
	// Each run is a fresh instance (phase 0), Scale 40 for plenty of detail.
	auto runFresh = [ & ]( float periodValue, int unit, float bpm, int frames, double dt ) {
		h.NewPlugin();
		Defaults( h );
		h.Set( P_SCALE, 40 );
		h.Set( P_UNIT, static_cast< float >( unit ) );
		h.Set( P_PERIOD, periodValue );
		h.plugin->SetBeatInfo( bpm, 0.0f );
		h.Run( frames, dt );
		return h.pixels;
	};
	// Half a period each: the first frame of an instance has dt = 0 in
	// Seconds/Beats (no previous frame), so the frame counts include one extra.
	const std::vector< float > p2s   = runFresh( 2, 1, 120, 61, 1.0 / 60.0 ); // 1 s of a 2 s period
	const std::vector< float > p4s   = runFresh( 4, 1, 120, 121, 1.0 / 60.0 );// 2 s of a 4 s period
	const std::vector< float > p4s30 = runFresh( 4, 1, 120, 61, 1.0 / 30.0 ); // the same at 30 fps
	const std::vector< float > p1b   = runFresh( 1, 2, 120, 16, 1.0 / 60.0 ); // 1 beat at 120 BPM = 0.5 s; 0.25 s
	const std::vector< float > p2b60 = runFresh( 1, 2, 60, 31, 1.0 / 60.0 );  // 1 beat at 60 BPM = 1 s; 0.5 s
	const std::vector< float > p8f   = runFresh( 8, 0, 120, 4, 1.0 / 24.0 );  // 4 of 8 frames, any dt
	const double               tol   = 2e-4;                                   // ~0.08 px
	CHECK( MaxAbsDiff( p2s, p4s ) < tol );
	CHECK( MaxAbsDiff( p2s, p4s30 ) < tol );
	CHECK( MaxAbsDiff( p2s, p1b ) < tol );
	CHECK( MaxAbsDiff( p2s, p2b60 ) < tol );
	CHECK( MaxAbsDiff( p2s, p8f ) < tol );
	// ...and a different amount of time is a different picture.
	const std::vector< float > p3s = runFresh( 2, 1, 120, 91, 1.0 / 60.0 );
	CHECK( MaxAbsDiff( p2s, p3s ) > 0.01 );

	// -- Drift: the pattern travels Drift Scale-widths per Period along Direction --
	h.NewPlugin();
	Defaults( h );
	h.Set( P_SCALE, 40 );
	h.Set( P_PERIOD, 8 );   // slow evolution...
	h.Set( P_DRIFT, 2 );    // ...fast drift: 80 px per 8 s = 10 px/s
	h.Set( P_DIRECTION, 0 );// to the right
	h.Run( 2, kDt );
	const std::vector< float > before = h.pixels;
	h.Run( 120, kDt );// 2 s -> 20 px
	int    bestShift = -1;
	double bestErr   = 1e9;
	for( int shift = 0; shift <= 40; ++shift )
	{
		double e = 0.0;
		for( int y = 30; y < kH - 30; ++y )
			for( int x = 50; x < kW - 50; ++x )
			{
				// Field now at x vs field before at x - shift.
				const int i = ( y * kW + x ) * 4, j = ( y * kW + x - shift ) * 4;
				const double dxNow = h.pixels[ i ] * kW - ( x + 0.5 ), dxThen = before[ j ] * kW - ( x - shift + 0.5 );
				const double dyNow = h.pixels[ i + 1 ] * kH - ( y + 0.5 ), dyThen = before[ j + 1 ] * kH - ( y + 0.5 );
				e += std::hypot( dxNow - dxThen, dyNow - dyThen );
			}
		if( e < bestErr )
		{
			bestErr   = e;
			bestShift = shift;
		}
	}
	std::printf( "  drift: pattern moved %d px in 2 s (expected 20)\n", bestShift );
	CHECK( std::abs( bestShift - 20 ) <= 1 );

	// -- No padding bleed, anywhere, in any mode: the padding holds 50.0 --
	h.NewPlugin();
	Defaults( h );
	h.Set( P_AMOUNT, 200 );
	h.Set( P_SCALE, 64 );
	h.Set( P_DETAIL, 4 );
	double worstValue = 0.0;
	for( int source = 0; source < 2; ++source )
		for( int edgeMode = 0; edgeMode < 2; ++edgeMode )
			for( float smearValue : { 0.0f, 0.5f } )
				for( float angleValue : { 0.0f, 90.0f, 200.0f } )
				{
					h.Set( P_SOURCE, static_cast< float >( source ) );
					h.Set( P_EDGE, static_cast< float >( edgeMode ) );
					h.Set( P_SMEAR, smearValue );
					h.Set( P_ANGLE, angleValue );
					h.Set( P_DRIFT, smearValue > 0 ? 1.0f : 0.0f );
					h.Run( 8, kDt );
					for( float v : h.pixels )
						worstValue = std::max( worstValue, static_cast< double >( v ) );
				}
	std::printf( "  edges: brightest output value with 50.0 in the padding: %.4f\n", worstValue );
	CHECK( worstValue <= 1.0001 );

	CHECK( h.hostStateKept );
	CHECK( !h.glError );
}

static void TestLuma()
{
	Harness h( kW, kH, kHW, kHH, GL_RGBA32F );
	if( !h.Init() )
	{
		std::printf( "FAIL could not init the plugin (luma harness)\n" );
		++failures;
		return;
	}

	// -- A horizontal luma ramp: g = slope * Scale = Scale / width --
	// Angle 0 samples uphill (+x here), so the picture moves left: content
	// moves away from bright. Scale 100 on a 400 px ramp -> g = 0.25 ->
	// 0.25 * Amount 40 = 10 px.
	Picture ramp( kW, kH );
	for( int y = 0; y < kH; ++y )
		for( int x = 0; x < kW; ++x )
		{
			const float v = ( x + 0.5f ) / kW;
			ramp.At( x, y ) = { v, v, v, 1.0f };
		}
	h.Upload( ramp, { 50.0f, 50.0f, 50.0f, 50.0f } );
	Defaults( h );
	h.Set( P_SOURCE, 1 );
	h.Set( P_ANGLE, 0 );
	h.Set( P_AMOUNT, 40 );
	h.Set( P_SCALE, 100 );
	h.Set( P_EDGE, 1 );// Clamp
	h.Run( 2, kDt );
	const double shift0 = h.Dx( 200, 112 );
	CHECK_NEAR( shift0, 10.0, 0.8 );
	// (Only x is measured: the picture is grey, so G is the same ramp, not y.)
	// Clamp at the right edge holds the last column's value; Mirror folds the
	// lookup back, so the last column shows something darker. Amount 200 so
	// the push is still large at the border, where the smoothed slope flattens.
	const float lastColumn = h.inputReadback[ ( 112 * kW + kW - 1 ) * 4 ];
	h.Set( P_AMOUNT, 200 );
	h.Run( 1, kDt );
	CHECK_NEAR( h.At( kW - 1, 112, 0 ), lastColumn, 1e-4 );
	h.Set( P_EDGE, 0 );
	h.Run( 1, kDt );
	std::printf( "  luma: last column %.4f (Clamp holds %.4f, Mirror folds back)\n", h.At( kW - 1, 112, 0 ), lastColumn );
	CHECK( h.At( kW - 1, 112, 0 ) < lastColumn - 0.02f );
	// Angle 180 pulls the other way; Angle 90 moves along the contours.
	h.Set( P_AMOUNT, 40 );
	h.Set( P_EDGE, 1 );
	h.Set( P_ANGLE, 180 );
	h.Run( 1, kDt );
	CHECK_NEAR( h.Dx( 200, 112 ), -10.0, 0.8 );
	h.Set( P_ANGLE, 90 );
	h.Run( 1, kDt );
	CHECK_NEAR( h.Dx( 200, 112 ), 0.0, 0.5 );
	std::printf( "  luma: ramp shift %.2f px at Angle 0 (expected 10)\n", shift0 );
	// A steep ramp saturates at Amount: Scale 400 -> g = 1.0; Scale 800 caps.
	h.Set( P_ANGLE, 0 );
	h.Set( P_SCALE, 800 );
	h.Run( 1, kDt );
	CHECK( h.Dx( 200, 112 ) <= 40.0 + 0.05 );
	CHECK( h.Dx( 200, 112 ) > 38.0 );

	// -- A bright disc swells at Angle 0 and shrinks at Angle 180 --
	Picture disc( kW, kH, { 0.1f, 0.1f, 0.1f, 1.0f } );
	disc.Disc( 150, 110, 45, { 0.9f, 0.9f, 0.9f, 1.0f } );
	h.Upload( disc, { 50.0f, 50.0f, 50.0f, 50.0f } );
	auto brightArea = [ & ]() {
		int n = 0;
		for( int y = 0; y < kH; ++y )
			for( int x = 0; x < kW; ++x )
				n += h.Luma( x, y ) > 0.5f ? 1 : 0;
		return n;
	};
	h.Set( P_AMOUNT, 0 );
	h.Run( 1, kDt );
	const int area0 = brightArea();
	h.Set( P_AMOUNT, 15 );
	h.Set( P_SCALE, 64 );
	h.Set( P_ANGLE, 0 );
	h.Run( 1, kDt );
	const int areaPush = brightArea();
	h.Set( P_ANGLE, 180 );
	h.Run( 1, kDt );
	const int areaPull = brightArea();
	std::printf( "  luma: bright disc area %d px -> %d (Angle 0) / %d (Angle 180)\n", area0, areaPush, areaPull );
	CHECK( areaPush > area0 * 1.2 );
	CHECK( areaPull < area0 * 0.85 );

	CHECK( h.hostStateKept );
	CHECK( !h.glError );
}

static void TestSmear()
{
	Harness h( kW, kH, kHW, kHH, GL_RGBA32F );
	if( !h.Init() )
	{
		std::printf( "FAIL could not init the plugin (smear harness)\n" );
		++failures;
		return;
	}
	const Picture picture = TestPicture( kW, kH );
	h.Upload( picture, { 50.0f, 50.0f, 50.0f, 50.0f } );

	// -- Smear recovers to the input in the documented time --
	// Flow with Smear 1 s, then Amount 0: the history fades to 10 % at 0.5 s
	// and 1 % at 1 s, at 60 and at 30 fps.
	for( double fps : { 60.0, 30.0 } )
	{
		h.NewPlugin();
		Defaults( h );
		h.Set( P_AMOUNT, 40 );
		h.Set( P_SCALE, 80 );
		h.Set( P_PERIOD, 1 );
		h.Set( P_SMEAR, 1 );
		h.Run( static_cast< int >( fps ), 1.0 / fps );
		const double start = MeanAbsDiff( h.pixels, h.inputReadback );
		h.Set( P_AMOUNT, 0 );
		h.Run( static_cast< int >( fps / 2 ), 1.0 / fps );
		const double half = MeanAbsDiff( h.pixels, h.inputReadback );
		h.Run( static_cast< int >( fps / 2 ), 1.0 / fps );
		const double full = MeanAbsDiff( h.pixels, h.inputReadback );
		std::printf( "  smear @%2.0f fps: deviation %.4f -> %.4f at 0.5 s (%.3f) -> %.5f at 1 s (%.4f)\n",
		             fps, start, half, half / start, full, full / start );
		CHECK( start > 0.02 );
		CHECK_NEAR( half / start, 0.1, 0.01 );
		// 4e-3: the history is RGBA16F, whose step near 1.0 is 2^-11; at the 1 %
		// level that rounding is a visible share of what is left (and still
		// 0.13 / 255 in absolute terms, invisible).
		CHECK_NEAR( full / start, 0.01, 0.004 );
	}
	// Beats: Smear 2 beats at 120 BPM = 1 s.
	h.NewPlugin();
	Defaults( h );
	h.Set( P_AMOUNT, 40 );
	h.Set( P_SCALE, 80 );
	h.Set( P_SMEAR, 2 );
	h.Set( P_UNIT, 2 );
	h.plugin->SetBeatInfo( 120.0f, 0.0f );
	h.Run( 60, kDt );
	{
		const double start = MeanAbsDiff( h.pixels, h.inputReadback );
		h.Set( P_AMOUNT, 0 );
		h.Run( 30, kDt );
		CHECK_NEAR( MeanAbsDiff( h.pixels, h.inputReadback ) / start, 0.1, 0.01 );
	}

	// -- Smear really smears: with a frozen field the output is not the plain warp --
	h.NewPlugin();
	Defaults( h );
	h.Set( P_AMOUNT, 30 );
	h.Set( P_SCALE, 80 );
	h.Set( P_PERIOD, 0 );
	h.Run( 2, kDt );
	const std::vector< float > plainWarp = h.pixels;
	h.Set( P_SMEAR, 2 );
	h.Run( 1, kDt );
	// The first frame with Smear on starts from the warp: no stale history.
	// (1e-3: the warp went through the RGBA16F history once.)
	CHECK( MaxAbsDiff( h.pixels, plainWarp ) < 1e-3 );
	h.Run( 120, kDt );
	const double smeared = MeanAbsDiff( h.pixels, plainWarp );
	std::printf( "  smear: frozen field, 2 s smear differs from the plain warp by %.4f mean\n", smeared );
	CHECK( smeared > 0.01 );

	// -- A gap (layer stopped) drops the history: the next frame is the plain warp --
	h.Run( 1, 2.0 );
	CHECK( MaxAbsDiff( h.pixels, plainWarp ) < 1e-3 );

	// -- Mix 0 is a one-pass bypass that also stops keeping the history: the
	//    first frame back is the plain warp, not a stale smear --
	h.Run( 60, kDt );
	CHECK( MaxAbsDiff( h.pixels, plainWarp ) > 0.01 );// smeared again
	h.Set( P_MIX, 0 );
	h.Run( 5, kDt );
	CHECK( MaxAbsDiff( h.pixels, h.inputReadback ) == 0.0 );
	h.Set( P_MIX, 100 );
	h.Run( 1, kDt );
	CHECK( MaxAbsDiff( h.pixels, plainWarp ) < 1e-3 );

	// -- Mix 0 is exactly the input, Mix 50 is half way --
	h.Set( P_SMEAR, 0 );
	h.Set( P_MIX, 0 );
	h.Run( 1, kDt );
	CHECK( MaxAbsDiff( h.pixels, h.inputReadback ) == 0.0 );
	h.Set( P_MIX, 50 );
	h.Run( 1, kDt );
	{
		double worst = 0.0;
		for( size_t i = 0; i < h.pixels.size(); ++i )
			worst = std::max( worst, std::fabs( h.pixels[ i ] - 0.5 * ( h.inputReadback[ i ] + plainWarp[ i ] ) ) );
		CHECK( worst < 1e-4 );
	}

	CHECK( h.hostStateKept );
	CHECK( !h.glError );
}

// Arena's usual case: 8-bit input and output. Bypass paths must be bit-exact.
static void TestEightBit()
{
	Harness h( kW, kH, kHW, kHH, GL_RGBA8 );
	if( !h.Init() )
	{
		std::printf( "FAIL could not init the plugin (8-bit harness)\n" );
		++failures;
		return;
	}
	h.Upload( TestPicture( kW, kH ) );// magenta padding
	Defaults( h );
	h.Set( P_AMOUNT, 0 );
	h.Run( 3, kDt );
	CHECK( MaxAbsDiff( h.pixels, h.inputReadback ) == 0.0 );// Amount 0
	h.Set( P_AMOUNT, 60 );
	h.Set( P_MIX, 0 );
	h.Run( 1, kDt );
	CHECK( MaxAbsDiff( h.pixels, h.inputReadback ) == 0.0 );// Mix 0
	h.Set( P_MIX, 100 );
	h.Set( P_SMEAR, 1 );
	h.Set( P_AMOUNT, 0 );
	h.Run( 3, kDt );
	CHECK( MaxAbsDiff( h.pixels, h.inputReadback ) == 0.0 );// Amount 0 with Smear on

	// A resize (the picture shrinks inside the same hardware texture) is
	// handled: new buffers, history dropped, still correct.
	Harness small( 300, 200, kHW, kHH, GL_RGBA8 );
	CHECK( small.Init() );
	small.Upload( TestPicture( 300, 200 ) );
	small.Set( P_SMEAR, 1 );
	small.Run( 5, kDt );
	small.w = 280;// same texture, smaller picture: the plugin sees a resize
	small.Upload( TestPicture( 280, 200 ) );
	CHECK( small.Frame( kDt ) );
	CHECK( !small.glError );

	CHECK( h.hostStateKept );
	CHECK( !h.glError );
}

// Snapshots for the eye at 960x540, parameters halved from their 1080p
// values so the pictures show what a 1080p output would.
static void Snapshots()
{
	const int W = 960, H = 540;
	Harness   h( W, H, 1024, 1024, GL_RGBA8 );
	if( !h.Init() )
	{
		std::printf( "FAIL could not init the plugin (snapshots)\n" );
		++failures;
		return;
	}
	h.Upload( TestPicture( W, H ) );
	auto half = [ & ]() {
		Defaults( h );
		h.Set( P_AMOUNT, 12 );
		h.Set( P_SCALE, 160 );
	};

	half();
	h.Set( P_MIX, 0 );
	h.Run( 1, kDt );
	h.Save( "0_input.png" );

	half();
	h.Run( 60, kDt );
	h.Save( "1_noise_default.png" );
	h.Run( 60, kDt );
	h.Save( "1_noise_default_t+1s.png" );

	half();
	h.Set( P_AMOUNT, 40 );
	h.Set( P_SCALE, 120 );
	h.Set( P_DETAIL, 3 );
	h.Run( 30, kDt );
	h.Save( "2_noise_strong.png" );

	half();
	h.Set( P_AMOUNT, 40 );
	h.Set( P_SCALE, 120 );
	h.Set( P_ANGLE, 0 );
	h.Run( 30, kDt );
	h.Save( "2_noise_strong_gradient.png" );

	half();
	h.Set( P_SOURCE, 1 );
	h.Set( P_ANGLE, 0 );
	h.Set( P_AMOUNT, 20 );
	h.Set( P_SCALE, 32 );
	h.Run( 2, kDt );
	h.Save( "3_luma_push.png" );
	h.Set( P_ANGLE, 90 );
	h.Run( 2, kDt );
	h.Save( "3_luma_swirl.png" );

	half();
	h.Set( P_AMOUNT, 25 );
	h.Set( P_SCALE, 140 );
	h.Set( P_PERIOD, 3 );
	h.Set( P_SMEAR, 2 );
	h.Set( P_DRIFT, 0.3f );
	h.Set( P_DIRECTION, 270 );
	h.Run( 60, kDt );
	h.Save( "4_smear_1s.png" );
	h.Run( 120, kDt );
	h.Save( "4_smear_3s.png" );

	half();
	h.Set( P_SOURCE, 1 );
	h.Set( P_ANGLE, 90 );
	h.Set( P_AMOUNT, 20 );
	h.Set( P_SCALE, 48 );
	h.Set( P_SMEAR, 1.5f );
	h.Run( 120, kDt );
	h.Save( "5_luma_smear.png" );

	half();
	h.Set( P_AMOUNT, 100 );
	h.Set( P_SCALE, 200 );
	h.Run( 20, kDt );
	h.Save( "6_edge_mirror.png" );
	h.Set( P_EDGE, 1 );
	h.Run( 1, kDt );
	h.Save( "6_edge_clamp.png" );

	CHECK( h.hostStateKept );
	CHECK( !h.glError );
}

// GPU time, GL_TIME_ELAPSED medians: per pass (DISPLACE_PROFILE timers inside
// the plugin) and the whole ProcessOpenGL (a query around the call, on other
// frames -- timer queries cannot nest). The user's composition sizes, 8-bit
// like a default Arena composition; the default and the most expensive
// settings (everything on, Amount 200, which also scatters the texture reads).
static double Quantile( std::vector< double > v, double q )
{
	std::sort( v.begin(), v.end() );
	return v.empty() ? 0.0 : v[ static_cast< size_t >( q * ( v.size() - 1 ) ) ];
}

// BPM ne sme tiho ostati na privzetih 120: plugin enkrat zapiše, če Beats teče
// brez SetBeatInfo, in enkrat, ko prava vrednost pride.
static void TestBpmLog()
{
	Harness h( 160, 90, 256, 128, GL_RGBA8 );
	if( !h.Init() )
	{
		std::printf( "FAIL could not init the plugin (BPM log)\n" );
		++failures;
		return;
	}
	h.Upload( TestPicture( 160, 90 ) );
	Logs().clear();
	h.Frame( kDt, false );
	CHECK( !Logged( "has sent no BPM" ) );// Seconds: no reason to complain
	h.Set( P_UNIT, 2.0f );
	for( int i = 0; i < 130; ++i )
		h.Frame( kDt, false );
	CHECK( Logged( "Unit is Beats but the host has sent no BPM" ) );
	CHECK( !Logged( "from the host (used as" ) );
	h.plugin->SetBeatInfo( 128.0f, 0.0f );
	h.Frame( kDt, false );
	CHECK( Logged( "bpm 128.00 from the host (used as 128.0)" ) );
}

static void Timing()
{
	struct Size
	{
		int w, h, hw, hh;
	};
	struct Case
	{
		const char* name;
		float       source, amount, scale, detail, smear, drift;
	};
	const Case cases[] = {
		{ "default", 0, 24, 320, 1.5f, 0, 0 },
		{ "noise heavy", 0, 200, 64, 5, 2, 1 },
		{ "luma heavy", 1, 200, 64, 1.5f, 2, 1 },
		{ "amount 0", 0, 0, 320, 1.5f, 0, 0 },
	};
	std::printf( "  GPU ms, 5th percentiles              luma   field  smear  output | total  (median)\n" );
	// Dokaz, da so meritve res tekle: ProcessOpenGL uspe, izhod ni vhod (razen
	// Amount 0, ki je točna kopija), in kontrolna vsota izhoda (8-bitno
	// zaokrožen, FNV-1a) za primerjavo A/B gradenj z DISPLACE_TIMING_ONLY.
	std::uint64_t allChecksums = 1469598103934665603ull;
	for( const Size& z : { Size{ 1920, 1080, 2048, 1088 }, Size{ 2048, 768, 2048, 768 }, Size{ 1536, 1024, 1536, 1024 }, Size{ 3840, 2160, 4096, 2176 } } )
	{
		// Grob varovalo: 2 ms do 1080p, sorazmerno s številom pikslov nad tem (4K: 8 ms).
		const double budgetMs = 2.0 * std::max( 1.0, static_cast< double >( z.w ) * z.h / ( 1920.0 * 1080.0 ) );
		Harness h( z.w, z.h, z.hw, z.hh, GL_RGBA8 );
		if( !h.Init() )
		{
			std::printf( "FAIL could not init the plugin (timing)\n" );
			++failures;
			return;
		}
		h.Upload( TestPicture( z.w, z.h ) );
		for( const Case& c : cases )
		{
			Defaults( h );
			h.Set( P_SOURCE, c.source );
			h.Set( P_AMOUNT, c.amount );
			h.Set( P_SCALE, c.scale );
			h.Set( P_DETAIL, c.detail );
			h.Set( P_SMEAR, c.smear );
			h.Set( P_DRIFT, c.drift );
			h.Run( 20, kDt );// warm up
			// Isolated frames: glFinish after each, so every query times only
			// our own commands. This GPU is shared (other agents' suites run
			// alongside this one, as other layers do in Arena) and contention
			// only ever ADDS time -- medians of identical code moved +-50 %
			// between runs -- so the estimate is the 5th percentile (the
			// uncontended cost); the median is printed for reference.
			// (Tried and dropped: queries read 8 frames late, and one query
			// around a 20-frame batch -- on Apple's GL both also time the gaps
			// while the CPU submits, and came out 2-3x higher and noisier.)
			int processFailures = 0;
			h.plugin->EnableProfiling( true );
			for( int i = 0; i < 200; ++i )
			{
				if( !h.Frame( kDt, false ) )
					++processFailures;
				glFinish();
			}
			h.plugin->EnableProfiling( false );
			glFinish();
			double pass[ DisplacePlugin::kPassCount ];
			for( int p = 0; p < DisplacePlugin::kPassCount; ++p )
				pass[ p ] = Quantile( h.plugin->TakeProfile( p ), 0.05 );
			h.timeTotal = true;
			for( int i = 0; i < 200; ++i )
			{
				if( !h.Frame( kDt, false ) )
					++processFailures;
				glFinish();
			}
			h.timeTotal                       = false;
			const std::vector< double > total = h.TakeTotals();
			const double                t     = Quantile( total, 0.05 );
			if( !h.Frame( kDt, true ) )
				++processFailures;
			size_t        differing = 0;
			std::uint64_t sum       = 1469598103934665603ull;
			for( size_t i = 0; i < h.pixels.size(); i += 4 )
			{
				bool differs = false;
				for( int k = 0; k < 4; ++k )
				{
					const float v = h.pixels[ i + k ];
					sum = ( sum ^ static_cast< std::uint64_t >( std::lround( std::min( std::max( v, 0.0f ), 1.0f ) * 255.0f ) ) ) * 1099511628211ull;
					if( k < 3 && i + k < h.inputReadback.size() && std::fabs( v - h.inputReadback[ i + k ] ) > 0.5f / 255.0f )
						differs = true;
				}
				if( differs )
					++differing;
			}
			allChecksums = ( allChecksums ^ sum ) * 1099511628211ull;
			std::printf( "  %4dx%-4d %-22s %6.3f %6.3f %6.3f %6.3f | %6.3f %6.3f | %zu px differ, out %016llx\n", z.w, z.h, c.name,
			             pass[ 0 ], pass[ 1 ], pass[ 2 ], pass[ 3 ], t, Quantile( total, 0.5 ), differing, static_cast< unsigned long long >( sum ) );
			CHECK( t < budgetMs );
			CHECK( processFailures == 0 );
			if( c.amount > 0.0f )
			{
				CHECK( !total.empty() && Quantile( total, 0.5 ) > 0.0 );
				CHECK( differing > 0 );
			}
			else
				CHECK( differing == 0 );// Amount 0, no smear: the input, untouched
		}
		CHECK( !h.glError );
	}
	std::printf( "  output checksum over all timing cases: %016llx (compare A/B builds with DISPLACE_TIMING_ONLY=1)\n",
	             static_cast< unsigned long long >( allChecksums ) );
}

int main()
{
	FFGLLog::SetLogCallback( CaptureLog );
	TestMath();
	if( !MakeContext() )
	{
		std::printf( "FAIL could not create a GL context\n" );
		return 1;
	}
	if( std::getenv( "DISPLACE_TIMING_ONLY" ) )// A/B timing runs: skip the checks
	{
		Timing();
		std::printf( "Displace timing: %d failure(s)\n", failures );
		return failures == 0 ? 0 : 1;
	}
	TestParameters();
	TestNoise();
	TestLuma();
	TestSmear();
	TestEightBit();
	TestBpmLog();
	Snapshots();
	Timing();
	std::printf( "Displace tests: %d checks, %d failure(s)\n", checks, failures );
	return failures == 0 ? 0 : 1;
}
