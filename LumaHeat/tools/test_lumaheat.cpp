// Tests for P6 Overlay Heat, no Resolume and no window:
//
//   1. HeatMath, the CPU decisions (palettes, levels, decay per frame, units,
//      BPM, reset).
//   2. The REAL LumaHeatPlugin class with its real shaders, run offscreen in a
//      CGL context the way Arena runs it: a host FBO bound, a padded input
//      texture whose padding is magenta (a read past the picture shows), time
//      driven by hand, ProcessOpenGL once per frame.
//   3. GPU time at 1920x1080.
//
// Writes PNG snapshots to build/tests/: every palette as a strip, and a
// non-symmetric test picture through the default look. Run via
// tools/run_tests.sh.
#include "HeatMath.h"
#include "LumaHeatPlugin.h"

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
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

// Parameter indices, as the panel shows them.
enum : unsigned int
{
	P_PALETTE = 0,
	P_LOW,
	P_HIGH,
	P_GAMMA,
	P_BLUR,
	P_NOISE,
	P_MOTION,
	P_DECAY,
	P_UNIT,
	P_MIX
};

// Relative luminance of an sRGB colour, 0..1 (for "does it get brighter").
static double Luminance( const float rgb[ 3 ] )
{
	auto lin = []( double c ) {
		c /= 255.0;
		return c <= 0.04045 ? c / 12.92 : std::pow( ( c + 0.055 ) / 1.055, 2.4 );
	};
	return 0.2126 * lin( rgb[ 0 ] ) + 0.7152 * lin( rgb[ 1 ] ) + 0.0722 * lin( rgb[ 2 ] );
}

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
// 1. HeatMath
// ---------------------------------------------------------------------------
static void TestMath()
{
	using namespace heatmath;

	// -- Palette list: count, names in option order, well-formed stops --
	CHECK( PaletteCount() == 10 );
	CHECK( std::string( PaletteName( kIronbow ) ) == "Ironbow" );
	CHECK( std::string( PaletteName( kRainbowHC ) ) == "Rainbow HC" );
	CHECK( std::string( PaletteName( kBlackHot ) ) == "Black Hot" );
	CHECK( std::string( PaletteName( kMagma ) ) == "Magma" );
	CHECK( std::string( PaletteName( 99 ) ) == "Ironbow" );
	for( const PaletteDef& def : Palettes() )
	{
		bool sorted = def.stops.size() >= 2 && def.stops.front().position == 0.0f && def.stops.back().position == 1.0f;
		for( size_t i = 1; i < def.stops.size(); ++i )
			sorted = sorted && def.stops[ i ].position > def.stops[ i - 1 ].position;
		CHECK( sorted );
	}

	// -- The measured end colours survive (FLIR iron: #000013 .. #FFFFFB;
	//    matplotlib inferno: (0.001462, 0.000466, 0.013866) .. (0.988362, 0.998364, 0.644924)) --
	float c[ 3 ];
	EvaluatePalette( kIronbow, 0.0f, c );
	CHECK( c[ 0 ] == 0.0f && c[ 1 ] == 0.0f && c[ 2 ] == 19.0f );
	EvaluatePalette( kIronbow, 1.0f, c );
	CHECK( c[ 0 ] == 255.0f && c[ 1 ] == 255.0f && c[ 2 ] == 251.0f );
	EvaluatePalette( kInferno, 1.0f, c );
	CHECK_NEAR( c[ 0 ], 252.0, 0.6 );
	CHECK_NEAR( c[ 1 ], 255.0, 0.6 );
	CHECK_NEAR( c[ 2 ], 164.0, 0.6 );
	// Ironbow in the middle is FLIR's red-orange: row 216 of the 432-row table
	// is #E74813. Allow the stop reduction's 0.75 + resampling.
	EvaluatePalette( kIronbow, 216.0f / 431.0f, c );
	CHECK_NEAR( c[ 0 ], 0xE7, 1.5 );
	CHECK_NEAR( c[ 1 ], 0x48, 1.5 );
	CHECK_NEAR( c[ 2 ], 0x13, 1.5 );
	// t is clamped, NaN is cold.
	float lo[ 3 ], hi[ 3 ];
	EvaluatePalette( kIronbow, -3.0f, lo );
	EvaluatePalette( kIronbow, NAN, c );
	CHECK( lo[ 2 ] == 19.0f && c[ 2 ] == 19.0f );
	EvaluatePalette( kIronbow, 7.0f, hi );
	CHECK( hi[ 2 ] == 251.0f );

	// -- Palettes that are meant to brighten with heat do, step by step --
	for( int p : { kIronbow, kWhiteHot, kGlowbow, kInferno, kMagma, kArctic, kLava } )
	{
		double prev = -1.0, worstDrop = 0.0;
		for( int i = 0; i <= 255; ++i )
		{
			EvaluatePalette( p, i / 255.0f, c );
			const double y = Luminance( c );
			worstDrop      = std::max( worstDrop, prev - y );
			prev           = y;
		}
		// Measured tables carry rounding wiggles of a few 1e-3.
		if( worstDrop > 0.01 )
			std::printf( "  palette %s: luminance drops by %.4f somewhere\n", PaletteName( p ), worstDrop );
		CHECK( worstDrop <= 0.01 );
	}

	// -- Black Hot is White Hot inverted, exactly --
	bool inverted = true;
	for( int i = 0; i <= 255; ++i )
	{
		float w[ 3 ], b[ 3 ];
		EvaluatePalette( kWhiteHot, i / 255.0f, w );
		EvaluatePalette( kBlackHot, i / 255.0f, b );
		for( int k = 0; k < 3; ++k )
			inverted = inverted && std::fabs( w[ k ] + b[ k ] - 255.0f ) < 1e-3f;
	}
	CHECK( inverted );
	// White Hot is the luminance itself, not an OKLab-curved grey.
	EvaluatePalette( kWhiteHot, 0.5f, c );
	CHECK_NEAR( c[ 0 ], 127.5, 1e-3 );

	// -- OKLab palettes hit their own stops and stay in gamut --
	EvaluatePalette( kArctic, 0.0f, c );
	CHECK_NEAR( c[ 2 ], 0x12, 0.01 );
	EvaluatePalette( kArctic, 1.0f, c );
	CHECK_NEAR( c[ 0 ], 0xFF, 0.01 );
	CHECK_NEAR( c[ 2 ], 0xD4, 0.01 );

	// -- The texture: one row per palette, texel 0 / 255 = t 0 / 1 --
	const std::vector< std::uint8_t > tex = BuildPaletteTexture();
	CHECK( tex.size() == static_cast< size_t >( kPaletteWidth * PaletteCount() * 4 ) );
	CHECK( tex[ 0 ] == 0 && tex[ 1 ] == 0 && tex[ 2 ] == 19 && tex[ 3 ] == 255 );
	const size_t lastIron = ( kPaletteWidth - 1 ) * 4;
	CHECK( tex[ lastIron ] == 255 && tex[ lastIron + 2 ] == 251 );
	const size_t blackHot0 = static_cast< size_t >( kBlackHot ) * kPaletteWidth * 4;
	CHECK( tex[ blackHot0 ] == 255 && tex[ blackHot0 + kPaletteWidth * 4 - 4 ] == 0 );

	// -- Levels --
	CHECK_NEAR( HeatFromLuma( 0.5f, 0.0f, 1.0f, 1.0f ), 0.5, 1e-6 );
	CHECK_NEAR( HeatFromLuma( 0.2f, 0.2f, 0.8f, 1.0f ), 0.0, 1e-6 );
	CHECK_NEAR( HeatFromLuma( 0.8f, 0.2f, 0.8f, 1.0f ), 1.0, 1e-6 );
	CHECK_NEAR( HeatFromLuma( 0.5f, 0.2f, 0.8f, 1.0f ), 0.5, 1e-6 );
	CHECK_NEAR( HeatFromLuma( 0.1f, 0.2f, 0.8f, 1.0f ), 0.0, 1e-6 );// below Low: coldest
	CHECK_NEAR( HeatFromLuma( 0.95f, 0.2f, 0.8f, 1.0f ), 1.0, 1e-6 );// above High: hottest
	CHECK_NEAR( HeatFromLuma( 0.25f, 0.0f, 1.0f, 0.5f ), 0.0625, 1e-6 );// gamma < 1 darkens: t^2
	CHECK_NEAR( HeatFromLuma( 0.25f, 0.0f, 1.0f, 1.5f ), std::pow( 0.25, 1.0 / 1.5 ), 1e-6 );
	CHECK_NEAR( HeatFromLuma( 0.2f, 0.8f, 0.2f, 1.0f ), 1.0, 1e-6 );// High < Low inverts
	CHECK_NEAR( HeatFromLuma( 0.49f, 0.5f, 0.5f, 1.0f ), 0.0, 1e-6 );// High == Low: threshold
	CHECK_NEAR( HeatFromLuma( 0.51f, 0.5f, 0.5f, 1.0f ), 1.0, 1e-6 );

	// -- Time (DiffMath's tests, on the copy) --
	CHECK( UnitFromIndex( 0 ) == Unit::Frames );
	CHECK( UnitFromIndex( 1 ) == Unit::Seconds );
	CHECK( UnitFromIndex( 2 ) == Unit::Beats );
	CHECK( UnitFromIndex( 7 ) == Unit::Seconds );
	CHECK( std::string( UnitLabel( Unit::Beats ) ) == "beats" );
	CHECK( SanitizeBpm( 128.0f ) == 128.0f );
	CHECK( SanitizeBpm( 0.0f ) == kDefaultBpm );
	CHECK( SanitizeBpm( NAN ) == kDefaultBpm );
	CHECK( SanitizeBpm( 5000.0f ) == kMaxBpm );
	CHECK( DecayFactor( 0.0, Unit::Seconds, 1.0 / 60.0, 120.0f ) == 0.0 );
	for( double fps : { 24.0, 30.0, 60.0, 144.0 } )
	{
		const int n    = static_cast< int >( std::lround( 2.0 * fps ) );
		double    left = 1.0;
		for( int i = 0; i < n; ++i )
			left *= DecayFactor( 2.0, Unit::Seconds, 1.0 / fps, 120.0f );
		CHECK_NEAR( left, kFadeFloor, 1e-9 );
	}
	CHECK_NEAR( DecayFactor( 4.0, Unit::Beats, 0.1, 120.0f ), DecayFactor( 2.0, Unit::Seconds, 0.1, 0.0f ), 1e-12 );
	CHECK_NEAR( DecayFactor( 4.0, Unit::Beats, 0.1, NAN ), DecayFactor( 4.0, Unit::Beats, 0.1, 120.0f ), 1e-12 );
	CHECK( ClampFrameSeconds( 1.0, 3.0 ) == kMaxFrameSeconds );
	CHECK( ShouldReset( -1.0, 0.0 ) );
	CHECK( !ShouldReset( 1.0, 1.016 ) );
	CHECK( ShouldReset( 1.0, 1.0 + kResetGapSeconds + 0.01 ) );
}

// ---------------------------------------------------------------------------
// 2. The plugin, offscreen
// ---------------------------------------------------------------------------
namespace
{
struct Rgba
{
	float r, g, b, a;
};

struct Picture
{
	int                 w, h;
	std::vector< Rgba > px;
	Picture( int width, int height, Rgba fill = { 0.3f, 0.3f, 0.3f, 1.0f } ) :
		w( width ), h( height ), px( width * height, fill )
	{
	}
	void Rect( int x0, int y0, int rw, int rh, Rgba c )
	{
		for( int y = y0; y < y0 + rh; ++y )
			for( int x = x0; x < x0 + rw; ++x )
				if( x >= 0 && y >= 0 && x < w && y < h )
					px[ y * w + x ] = c;
	}
	// A horizontal grey ramp: column x has value x / (w - 1).
	static Picture Ramp( int width, int height )
	{
		Picture p( width, height );
		for( int y = 0; y < height; ++y )
			for( int x = 0; x < width; ++x )
			{
				const float v       = static_cast< float >( x ) / ( width - 1 );
				p.px[ y * width + x ] = { v, v, v, 1.0f };
			}
		return p;
	}
};

// Writes a PNG with stored (uncompressed) deflate blocks: stdlib only.
// `rgba` rows are bottom-up (GL order).
void WritePng( const std::string& path, const std::vector< std::uint8_t >& rgba, int w, int h )
{
	std::vector< std::uint8_t > raw;
	for( int y = h - 1; y >= 0; --y )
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
	Harness( int width, int height, int hwWidth, int hwHeight ) :
		W( width ), H( height ), HW( hwWidth ), HH( hwHeight )
	{
	}
	~Harness()
	{
		if( !ctx )
			return;
		CGLSetCurrentContext( ctx );
		plugin.DeInitGL();
		glDeleteTextures( 1, &inputTex );
		glDeleteTextures( 1, &outTex );
		glDeleteFramebuffers( 1, &hostFbo );
		CGLSetCurrentContext( nullptr );
		CGLDestroyContext( ctx );
	}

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

		// The padded hardware texture, filled with magenta: any read past the
		// picture shows up as colour where a grey picture has none.
		std::vector< std::uint8_t > magenta( HW * HH * 4 );
		for( int i = 0; i < HW * HH; ++i )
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
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, HW, HH, 0, GL_RGBA, GL_UNSIGNED_BYTE, magenta.data() );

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
		FFGLViewportStruct vp = { 0, 0, static_cast< GLuint >( W ), static_cast< GLuint >( H ) };
		return plugin.InitGL( &vp ) == FF_SUCCESS;
	}

	void Upload( const Picture& p )
	{
		// Picture rows are top-down, GL rows bottom-up.
		inputBytes.assign( W * H * 4, 0 );
		for( int i = 0; i < W * H; ++i )
		{
			const Rgba& c          = p.px[ ( H - 1 - i / W ) * W + i % W ];
			inputBytes[ i * 4 + 0 ] = std::uint8_t( std::lround( c.r * c.a * 255.0f ) );// premultiplied, like Arena
			inputBytes[ i * 4 + 1 ] = std::uint8_t( std::lround( c.g * c.a * 255.0f ) );
			inputBytes[ i * 4 + 2 ] = std::uint8_t( std::lround( c.b * c.a * 255.0f ) );
			inputBytes[ i * 4 + 3 ] = std::uint8_t( std::lround( c.a * 255.0f ) );
		}
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, inputBytes.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
	}

	// One host frame: advance time, bind the host FBO, call ProcessOpenGL.
	bool Frame( const Picture& p, double dt, bool upload = true, bool readBack = true )
	{
		now += dt;
		if( upload )
			Upload( p );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, W, H );
		glClearColor( 0, 1, 0, 1 );// green: anything not drawn shows up
		glClear( GL_COLOR_BUFFER_BIT );

		FFGLTextureStruct   tex  = { static_cast< GLuint >( W ), static_cast< GLuint >( H ), static_cast< GLuint >( HW ), static_cast< GLuint >( HH ), inputTex };
		FFGLTextureStruct*  list = &tex;
		ProcessOpenGLStruct gl   = { 1, &list, hostFbo };
		const bool          ok   = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS;

		GLint fbo = -1, vpNow[ 4 ] = {};
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &fbo );
		glGetIntegerv( GL_VIEWPORT, vpNow );
		hostStateKept = hostStateKept && fbo == static_cast< GLint >( hostFbo ) && vpNow[ 2 ] == W && vpNow[ 3 ] == H;
		glError       = glError || glGetError() != GL_NO_ERROR;

		if( readBack )
		{
			pixels.assign( W * H * 4, 0 );
			glReadPixels( 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
		}
		return ok;
	}

	// Picture coordinates are top-down (y = 0 at the top), GL rows bottom-up.
	float At( int x, int y, int channel ) const
	{
		return pixels[ ( ( H - 1 - y ) * W + x ) * 4 + channel ] / 255.0f;
	}
	void Save( const std::string& name ) const
	{
		WritePng( std::string( TEST_OUT_DIR ) + "/" + name, pixels, W, H );
	}
	void Set( unsigned int index, float value )
	{
		plugin.SetFloatParameter( index, value );
	}
	// A clean, deterministic look for numeric checks.
	void Plain( int palette )
	{
		Set( P_PALETTE, static_cast< float >( palette ) );
		Set( P_LOW, 0.0f );
		Set( P_HIGH, 1.0f );
		Set( P_GAMMA, 1.0f );
		Set( P_BLUR, 0.0f );
		Set( P_NOISE, 0.0f );
		Set( P_MOTION, 0.0f );
		Set( P_MIX, 100.0f );
	}

	const int                   W, H, HW, HH;
	LumaHeatPlugin              plugin;
	std::vector< std::uint8_t > pixels;
	std::vector< std::uint8_t > inputBytes;// the last upload, GL order
	double                      now           = 100.0;
	bool                        hostStateKept = true;
	bool                        glError       = false;
	CGLContextObj               ctx           = nullptr;
	GLuint                      inputTex = 0, outTex = 0, hostFbo = 0;
};

// What the plugin should output for 8-bit grey `v` (0..255) on a ramp.
void Expected( int palette, int v, float low, float high, float gamma, float out[ 3 ] )
{
	heatmath::EvaluatePalette( palette, heatmath::HeatFromLuma( v / 255.0f, low, high, gamma ), out );
}
}// namespace

static void TestPlugin()
{
	constexpr int kW = 160, kH = 90;
	Harness       h( kW, kH, 256, 128 );
	if( !h.Init() )
	{
		std::printf( "FAIL could not create a GL context / init the plugin\n" );
		++failures;
		return;
	}
	const double dt = 1.0 / 60.0;

	// -- Defaults are what the panel says --
	CHECK_NEAR( h.plugin.GetFloatParameter( P_PALETTE ), 0.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_LOW ), 0.05, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_HIGH ), 0.95, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_GAMMA ), 1.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_BLUR ), 4.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_NOISE ), 10.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MOTION ), 0.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_DECAY ), 1.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_UNIT ), 1.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MIX ), 100.0, 1e-6 );

	// -- Setters clamp, never fail --
	CHECK( h.plugin.SetFloatParameter( P_PALETTE, 42.0f ) == FF_SUCCESS );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_PALETTE ), heatmath::PaletteCount() - 1, 1e-6 );
	CHECK( h.plugin.SetFloatParameter( P_GAMMA, NAN ) == FF_SUCCESS );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_GAMMA ), 0.25, 1e-6 );
	CHECK( h.plugin.SetFloatParameter( P_BLUR, 1000.0f ) == FF_SUCCESS );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_BLUR ), 32.0, 1e-6 );
	CHECK( h.plugin.SetFloatParameter( 77, 1.0f ) == FF_SUCCESS );
	CHECK( h.plugin.SetTextParameter( 3, "x" ) == FF_SUCCESS );

	// -- A grey ramp through every palette matches the CPU's palette(levels(x)),
	//    end to end: luma, the (zero) blur, levels, the lookup texture --
	const Picture ramp = Picture::Ramp( kW, kH );
	for( int p = 0; p < heatmath::PaletteCount(); ++p )
	{
		h.Plain( p );
		CHECK( h.Frame( ramp, dt ) );
		float worst = 0.0f;
		for( int x = 0; x < kW; x += 3 )
		{
			const int v = h.inputBytes[ ( ( kH - 1 - 45 ) * kW + x ) * 4 ];
			float     e[ 3 ];
			Expected( p, v, 0.0f, 1.0f, 1.0f, e );
			for( int k = 0; k < 3; ++k )
				worst = std::max( worst, std::fabs( h.At( x, 45, k ) * 255.0f - e[ k ] ) );
		}
		// Half-float luma + linear filtering between 256 texels: a couple of
		// 8-bit steps where a palette is steep (Rainbow HC), well under one
		// palette texel's worth of colour change.
		if( worst > 4.0f )
			std::printf( "  palette %s: worst ramp error %.2f / 255\n", heatmath::PaletteName( p ), worst );
		CHECK( worst <= 4.0f );
		// The palette's own end colours at the ramp's ends.
		float e0[ 3 ], e1[ 3 ];
		heatmath::EvaluatePalette( p, 0.0f, e0 );
		heatmath::EvaluatePalette( p, 1.0f, e1 );
		CHECK_NEAR( h.At( 0, 45, 0 ) * 255.0, e0[ 0 ], 1.01 );
		CHECK_NEAR( h.At( 0, 45, 2 ) * 255.0, e0[ 2 ], 1.01 );
		CHECK_NEAR( h.At( kW - 1, 45, 0 ) * 255.0, e1[ 0 ], 1.01 );
		CHECK_NEAR( h.At( kW - 1, 45, 2 ) * 255.0, e1[ 2 ], 1.01 );
	}

	// -- White Hot is the luminance itself; monotonic along the ramp --
	h.Plain( heatmath::kWhiteHot );
	h.Frame( ramp, dt );
	std::vector< float > white( kW );
	bool                 monotonic = true;
	for( int x = 0; x < kW; ++x )
	{
		white[ x ] = h.At( x, 45, 1 );
		monotonic  = monotonic && ( x == 0 || white[ x ] >= white[ x - 1 ] );
	}
	CHECK( monotonic );
	CHECK_NEAR( white[ 80 ], 80.0 / 159.0, 1.5 / 255.0 );
	// Ironbow, too, gets brighter all the way along.
	h.Plain( heatmath::kIronbow );
	h.Frame( ramp, dt );
	{
		double prev = -1.0, drop = 0.0;
		for( int x = 0; x < kW; ++x )
		{
			const float rgb[ 3 ] = { h.At( x, 45, 0 ) * 255.0f, h.At( x, 45, 1 ) * 255.0f, h.At( x, 45, 2 ) * 255.0f };
			const double y       = Luminance( rgb );
			drop                 = std::max( drop, prev - y );
			prev                 = y;
		}
		CHECK( drop <= 0.01 );
	}

	// -- Black Hot is White Hot inverted, on screen --
	h.Plain( heatmath::kBlackHot );
	h.Frame( ramp, dt );
	{
		float worst = 0.0f;
		for( int x = 0; x < kW; ++x )
			worst = std::max( worst, std::fabs( h.At( x, 45, 1 ) + white[ x ] - 1.0f ) );
		CHECK( worst <= 1.01f / 255.0f );
	}

	// -- Low / High / Gamma move the mapping as documented --
	h.Plain( heatmath::kWhiteHot );
	h.Set( P_LOW, 0.25f );
	h.Set( P_HIGH, 0.75f );
	h.Frame( ramp, dt );
	CHECK( h.At( 20, 45, 0 ) < 0.5f / 255.0f );     // x 20 -> 0.126: below Low, coldest
	CHECK( h.At( 150, 45, 0 ) > 254.5f / 255.0f );  // x 150 -> 0.943: above High, hottest
	CHECK_NEAR( h.At( 80, 45, 0 ), ( 80.0 / 159.0 - 0.25 ) / 0.5, 2.0 / 255.0 );
	h.Set( P_LOW, 0.75f );// High below Low: inverted
	h.Set( P_HIGH, 0.25f );
	h.Frame( ramp, dt );
	CHECK( h.At( 20, 45, 0 ) > 254.5f / 255.0f );
	CHECK( h.At( 150, 45, 0 ) < 0.5f / 255.0f );
	h.Set( P_LOW, 0.0f );
	h.Set( P_HIGH, 1.0f );
	h.Set( P_GAMMA, 0.5f );// t^2
	h.Frame( ramp, dt );
	CHECK_NEAR( h.At( 80, 45, 0 ), std::pow( 80.0 / 159.0, 2.0 ), 2.0 / 255.0 );
	h.Set( P_GAMMA, 1.5f );// t^(1/1.5)
	h.Frame( ramp, dt );
	CHECK_NEAR( h.At( 80, 45, 0 ), std::pow( 80.0 / 159.0, 1.0 / 1.5 ), 2.0 / 255.0 );

	// -- Luminance from the un-premultiplied colour; alpha kept --
	h.Plain( heatmath::kWhiteHot );
	Picture half( kW, kH, { 0.6f, 0.6f, 0.6f, 0.5f } );
	h.Frame( half, dt );
	CHECK_NEAR( h.At( 80, 45, 3 ), 0.5, 1.0 / 255.0 );        // alpha kept
	CHECK_NEAR( h.At( 80, 45, 0 ), 0.6 * 0.5, 1.5 / 255.0 ); // grey 0.6 premultiplied by 0.5
	// Pure colour: Rec. 709 luma of red is 0.2126.
	h.Frame( Picture( kW, kH, { 1.0f, 0.0f, 0.0f, 1.0f } ), dt );
	CHECK_NEAR( h.At( 80, 45, 1 ), 0.2126, 1.5 / 255.0 );
	CHECK_NEAR( h.At( 80, 45, 3 ), 1.0, 0.5 / 255.0 );

	// -- Blur 0 is sharp; Blur softens; the padding never leaks in --
	Picture edge( kW, kH, { 0.0f, 0.0f, 0.0f, 1.0f } );
	edge.Rect( 80, 0, 80, kH, { 1.0f, 1.0f, 1.0f, 1.0f } );
	h.Frame( edge, dt );
	CHECK( h.At( 79, 45, 0 ) < 0.5f / 255.0f );
	CHECK( h.At( 80, 45, 0 ) > 254.5f / 255.0f );
	h.Set( P_BLUR, 8.0f );
	h.Frame( edge, dt );
	CHECK( h.At( 79, 45, 0 ) > 0.3f && h.At( 79, 45, 0 ) < 0.7f );
	CHECK( h.At( 60, 45, 0 ) < 0.5f / 255.0f );// beyond the 8 px radius: untouched
	h.Set( P_BLUR, 32.0f );
	h.Frame( Picture( kW, kH, { 0.5f, 0.5f, 0.5f, 1.0f } ), dt );
	{
		// A flat grey with the widest blur: every pixel, corners included, is
		// still that grey and still grey (no magenta from the padding).
		float worst = 0.0f;
		for( int y : { 0, 1, kH / 2, kH - 2, kH - 1 } )
			for( int x : { 0, 1, kW / 2, kW - 2, kW - 1 } )
				for( int k = 0; k < 3; ++k )
					worst = std::max( worst, std::fabs( h.At( x, y, k ) - 128.0f / 255.0f ) );
		CHECK( worst <= 1.5f / 255.0f );
	}
	// A white logo on transparency: blurring premultiplied luminance with its
	// alpha keeps the logo white to its edge instead of a dark halo.
	{
		Picture logo( kW, kH, { 0.0f, 0.0f, 0.0f, 0.0f } );
		logo.Rect( 40, 20, 80, 50, { 1.0f, 1.0f, 1.0f, 1.0f } );
		h.Set( P_BLUR, 8.0f );
		h.Frame( logo, dt );
		CHECK_NEAR( h.At( 40, 45, 3 ), 1.0, 0.5 / 255.0 );// alpha is the input's, sharp
		CHECK( h.At( 40, 45, 0 ) > 0.97f );                 // still white at the very edge
		CHECK( h.At( 39, 45, 3 ) < 0.5f / 255.0f );        // outside stays transparent
		CHECK( h.At( 39, 45, 0 ) < 0.5f / 255.0f );        // and premultiplied
	}

	// -- Noise 0 is deterministic; Noise moves pixels frame to frame but not the average --
	h.Plain( heatmath::kWhiteHot );
	h.Frame( ramp, dt );
	const std::vector< std::uint8_t > first = h.pixels;
	h.Frame( ramp, dt );
	CHECK( h.pixels == first );
	h.Set( P_NOISE, 100.0f );
	h.Frame( ramp, dt );
	const std::vector< std::uint8_t > noisy1 = h.pixels;
	h.Frame( ramp, dt );
	CHECK( h.pixels != noisy1 );
	{
		double sumClean = 0.0, sumNoisy = 0.0, maxDev = 0.0;
		for( int y = 0; y < kH; ++y )
			for( int x = 40; x < 120; ++x )// away from the clamped ends
			{
				const size_t i = ( ( kH - 1 - y ) * kW + x ) * 4;
				sumClean += first[ i ];
				sumNoisy += h.pixels[ i ];
				maxDev = std::max( maxDev, std::fabs( double( h.pixels[ i ] ) - first[ i ] ) );
			}
		const double n = kH * 80.0;
		CHECK_NEAR( sumNoisy / n, sumClean / n, 4.0 );// grain is zero-mean (the static column part averages over only 80 columns)
		CHECK( maxDev > 5.0 );                       // and visible
		CHECK( maxDev <= 0.15 * 1.15 * 255.0 + 1.0 );// never past its documented amplitude
	}
	h.Set( P_NOISE, 0.0f );

	// -- Motion: a moved square heats up, then cools over Heat Decay --
	h.Plain( heatmath::kWhiteHot );
	h.Set( P_MOTION, 100.0f );
	h.Set( P_DECAY, 0.5f );
	h.Set( P_UNIT, 1.0f );
	auto squareAt = [ & ]( int x ) {
		Picture p( kW, kH, { 0.3f, 0.3f, 0.3f, 1.0f } );
		p.Rect( x, 30, 20, 20, { 0.6f, 0.6f, 0.6f, 1.0f } );
		return p;
	};
	for( int i = 0; i < 60; ++i )// a second: whatever the earlier tests left has cooled
		h.Frame( squareAt( 20 ), dt );
	CHECK_NEAR( h.At( 30, 40, 0 ), 0.6, 1.5 / 255.0 );// still: no heat
	CHECK_NEAR( h.At( 100, 40, 0 ), 0.3, 1.5 / 255.0 );
	h.Frame( squareAt( 60 ), dt );
	h.Save( "motion_1_moved.png" );
	CHECK( h.At( 70, 40, 0 ) > 0.99f );               // new place: 0.6 + full heat
	CHECK( h.At( 30, 40, 0 ) > 0.99f );               // old place: 0.3 + full heat
	CHECK_NEAR( h.At( 120, 40, 0 ), 0.3, 1.5 / 255.0 );// nothing moved here
	int frames = 0;
	for( ; frames < 15; ++frames )// 0.25 s parked: heat at 10 %
		h.Frame( squareAt( 60 ), dt );
	CHECK_NEAR( h.At( 30, 40, 0 ), 0.3 + 0.1, 0.012 );
	for( ; frames < 30; ++frames )// 0.5 s: 1 %
		h.Frame( squareAt( 60 ), dt );
	CHECK_NEAR( h.At( 30, 40, 0 ), 0.3 + 0.01, 0.008 );
	h.Save( "motion_2_cooled.png" );
	// The same Heat Decay at 30 fps is the same in time.
	h.Frame( squareAt( 20 ), 1.0 / 30.0 );
	for( int i = 0; i < 8; ++i )// 0.267 s
		h.Frame( squareAt( 20 ), 1.0 / 30.0 );
	CHECK_NEAR( h.At( 70, 40, 0 ), 0.3 + std::pow( 0.01, 0.2667 / 0.5 ), 0.015 );
	// Beats: 1 beat at 60 BPM = 1 s; 0.5 s in, 10 %.
	h.Set( P_UNIT, 2.0f );
	h.Set( P_DECAY, 1.0f );
	h.plugin.SetBeatInfo( 60.0f, 0.0f );
	h.Frame( squareAt( 60 ), dt );
	for( int i = 0; i < 30; ++i )
		h.Frame( squareAt( 60 ), dt );
	CHECK_NEAR( h.At( 30, 40, 0 ), 0.3 + 0.1, 0.015 );
	h.plugin.SetBeatInfo( 120.0f, 0.0f );
	h.Set( P_UNIT, 1.0f );
	h.Set( P_DECAY, 0.5f );
	// Half the Motion amount: half the heat.
	h.Set( P_MOTION, 50.0f );
	h.Frame( squareAt( 20 ), dt );
	CHECK_NEAR( h.At( 70, 40, 0 ), 0.3 + 0.5, 2.0 / 255.0 );
	// A gap (layer stopped): the stale frame is not movement.
	h.Set( P_MOTION, 100.0f );
	h.Frame( squareAt( 100 ), 2.0 );
	CHECK_NEAR( h.At( 30, 40, 0 ), 0.3, 1.5 / 255.0 );
	CHECK_NEAR( h.At( 110, 40, 0 ), 0.6, 1.5 / 255.0 );
	// Motion 0: moving does nothing.
	h.Set( P_MOTION, 0.0f );
	h.Frame( squareAt( 20 ), dt );
	CHECK_NEAR( h.At( 110, 40, 0 ), 0.3, 1.5 / 255.0 );
	// Turned back up later: starts cold, not with heat left from before.
	h.Frame( squareAt( 20 ), dt );
	h.Set( P_MOTION, 100.0f );
	h.Frame( squareAt( 20 ), dt );
	CHECK_NEAR( h.At( 110, 40, 0 ), 0.3, 1.5 / 255.0 );
	CHECK_NEAR( h.At( 30, 40, 0 ), 0.6, 1.5 / 255.0 );
	// Mix 0 ustavi vse delo, tudi gibanje: premik med Mix 0 ne pusti toplote,
	// in ko se Mix vrne, toplota začne na novo (prva sličica ne primerja s
	// sličico izpred Mix 0, zato tudi tam nič ne "se premakne").
	for( int i = 0; i < 60; ++i )
		h.Frame( squareAt( 20 ), dt );
	h.Set( P_MIX, 0.0f );
	h.Frame( squareAt( 60 ), dt );
	h.Frame( squareAt( 60 ), dt );
	h.Set( P_MIX, 100.0f );
	h.Frame( squareAt( 60 ), dt );
	CHECK_NEAR( h.At( 30, 40, 0 ), 0.3, 1.5 / 255.0 );// staro mesto: brez toplote
	CHECK_NEAR( h.At( 70, 40, 0 ), 0.6, 1.5 / 255.0 );// novo mesto: brez toplote
	h.Frame( squareAt( 20 ), dt );// premik po vrnitvi pa spet greje
	CHECK( h.At( 30, 40, 0 ) > 0.99f );
	// The same at the default Blur, where the luminance work runs at half
	// resolution: still the same picture after a second, heat where it moved.
	h.Set( P_BLUR, 4.0f );
	for( int i = 0; i < 60; ++i )
		h.Frame( squareAt( 20 ), dt );
	CHECK_NEAR( h.At( 30, 40, 0 ), 0.6, 2.0 / 255.0 );
	CHECK_NEAR( h.At( 120, 40, 0 ), 0.3, 2.0 / 255.0 );
	h.Frame( squareAt( 60 ), dt );
	CHECK( h.At( 30, 40, 0 ) > 0.95f );
	CHECK( h.At( 70, 40, 0 ) > 0.95f );
	CHECK_NEAR( h.At( 120, 40, 0 ), 0.3, 2.0 / 255.0 );
	h.Set( P_BLUR, 0.0f );
	h.Set( P_MOTION, 0.0f );

	// -- Mix 0 is the untouched input, bit for bit --
	h.Set( P_PALETTE, 0.0f );
	h.Set( P_BLUR, 4.0f );
	h.Set( P_NOISE, 30.0f );
	h.Set( P_MIX, 0.0f );
	{
		Picture mixed = squareAt( 50 );
		mixed.Rect( 0, 0, 30, 20, { 0.9f, 0.2f, 0.1f, 0.5f } );
		h.Frame( mixed, dt );
		bool same = true;
		for( int i = 0; i < kW * kH * 4; ++i )
			same = same && h.pixels[ i ] == h.inputBytes[ i ];
		CHECK( same );
	}
	h.Set( P_MIX, 100.0f );

	// -- Host state, GL errors --
	CHECK( h.hostStateKept );
	CHECK( !h.glError );
}

// Every palette as a horizontal ramp, stacked top to bottom in option order.
// BPM ne sme tiho ostati na privzetih 120: plugin enkrat zapiše, če Beats teče
// brez SetBeatInfo, in enkrat, ko prava vrednost pride.
static void TestBpmLog()
{
	Harness h( 160, 90, 256, 128 );
	if( !h.Init() )
	{
		std::printf( "FAIL could not init the plugin (BPM log)\n" );
		++failures;
		return;
	}
	Logs().clear();
	const Picture still( 160, 90 );
	h.Frame( still, 1.0 / 60.0, true, false );
	CHECK( !Logged( "has sent no BPM" ) );// Seconds: no reason to complain
	h.Set( P_UNIT, 2.0f );
	for( int i = 0; i < 130; ++i )
		h.Frame( still, 1.0 / 60.0, false, false );
	CHECK( Logged( "Unit is Beats but the host has sent no BPM" ) );
	CHECK( !Logged( "from the host (used as" ) );
	h.plugin.SetBeatInfo( 128.0f, 0.0f );
	h.Frame( still, 1.0 / 60.0, false, false );
	CHECK( Logged( "bpm 128.00 from the host (used as 128.0)" ) );
}

static void PaletteStrips()
{
	constexpr int kW = 512, kRow = 28, kGap = 4;
	Harness       h( kW, kRow, 512, 32 );
	if( !h.Init() )
	{
		++failures;
		return;
	}
	const int                   n = heatmath::PaletteCount();
	const int                   H = n * ( kRow + kGap );
	std::vector< std::uint8_t > sheet( kW * H * 4, 40 );
	for( int p = 0; p < n; ++p )
	{
		h.Plain( p );
		CHECK( h.Frame( Picture::Ramp( kW, kRow ), 1.0 / 60.0 ) );
		// GL rows are bottom-up: palette 0 goes at the top of the image.
		const int top = H - ( p + 1 ) * ( kRow + kGap ) + kGap;
		for( int y = 0; y < kRow; ++y )
			std::copy( h.pixels.begin() + y * kW * 4, h.pixels.begin() + ( y + 1 ) * kW * 4, sheet.begin() + ( top + y ) * kW * 4 );
	}
	WritePng( std::string( TEST_OUT_DIR ) + "/palettes.png", sheet, kW, H );
	CHECK( !h.glError );
}

// A non-symmetric scene through the default look, and through a few others.
static Picture Scene( int w, int h )
{
	Picture p( w, h );
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
		{
			// Sky darker at the top, lighter toward a horizon at 60 %; ground darker again.
			const float fy = static_cast< float >( y ) / h;
			float       v  = fy < 0.6f ? 0.15f + 0.35f * fy / 0.6f : 0.35f - 0.15f * ( fy - 0.6f ) / 0.4f;
			v += 0.05f * static_cast< float >( x ) / w;// and lighter to the right
			p.px[ y * w + x ] = { v * 0.8f, v, v * 1.1f, 1.0f };
		}
	// A "sun", top left, with a soft falloff.
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
		{
			const float dx = x - w * 0.22f, dy = y - h * 0.2f;
			const float d  = std::sqrt( dx * dx + dy * dy ) / ( h * 0.18f );
			if( d < 1.6f )
			{
				Rgba&       c = p.px[ y * w + x ];
				const float k = std::max( 0.0f, 1.0f - d * d / 2.56f );
				c.r += ( 1.0f - c.r ) * k;
				c.g += ( 0.95f - c.g ) * k;
				c.b += ( 0.8f - c.b ) * k;
			}
		}
	// A warm "person": head and body, right of centre.
	const int px = static_cast< int >( w * 0.62f );
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
		{
			const float hx = x - px, hy = y - h * 0.42f;
			if( hx * hx + hy * hy < ( h * 0.07f ) * ( h * 0.07f ) )
				p.px[ y * w + x ] = { 0.85f, 0.7f, 0.6f, 1.0f };
		}
	p.Rect( px - static_cast< int >( h * 0.09f ), static_cast< int >( h * 0.5f ), static_cast< int >( h * 0.18f ), static_cast< int >( h * 0.38f ), { 0.75f, 0.55f, 0.45f, 1.0f } );
	// A dark block bottom left, a bright stripe bottom right, a mid "car".
	p.Rect( static_cast< int >( w * 0.05f ), static_cast< int >( h * 0.72f ), static_cast< int >( w * 0.18f ), static_cast< int >( h * 0.2f ), { 0.03f, 0.03f, 0.04f, 1.0f } );
	p.Rect( static_cast< int >( w * 0.8f ), static_cast< int >( h * 0.85f ), static_cast< int >( w * 0.17f ), static_cast< int >( h * 0.05f ), { 0.95f, 0.95f, 0.95f, 1.0f } );
	p.Rect( static_cast< int >( w * 0.3f ), static_cast< int >( h * 0.68f ), static_cast< int >( w * 0.16f ), static_cast< int >( h * 0.1f ), { 0.45f, 0.2f, 0.2f, 1.0f } );
	p.Rect( static_cast< int >( w * 0.33f ), static_cast< int >( h * 0.62f ), static_cast< int >( w * 0.09f ), static_cast< int >( h * 0.07f ), { 0.35f, 0.4f, 0.5f, 1.0f } );
	return p;
}

static void SceneSnapshots()
{
	constexpr int kW = 480, kH = 270;
	Harness       h( kW, kH, 512, 512 );
	if( !h.Init() )
	{
		++failures;
		return;
	}
	const Picture scene = Scene( kW, kH );
	// The input itself, through Mix 0.
	h.Set( P_MIX, 0.0f );
	h.Frame( scene, 1.0 / 60.0 );
	h.Save( "scene_0_input.png" );
	h.Set( P_MIX, 100.0f );
	// The default look, untouched.
	h.Frame( scene, 1.0 / 60.0 );
	h.Save( "scene_1_default_ironbow.png" );
	// The top of the frame is cold, the "sun" hot: the shader did not flip Y.
	CHECK( h.At( static_cast< int >( kW * 0.22f ), static_cast< int >( kH * 0.2f ), 1 ) > 0.9f );
	CHECK( h.At( kW / 2, 2, 1 ) < 0.1f );
	const struct
	{
		int         palette;
		const char* file;
	} looks[] = {
		{ heatmath::kRainbowHC, "scene_2_rainbow_hc.png" },
		{ heatmath::kWhiteHot, "scene_3_white_hot.png" },
		{ heatmath::kArctic, "scene_4_arctic.png" },
		{ heatmath::kLava, "scene_5_lava.png" },
	};
	for( const auto& look : looks )
	{
		h.Set( P_PALETTE, static_cast< float >( look.palette ) );
		h.Frame( scene, 1.0 / 60.0 );
		h.Save( look.file );
	}
	CHECK( !h.glError );
	CHECK( h.hostStateKept );
}

// ---------------------------------------------------------------------------
// 3. GPU time: medians per pass and in total, at the user's composition sizes
// ---------------------------------------------------------------------------
namespace
{
double Median( std::vector< double > v )
{
	if( v.empty() )
		return 0.0;
	std::sort( v.begin(), v.end() );
	return v[ v.size() / 2 ];
}

struct Timing
{
	double pass[ 4 ] = {};// luma/blur H, blur V, motion, output
	double total     = 0.0;
	double cpu       = 0.0;// ms on the calling thread per frame: submission, not GPU work
	int    processFailures = 0;// ProcessOpenGL calls that did not return FF_SUCCESS
};

// Frames are submitted back to back and every query is read only after the
// whole batch, the way a show runs: reading a query after each frame stalls
// the pipeline and lets the GPU idle down, which roughly doubled the figures
// in the first version of this benchmark. GL_TIME_ELAPSED queries cannot
// nest, so the per-pass and the total figures come from two batches.
Timing Measure( Harness& h, const Picture& scene )
{
	constexpr int kFrames = 120;
	Timing        t;
	for( int i = 0; i < 30; ++i )// warm up; let Motion's buffers settle
		if( !h.Frame( scene, 1.0 / 60.0, false, false ) )
			++t.processFailures;

	std::vector< GLuint > q( kFrames * 4 );
	std::vector< bool >   used( kFrames * 4, false );// a skipped pass never begins its query
	glGenQueries( static_cast< GLsizei >( q.size() ), q.data() );
	int frame = 0;
	h.plugin.profileHook = [ & ]( int pass, bool begin ) {
		if( begin )
		{
			used[ frame * 4 + pass ] = true;
			glBeginQuery( GL_TIME_ELAPSED, q[ frame * 4 + pass ] );
		}
		else
		{
			// Apple's GL runs a render pass only when the next one starts, so
			// without a flush a pass's time lands in the next pass's query.
			// Test-only; costs the per-pass batch a little, not the total.
			glFlush();
			glEndQuery( GL_TIME_ELAPSED );
		}
	};
	for( frame = 0; frame < kFrames; ++frame )
		if( !h.Frame( scene, 1.0 / 60.0, false, false ) )
			++t.processFailures;
	h.plugin.profileHook = nullptr;
	for( int pass = 0; pass < 4; ++pass )
	{
		std::vector< double > ms;
		for( int f = 0; f < kFrames; ++f )
		{
			GLuint64 ns = 0;
			if( used[ f * 4 + pass ] )
				glGetQueryObjectui64v( q[ f * 4 + pass ], GL_QUERY_RESULT, &ns );
			ms.push_back( static_cast< double >( ns ) / 1e6 );
		}
		t.pass[ pass ] = Median( ms );
	}

	std::vector< double > totals;
	for( int f = 0; f < kFrames; ++f )
	{
		glBeginQuery( GL_TIME_ELAPSED, q[ f ] );
		if( !h.Frame( scene, 1.0 / 60.0, false, false ) )// includes the harness's own clear of the host FBO
			++t.processFailures;
		glEndQuery( GL_TIME_ELAPSED );
	}
	for( int f = 0; f < kFrames; ++f )
	{
		GLuint64 ns = 0;
		glGetQueryObjectui64v( q[ f ], GL_QUERY_RESULT, &ns );
		totals.push_back( static_cast< double >( ns ) / 1e6 );
	}
	t.total = Median( totals );

	// CPU cost of one frame's submission on the render thread, measured from
	// an idle GPU: back to back, the driver blocks when its queue is full and
	// the figure would be GPU time again.
	std::vector< double > cpu;
	for( int f = 0; f < 60; ++f )
	{
		glFinish();
		const auto start = std::chrono::steady_clock::now();
		if( !h.Frame( scene, 1.0 / 60.0, false, false ) )
			++t.processFailures;
		cpu.push_back( std::chrono::duration< double, std::milli >( std::chrono::steady_clock::now() - start ).count() );
	}
	t.cpu = Median( cpu );
	glDeleteQueries( static_cast< GLsizei >( q.size() ), q.data() );
	return t;
}

void BenchmarkAt( int w, int h, double budgetMs = 2.0 )
{
	Harness harness( w, h, w, h );
	if( !harness.Init() )
	{
		++failures;
		return;
	}
	const Picture scene = Scene( w, h );
	harness.Upload( scene );

	struct Config
	{
		const char* name;
		float       blur, noise, motion;
	} configs[] = {
		{ "default (blur 4, noise 10)", 4.0f, 10.0f, 0.0f },
		{ "default + motion 100", 4.0f, 10.0f, 100.0f },
		{ "blur 0, noise 10 (sharp)", 0.0f, 10.0f, 0.0f },
		{ "blur 0 + motion 100", 0.0f, 10.0f, 100.0f },
		{ "max (blur 32, noise 100, motion 100)", 32.0f, 100.0f, 100.0f },
	};
	for( const Config& c : configs )
	{
		harness.Set( P_BLUR, c.blur );
		harness.Set( P_NOISE, c.noise );
		harness.Set( P_MOTION, c.motion );
		// Best of five medians: other processes share this GPU (Arena does
		// too, in a show), and their bursts only ever add time.
		Timing t = Measure( harness, scene );
		for( int r = 1; r < 5; ++r )
		{
			const Timing again = Measure( harness, scene );
			t.total            = std::min( t.total, again.total );
			t.cpu              = std::min( t.cpu, again.cpu );
			t.processFailures += again.processFailures;
			for( int k = 0; k < 4; ++k )
				t.pass[ k ] = std::min( t.pass[ k ], again.pass[ k ] );
		}
		// Dokaz, da je plugin res delal: en prebran frame, izhod proti vhodu.
		CHECK( harness.Frame( scene, 1.0 / 60.0, false, true ) );
		size_t differing = 0;
		for( size_t i = 0; i + 3 < harness.pixels.size() && i + 3 < harness.inputBytes.size(); i += 4 )
			if( harness.pixels[ i ] != harness.inputBytes[ i ] || harness.pixels[ i + 1 ] != harness.inputBytes[ i + 1 ] ||
			    harness.pixels[ i + 2 ] != harness.inputBytes[ i + 2 ] )
				++differing;
		std::printf( "  GPU %4dx%-4d %-38s total %.3f ms | per pass (flushed): luma/blurH %.3f  blurV %.3f  motion %.3f  output %.3f | CPU %.3f ms | %zu px differ\n",
		             w, h, c.name, t.total, t.pass[ 0 ], t.pass[ 1 ], t.pass[ 2 ], t.pass[ 3 ], t.cpu, differing );
		CHECK( t.processFailures == 0 );
		CHECK( t.total > 0.0 );
		CHECK( differing > 0 );
		// A coarse regression guard, not the target: this GPU is shared (Arena
		// and other test runs were up while these were measured) and a busy
		// moment adds time. The figures above are the measurement.
		CHECK( t.total < budgetMs );
	}
	CHECK( !harness.glError );
	CHECK( harness.hostStateKept );
}
}// namespace

static void Benchmark()
{
	BenchmarkAt( 1920, 1080 );
	BenchmarkAt( 2048, 768 );
	BenchmarkAt( 3840, 2160, 8.0 );// 4K: 4x piksli, 4x varovalo
}

int main()
{
	FFGLLog::SetLogCallback( CaptureLog );
	TestMath();
	TestPlugin();
	TestBpmLog();
	PaletteStrips();
	SceneSnapshots();
	Benchmark();
	std::printf( "LumaHeat tests: %d checks, %d failure(s)\n", checks, failures );
	return failures == 0 ? 0 : 1;
}
