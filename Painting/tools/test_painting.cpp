// Tests for P6 Overlay Paint, no Resolume and no window:
//
//   1. PaintMath, the CPU decisions (work size, tap step, tensor smoothing).
//   2. The REAL PaintingPlugin class with its real shaders, run offscreen in a
//      CGL context the way Arena runs it: a host FBO bound, a picture inside a
//      larger padded texture (the padding painted magenta, so anything that
//      reads it shows), ProcessOpenGL once per frame.
//   3. GPU time per frame at 1920x1080, measured with GL timer queries.
//
// Writes PNG snapshots to build/tests/ so the look can be judged by eye: a
// synthetic, deliberately non-symmetric landscape, and a real photograph when
// macOS's default wallpaper is on disk. Run via tools/run_tests.sh.
#include "PaintMath.h"
#include "PaintingPlugin.h"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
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

// ---------------------------------------------------------------------------
// 1. PaintMath
// ---------------------------------------------------------------------------
static void TestMath()
{
	using namespace paintmath;

	CHECK( QualityFromIndex( 0 ) == Quality::Full );
	CHECK( QualityFromIndex( 1 ) == Quality::Half );
	CHECK( QualityFromIndex( 2 ) == Quality::Quarter );
	CHECK( QualityFromIndex( 9 ) == Quality::Half );
	CHECK( QualityFromIndex( -1 ) == Quality::Half );
	CHECK( QualityDivisor( Quality::Full ) == 1 );
	CHECK( QualityDivisor( Quality::Half ) == 2 );
	CHECK( QualityDivisor( Quality::Quarter ) == 4 );

	CHECK( WorkSize( 1920, 2 ) == 960 );
	CHECK( WorkSize( 1080, 4 ) == 270 );
	CHECK( WorkSize( 1081, 4 ) == 271 );// the last row is kept, not dropped
	CHECK( WorkSize( 3, 4 ) == 1 );
	CHECK( WorkSize( 0, 2 ) == 0 );
	CHECK( WorkSize( 100, 0 ) == 100 );

	// Every work pixel up to kMaxStepsPerRadius, then a bounded tap count.
	CHECK( TapStep( 2.0f ) == 1.0f );
	CHECK( TapStep( kMaxStepsPerRadius ) == 1.0f );
	CHECK_NEAR( TapStep( 32.0f ), 32.0f / kMaxStepsPerRadius, 1e-6 );
	CHECK( TapStep( NAN ) == 1.0f );
	CHECK_NEAR( 32.0f / TapStep( 32.0f ), kMaxStepsPerRadius, 1e-5 );

	// Coarse source levels: a tap never averages more than its own cell.
	CHECK( SourceLevel( 1.0f ) == 0 );
	CHECK( SourceLevel( 1.99f ) == 0 );
	CHECK( SourceLevel( 2.0f ) == 1 );
	CHECK( SourceLevel( 3.9f ) == 1 );
	CHECK( SourceLevel( 4.0f ) == 2 );
	CHECK( SourceLevel( 1000.0f ) == kMaxSourceLevel );
	CHECK( SourceLevel( NAN ) == 0 );
	// The flow runs at half the work resolution, never below a quarter picture.
	CHECK( FlowDivisor( 1 ) == 2 );
	CHECK( FlowDivisor( 2 ) == 4 );
	CHECK( FlowDivisor( 4 ) == 4 );

	// Tensor smoothing is the same in OUTPUT px at every Quality.
	CHECK_NEAR( FlowSigma( 10.0f, 1 ), 5.0, 1e-6 );
	CHECK_NEAR( FlowSigma( 10.0f, 2 ) * 2.0f, FlowSigma( 10.0f, 1 ), 1e-6 );
	CHECK( FlowSigma( 2.0f, 4 ) >= 0.75f );
	CHECK( FlowSigma( NAN, 1 ) > 0.0f );
	CHECK( BlurTaps( 2.0f ) == 5 );
	CHECK( BlurTaps( 1000.0f ) == kMaxBlurTaps );
	CHECK( BlurTaps( 0.0f ) == 0 );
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
	const int   ix = static_cast< int >( std::floor( x ) ), iy = static_cast< int >( std::floor( y ) );
	float       fx = x - ix, fy = y - iy;
	fx             = fx * fx * ( 3 - 2 * fx );
	fy             = fy * fy * ( 3 - 2 * fy );
	const float a = Hash( ix, iy, seed ), b = Hash( ix + 1, iy, seed ), c = Hash( ix, iy + 1, seed ), d = Hash( ix + 1, iy + 1, seed );
	return ( a + ( b - a ) * fx ) * ( 1 - fy ) + ( c + ( d - c ) * fx ) * fy;
}

struct Picture
{
	int                 w, h;
	std::vector< Rgba > px;
	Picture( int width, int height, Rgba fill = { 0.3f, 0.3f, 0.3f, 1.0f } ) :
		w( width ), h( height ), px( width * height, fill ) {}
	Rgba& At( int x, int y ) { return px[ y * w + x ]; }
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
				const float k = std::min( std::max( r - d + 0.5f, 0.0f ), 1.0f );// 1 px anti-aliased rim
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

// A non-symmetric "natural-ish" scene: sky gradient, sun, textured hills, a red
// disc, a field of diagonal stripes, block letters, fine noise everywhere. Not
// mirror-symmetric in either axis, so a flipped or mirrored pass cannot hide.
Picture Landscape( int w, int h )
{
	Picture p( w, h );
	const float horizon = 0.55f * h;
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
		{
			const float hill = horizon + 0.07f * h * std::sin( x * 6.0f / w + 0.7f ) + 0.03f * h * std::sin( x * 17.0f / w );
			if( y < hill )
			{
				const float t = static_cast< float >( y ) / hill;
				p.At( x, y )  = { 0.22f + 0.6f * t, 0.42f + 0.38f * t, 0.85f - 0.15f * t, 1.0f };
			}
			else
			{
				const float n = 0.55f * ValueNoise( x / 9.0f, y / 6.0f, 1 ) + 0.3f * ValueNoise( x / 3.0f, y / 3.0f, 2 ) + 0.15f * ValueNoise( x / 30.0f, y / 30.0f, 3 );
				p.At( x, y )  = { 0.12f + 0.25f * n, 0.32f + 0.35f * n, 0.08f + 0.12f * n, 1.0f };
			}
		}
	p.Disc( 0.2f * w, 0.18f * h, 0.08f * h, { 1.0f, 0.85f, 0.35f, 1.0f } );
	p.Disc( 0.68f * w, 0.62f * h, 0.09f * h, { 0.8f, 0.15f, 0.1f, 1.0f } );
	// Diagonal stripes, 30 degrees, bottom right.
	for( int y = static_cast< int >( 0.74f * h ); y < h; ++y )
		for( int x = static_cast< int >( 0.55f * w ); x < w; ++x )
		{
			const float u = x * 0.5f + y * 0.866f;
			const float s = 0.5f + 0.5f * std::sin( u * 6.2831853f / ( 0.035f * h ) );
			p.At( x, y )  = { 0.85f - 0.45f * s, 0.7f - 0.4f * s, 0.25f - 0.15f * s, 1.0f };
		}
	// Block letters "P6" on a dark plate, bottom left.
	const int u  = std::max( 2, h / 45 );
	const int x0 = static_cast< int >( 0.06f * w ), y0 = static_cast< int >( 0.72f * h );
	p.Rect( x0 - u, y0 - u, 13 * u, 9 * u, { 0.08f, 0.08f, 0.12f, 1.0f } );
	const Rgba ink = { 0.95f, 0.95f, 0.9f, 1.0f };
	p.Rect( x0, y0, u, 7 * u, ink );          // P stem
	p.Rect( x0, y0, 4 * u, u, ink );          // P top
	p.Rect( x0 + 3 * u, y0, u, 4 * u, ink );  // P bowl right
	p.Rect( x0, y0 + 3 * u, 4 * u, u, ink );  // P bowl bottom
	p.Rect( x0 + 6 * u, y0, 5 * u, u, ink );  // 6 top
	p.Rect( x0 + 6 * u, y0, u, 7 * u, ink );  // 6 left
	p.Rect( x0 + 6 * u, y0 + 6 * u, 5 * u, u, ink );
	p.Rect( x0 + 10 * u, y0 + 3 * u, u, 4 * u, ink );
	p.Rect( x0 + 6 * u, y0 + 3 * u, 5 * u, u, ink );
	p.Noise( 0.03f, 7 );
	return p;
}

// macOS's default wallpaper (a photograph of Lake Tahoe), scaled to w x h.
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
	std::vector< std::uint8_t > bytes( p.w * p.h * 4 );
	CGColorSpaceRef             space = CGColorSpaceCreateDeviceRGB();
	CGContextRef                ctx   = CGBitmapContextCreate( bytes.data(), p.w, p.h, 8, p.w * 4, space, kCGImageAlphaPremultipliedLast );
	CGContextSetInterpolationQuality( ctx, kCGInterpolationHigh );
	CGContextDrawImage( ctx, CGRectMake( 0, 0, p.w, p.h ), image );
	CGContextRelease( ctx );
	CGColorSpaceRelease( space );
	CGImageRelease( image );
	for( int i = 0; i < p.w * p.h; ++i )// bitmap memory is top row first, like Picture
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
	P_RADIUS = 0,
	P_STRETCH,
	P_SHARPNESS,
	P_HARDNESS,
	P_BRUSH,
	P_CANVAS,
	P_EDGES,
	P_SATURATION,
	P_QUALITY,
	P_MIX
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
		FFGLViewportStruct vp = { 0, 0, static_cast< GLuint >( w ), static_cast< GLuint >( h ) };
		return plugin.InitGL( &vp ) == FF_SUCCESS;
	}

	// A new input size, as when a clip of another resolution is dropped on the layer.
	bool Resize( int width, int height, int hwWidth, int hwHeight )
	{
		w  = width;
		h  = height;
		hw = hwWidth;
		hh = hwHeight;
		// The padding is opaque magenta: a kernel that reads past the picture
		// drags magenta in, which no test picture contains.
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
			const Rgba& c          = p.px[ ( h - 1 - i / w ) * w + i % w ];
			uploaded[ i * 4 + 0 ] = std::uint8_t( std::lround( c.r * c.a * 255.0f ) );// premultiplied, like Arena
			uploaded[ i * 4 + 1 ] = std::uint8_t( std::lround( c.g * c.a * 255.0f ) );
			uploaded[ i * 4 + 2 ] = std::uint8_t( std::lround( c.b * c.a * 255.0f ) );
			uploaded[ i * 4 + 3 ] = std::uint8_t( std::lround( c.a * 255.0f ) );
		}
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, uploaded.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
	}

	// One host frame: bind the host FBO, call ProcessOpenGL, read back.
	bool Frame( const Picture& p )
	{
		Upload( p );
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
		const bool ok = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS;
		hostStateKept = hostStateKept && glIsEnabled( GL_BLEND );
		glDisable( GL_BLEND );

		GLint fbo = -1, vpNow[ 4 ] = {};
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &fbo );
		glGetIntegerv( GL_VIEWPORT, vpNow );
		hostStateKept = hostStateKept && fbo == static_cast< GLint >( hostFbo ) && vpNow[ 2 ] == w && vpNow[ 3 ] == h;
		glError       = glError || glGetError() != GL_NO_ERROR;
		return ok;
	}

	// GPU milliseconds for one ProcessOpenGL: median of `frames`, and the 10th
	// percentile (the frame's own cost when another process shares the GPU;
	// the very minimum is not trusted, single queries sometimes come back
	// short).
	// gpuMsOk pove, ali je vsak ProcessOpenGL pri tem vrnil FF_SUCCESS.
	double GpuMs( int frames, double* minimum = nullptr )
	{
		bool ok = true;
		for( int i = 0; i < 20; ++i )// warm-up: allocation, first use, GPU clocks
			ok = Process() && ok;
		glFinish();
		std::vector< double > ms;
		for( int i = 0; i < frames; ++i )
		{
			glBeginQuery( GL_TIME_ELAPSED, timer );
			ok = Process() && ok;
			glEndQuery( GL_TIME_ELAPSED );
			GLuint64 ns = 0;
			glGetQueryObjectui64v( timer, GL_QUERY_RESULT, &ns );
			ms.push_back( static_cast< double >( ns ) / 1e6 );
		}
		std::sort( ms.begin(), ms.end() );
		if( minimum )
			*minimum = ms[ ms.size() / 10 ];// 10th percentile: single queries sometimes come back short
		gpuMsOk = ok;
		return ms[ ms.size() / 2 ];
	}

	// Prebere izhod zadnjega Process() iz gostiteljevega FBO.
	void ReadBack()
	{
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		pixels.assign( static_cast< size_t >( w ) * h * 4, 0 );
		glReadPixels( 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
	}

	// Picture coordinates are top-down (y = 0 at the top), GL rows bottom-up.
	float At( int x, int y, int channel ) const
	{
		return pixels[ ( static_cast< size_t >( h - 1 - y ) * w + x ) * 4 + channel ] / 255.0f;
	}
	float Luma( int x, int y ) const
	{
		return 0.2126f * At( x, y, 0 ) + 0.7152f * At( x, y, 1 ) + 0.0722f * At( x, y, 2 );
	}
	void Save( const std::string& name ) const
	{
		WritePng( std::string( TEST_OUT_DIR ) + "/" + name, pixels, w, h );
	}
	// A 1:1 crop, picture coordinates (top-left origin).
	void SaveCrop( const std::string& name, int x0, int y0, int cw, int ch ) const
	{
		std::vector< std::uint8_t > crop( static_cast< size_t >( cw ) * ch * 4 );
		for( int y = 0; y < ch; ++y )// crop rows bottom-up too, for WritePng
			for( int x = 0; x < cw; ++x )
				for( int c = 0; c < 4; ++c )
					crop[ ( static_cast< size_t >( ch - 1 - y ) * cw + x ) * 4 + c ] = pixels[ ( static_cast< size_t >( h - 1 - ( y0 + y ) ) * w + x0 + x ) * 4 + c ];
		WritePng( std::string( TEST_OUT_DIR ) + "/" + name, crop, cw, ch );
	}
	void SaveInput( const std::string& name ) const
	{
		WritePng( std::string( TEST_OUT_DIR ) + "/" + name, uploaded, w, h );
	}
	void Set( unsigned int index, float value )
	{
		plugin.SetFloatParameter( index, value );
	}
	void Extras( float brush, float canvas, float edges, float saturation )
	{
		Set( P_BRUSH, brush );
		Set( P_CANVAS, canvas );
		Set( P_EDGES, edges );
		Set( P_SATURATION, saturation );
	}
	void Defaults()
	{
		Set( P_RADIUS, 10.0f );
		Set( P_STRETCH, 1.0f );
		Set( P_SHARPNESS, 8.0f );
		Set( P_HARDNESS, 8.0f );
		Extras( 40.0f, 15.0f, 30.0f, 115.0f );
		Set( P_QUALITY, 2.0f );
		Set( P_MIX, 100.0f );
	}

	// Flow texture readback: ( cos 2t, sin 2t, A, strength ) per work texel.
	std::vector< float > Flow()
	{
		const int            fw = plugin.FlowWidthForTests(), fh = plugin.FlowHeightForTests();
		std::vector< float > f( static_cast< size_t >( fw ) * fh * 4 );
		glBindTexture( GL_TEXTURE_2D, plugin.FlowTextureForTests() );
		glGetTexImage( GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, f.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
		return f;
	}

	PaintingPlugin              plugin;
	std::vector< std::uint8_t > pixels, uploaded;
	int                         w = 0, h = 0, hw = 0, hh = 0;
	bool                        hostStateKept = true;
	bool                        glError       = false;
	bool                        gpuMsOk       = true;

private:
	GLuint inputTex = 0, outTex = 0, hostFbo = 0, timer = 0;
};

// Mean and variance of luma in a box of the last frame (output) or of a picture.
void BoxStats( const Harness& hn, int x0, int y0, int bw, int bh, double& mean, double& variance )
{
	double s = 0, s2 = 0;
	for( int y = y0; y < y0 + bh; ++y )
		for( int x = x0; x < x0 + bw; ++x )
		{
			const double l = hn.Luma( x, y );
			s += l;
			s2 += l * l;
		}
	const double n = static_cast< double >( bw ) * bh;
	mean           = s / n;
	variance       = s2 / n - mean * mean;
}

void PictureStats( const Picture& p, int x0, int y0, int bw, int bh, double& mean, double& variance )
{
	double s = 0, s2 = 0;
	for( int y = y0; y < y0 + bh; ++y )
		for( int x = x0; x < x0 + bw; ++x )
		{
			const Rgba&  c = p.px[ y * p.w + x ];
			const double l = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
			s += l;
			s2 += l * l;
		}
	const double n = static_cast< double >( bw ) * bh;
	mean           = s / n;
	variance       = s2 / n - mean * mean;
}

// Width in px of the 10 %..90 % rise of a row-averaged profile across a
// vertical edge, between columns x0 and x1.
double EdgeWidth( const Harness& hn, int x0, int x1, int y0, int y1 )
{
	std::vector< double > profile;
	for( int x = x0; x < x1; ++x )
	{
		double s = 0;
		for( int y = y0; y < y1; ++y )
			s += hn.Luma( x, y );
		profile.push_back( s / ( y1 - y0 ) );
	}
	const double lo = profile.front(), hi = profile.back();
	double       a = -1, b = -1;
	for( size_t i = 0; i < profile.size(); ++i )
	{
		const double t = ( profile[ i ] - lo ) / ( hi - lo );
		if( a < 0 && t > 0.1 )
			a = static_cast< double >( i ) - ( t - 0.1 ) / std::max( 1e-6, t - ( i > 0 ? ( profile[ i - 1 ] - lo ) / ( hi - lo ) : 0.0 ) );
		if( b < 0 && t > 0.9 )
			b = static_cast< double >( i ) - ( t - 0.9 ) / std::max( 1e-6, t - ( i > 0 ? ( profile[ i - 1 ] - lo ) / ( hi - lo ) : 0.0 ) );
	}
	return ( a < 0 || b < 0 ) ? 1e9 : b - a;
}

// Horizontal distance at which the luma autocorrelation of the output falls
// below 0.5: how wide a "stroke" is.
double CorrelationLength( const Harness& hn )
{
	double s = 0, s2 = 0;
	int    n = 0;
	for( int y = 8; y < hn.h - 8; ++y )
		for( int x = 8; x < hn.w - 8; ++x )
		{
			s += hn.Luma( x, y );
			s2 += hn.Luma( x, y ) * hn.Luma( x, y );
			++n;
		}
	const double mean = s / n, var = s2 / n - mean * mean;
	for( int d = 1; d < 60; ++d )
	{
		double c = 0;
		int    m = 0;
		for( int y = 8; y < hn.h - 8; ++y )
			for( int x = 8; x + d < hn.w - 8; ++x )
			{
				c += ( hn.Luma( x, y ) - mean ) * ( hn.Luma( x + d, y ) - mean );
				++m;
			}
		if( c / m / var < 0.5 )
			return d;
	}
	return 60;
}
}// namespace

static void TestPlugin()
{
	Harness h;
	if( !h.Init( 160, 90, 256, 128 ) )
	{
		std::printf( "FAIL could not init the harness / the plugin\n" );
		++failures;
		return;
	}

	// -- Defaults are what the panel says --
	CHECK_NEAR( h.plugin.GetFloatParameter( P_RADIUS ), 10.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_STRETCH ), 1.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_SHARPNESS ), 8.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_HARDNESS ), 8.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_BRUSH ), 40.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_CANVAS ), 15.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_EDGES ), 30.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_SATURATION ), 115.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_QUALITY ), 2.0, 1e-6 );// Quarter
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MIX ), 100.0, 1e-6 );

	// -- Setters clamp, never fail --
	h.Set( P_RADIUS, 1000.0f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_RADIUS ), 32.0, 1e-6 );
	h.Set( P_RADIUS, NAN );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_RADIUS ), 2.0, 1e-6 );
	h.Set( P_QUALITY, 7.0f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_QUALITY ), 2.0, 1e-6 );
	h.Set( P_QUALITY, 0.0f );
	h.Set( P_QUALITY, NAN );// NaN: privzeta vrednost (Quarter), ne Half
	CHECK_NEAR( h.plugin.GetFloatParameter( P_QUALITY ), 2.0, 1e-6 );
	h.Set( P_SATURATION, -5.0f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_SATURATION ), 0.0, 1e-6 );
	CHECK( h.plugin.SetFloatParameter( 99, 1.0f ) == FF_SUCCESS );
	CHECK( h.plugin.SetTextParameter( 0, "x" ) == FF_SUCCESS );
	h.Defaults();

	// -- Vsaka shranjena lokacija uniforme je veljavna (ni -1) --
	// Program::Location shrani lokacijo ob prvi rabi imena, zato najprej en
	// okvir po glavni poti in en z Mix 0; potem so v predpomnilniku vsa imena,
	// ki jih C++ nastavlja: 10 vzorcevalnikov iz InitGL in 25 uniform okvirja.
	{
		const Picture grey( 160, 90, { 0.5f, 0.4f, 0.3f, 1.0f } );
		CHECK( h.Frame( grey ) );
		h.Set( P_MIX, 0.0f );
		CHECK( h.Frame( grey ) );
		h.Set( P_MIX, 100.0f );
		const auto uniforms = h.plugin.UniformLocationsForTests();
		int        missing  = 0;
		for( const auto& u : uniforms )
			if( u.location < 0 )
			{
				std::printf( "  uniform %s/%s: location -1\n", u.program, u.name );
				++missing;
			}
		CHECK( missing == 0 );
		CHECK( uniforms.size() == 35 );
	}

	// -- A flat colour stays exactly that colour, at every Quality --
	// (Brush / Canvas / Edges off, Saturation 100 %: the Kuwahara of a flat
	// field is the field.)
	const Picture flat( 160, 90, { 0.6f, 0.3f, 0.2f, 1.0f } );
	h.Extras( 0.0f, 0.0f, 0.0f, 100.0f );
	for( int q = 0; q < 3; ++q )
	{
		h.Set( P_QUALITY, static_cast< float >( q ) );
		CHECK( h.Frame( flat ) );
		int worst = 0;
		for( size_t i = 0; i < h.pixels.size(); ++i )
			worst = std::max( worst, std::abs( int( h.pixels[ i ] ) - int( h.uploaded[ i ] ) ) );
		CHECK( worst <= 1 );
		CHECK( h.plugin.WorkWidthForTests() == paintmath::WorkSize( 160, paintmath::QualityDivisor( paintmath::QualityFromIndex( q ) ) ) );
	}
	// Buffers are built on a real size or Quality change only, never per frame.
	{
		const int before = h.plugin.AllocationsForTests();
		for( int i = 0; i < 5; ++i )
			CHECK( h.Frame( flat ) );
		h.Set( P_RADIUS, 30.0f );// a Radius change needs no new buffers either
		CHECK( h.Frame( flat ) );
		h.Set( P_RADIUS, 10.0f );
		CHECK( h.plugin.AllocationsForTests() == before );
		h.Set( P_QUALITY, 0.0f );
		CHECK( h.Frame( flat ) );
		CHECK( h.plugin.AllocationsForTests() == before + 1 );
	}
	// With the brush and canvas on, it is textured but the same colour on average.
	h.Extras( 40.0f, 15.0f, 30.0f, 100.0f );
	h.Set( P_QUALITY, 1.0f );
	CHECK( h.Frame( flat ) );
	{
		double r = 0, g = 0, b = 0;
		for( int y = 0; y < 90; ++y )
			for( int x = 0; x < 160; ++x )
			{
				r += h.At( x, y, 0 );
				g += h.At( x, y, 1 );
				b += h.At( x, y, 2 );
			}
		CHECK_NEAR( r / 14400, 0.6, 0.02 );
		CHECK_NEAR( g / 14400, 0.3, 0.015 );
		CHECK_NEAR( b / 14400, 0.2, 0.015 );
	}
	// Saturation 200 % pushes it away from grey; 0 % makes it grey.
	h.Extras( 0.0f, 0.0f, 0.0f, 0.0f );
	CHECK( h.Frame( flat ) );
	CHECK_NEAR( h.At( 80, 45, 0 ), h.At( 80, 45, 2 ), 1.0 / 255 );
	h.Extras( 0.0f, 0.0f, 0.0f, 200.0f );
	CHECK( h.Frame( flat ) );
	CHECK( h.At( 80, 45, 0 ) - h.At( 80, 45, 2 ) > 0.4 + 0.2 );

	// -- Alpha: kept, and the colour stays premultiplied --
	h.Extras( 40.0f, 15.0f, 30.0f, 200.0f );
	const Picture halfAlpha( 160, 90, { 0.6f, 0.3f, 0.2f, 0.5f } );
	CHECK( h.Frame( halfAlpha ) );
	{
		bool ok = true;
		for( int y = 0; y < 90; ++y )
			for( int x = 0; x < 160; ++x )
				ok = ok && std::fabs( h.At( x, y, 3 ) - 0.5f ) <= 1.5f / 255 && h.At( x, y, 0 ) <= h.At( x, y, 3 ) + 1.0f / 255;
		CHECK( ok );
	}
	const Picture clear( 160, 90, { 0.0f, 0.0f, 0.0f, 0.0f } );
	CHECK( h.Frame( clear ) );
	{
		int worst = 0;
		for( std::uint8_t v : h.pixels )
			worst = std::max( worst, int( v ) );
		CHECK( worst == 0 );
	}

	// -- Edge-preserving: noise inside a region flattens, the edge stays hard --
	Picture edge( 160, 90, { 0.2f, 0.2f, 0.2f, 1.0f } );
	edge.Rect( 80, 0, 80, 90, { 0.8f, 0.8f, 0.8f, 1.0f } );
	edge.Noise( 0.08f, 3 );
	h.Extras( 0.0f, 0.0f, 0.0f, 100.0f );
	h.Set( P_RADIUS, 8.0f );
	for( int q = 0; q < 3; ++q )
	{
		h.Set( P_QUALITY, static_cast< float >( q ) );
		CHECK( h.Frame( edge ) );
		double inMean, inVar, outMean, outVar;
		PictureStats( edge, 10, 20, 55, 50, inMean, inVar );
		BoxStats( h, 10, 20, 55, 50, outMean, outVar );
		CHECK( outVar < inVar / 4.0 );          // flattened
		CHECK_NEAR( outMean, inMean, 0.01 );    // without changing the colour
		const double width = EdgeWidth( h, 70, 90, 10, 80 );
		// A hard step stays a step: <= 3 px at every Quality. (Full was
		// <= 2 px before the tap grid got sparser: at Radius 8 the taps are
		// now 3.2 px apart and read the 2x box copy, which softens the
		// sector means right at the edge by about half a pixel.)
		CHECK( width <= 3.0 );
		if( width > 3.0 )
			std::printf( "  edge at quality %d is %.2f px wide (in var %.5f out %.5f)\n", q, width, inVar, outVar );
		if( q == 0 )
			h.Save( "edge_full.png" );
	}

	// -- The flow pass measures the stripe direction --
	// Stripes running at `deg` in picture coordinates (y down); GL's y is up,
	// so the measured angle must be -deg (mod 180).
	{
		Harness s;
		CHECK( s.Init( 128, 128, 256, 256 ) );
		s.Set( P_QUALITY, 0.0f );
		s.Set( P_RADIUS, 6.0f );
		for( double deg : { 0.0, 30.0, 75.0, 120.0, 160.0 } )
		{
			const double rad = deg * M_PI / 180.0;
			Picture      p( 128, 128 );
			for( int y = 0; y < 128; ++y )
				for( int x = 0; x < 128; ++x )
				{
					const double across = -( x + 0.5 ) * std::sin( rad ) + ( y + 0.5 ) * std::cos( rad );
					const float  v      = static_cast< float >( 0.5 + 0.4 * std::sin( across * 2.0 * M_PI / 9.0 ) );
					p.At( x, y )        = { v, v * 0.8f, 0.3f, 1.0f };
				}
			CHECK( s.Frame( p ) );
			const std::vector< float > f  = s.Flow();
			const int                  fw = s.plugin.FlowWidthForTests(), fh = s.plugin.FlowHeightForTests();
			const size_t               c  = ( static_cast< size_t >( fh / 2 ) * fw + fw / 2 ) * 4;
			double                     gl = 0.5 * std::atan2( f[ c + 1 ], f[ c ] ) * 180.0 / M_PI;// GL angle
			double                     d  = std::fmod( gl + deg + 360.0, 180.0 );                  // gl should be -deg
			d                             = std::min( d, 180.0 - d );
			CHECK( d < 3.0 );
			CHECK( f[ c + 2 ] > 0.8f );// a clean stripe pattern is strongly anisotropic
			if( d >= 3.0 )
				std::printf( "  stripes at %.0f deg measured %.2f (GL), off by %.2f\n", deg, gl, d );
		}
		CHECK( s.hostStateKept );
		CHECK( !s.glError );
		s.plugin.DeInitGL();
	}

	// -- Radius sets the stroke size --
	{
		Harness r;
		CHECK( r.Init( 320, 180, 512, 256 ) );
		Picture noise( 320, 180 );
		for( int y = 0; y < 180; ++y )
			for( int x = 0; x < 320; ++x )
			{
				const float v   = 0.6f * ValueNoise( x / 2.0f, y / 2.0f, 11 ) + 0.4f * Hash( x, y, 12 );
				noise.At( x, y ) = { v, 0.5f * v + 0.2f, 1.0f - v, 1.0f };
			}
		r.Set( P_QUALITY, 0.0f );
		r.Extras( 0.0f, 0.0f, 0.0f, 100.0f );
		double length[ 3 ];
		const float radii[ 3 ] = { 4.0f, 10.0f, 20.0f };
		for( int i = 0; i < 3; ++i )
		{
			r.Set( P_RADIUS, radii[ i ] );
			CHECK( r.Frame( noise ) );
			length[ i ] = CorrelationLength( r );
		}
		std::printf( "  stroke size (autocorrelation length): radius 4 -> %.0f px, 10 -> %.0f px, 20 -> %.0f px\n", length[ 0 ], length[ 1 ], length[ 2 ] );
		CHECK( length[ 1 ] > length[ 0 ] * 1.4 );
		CHECK( length[ 2 ] > length[ 1 ] * 1.4 );
		r.plugin.DeInitGL();
	}

	// -- No bleed at the frame edges: magenta padding never shows --
	// A grey picture stays grey everywhere (brush/canvas/edges are colourless
	// multipliers on grey), at every Quality and the largest Radius.
	h.Defaults();
	h.Set( P_RADIUS, 32.0f );
	h.Set( P_STRETCH, 3.0f );
	const Picture grey( 160, 90, { 0.5f, 0.5f, 0.5f, 1.0f } );
	for( int q = 0; q < 3; ++q )
	{
		h.Set( P_QUALITY, static_cast< float >( q ) );
		CHECK( h.Frame( grey ) );
		float tint = 0.0f;
		for( int y = 0; y < 90; ++y )
			for( int x = 0; x < 160; ++x )
				tint = std::max( tint, std::max( std::fabs( h.At( x, y, 0 ) - h.At( x, y, 1 ) ), std::fabs( h.At( x, y, 2 ) - h.At( x, y, 1 ) ) ) );
		CHECK( tint <= 1.0f / 255 );
	}
	// ... nor in a coloured picture right at the border: the edge row of a
	// red picture is still red, not pink.
	h.Defaults();
	const Picture red( 160, 90, { 0.8f, 0.1f, 0.1f, 1.0f } );
	for( int q = 0; q < 3; ++q )
	{
		h.Set( P_QUALITY, static_cast< float >( q ) );
		h.Set( P_RADIUS, 32.0f );
		CHECK( h.Frame( red ) );
		float blue = 0.0f;
		for( int x = 0; x < 160; ++x )
			blue = std::max( { blue, h.At( x, 0, 2 ), h.At( x, 89, 2 ) } );
		for( int y = 0; y < 90; ++y )
			blue = std::max( { blue, h.At( 0, y, 2 ), h.At( 159, y, 2 ) } );
		CHECK( blue < 0.15f );
	}

	// -- Mix 0 is the untouched input, bit for bit --
	h.Defaults();
	h.Set( P_MIX, 0.0f );
	const Picture land = Landscape( 160, 90 );
	CHECK( h.Frame( land ) );
	CHECK( h.pixels == h.uploaded );
	h.Set( P_MIX, 100.0f );
	CHECK( h.Frame( land ) );
	CHECK( h.pixels != h.uploaded );

	// -- A new input size reallocates and still renders correctly --
	CHECK( h.Resize( 200, 120, 256, 128 ) );
	h.Extras( 0.0f, 0.0f, 0.0f, 100.0f );
	h.Set( P_QUALITY, 2.0f );
	const Picture flat2( 200, 120, { 0.25f, 0.5f, 0.75f, 1.0f } );
	CHECK( h.Frame( flat2 ) );
	CHECK( h.plugin.WorkWidthForTests() == 50 );
	CHECK( h.plugin.WorkHeightForTests() == 30 );
	{
		int worst = 0;
		for( size_t i = 0; i < h.pixels.size(); ++i )
			worst = std::max( worst, std::abs( int( h.pixels[ i ] ) - int( h.uploaded[ i ] ) ) );
		CHECK( worst <= 1 );
	}

	// -- Host state, GL errors --
	CHECK( h.hostStateKept );
	CHECK( !h.glError );
	h.plugin.DeInitGL();
}

// Snapshots for the eye, and the 1080p timing.
// The default must fit this at 1920x1080, as the 10th percentile of 80
// frames' GL_TIME_ELAPSED: the median is mostly whatever else shares the GPU (Arena
// itself was rendering during these tests), a low percentile is the frame's own
// cost.
constexpr double kDefaultBudgetMs = 1.0;

// GPU time of one ProcessOpenGL per setting, per pass, and wall-clock time per
// frame with frames submitted back to back (what the host actually pays when
// the GPU is the bottleneck; it also catches CPU-side stalls a GPU timer
// cannot see). Returns the default's 10th-percentile GPU ms.
static double TimeSettings( Harness& h, const char* label, bool defaultOnly = false )
{
	struct Setting
	{
		const char* name;
		bool        defaults;
		float       radius, stretch, sharpness, hardness, brush, canvas, edges, saturation, quality;
	};
	const Setting settings[] = {
		{ "default", true, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
		{ "Full, radius 10", false, 10, 1, 8, 8, 40, 15, 30, 115, 0 },
		{ "Half, radius 10", false, 10, 1, 8, 8, 40, 15, 30, 115, 1 },
		{ "Quarter, radius 10", false, 10, 1, 8, 8, 40, 15, 30, 115, 2 },
		{ "Half, radius 20", false, 20, 1, 8, 8, 40, 15, 30, 115, 1 },
		{ "max: Full, radius 32, everything up", false, 32, 3, 16, 32, 100, 100, 100, 200, 0 },
	};
	std::printf( "  %s -- GPU ms per frame, GL_TIME_ELAPSED median (10th percentile of 80) | per pass, 20th pct of 25 | wall ms per frame, 60 back to back:\n", label );
	double defaultMs = 0;
	for( const Setting& s : settings )
	{
		if( defaultOnly && !s.defaults )
			continue;
		if( s.defaults )
			h.Defaults();
		else
		{
			h.Set( P_RADIUS, s.radius );
			h.Set( P_STRETCH, s.stretch );
			h.Set( P_SHARPNESS, s.sharpness );
			h.Set( P_HARDNESS, s.hardness );
			h.Extras( s.brush, s.canvas, s.edges, s.saturation );
			h.Set( P_QUALITY, s.quality );
		}
		double       minMs = 0;
		const double ms    = h.GpuMs( 80, &minMs );
		bool         ok    = h.gpuMsOk;
		if( s.defaults )
		{
			defaultMs = minMs;
			// Izmerjena je bila prava pot (slika), ne kopija vhoda.
			h.ReadBack();
			CHECK( h.pixels != h.uploaded );
		}

		h.plugin.profilePasses = true;
		constexpr int         kP = PaintingPlugin::kPasses;
		std::vector< double > runs[ kP ];
		for( int i = 0; i < 25; ++i )
		{
			ok = h.Process() && ok;
			for( int k = 0; k < kP; ++k )
				if( h.plugin.passMs[ k ] > 0.0 )// short passes often read 0 on Apple's GL
					runs[ k ].push_back( h.plugin.passMs[ k ] );
		}
		h.plugin.profilePasses = false;
		double p[ kP ];
		for( int k = 0; k < kP; ++k )
		{
			std::sort( runs[ k ].begin(), runs[ k ].end() );
			p[ k ] = runs[ k ].empty() ? 0.0 : runs[ k ][ runs[ k ].size() / 5 ];// 20th percentile of the non-zero readings
		}

		glFinish();
		const auto t0 = std::chrono::steady_clock::now();
		for( int i = 0; i < 60; ++i )
			ok = h.Process() && ok;
		glFinish();
		const double wall = std::chrono::duration< double, std::milli >( std::chrono::steady_clock::now() - t0 ).count() / 60.0;
		CHECK( ok );

		std::printf( "    %-36s %5.2f ms (p10 %5.2f) | prep %.2f down %.2f tensor %.2f blur %.2f+%.2f kuwahara %.2f output %.2f | wall %5.2f\n",
		             s.name, ms, minMs, p[ 0 ], p[ 1 ], p[ 2 ], p[ 3 ], p[ 4 ], p[ 5 ], p[ 6 ], wall );
	}
	h.Defaults();
	return defaultMs;
}

static void TestLookAndSpeed()
{
	// -- The synthetic landscape at a few settings --
	{
		Harness s;
		CHECK( s.Init( 640, 360, 1024, 512 ) );
		const Picture land = Landscape( 640, 360 );
		s.Defaults();
		CHECK( s.Frame( land ) );
		s.SaveInput( "land_0_input.png" );
		s.Save( "land_1_default.png" );
		s.Set( P_RADIUS, 4.0f );
		CHECK( s.Frame( land ) );
		s.Save( "land_2_radius4.png" );
		s.Set( P_RADIUS, 20.0f );
		CHECK( s.Frame( land ) );
		s.Save( "land_3_radius20.png" );
		s.Defaults();
		s.Extras( 0.0f, 0.0f, 0.0f, 100.0f );
		CHECK( s.Frame( land ) );
		s.Save( "land_4_kuwahara_only.png" );
		s.Defaults();
		s.Set( P_STRETCH, 0.0f );
		CHECK( s.Frame( land ) );
		s.Save( "land_5_stretch0.png" );
		s.Defaults();
		s.Set( P_QUALITY, 2.0f );
		CHECK( s.Frame( land ) );
		s.Save( "land_6_quarter.png" );
		CHECK( s.hostStateKept );
		CHECK( !s.glError );
		s.plugin.DeInitGL();
	}

	// -- 1920 x 1080: the real photograph, and GPU time --
	Harness    big;
	const bool bigInited = big.Init( 1920, 1080, 2048, 1088 );
	CHECK( bigInited );
	if( !bigInited )
		return;
	Picture photo( 1920, 1080 );
	const bool havePhoto = LoadPhoto( photo );
	if( !havePhoto )
	{
		std::printf( "  (no macOS default wallpaper on disk: timing on the synthetic landscape)\n" );
		photo = Landscape( 1920, 1080 );
	}
	big.Defaults();
	CHECK( big.Frame( photo ) );
	big.SaveInput( "photo_0_input.png" );
	big.Save( "photo_1_default.png" );
	big.SaveCrop( "photo_1_default_crop.png", 1100, 560, 640, 360 );
	{
		Harness& b = big;
		b.Set( P_QUALITY, 0.0f );
		CHECK( b.Frame( photo ) );
		b.SaveCrop( "photo_2_full_crop.png", 1100, 560, 640, 360 );
		b.Set( P_QUALITY, 2.0f );
		CHECK( b.Frame( photo ) );
		b.SaveCrop( "photo_2_quarter_crop.png", 1100, 560, 640, 360 );
		b.Save( "photo_2_quarter.png" );
		b.Set( P_QUALITY, 1.0f );
		CHECK( b.Frame( photo ) );
		b.SaveCrop( "photo_2_half_crop.png", 1100, 560, 640, 360 );
		b.Defaults();
		b.Set( P_RADIUS, 20.0f );
		CHECK( b.Frame( photo ) );
		b.Save( "photo_3_radius20.png" );
		b.SaveCrop( "photo_3_radius20_crop.png", 1100, 560, 640, 360 );
		b.Set( P_QUALITY, 0.0f );
		CHECK( b.Frame( photo ) );
		b.SaveCrop( "photo_4_full_radius20_crop.png", 1100, 560, 640, 360 );
		b.Defaults();
	}
	// Input crop for comparison.
	{
		Harness& b = big;
		b.Set( P_MIX, 0.0f );
		CHECK( b.Frame( photo ) );
		b.SaveCrop( "photo_0_input_crop.png", 1100, 560, 640, 360 );
		b.Defaults();
		b.Frame( photo );// leave the photo uploaded for timing
	}

	const double defaultMs = TimeSettings( big, "1920x1080" );// 10th percentile of 80
	CHECK( defaultMs > 0.0 );
	CHECK( defaultMs <= kDefaultBudgetMs );
	CHECK( big.hostStateKept );
	CHECK( !big.glError );
	big.plugin.DeInitGL();

	// -- The user's other composition sizes, and 4K --
	const int sizes[][ 2 ] = { { 2048, 768 }, { 1536, 1024 }, { 3840, 2160 } };
	for( const auto& size : sizes )
	{
		Harness    other;
		const bool inited = other.Init( size[ 0 ], size[ 1 ], size[ 0 ], size[ 1 ] );
		CHECK( inited );
		if( !inited )
			continue;
		Picture picture( size[ 0 ], size[ 1 ] );
		if( !LoadPhoto( picture ) )
			picture = Landscape( size[ 0 ], size[ 1 ] );
		other.Defaults();
		CHECK( other.Frame( picture ) );
		char label[ 32 ];
		std::snprintf( label, sizeof( label ), "%dx%d", size[ 0 ], size[ 1 ] );
		TimeSettings( other, label, size[ 0 ] == 3840 );
		CHECK( other.hostStateKept );
		CHECK( !other.glError );
		other.plugin.DeInitGL();
	}
}

int main()
{
	if( !CreateContext() )
	{
		std::printf( "FAIL could not create a GL 4.1 context\n" );
		return 1;
	}
	TestMath();
	TestPlugin();
	TestLookAndSpeed();
	std::printf( "Painting tests: %d checks, %d failure(s)\n", checks, failures );
	return failures == 0 ? 0 : 1;
}
