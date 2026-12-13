// Tests for P6 Overlay Sort, no Resolume and no window:
//
//   1. SortMath, the CPU decisions (units, phases per frame, geometry, cells).
//   2. The REAL PixelSortPlugin class with its real shaders, run offscreen in a
//      CGL context the way Arena runs it: a host FBO bound, a picture inside a
//      larger padded texture (the padding painted magenta, so anything that
//      sorts it in shows), ProcessOpenGL once per frame, time driven by hand.
//      Every span of the output is checked against a CPU model of the spans:
//      pixels outside the band untouched, each span a permutation of its own
//      input pixels, sorted by the key in the sort direction.
//   3. PNG snapshots to build/tests/ (a synthetic, non-symmetric landscape,
//      and macOS's default wallpaper when it is on disk).
//   4. GPU time per frame at 1920x1080 and 2048x768 (GL_TIME_ELAPSED).
//
// Run via tools/run_tests.sh.
#include "PixelSortPlugin.h"
#include "SortMath.h"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

// ---------------------------------------------------------------------------
// 1. SortMath
// ---------------------------------------------------------------------------
static void TestMath()
{
	using namespace sortmath;

	CHECK( UnitFromIndex( 0 ) == Unit::Frames );
	CHECK( UnitFromIndex( 1 ) == Unit::Seconds );
	CHECK( UnitFromIndex( 2 ) == Unit::Beats );
	CHECK( UnitFromIndex( 9 ) == Unit::Seconds );
	CHECK( std::strcmp( UnitLabel( Unit::Beats ), "beats" ) == 0 );
	CHECK( SanitizeBpm( 128.0f ) == 128.0f );
	CHECK( SanitizeBpm( 0.0f ) == kDefaultBpm );
	CHECK( SanitizeBpm( NAN ) == kDefaultBpm );
	CHECK( SanitizeBpm( 5000.0f ) == kMaxBpm );

	// Settle fractions: 2 s at 1/60 s per frame; 8 frames; 4 beats at 120 BPM = 2 s.
	CHECK_NEAR( SettleFraction( 2.0, Unit::Seconds, 1.0 / 60.0, 120.0f ), 1.0 / 120.0, 1e-12 );
	CHECK_NEAR( SettleFraction( 8.0, Unit::Frames, 0.123, 120.0f ), 1.0 / 8.0, 1e-12 );
	CHECK_NEAR( SettleFraction( 4.0, Unit::Beats, 0.1, 120.0f ), SettleFraction( 2.0, Unit::Seconds, 0.1, 0.0f ), 1e-12 );
	CHECK_NEAR( SettleFraction( 4.0, Unit::Beats, 0.1, NAN ), SettleFraction( 4.0, Unit::Beats, 0.1, 120.0f ), 1e-12 );
	CHECK( SettleFraction( 0.0, Unit::Seconds, 0.01, 120.0f ) == 1.0 );

	// The same number of phases per second at any frame rate.
	for( double fps : { 24.0, 30.0, 60.0, 144.0 } )
	{
		double carry = 0.0;
		int    total = 0;
		for( int i = 0; i < static_cast< int >( std::lround( fps ) ); ++i )
			total += PhasesThisFrame( 128.0, SettleFraction( 1.0, Unit::Seconds, 1.0 / fps, 120.0f ), carry, 1000 );
		CHECK( total == 128 );
	}
	{
		double carry = 0.0;
		CHECK( PhasesThisFrame( 1024.0, 1.0, carry, 48 ) == 48 );
		CHECK( carry == 0.0 );// the excess is dropped, never banked
		CHECK( PhasesThisFrame( 128.0, 0.0, carry, 48 ) == 0 );
	}

	// Geometry: exact at multiples of 90 degrees.
	{
		const Geometry g0 = MakeGeometry( 320, 180, 0.0f );
		CHECK( g0.axisAligned && g0.dirX == 1.0f && g0.dirY == 0.0f && g0.acrossY == 1.0f );
		CHECK( g0.workWidth == 320 && g0.workHeight == 180 && g0.groups == 80 );
		const Geometry g90 = MakeGeometry( 320, 180, 90.0f );
		CHECK( g90.dirX == 0.0f && g90.dirY == -1.0f );// down the screen = -y in GL
		CHECK( g90.workWidth == 180 && g90.workHeight == 320 );
		const Geometry g270 = MakeGeometry( 321, 181, 270.004f );// snapped
		CHECK( g270.axisAligned && g270.dirY == 1.0f && g270.workWidth == 184 && g270.workHeight == 321 );
		const Geometry g45 = MakeGeometry( 320, 180, 45.0f );
		CHECK( !g45.axisAligned );
		CHECK( g45.workWidth % 4 == 0 && g45.workWidth >= 353 && g45.workWidth <= 360 );
		CHECK( g45.workWidth <= MaxWorkWidth( 320, 180 ) && g45.workHeight <= MaxWorkHeight( 320, 180 ) );
		const Geometry gBig = MakeGeometry( 320, 180, 29.36f );// near the diagonal angle
		CHECK( gBig.workWidth <= MaxWorkWidth( 320, 180 ) && gBig.workHeight <= MaxWorkHeight( 320, 180 ) );
		const Geometry gNaN = MakeGeometry( 320, 180, NAN );
		CHECK( gNaN.axisAligned && gNaN.workWidth == 320 );
	}

	CHECK( CellLength( 256.0f ) == 256 );
	CHECK( CellLength( 9.0f ) == 8 );
	CHECK( CellLength( 1.0f ) == kMinCellLength );
	CHECK( CellLength( 99999.0f ) == kMaxCellLength );
	CHECK( CellLength( NAN ) == kMaxCellLength );

	// Cells: whole groups of 4, hold u, at most Length long; exactly Length
	// (inside the line) at Randomness 0.
	bool cellsOk = true, exactLength = true;
	for( int line = 0; line < 200; ++line )
		for( int u = 0; u < 400; u += 3 )
		{
			int s = 0, e = 0;
			CellBounds( line, u, 64, 1.0f, 400, s, e );
			cellsOk = cellsOk && s <= u && u < e && s % 4 == 0 && ( e % 4 == 0 ) && e - s <= 64 && ( e - s >= 16 || s == 0 || e == 400 );
			CellBounds( line, u, 64, 0.0f, 400, s, e );
			exactLength = exactLength && ( e - s == 64 || s == 0 || e == 400 );
		}
	CHECK( cellsOk );
	CHECK( exactLength );
	CHECK( std::fabs( ThresholdJitter( 7, 1.0f ) ) <= kThresholdJitter );
	CHECK( ThresholdJitter( 7, 0.0f ) == 0.0f );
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

float Hash( int x, int y, int seed = 0 )
{
	std::uint32_t h = static_cast< std::uint32_t >( x ) * 374761393u + static_cast< std::uint32_t >( y ) * 668265263u + static_cast< std::uint32_t >( seed ) * 2246822519u;
	h               = ( h ^ ( h >> 13 ) ) * 1274126177u;
	return static_cast< float >( ( h ^ ( h >> 16 ) ) & 0xffffffu ) / 16777215.0f;
}

float ValueNoise( float x, float y, int seed )
{
	const int ix = static_cast< int >( std::floor( x ) ), iy = static_cast< int >( std::floor( y ) );
	float     fx = x - ix, fy = y - iy;
	fx           = fx * fx * ( 3 - 2 * fx );
	fy           = fy * fy * ( 3 - 2 * fy );
	const float a = Hash( ix, iy, seed ), b = Hash( ix + 1, iy, seed ), c = Hash( ix, iy + 1, seed ), d = Hash( ix + 1, iy + 1, seed );
	return ( a + ( b - a ) * fx ) * ( 1 - fy ) + ( c + ( d - c ) * fx ) * fy;
}

struct Picture
{
	int                 w, h;
	std::vector< Rgba > px;
	Picture( int width, int height, Rgba fill = { 0.3f, 0.3f, 0.3f, 1.0f } ) :
		w( width ), h( height ), px( static_cast< size_t >( width ) * height, fill ) {}
	Rgba& At( int x, int y ) { return px[ static_cast< size_t >( y ) * w + x ]; }// y = 0 at the top
	void  Rect( int x0, int y0, int rw, int rh, Rgba c )
	{
		for( int y = std::max( y0, 0 ); y < std::min( y0 + rh, h ); ++y )
			for( int x = std::max( x0, 0 ); x < std::min( x0 + rw, w ); ++x )
				At( x, y ) = c;
	}
	void Disc( float cx, float cy, float r, Rgba c )
	{
		for( int y = 0; y < h; ++y )
			for( int x = 0; x < w; ++x )
			{
				const float d = std::hypot( x + 0.5f - cx, y + 0.5f - cy );
				const float k = std::min( std::max( r - d + 0.5f, 0.0f ), 1.0f );
				if( k > 0.0f )
				{
					Rgba& p = At( x, y );
					p       = { p.r + ( c.r - p.r ) * k, p.g + ( c.g - p.g ) * k, p.b + ( c.b - p.b ) * k, 1.0f };
				}
			}
	}
	void Noise( float amount, int seed )
	{
		for( int y = 0; y < h; ++y )
			for( int x = 0; x < w; ++x )
			{
				const float n = ( Hash( x, y, seed ) - 0.5f ) * 2.0f * amount;
				Rgba&       p = At( x, y );
				p.r           = std::min( std::max( p.r + n, 0.0f ), 1.0f );
				p.g           = std::min( std::max( p.g + n, 0.0f ), 1.0f );
				p.b           = std::min( std::max( p.b + n, 0.0f ), 1.0f );
			}
	}
};

// A non-symmetric "natural-ish" scene: a sky brightening toward the horizon,
// a sun, clouds, dark textured hills, a red disc, diagonal stripes, block
// letters, fine noise everywhere. Not mirror-symmetric in either axis, so a
// flipped direction cannot hide.
Picture Landscape( int w, int h )
{
	Picture     p( w, h );
	const float horizon = 0.55f * h;
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
		{
			const float hill = horizon + 0.07f * h * std::sin( x * 6.0f / w + 0.7f ) + 0.03f * h * std::sin( x * 17.0f / w );
			if( y < hill )
			{
				const float t     = static_cast< float >( y ) / hill;
				const float cloud = std::max( 0.0f, ValueNoise( x / ( 0.08f * w ), y / ( 0.03f * h ), 5 ) - 0.55f ) * 1.6f;
				p.At( x, y )      = { std::min( 1.0f, 0.25f + 0.7f * t + cloud ), std::min( 1.0f, 0.4f + 0.45f * t + cloud ), std::min( 1.0f, 0.85f - 0.1f * t + cloud * 0.8f ), 1.0f };
			}
			else
			{
				const float n = 0.55f * ValueNoise( x / 9.0f, y / 6.0f, 1 ) + 0.3f * ValueNoise( x / 3.0f, y / 3.0f, 2 ) + 0.15f * ValueNoise( x / 30.0f, y / 30.0f, 3 );
				p.At( x, y )  = { 0.12f + 0.3f * n, 0.3f + 0.4f * n, 0.08f + 0.15f * n, 1.0f };
			}
		}
	p.Disc( 0.22f * w, 0.2f * h, 0.09f * h, { 1.0f, 0.9f, 0.45f, 1.0f } );
	p.Disc( 0.68f * w, 0.66f * h, 0.1f * h, { 0.85f, 0.15f, 0.1f, 1.0f } );
	for( int y = static_cast< int >( 0.76f * h ); y < h; ++y )
		for( int x = static_cast< int >( 0.55f * w ); x < w; ++x )
		{
			const float u = x * 0.5f + y * 0.866f;
			const float s = 0.5f + 0.5f * std::sin( u * 6.2831853f / ( 0.035f * h ) );
			p.At( x, y )  = { 0.9f - 0.5f * s, 0.75f - 0.45f * s, 0.3f - 0.2f * s, 1.0f };
		}
	const int u  = std::max( 2, h / 45 );
	const int x0 = static_cast< int >( 0.06f * w ), y0 = static_cast< int >( 0.74f * h );
	p.Rect( x0 - u, y0 - u, 13 * u, 9 * u, { 0.08f, 0.08f, 0.12f, 1.0f } );
	const Rgba ink = { 0.95f, 0.95f, 0.9f, 1.0f };
	p.Rect( x0, y0, u, 7 * u, ink );
	p.Rect( x0, y0, 4 * u, u, ink );
	p.Rect( x0 + 3 * u, y0, u, 4 * u, ink );
	p.Rect( x0, y0 + 3 * u, 4 * u, u, ink );
	p.Rect( x0 + 6 * u, y0, 5 * u, u, ink );
	p.Rect( x0 + 6 * u, y0, u, 7 * u, ink );
	p.Rect( x0 + 6 * u, y0 + 6 * u, 5 * u, u, ink );
	p.Rect( x0 + 10 * u, y0 + 3 * u, u, 4 * u, ink );
	p.Rect( x0 + 6 * u, y0 + 3 * u, 5 * u, u, ink );
	p.Noise( 0.03f, 7 );
	return p;
}

// macOS's default wallpaper (a photograph), scaled to w x h. Optional.
bool LoadPhoto( Picture& p )
{
	const char* path = "/System/Library/Wallpapers/.default/DefaultAerial.jpg";
	CFURLRef    url  = CFURLCreateFromFileSystemRepresentation( nullptr, reinterpret_cast< const UInt8* >( path ), std::strlen( path ), false );
	if( !url )
		return false;
	CGImageSourceRef source = CGImageSourceCreateWithURL( url, nullptr );
	CFRelease( url );
	if( !source )
		return false;
	CGImageRef image = CGImageSourceCreateImageAtIndex( source, 0, nullptr );
	CFRelease( source );
	if( !image )
		return false;
	std::vector< std::uint8_t > bytes( static_cast< size_t >( p.w ) * p.h * 4 );
	CGColorSpaceRef             space = CGColorSpaceCreateDeviceRGB();
	CGContextRef                ctx   = CGBitmapContextCreate( bytes.data(), p.w, p.h, 8, p.w * 4, space, kCGImageAlphaPremultipliedLast );
	CGContextSetInterpolationQuality( ctx, kCGInterpolationHigh );
	CGContextDrawImage( ctx, CGRectMake( 0, 0, p.w, p.h ), image );
	CGContextRelease( ctx );
	CGColorSpaceRelease( space );
	CGImageRelease( image );
	for( int i = 0; i < p.w * p.h; ++i )
		p.px[ i ] = { bytes[ i * 4 ] / 255.0f, bytes[ i * 4 + 1 ] / 255.0f, bytes[ i * 4 + 2 ] / 255.0f, 1.0f };
	return true;
}

// Writes a PNG with stored (uncompressed) deflate blocks: stdlib only.
void WritePng( const std::string& path, const std::vector< std::uint8_t >& rgba, int w, int h )
{
	std::vector< std::uint8_t > raw;
	for( int y = h - 1; y >= 0; --y )// GL rows are bottom-up
	{
		raw.push_back( 0 );
		raw.insert( raw.end(), rgba.begin() + static_cast< size_t >( y ) * w * 4, rgba.begin() + static_cast< size_t >( y + 1 ) * w * 4 );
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

CGLContextObj CreateContext()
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
	if( CGLChoosePixelFormat( attrs, &pix, &npix ) != kCGLNoError || CGLCreateContext( pix, nullptr, &ctx ) != kCGLNoError )
		return nullptr;
	CGLDestroyPixelFormat( pix );
	CGLSetCurrentContext( ctx );
	return ctx;
}

// Parameter indices, as the panel shows them.
enum : unsigned int
{
	P_LOW = 0,
	P_HIGH,
	P_MASK_BY,
	P_SORT_BY,
	P_ANGLE,
	P_REVERSE,
	P_LENGTH,
	P_RANDOMNESS,
	P_FEATHER,
	P_MODE,
	P_SETTLE,
	P_UNIT,
	P_MIX
};

// Everything the CPU model needs to know about the settings.
struct Settings
{
	float low = 0.30f, high = 1.0f;
	int   maskBy = 0, sortBy = 0;
	float angle   = 90.0f;
	bool  reverse = false;
	float length = 256.0f, randomness = 50.0f, feather = 0.0f;
	int   mode   = 0;
	float settle = 2.0f;
	int   unit   = 1;
	float mix    = 100.0f;
};

class Harness
{
public:
	// The picture is w x h inside a hardware texture of hw x hh, like Arena's.
	bool Init( int width, int height, int hwWidth, int hwHeight )
	{
		glGenTextures( 1, &inputTex );
		glGenTextures( 1, &outTex );
		glGenFramebuffers( 1, &hostFbo );
		glGenQueries( 1, &timer );
		if( !Resize( width, height, hwWidth, hwHeight ) )
			return false;
		plugin.SetClockForTests( [ this ] { return now; } );
		FFGLViewportStruct vp = { 0, 0, static_cast< GLuint >( w ), static_cast< GLuint >( h ) };
		return plugin.InitGL( &vp ) == FF_SUCCESS;
	}
	~Harness()
	{
		plugin.DeInitGL();
		glDeleteTextures( 1, &inputTex );
		glDeleteTextures( 1, &outTex );
		glDeleteFramebuffers( 1, &hostFbo );
		glDeleteQueries( 1, &timer );
	}

	bool Resize( int width, int height, int hwWidth, int hwHeight )
	{
		w  = width;
		h  = height;
		hw = hwWidth;
		hh = hwHeight;
		// Opaque magenta padding: no test picture contains it, so a pass that
		// sorts padding in shows up in the output.
		std::vector< std::uint8_t > padding( static_cast< size_t >( hw ) * hh * 4 );
		for( size_t i = 0; i < padding.size(); i += 4 )
		{
			padding[ i ]     = 255;
			padding[ i + 1 ] = 0;
			padding[ i + 2 ] = 255;
			padding[ i + 3 ] = 255;
		}
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, hw, hh, 0, GL_RGBA, GL_UNSIGNED_BYTE, padding.data() );
		glBindTexture( GL_TEXTURE_2D, outTex );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glBindTexture( GL_TEXTURE_2D, 0 );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outTex, 0 );
		return glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE;
	}

	void Upload( const Picture& p )
	{
		// Picture rows are top-down, GL rows bottom-up.
		uploaded.assign( static_cast< size_t >( w ) * h * 4, 0 );
		for( int i = 0; i < w * h; ++i )
		{
			const Rgba& c         = p.px[ static_cast< size_t >( h - 1 - i / w ) * w + i % w ];
			uploaded[ i * 4 + 0 ] = std::uint8_t( std::lround( c.r * c.a * 255.0f ) );// premultiplied, like Arena
			uploaded[ i * 4 + 1 ] = std::uint8_t( std::lround( c.g * c.a * 255.0f ) );
			uploaded[ i * 4 + 2 ] = std::uint8_t( std::lround( c.b * c.a * 255.0f ) );
			uploaded[ i * 4 + 3 ] = std::uint8_t( std::lround( c.a * 255.0f ) );
		}
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, uploaded.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
	}

	// One host frame: advance time, upload, ProcessOpenGL, read back.
	bool Frame( const Picture& p, double dt = 1.0 / 60.0 )
	{
		Upload( p );
		now += dt;
		const bool ok = Process();
		pixels.assign( static_cast< size_t >( w ) * h * 4, 0 );
		glReadPixels( 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
		return ok;
	}

	bool Process()
	{
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, w, h );
		glClearColor( 0, 1, 0, 1 );// green: anything not drawn shows up
		glClear( GL_COLOR_BUFFER_BIT );
		// Blending on, as a host may leave it: our own passes must switch it
		// off and back on. ONE / ZERO so the readback is the shader's output.
		glEnable( GL_BLEND );
		glBlendFunc( GL_ONE, GL_ZERO );

		FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( w ), static_cast< FFUInt32 >( h ), static_cast< FFUInt32 >( hw ), static_cast< FFUInt32 >( hh ), inputTex };
		FFGLTextureStruct*  list = &tex;
		ProcessOpenGLStruct gl   = { 1, &list, hostFbo };
		const bool          ok   = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS;
		hostStateKept            = hostStateKept && glIsEnabled( GL_BLEND );
		glDisable( GL_BLEND );

		GLint fbo = -1, vpNow[ 4 ] = {}, active = -1, program = -1, bound = -1;
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &fbo );
		glGetIntegerv( GL_VIEWPORT, vpNow );
		glGetIntegerv( GL_ACTIVE_TEXTURE, &active );
		glGetIntegerv( GL_CURRENT_PROGRAM, &program );
		glGetIntegerv( GL_TEXTURE_BINDING_2D, &bound );
		hostStateKept = hostStateKept && fbo == static_cast< GLint >( hostFbo ) && vpNow[ 2 ] == w && vpNow[ 3 ] == h &&
		                active == GL_TEXTURE0 && program == 0 && bound == 0;
		glError = glError || glGetError() != GL_NO_ERROR;
		return ok;
	}

	// GPU milliseconds for one ProcessOpenGL: median and 10th percentile.
	// gpuMsOk pove, ali je vsak ProcessOpenGL pri tem vrnil FF_SUCCESS: cas
	// neuspelega klica ni cas efekta.
	double GpuMs( int frames, double* p10 )
	{
		bool ok = true;
		for( int i = 0; i < 20; ++i )// warm-up: allocation, first use, GPU clocks
		{
			now += 1.0 / 60.0;
			ok = Process() && ok;
		}
		glFinish();
		std::vector< double > ms;
		for( int i = 0; i < frames; ++i )
		{
			now += 1.0 / 60.0;
			glBeginQuery( GL_TIME_ELAPSED, timer );
			ok = Process() && ok;
			glEndQuery( GL_TIME_ELAPSED );
			GLuint64 ns = 0;
			glGetQueryObjectui64v( timer, GL_QUERY_RESULT, &ns );
			ms.push_back( static_cast< double >( ns ) / 1e6 );
		}
		std::sort( ms.begin(), ms.end() );
		*p10    = ms[ ms.size() / 10 ];
		gpuMsOk = ok;
		return ms[ ms.size() / 2 ];
	}

	// Prebere izhod zadnjega Process() (gostiteljev FBO je se vezan).
	void ReadBack()
	{
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		pixels.assign( static_cast< size_t >( w ) * h * 4, 0 );
		glReadPixels( 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
	}

	const std::uint8_t* In( int x, int y ) const { return &uploaded[ ( static_cast< size_t >( y ) * w + x ) * 4 ]; }// GL rows
	const std::uint8_t* Out( int x, int y ) const { return &pixels[ ( static_cast< size_t >( y ) * w + x ) * 4 ]; }
	bool                OutputEqualsInput() const { return pixels == uploaded; }
	bool                AnyMagenta() const
	{
		for( size_t i = 0; i < pixels.size(); i += 4 )
			if( pixels[ i ] == 255 && pixels[ i + 1 ] == 0 && pixels[ i + 2 ] == 255 )
				return true;
		return false;
	}

	void Save( const std::string& name ) const { WritePng( std::string( TEST_OUT_DIR ) + "/" + name, pixels, w, h ); }
	void SaveInput( const std::string& name ) const { WritePng( std::string( TEST_OUT_DIR ) + "/" + name, uploaded, w, h ); }
	void Set( unsigned int index, float value ) { plugin.SetFloatParameter( index, value ); }
	void Apply( const Settings& s )
	{
		Set( P_LOW, s.low );
		Set( P_HIGH, s.high );
		Set( P_MASK_BY, static_cast< float >( s.maskBy ) );
		Set( P_SORT_BY, static_cast< float >( s.sortBy ) );
		Set( P_ANGLE, s.angle );
		Set( P_REVERSE, s.reverse ? 1.0f : 0.0f );
		Set( P_LENGTH, s.length );
		Set( P_RANDOMNESS, s.randomness );
		Set( P_FEATHER, s.feather );
		Set( P_MODE, static_cast< float >( s.mode ) );
		Set( P_SETTLE, s.settle );
		Set( P_UNIT, static_cast< float >( s.unit ) );
		Set( P_MIX, s.mix );
	}

	PixelSortPlugin             plugin;
	std::vector< std::uint8_t > pixels, uploaded;
	double                      now           = 100.0;
	bool                        hostStateKept = true;
	bool                        glError       = false;
	bool                        gpuMsOk       = true;
	int                         w = 0, h = 0, hw = 0, hh = 0;

private:
	GLuint inputTex = 0, outTex = 0, hostFbo = 0, timer = 0;
};

// ---- The CPU model of the spans ----

float Luma( float r, float g, float b )
{
	return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

void HueSat( float r, float g, float b, float& hue, float& sat )
{
	const float mx = std::max( r, std::max( g, b ) ), mn = std::min( r, std::min( g, b ) ), d = mx - mn;
	sat = mx > 0.0f ? d / mx : 0.0f;
	hue = 0.0f;
	if( d <= 0.0f )
		return;
	float hh;
	if( mx == r )
		hh = ( g - b ) / d;
	else if( mx == g )
		hh = ( b - r ) / d + 2.0f;
	else
		hh = ( r - g ) / d + 4.0f;
	hh /= 6.0f;
	hue = hh < 0.0f ? hh + 1.0f : hh;
}

float Channel( const std::uint8_t* p, int which )
{
	const float a = p[ 3 ] / 255.0f;
	float       rgb[ 3 ];
	for( int c = 0; c < 3; ++c )
		rgb[ c ] = a > 0.0f ? std::min( std::max( ( p[ c ] / 255.0f ) / a, 0.0f ), 1.0f ) : 0.0f;
	if( which == 0 )
		return Luma( rgb[ 0 ], rgb[ 1 ], rgb[ 2 ] );
	float hue, sat;
	HueSat( rgb[ 0 ], rgb[ 1 ], rgb[ 2 ], hue, sat );
	return which == 1 ? hue : sat;
}

bool InBand( float v, float lo, float hi )
{
	return lo <= hi ? ( v >= lo && v <= hi ) : ( v >= lo || v <= hi );
}

struct SpanReport
{
	int  lines = 0, skippedLines = 0, spans = 0, longest = 0;
	int  untouchedBad = 0, permutationBad = 0, orderBad = 0;
	bool Clean() const { return untouchedBad == 0 && permutationBad == 0 && orderBad == 0; }
};

// Walks every line of the work space exactly as the shaders define it
// (SortMath's geometry and cells) and checks the output against the input.
// Only for axis-aligned angles: there the work space is an exact permutation
// of the picture. A pixel within kEdge of a band edge is "uncertain" (the
// GPU's float maths may legitimately decide the other way): the stretch of
// line it could belong to -- up to the nearest certainly-unkeyed pixels or
// the cell's ends -- is not judged.
SpanReport CheckSpans( const Harness& h, const Settings& s )
{
	constexpr float          kEdge = 1e-4f;
	SpanReport               report;
	const sortmath::Geometry geo  = sortmath::MakeGeometry( h.w, h.h, s.angle );
	const int                cell = sortmath::CellLength( s.length );
	const float              rnd  = s.randomness / 100.0f;
	enum State
	{
		Outside,
		Unkeyed,
		Keyed,
		Uncertain
	};
	auto pixel = [ & ]( const std::vector< std::uint8_t >& img, int index ) {
		const std::uint8_t* p = &img[ static_cast< size_t >( index ) * 4 ];
		return static_cast< std::uint32_t >( p[ 0 ] ) | ( p[ 1 ] << 8 ) | ( p[ 2 ] << 16 ) | ( static_cast< std::uint32_t >( p[ 3 ] ) << 24 );
	};
	for( int v = 0; v < geo.workHeight; ++v )
	{
		const float jitter = sortmath::ThresholdJitter( v, rnd );
		float       lo = s.low + jitter, hi = s.high + jitter;
		if( s.low <= s.high )// an end of the slider is never jittered (pixelsort_key.frag)
		{
			lo = s.low <= 0.0f ? -1.0f : lo;
			hi = s.high >= 1.0f ? 2.0f : hi;
		}
		std::vector< int > where( geo.workWidth, -1 );// GL pixel index
		std::vector< int > state( geo.workWidth, Outside );
		bool               anyUncertain = false;
		for( int u = 0; u < geo.workWidth; ++u )
		{
			const float px = h.w * 0.5f + ( u + 0.5f - geo.centerU ) * geo.dirX + ( v + 0.5f - geo.centerV ) * geo.acrossX;
			const float py = h.h * 0.5f + ( u + 0.5f - geo.centerU ) * geo.dirY + ( v + 0.5f - geo.centerV ) * geo.acrossY;
			const int   x = static_cast< int >( std::floor( px ) ), y = static_cast< int >( std::floor( py ) );
			if( x < 0 || y < 0 || x >= h.w || y >= h.h )
				continue;
			where[ u ]                = y * h.w + x;
			const std::uint8_t* in    = h.In( x, y );
			const float         value = Channel( in, s.maskBy );
			if( in[ 3 ] == 0 )
				state[ u ] = Unkeyed;
			else if( std::fabs( value - lo ) < kEdge || std::fabs( value - hi ) < kEdge )
				state[ u ] = Uncertain;
			else
				state[ u ] = InBand( value, lo, hi ) ? Keyed : Unkeyed;
			anyUncertain = anyUncertain || state[ u ] == Uncertain;
		}
		++report.lines;
		report.skippedLines += anyUncertain;
		int u = 0;
		while( u < geo.workWidth )
		{
			if( state[ u ] == Outside )
			{
				++u;
				continue;
			}
			if( state[ u ] == Unkeyed )
			{
				if( pixel( h.pixels, where[ u ] ) != pixel( h.uploaded, where[ u ] ) )
					++report.untouchedBad;
				++u;
				continue;
			}
			// A stretch of keyed / uncertain pixels inside one cell.
			int cs = 0, ce = 0;
			sortmath::CellBounds( v, u, cell, rnd, geo.workWidth, cs, ce );
			int  e         = u;
			bool uncertain = false;
			while( e < ce && ( state[ e ] == Keyed || state[ e ] == Uncertain ) )
			{
				uncertain = uncertain || state[ e ] == Uncertain;
				++e;
			}
			if( uncertain )
			{
				u = e;
				continue;
			}
			++report.spans;
			report.longest = std::max( report.longest, e - u );
			std::vector< std::uint32_t > a, b;
			float                        previous = -1.0f;
			for( int i = u; i < e; ++i )
			{
				a.push_back( pixel( h.uploaded, where[ i ] ) );
				b.push_back( pixel( h.pixels, where[ i ] ) );
				float k = Channel( &h.pixels[ static_cast< size_t >( where[ i ] ) * 4 ], s.sortBy );
				if( s.reverse )
					k = 1.0f - k;
				if( k < previous - 1e-3f )
					++report.orderBad;
				previous = std::max( previous, k );
			}
			std::sort( a.begin(), a.end() );
			std::sort( b.begin(), b.end() );
			if( a != b )
				++report.permutationBad;
			u = e;
		}
	}
	return report;
}

void PrintReport( const char* label, const SpanReport& r )
{
	std::printf( "  %-34s %5d lines (%d with an uncertain stretch), %6d spans, longest %4d | untouched-bad %d, permutation-bad %d, order-bad %d\n",
	             label, r.lines, r.skippedLines, r.spans, r.longest, r.untouchedBad, r.permutationBad, r.orderBad );
}
}// namespace

static void TestPlugin()
{
	Harness h;
	if( !h.Init( 320, 180, 512, 256 ) )
	{
		std::printf( "FAIL could not create a GL context / init the plugin\n" );
		++failures;
		return;
	}
	const Picture land = Landscape( 320, 180 );

	// -- Vsaka uniforma, ki jo C++ nastavi na programu, v tem programu obstaja --
	// Lokacija -1 pomeni, da glUniform tiho ne naredi nic (tipkarska napaka v
	// imenu ali uniforma, ki jo je prevajalnik odstranil). Skupne uniforme
	// (setCommon) dobi vsak program razen copy; nekateri jih ne berejo, ti so
	// nasteti v kUnused, namenoma.
	{
		const std::vector< const char* > common = { "PictureSize", "WorkCenter", "Dir", "Across", "WorkWidth", "WorkHeight", "CellLength", "Randomness" };
		struct Uses
		{
			const char*                program;
			bool                       common;
			std::vector< const char* > own;
		};
		const Uses uses[ PixelSortPlugin::kProgramsForTests ] = {
			{ "key", true, { "Low", "High", "MaskBy", "SortBy", "Reverse", "Jitter" } },
			{ "walls", true, {} },
			{ "init", true, { "Final" } },
			{ "merge", true, { "RunLength", "Final" } },
			{ "reseed", true, { "Reset" } },
			{ "step", true, { "Parity", "Phases" } },
			{ "output", true, { "Feather", "Mix" } },
			{ "copy", false, { "PictureSize" } },
		};
		// Namenoma neuporabljene: skupne uniforme, ki jih setCommon nastavi
		// vsem, a jih senclnik tega programa ne bere (pixelsort_common.glsl jih
		// deklarira, prevajalnik jih odstrani). Lastne uniforme niso nikoli tu.
		const std::vector< std::string > kUnused = {
			"key/WorkHeight", "key/CellLength", "key/Randomness",
			"walls/PictureSize", "walls/WorkCenter", "walls/Dir", "walls/Across", "walls/WorkHeight", "walls/CellLength", "walls/Randomness",
			"init/PictureSize", "init/WorkCenter", "init/Dir", "init/Across", "init/WorkHeight",
			"merge/PictureSize", "merge/WorkCenter", "merge/Dir", "merge/Across", "merge/WorkHeight",
			"reseed/PictureSize", "reseed/WorkCenter", "reseed/Dir", "reseed/Across", "reseed/WorkHeight",
			"step/PictureSize", "step/WorkCenter", "step/Dir", "step/Across", "step/WorkHeight",
		};
		auto indexOf = []( const char* name ) {
			for( int i = 0; PixelSortPlugin::UniformNameForTests( i ) != nullptr; ++i )
				if( std::strcmp( PixelSortPlugin::UniformNameForTests( i ), name ) == 0 )
					return i;
			return -1;
		};
		int missing = 0;
		for( int p = 0; p < PixelSortPlugin::kProgramsForTests; ++p )
		{
			std::vector< const char* > names = uses[ p ].own;
			if( uses[ p ].common )
				names.insert( names.end(), common.begin(), common.end() );
			for( const char* name : names )
			{
				const std::string key = std::string( uses[ p ].program ) + "/" + name;
				if( std::find( kUnused.begin(), kUnused.end(), key ) != kUnused.end() )
					continue;
				const int u = indexOf( name );
				if( u < 0 || h.plugin.UniformLocationForTests( p, u ) < 0 )
				{
					std::printf( "  uniform %s: location -1\n", key.c_str() );
					++missing;
				}
			}
		}
		CHECK( missing == 0 );
	}

	// -- Defaults are what the panel says --
	const Settings defaults;
	CHECK_NEAR( h.plugin.GetFloatParameter( P_LOW ), defaults.low, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_HIGH ), defaults.high, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_ANGLE ), defaults.angle, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_LENGTH ), defaults.length, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_RANDOMNESS ), defaults.randomness, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MODE ), 0.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_SETTLE ), defaults.settle, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_UNIT ), 1.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MIX ), 100.0, 1e-6 );
	CHECK( !h.plugin.ParamVisibleForTests( P_SETTLE ) );// Sort: Settle does nothing, so it is hidden
	CHECK( !h.plugin.ParamVisibleForTests( P_UNIT ) );

	// -- Setters clamp and never fail --
	CHECK( h.plugin.SetFloatParameter( 99, 1.0f ) == FF_SUCCESS );
	CHECK( h.plugin.SetTextParameter( 3, "x" ) == FF_SUCCESS );
	h.Set( P_LENGTH, 1e9f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_LENGTH ), 1024.0, 1e-6 );
	h.Set( P_LOW, NAN );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_LOW ), 0.0, 1e-6 );
	h.Set( P_MODE, 7.0f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MODE ), 1.0, 1e-6 );
	CHECK( h.plugin.ParamVisibleForTests( P_SETTLE ) );
	h.Set( P_UNIT, NAN );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_UNIT ), 1.0, 1e-6 );
	CHECK( h.plugin.ParamLabelForTests( P_SETTLE ) == "Settle (seconds)" );
	h.Set( P_UNIT, 2.0f );
	CHECK( h.plugin.ParamLabelForTests( P_SETTLE ) == "Settle (beats)" );
	h.Set( P_UNIT, 0.0f );
	CHECK( h.plugin.ParamLabelForTests( P_SETTLE ) == "Settle (frames)" );
	h.Apply( defaults );

	// -- A band slider at its end is not jittered: at the defaults (High 1,
	//    Randomness 50) pure white is keyed on every line, and with Low 0 so is
	//    pure black. A bar of it above grey noise must be sorted away. --
	for( const bool white : { true, false } )
	{
		Picture bar = land;
		for( int y = 0; y < 180; ++y )
			for( int x = 0; x < 320; ++x )
			{
				const float g         = y >= 80 && y < 100 ? ( white ? 1.0f : 0.0f ) : 0.5f + 0.25f * static_cast< float >( ( x * 37 + y * 101 ) % 64 ) / 64.0f;
				bar.px[ y * 320 + x ] = Rgba{ g, g, g, 1.0f };
			}
		h.Apply( defaults );
		h.Set( P_LENGTH, 1024.0f );
		if( !white )
			h.Set( P_LOW, 0.0f );
		h.Frame( bar );
		int kept = 0;
		for( int x = 0; x < 320; ++x )
		{
			bool same = true;
			for( int y = 80; y < 100; ++y )// GL rows: the bar is symmetric about the middle
				same = same && std::memcmp( h.Out( x, y ), h.In( x, y ), 4 ) == 0;
			kept += same;
		}
		// A line whose cell happens to end at the bar keeps it; half of all lines did.
		std::printf( "  %s bar at the band's end: %d of 320 lines kept it\n", white ? "white" : "black", kept );
		CHECK( kept <= 16 );
	}
	h.Apply( defaults );

	// -- The default look: every span sorted, everything else untouched --
	CHECK( h.Frame( land ) );
	{
		const SpanReport r = CheckSpans( h, defaults );
		PrintReport( "default (down, 50 % random)", r );
		CHECK( r.Clean() );
		CHECK( r.spans > 1000 );
		CHECK( !h.OutputEqualsInput() );
		CHECK( !h.AnyMagenta() );
	}

	// -- Every axis direction, with and without randomness, Length 64 --
	for( float angle : { 0.0f, 90.0f, 180.0f, 270.0f } )
		for( float random : { 0.0f, 100.0f } )
		{
			Settings s   = defaults;
			s.angle      = angle;
			s.randomness = random;
			s.length     = 64.0f;
			h.Apply( s );
			CHECK( h.Frame( land ) );
			const SpanReport r = CheckSpans( h, s );
			char             label[ 64 ];
			std::snprintf( label, sizeof( label ), "angle %.0f, Length 64, random %.0f", angle, random );
			PrintReport( label, r );
			CHECK( r.Clean() );
			CHECK( r.longest <= 64 );// Length bounds every streak
			CHECK( r.spans > 300 );
			CHECK( !h.AnyMagenta() );
		}

	// -- Reverse: the same spans, descending --
	{
		Settings s = defaults;
		s.reverse  = true;
		h.Apply( s );
		CHECK( h.Frame( land ) );
		const SpanReport r = CheckSpans( h, s );
		PrintReport( "reverse", r );
		CHECK( r.Clean() );
		const std::vector< std::uint8_t > reversed = h.pixels;
		h.Apply( defaults );
		CHECK( h.Frame( land ) );
		CHECK( reversed != h.pixels );
	}

	// -- Mask By / Sort By: hue band, saturation key; an inverted band --
	{
		Settings s = defaults;
		s.maskBy   = 1;
		s.low      = 0.5f;// hue 0.5 .. 0.75: the blue sky
		s.high     = 0.75f;
		s.sortBy   = 2;
		h.Apply( s );
		CHECK( h.Frame( land ) );
		SpanReport r = CheckSpans( h, s );
		PrintReport( "hue band, saturation key", r );
		CHECK( r.Clean() );
		CHECK( r.spans > 100 );

		s        = defaults;
		s.low    = 0.7f;// Low > High: everything OUTSIDE 0.25 .. 0.7
		s.high   = 0.25f;
		s.sortBy = 1;
		h.Apply( s );
		CHECK( h.Frame( land ) );
		r = CheckSpans( h, s );
		PrintReport( "inverted band, hue key", r );
		CHECK( r.Clean() );
		CHECK( r.spans > 100 );
	}

	// -- Direction, by construction: one row, bright -> dark to the right --
	// Sorting to the right (0) must reverse it; to the left (180) it is
	// already sorted and must not change.
	{
		Harness row;
		CHECK( row.Init( 64, 4, 128, 8 ) );
		Picture ramp( 64, 4 );
		for( int y = 0; y < 4; ++y )
			for( int x = 0; x < 64; ++x )
			{
				const float t   = 1.0f - x / 80.0f;// 1.0 .. 0.21, all inside 0.1 .. 1
				ramp.At( x, y ) = { t, t, t, 1.0f };
			}
		Settings s   = defaults;
		s.low        = 0.1f;
		s.randomness = 0.0f;
		s.length     = 1024.0f;
		s.angle      = 0.0f;
		row.Apply( s );
		CHECK( row.Frame( ramp ) );
		CHECK( row.Out( 0, 0 )[ 0 ] < row.Out( 63, 0 )[ 0 ] );   // now dark -> bright
		CHECK( row.Out( 0, 0 )[ 0 ] == row.In( 63, 0 )[ 0 ] );  // exactly reversed
		CHECK( row.Out( 63, 0 )[ 0 ] == row.In( 0, 0 )[ 0 ] );
		s.angle = 180.0f;
		row.Apply( s );
		CHECK( row.Frame( ramp ) );
		CHECK( row.OutputEqualsInput() );
		s.reverse = true;// reverse to the right = left, already sorted
		s.angle   = 0.0f;
		row.Apply( s );
		CHECK( row.Frame( ramp ) );
		CHECK( row.OutputEqualsInput() );
		CHECK( row.hostStateKept && !row.glError );
	}

	// -- Length bounds the streaks on a field that is all one span --
	{
		Picture field( 320, 180 );
		for( int y = 0; y < 180; ++y )
			for( int x = 0; x < 320; ++x )
			{
				const float t   = 0.4f + 0.55f * Hash( x, y, 11 );
				field.At( x, y ) = { t, t, t, 1.0f };
			}
		Settings s   = defaults;
		s.low        = 0.3f;
		s.length     = 32.0f;
		s.randomness = 0.0f;
		s.angle      = 0.0f;
		h.Apply( s );
		CHECK( h.Frame( field ) );
		const SpanReport r = CheckSpans( h, s );
		PrintReport( "noise field, Length 32", r );
		CHECK( r.Clean() );
		CHECK( r.longest == 32 );
		// The longest non-decreasing run in any row is at most one cell (+1:
		// the next cell's first pixel can happen to be brighter).
		int longestRun = 0;
		for( int y = 0; y < 180; ++y )
		{
			int run = 1;
			for( int x = 1; x < 320; ++x )
			{
				run        = h.Out( x, y )[ 0 ] >= h.Out( x - 1, y )[ 0 ] ? run + 1 : 1;
				longestRun = std::max( longestRun, run );
			}
		}
		CHECK( longestRun <= 34 );
		CHECK( longestRun >= 28 );
	}

	// -- Progressive: a still picture sorts in steps, then matches Sort exactly --
	{
		Settings s = defaults;
		s.length   = 64.0f;
		h.Apply( s );
		CHECK( h.Frame( land ) );
		const std::vector< std::uint8_t > exact = h.pixels;

		s.mode   = 1;
		s.settle = 1.0f;// 64 phases per second
		h.Apply( s );
		CHECK( h.Frame( land ) );// entering Progressive: starts unsorted, 1 phase
		CHECK( h.plugin.PhasesLastFrameForTests() == 1 );
		const std::vector< std::uint8_t > first = h.pixels;
		CHECK( first != exact );
		for( int i = 0; i < 20; ++i )
			h.Frame( land );
		CHECK( h.pixels != exact );// a third of the way: not there yet
		CHECK( h.pixels != first );
		h.Save( "prog_1_third.png" );
		for( int i = 0; i < 45; ++i )// past 1 s: >= 64 phases
			h.Frame( land );
		CHECK( h.pixels == exact );
		// And it stays put: no flicker on a still picture.
		bool stable = true;
		for( int i = 0; i < 30; ++i )
		{
			h.Frame( land );
			stable = stable && h.pixels == exact;
		}
		CHECK( stable );
		CHECK( !h.AnyMagenta() );

		// A gap (layer off for a second) starts over from the unsorted picture.
		CHECK( h.Frame( land, 1.0 ) );
		CHECK( h.pixels != exact );
		for( int i = 0; i < 70; ++i )
			h.Frame( land );
		CHECK( h.pixels == exact );

		// Settle 0 = sorted at once.
		s.settle = 0.0f;
		h.Apply( s );
		CHECK( h.Frame( land, 1.0 ) );// even right after a gap
		CHECK( h.pixels == exact );
	}

	// -- Progressive timing: seconds at 30 vs 60 fps, beats, frames --
	{
		auto runFor = [ & ]( double seconds, double fps, int unit, float settleValue, float bpm, long long& phases ) {
			Settings s = defaults;
			s.length   = 128.0f;
			s.mode     = 1;
			s.settle   = settleValue;
			s.unit     = unit;
			h.Apply( s );
			h.plugin.SetBeatInfo( bpm, 0.0f );
			h.Frame( land, 1.0 );// a gap: restart from the unsorted picture
			const long long start = h.plugin.PhasesForTests();
			const int       n     = static_cast< int >( std::lround( seconds * fps ) );
			for( int i = 0; i < n; ++i )
				h.Frame( land, 1.0 / fps );
			phases = h.plugin.PhasesForTests() - start;
			return h.pixels;
		};
		long long p30 = 0, p60 = 0, pBeats = 0, pFrames = 0;
		const auto at30 = runFor( 0.5, 30.0, 1, 2.0f, 120.0f, p30 );
		const auto at60 = runFor( 0.5, 60.0, 1, 2.0f, 120.0f, p60 );
		std::printf( "  Progressive, Settle 2 s, Length 128: %lld phases in 0.5 s at 30 fps, %lld at 60 fps\n", p30, p60 );
		CHECK( p30 == 32 && p60 == 32 );// 128 phases per 2 s, for 0.5 s
		CHECK( at30 == at60 );          // same phases -> the same picture, at any frame rate
		runFor( 0.5, 60.0, 2, 2.0f, 60.0f, pBeats );// 2 beats at 60 BPM = 2 s
		CHECK( pBeats == 32 );
		runFor( 0.5, 60.0, 2, 2.0f, 240.0f, pBeats );// 2 beats at 240 BPM = 0.5 s
		CHECK( pBeats == 128 );
		runFor( 10.0 / 60.0, 60.0, 0, 16.0f, 120.0f, pFrames );// 16 frames: 8 phases a frame
		CHECK( h.plugin.PhasesLastFrameForTests() == 8 );
	}

	// -- Live video: the input changes every frame --
	// Sort keeps no state: a frame's output depends on that frame only, so a
	// picture looks the same whatever came before it (no flicker of its own).
	{
		Picture moved = land;
		for( int y = 0; y < 180; ++y )
			for( int x = 0; x < 320; ++x )
				moved.At( x, y ) = land.px[ static_cast< size_t >( y ) * 320 + ( x + 7 ) % 320 ];
		h.Apply( defaults );
		CHECK( h.Frame( moved ) );
		const std::vector< std::uint8_t > fresh = h.pixels;
		CHECK( h.Frame( land ) );
		CHECK( h.Frame( moved ) );
		CHECK( h.pixels == fresh );

		// Progressive on a scrolling picture: every unkeyed pixel stays the
		// input of THIS frame, nothing from the padding, and every shown pixel
		// comes from this frame's own line (no ghost of an older frame).
		Settings s = defaults;
		s.mode     = 1;
		s.settle   = 1.0f;
		s.angle    = 0.0f;// lines = rows, so "own line" is easy to check
		h.Apply( s );
		bool clean = true, ownLine = true;
		for( int i = 0; i < 40; ++i )
		{
			Picture scrolled = land;
			for( int y = 0; y < 180; ++y )
				for( int x = 0; x < 320; ++x )
					scrolled.At( x, y ) = land.px[ static_cast< size_t >( y ) * 320 + ( x + 3 * i ) % 320 ];
			CHECK( h.Frame( scrolled ) );
			clean = clean && CheckSpans( h, s ).untouchedBad == 0 && !h.AnyMagenta();
			for( int y = 0; y < 180 && ownLine; y += 7 )
			{
				std::vector< std::uint32_t > row;
				for( int x = 0; x < 320; ++x )
				{
					std::uint32_t v;
					std::memcpy( &v, h.In( x, y ), 4 );
					row.push_back( v );
				}
				std::sort( row.begin(), row.end() );
				for( int x = 0; x < 320 && ownLine; ++x )
				{
					std::uint32_t v;
					std::memcpy( &v, h.Out( x, y ), 4 );
					ownLine = std::binary_search( row.begin(), row.end(), v );
				}
			}
		}
		CHECK( clean );
		CHECK( ownLine );
	}

	// -- Mix 0 is bit-exact, in both modes; Mix 50 is in between --
	for( int m : { 0, 1 } )
	{
		Settings s = defaults;
		s.mode     = m;
		s.mix      = 0.0f;
		h.Apply( s );
		CHECK( h.Frame( land ) );
		CHECK( h.OutputEqualsInput() );
	}
	{
		Settings s = defaults;
		h.Apply( s );
		CHECK( h.Frame( land ) );
		const std::vector< std::uint8_t > full = h.pixels;
		s.mix                                  = 50.0f;
		h.Apply( s );
		CHECK( h.Frame( land ) );
		int between = 0, changed = 0;
		for( size_t i = 0; i < full.size(); i += 4 )
			if( full[ i ] != h.uploaded[ i ] )
			{
				++changed;
				const int lo = std::min( full[ i ], h.uploaded[ i ] ), hi = std::max( full[ i ], h.uploaded[ i ] );
				between += h.pixels[ i ] >= lo && h.pixels[ i ] <= hi;
			}
		CHECK( changed > 1000 && between == changed );
	}

	// -- Feather: span ends fade to the input, the rest of the rule holds --
	{
		Settings s = defaults;
		s.feather  = 16.0f;
		h.Apply( s );
		CHECK( h.Frame( land ) );
		const std::vector< std::uint8_t > feathered = h.pixels;
		s.feather                                   = 0.0f;
		h.Apply( s );
		CHECK( h.Frame( land ) );
		CHECK( feathered != h.pixels );
		// Feathered is never further from the input than hard-edged.
		long long dHard = 0, dSoft = 0;
		for( size_t i = 0; i < feathered.size(); ++i )
		{
			dHard += std::abs( h.pixels[ i ] - h.uploaded[ i ] );
			dSoft += std::abs( feathered[ i ] - h.uploaded[ i ] );
		}
		CHECK( dSoft < dHard );
		CHECK( dSoft > dHard / 10 );
	}

	// -- A free angle: nothing from the padding, far-from-band pixels untouched --
	for( float angle : { 30.0f, 135.0f, 333.0f } )
	{
		Settings s = defaults;
		s.angle    = angle;
		s.low      = 0.6f;
		h.Apply( s );
		CHECK( h.Frame( land ) );
		CHECK( !h.AnyMagenta() );
		int bad = 0, dark = 0;
		for( int y = 1; y < h.h - 1; ++y )
			for( int x = 1; x < h.w - 1; ++x )
			{
				bool allDark = true;// the whole 3x3 is well below Low (Randomness moves it by 0.025)
				for( int dy = -1; dy <= 1 && allDark; ++dy )
					for( int dx = -1; dx <= 1; ++dx )
						allDark = allDark && Channel( h.In( x + dx, y + dy ), 0 ) < 0.5f;
				if( !allDark )
					continue;
				++dark;
				bad += std::memcmp( h.Out( x, y ), h.In( x, y ), 4 ) != 0;
			}
		CHECK( dark > 10000 );
		CHECK( bad == 0 );
		CHECK( !h.OutputEqualsInput() );
	}

	// -- Turning Angle never reallocates; a new input size does, once --
	{
		const int before = h.plugin.AllocationsForTests();
		Settings  s      = defaults;
		for( int a = 0; a <= 360; a += 15 )
		{
			s.angle = static_cast< float >( a );
			h.Apply( s );
			h.Frame( land );
		}
		CHECK( h.plugin.AllocationsForTests() == before );
		CHECK( h.Resize( 200, 120, 256, 128 ) );
		const Picture small = Landscape( 200, 120 );
		s.angle             = 90.0f;
		h.Apply( s );
		CHECK( h.Frame( small ) );
		CHECK( h.plugin.AllocationsForTests() == before + 1 );
		const SpanReport r = CheckSpans( h, s );
		CHECK( r.Clean() && r.spans > 100 );
		CHECK( h.Resize( 320, 180, 512, 256 ) );
	}

	// -- Transparent pixels are walls: a clip's shape is kept --
	{
		Picture cut = land;
		for( int y = 0; y < 180; ++y )
			for( int x = 100; x < 140; ++x )
				cut.At( x, y ).a = 0.0f;
		h.Apply( defaults );
		CHECK( h.Frame( cut ) );
		bool kept = true;
		for( int y = 0; y < 180; ++y )
			for( int x = 100; x < 140; ++x )
				kept = kept && h.Out( x, y )[ 3 ] == 0;
		CHECK( kept );
		CHECK( CheckSpans( h, defaults ).Clean() );
	}

	CHECK( h.hostStateKept );
	CHECK( !h.glError );
}

// ---------------------------------------------------------------------------
// 3. Snapshots for the eye
// ---------------------------------------------------------------------------
static void TestLook()
{
	Harness s;
	CHECK( s.Init( 640, 360, 1024, 512 ) );
	const Settings defaults;
	struct Shot
	{
		const char* name;
		Settings    settings;
	};
	std::vector< Shot > shots;
	shots.push_back( { "1_default.png", defaults } );
	Settings t = defaults;
	t.angle    = 0.0f;
	shots.push_back( { "2_right.png", t } );
	t         = defaults;
	t.reverse = true;
	shots.push_back( { "3_reverse.png", t } );
	t        = defaults;
	t.sortBy = 1;
	t.low    = 0.2f;
	shots.push_back( { "4_hue.png", t } );
	t            = defaults;
	t.length     = 1024.0f;
	t.randomness = 0.0f;
	shots.push_back( { "5_length1024.png", t } );
	t         = defaults;
	t.feather = 24.0f;
	shots.push_back( { "6_feather.png", t } );
	t       = defaults;
	t.angle = 60.0f;
	shots.push_back( { "7_angle60.png", t } );
	t        = defaults;
	t.low    = 0.75f;
	t.high   = 0.2f;
	shots.push_back( { "8_outside_band.png", t } );

	const Picture land = Landscape( 640, 360 );
	Picture       photo( 640, 360 );
	const bool    hasPhoto = LoadPhoto( photo );
	for( int which = 0; which < ( hasPhoto ? 2 : 1 ); ++which )
	{
		const Picture&    p      = which == 0 ? land : photo;
		const std::string prefix = which == 0 ? "land_" : "photo_";
		s.Apply( defaults );
		CHECK( s.Frame( p ) );
		s.SaveInput( prefix + "0_input.png" );
		for( const Shot& shot : shots )
		{
			s.Apply( shot.settings );
			CHECK( s.Frame( p ) );
			CHECK( !s.AnyMagenta() );
			s.Save( prefix + shot.name );
		}
		// Progressive, a quarter of the way into Settle.
		Settings prog = defaults;
		prog.mode     = 1;
		prog.settle   = 2.0f;
		s.Apply( prog );
		s.Frame( p, 1.0 );
		for( int i = 0; i < 30; ++i )
			s.Frame( p );
		s.Save( prefix + "9_progressive_half_second.png" );
	}
	CHECK( s.hostStateKept && !s.glError );
}

// ---------------------------------------------------------------------------
// 4. GPU time
// ---------------------------------------------------------------------------
static void TestSpeed()
{
	struct Size
	{
		int w, h, hw, hh;
	};
	for( const Size size : { Size{ 1920, 1080, 2048, 2048 }, Size{ 2048, 768, 2048, 1024 } } )
	{
		Harness    b;
		const bool inited = b.Init( size.w, size.h, size.hw, size.hh );
		CHECK( inited );
		if( !inited )
			continue;
		Picture land = Landscape( size.w, size.h );
		Picture photo( size.w, size.h );
		if( LoadPhoto( photo ) )
			land = photo;
		Picture bright( size.w, size.h );// the worst case: one span per cell everywhere
		for( int y = 0; y < size.h; ++y )
			for( int x = 0; x < size.w; ++x )
			{
				const float t   = 0.5f + 0.5f * Hash( x, y, 3 );
				bright.At( x, y ) = { t, t, t, 1.0f };
			}

		struct Case
		{
			const char* name;
			Settings    settings;
			bool        worst;
			bool        isDefault = false;// privzete nastavitve: preveri, da izhod ni vhod
		};
		const Settings  d;
		std::vector< Case > cases;
		Settings        t = d;
		t.mix             = 0.0f;
		cases.push_back( { "Mix 0 (one copy pass: the floor)", t, false } );
		cases.push_back( { "Sort, defaults (Length 256)", d, false, true } );
		t        = d;
		t.length = 8.0f;
		cases.push_back( { "Sort, Length 8", t, false } );
		t        = d;
		t.low    = 1.0f;
		t.high   = 1.0f;
		cases.push_back( { "Sort, nothing in band", t, false } );
		t        = d;
		t.angle  = 0.0f;
		cases.push_back( { "Sort, right (rows)", t, false } );
		t        = d;
		t.angle  = 45.0f;
		cases.push_back( { "Sort, 45 degrees", t, false } );
		t         = d;
		t.feather = 16.0f;
		cases.push_back( { "Sort, Feather 16", t, false } );
		t        = d;
		t.length = 1024.0f;
		cases.push_back( { "Sort, Length 1024", t, false } );
		cases.push_back( { "Sort, defaults, all one band", d, true } );
		t        = d;
		t.length = 1024.0f;
		cases.push_back( { "Sort, Length 1024, all one band", t, true } );
		t      = d;
		t.mode = 1;
		cases.push_back( { "Progressive, Settle 2 s (~2 phases)", t, false } );
		t.settle = 0.01f;
		cases.push_back( { "Progressive, 32 phases (the cap)", t, false } );
		cases.push_back( { "Progressive, 32 phases, all one band", t, true } );

		std::printf( "  %dx%d -- GPU ms per frame, GL_TIME_ELAPSED median (10th percentile) of 80:\n", size.w, size.h );
		for( const Case& c : cases )
		{
			b.Apply( c.settings );
			b.Upload( c.worst ? bright : land );
			double       p10 = 0.0;
			const double med = b.GpuMs( 80, &p10 );
			bool         ok  = b.gpuMsOk;
			if( c.isDefault )// izmerjena je bila prava pot, ne kopija vhoda
			{
				b.ReadBack();
				CHECK( !b.OutputEqualsInput() );
			}

			// Per pass group, 20th percentile of 25 frames' non-zero readings.
			b.plugin.profilePasses = true;
			constexpr int         kP = PixelSortPlugin::kPasses;
			std::vector< double > runs[ kP ];
			for( int i = 0; i < 25; ++i )
			{
				b.now += 1.0 / 60.0;
				ok = b.Process() && ok;
				for( int k = 0; k < kP; ++k )
					if( b.plugin.passMs[ k ] > 0.0 )
						runs[ k ].push_back( b.plugin.passMs[ k ] );
			}
			b.plugin.profilePasses = false;
			CHECK( ok );
			double pass[ kP ];
			for( int k = 0; k < kP; ++k )
			{
				std::sort( runs[ k ].begin(), runs[ k ].end() );
				pass[ k ] = runs[ k ].empty() ? 0.0 : runs[ k ][ runs[ k ].size() / 5 ];
			}
			std::printf( "    %-40s %6.2f ms (p10 %5.2f) | key %.2f walls %.2f init %.2f merges %.2f reseed %.2f steps %.2f output %.2f\n",
			             c.name, med, p10, pass[ 0 ], pass[ 1 ], pass[ 2 ], pass[ 3 ], pass[ 4 ], pass[ 5 ], pass[ 6 ] );
		}
		CHECK( b.hostStateKept && !b.glError );
	}
}

int main()
{
	CGLContextObj ctx = CreateContext();
	if( !ctx )
	{
		std::printf( "FAIL no OpenGL 4.1 context\n" );
		return 1;
	}
	TestMath();
	TestPlugin();
	TestLook();
	TestSpeed();
	CGLSetCurrentContext( nullptr );
	CGLDestroyContext( ctx );
	std::printf( "%d checks, %d failed\n", checks, failures );
	return failures == 0 ? 0 : 1;
}
