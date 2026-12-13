// Tests for P6 Overlay Film, no Resolume and no window:
//
//   1. FilmMath, the CPU decisions (trail decay, units, BPM, reset, grain
//      seed and strength, pyramid size and normalisation, halation tint).
//   2. The REAL FilmPlugin class with its real shaders, run offscreen in a CGL
//      context the way Arena runs it: a host FBO bound, the picture inside a
//      larger padded texture whose padding is WHITE (so any read past the
//      picture glows and fails a check), ProcessOpenGL once per frame, time
//      driven by hand.
//   3. GPU time per frame at 1920x1080.
//
// Writes PNG snapshots of a non-symmetric test picture to build/tests/ so the
// look can be judged by eye. Run via tools/run_tests.sh.
#include "FilmMath.h"
#include "FilmPlugin.h"

#include <OpenGL/OpenGL.h>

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
// 1. FilmMath
// ---------------------------------------------------------------------------
static void TestMath()
{
	using namespace filmmath;

	CHECK( UnitFromIndex( 0 ) == Unit::Frames );
	CHECK( UnitFromIndex( 1 ) == Unit::Seconds );
	CHECK( UnitFromIndex( 2 ) == Unit::Beats );
	CHECK( UnitFromIndex( 9 ) == Unit::Seconds );
	CHECK( std::string( UnitLabel( Unit::Beats ) ) == "beats" );

	CHECK( SanitizeBpm( 128.0f ) == 128.0f );
	CHECK( SanitizeBpm( 0.0f ) == kDefaultBpm );
	CHECK( SanitizeBpm( NAN ) == kDefaultBpm );
	CHECK( SanitizeBpm( 5000.0f ) == kMaxBpm );

	CHECK( DecayFactor( 0.0, Unit::Seconds, 1.0 / 60.0, 120.0f ) == 0.0 );
	for( double fps : { 24.0, 30.0, 60.0, 144.0 } )
	{
		double left = 1.0;
		for( int i = 0, n = static_cast< int >( std::lround( 0.5 * fps ) ); i < n; ++i )
			left *= DecayFactor( 0.5, Unit::Seconds, 1.0 / fps, 120.0f );
		CHECK_NEAR( left, kFadeFloor, 1e-9 );
	}
	CHECK_NEAR( DecayFactor( 4.0, Unit::Beats, 0.1, 120.0f ), DecayFactor( 2.0, Unit::Seconds, 0.1, 0.0f ), 1e-12 );
	CHECK_NEAR( DecayFactor( 4.0, Unit::Beats, 0.1, NAN ), DecayFactor( 4.0, Unit::Beats, 0.1, 120.0f ), 1e-12 );
	CHECK( ClampFrameSeconds( 1.0, 3.0 ) == kMaxFrameSeconds );
	CHECK( ShouldReset( -1.0, 0.0 ) );
	CHECK( !ShouldReset( 1.0, 1.016 ) );
	CHECK( ShouldReset( 1.0, 1.6 ) );
	CHECK( ShouldReset( 2.0, 1.0 ) );

	// Grain: 24 patterns a second, held in between, whatever the frame rate.
	CHECK( GrainSeed( 0.0 ) == 0u );
	CHECK( GrainSeed( 1.0 ) == 24u );
	CHECK( GrainSeed( 1.0 + 0.5 / 24.0 ) == 24u );
	CHECK( GrainSeed( 1.0 + 1.01 / 24.0 ) == 25u );
	CHECK( GrainSeed( -3.0 ) == 0u );
	CHECK( GrainSeed( 1e12 ) == GrainSeed( 1e12 ) );// no UB on a huge uptime (UBSan watches)
	CHECK( GrainSigma( 0.0f ) == 0.0f );
	CHECK_NEAR( GrainSigma( 100.0f ), kGrainSigmaAtFull, 1e-7 );
	CHECK( GrainSigma( 500.0f ) == kGrainSigmaAtFull );
	CHECK( GrainSigma( NAN ) == 0.0f );

	// Pyramid.
	CHECK( LevelCount( 1920, 1080 ) == 7 );// 960x540 .. 15x9
	CHECK( LevelSize( 1080, 6 ) == 9 );
	CHECK( LevelCount( 320, 180 ) == 4 ); // 160x90 .. 20x12
	CHECK( LevelCount( 4, 4 ) == 1 );
	CHECK( LevelCount( 0, 100 ) == 0 );
	CHECK( LevelCount( 3840, 2160 ) == 7 );
	CHECK_NEAR( SpreadFromSize( 0.0f ), kSpreadMin, 1e-6 );
	CHECK_NEAR( SpreadFromSize( 100.0f ), kSpreadMax, 1e-6 );
	CHECK_NEAR( PyramidNormalisation( 1.0f, 4 ), 0.25, 1e-6 );
	CHECK_NEAR( PyramidNormalisation( 0.5f, 2 ), 1.0 / 1.5, 1e-6 );
	CHECK_NEAR( PyramidNormalisation( 0.5f, 0 ), 1.0, 1e-6 );

	// Halation: always red-dominant and warm; more green toward orange.
	for( float hue : { 0.0f, 35.0f, 100.0f } )
	{
		const Rgb t = HalationTint( hue );
		CHECK( t.r == 1.0f && t.r > t.g && t.g > t.b );
	}
	CHECK( HalationTint( 100.0f ).g > HalationTint( 0.0f ).g );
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
	int                 w = 320, h = 180;
	std::vector< Rgba > px;

	Picture( int width = 320, int height = 180, Rgba fill = { 0.1f, 0.1f, 0.1f, 1.0f } ) :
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
	void Disc( float cx, float cy, float r, Rgba c )
	{
		for( int y = 0; y < h; ++y )
			for( int x = 0; x < w; ++x )
				if( ( x + 0.5f - cx ) * ( x + 0.5f - cx ) + ( y + 0.5f - cy ) * ( y + 0.5f - cy ) <= r * r )
					px[ y * w + x ] = c;
	}
	void Line( float x0, float y0, float x1, float y1, float width, Rgba c )
	{
		const float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
		for( int y = 0; y < h; ++y )
			for( int x = 0; x < w; ++x )
			{
				const float px_ = x + 0.5f - x0, py_ = y + 0.5f - y0;
				const float t   = std::min( std::max( ( px_ * dx + py_ * dy ) / len2, 0.0f ), 1.0f );
				const float ex = px_ - t * dx, ey = py_ - t * dy;
				if( ex * ex + ey * ey <= width * width * 0.25f )
					px[ y * w + x ] = c;
			}
	}
};

// The look picture: NOT symmetric in either axis. A left-to-right gradient
// (dark -> mid, with a vertical warm/cool shift), a black block bottom left, a
// mid-grey patch, a white disc upper left of centre, a small orange "lamp"
// lower right, a thin white diagonal and a row of bright dots along the top.
Picture LookPicture( int w, int h )
{
	Picture p( w, h );
	const float sx = w / 320.0f, sy = h / 180.0f;
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
		{
			const float t = x / float( w - 1 ), v = y / float( h - 1 );
			p.px[ y * w + x ] = { 0.04f + 0.5f * t + 0.06f * v, 0.04f + 0.45f * t, 0.06f + 0.42f * t - 0.04f * v, 1.0f };
		}
	p.Rect( int( 8 * sx ), int( 120 * sy ), int( 70 * sx ), int( 52 * sy ), { 0.0f, 0.0f, 0.0f, 1.0f } );
	p.Rect( int( 200 * sx ), int( 20 * sy ), int( 60 * sx ), int( 40 * sy ), { 0.45f, 0.45f, 0.45f, 1.0f } );
	p.Disc( 105 * sx, 62 * sy, 22 * sy, { 1.0f, 1.0f, 1.0f, 1.0f } );
	p.Rect( int( 262 * sx ), int( 128 * sy ), int( 14 * sx ), int( 22 * sy ), { 1.0f, 0.72f, 0.35f, 1.0f } );
	p.Line( 150 * sx, 150 * sy, 230 * sx, 95 * sy, 1.5f * sy, { 1.0f, 1.0f, 1.0f, 1.0f } );
	for( int i = 0; i < 6; ++i )
		p.Disc( ( 20 + 9 * i ) * sx, 12 * sy, 2.2f * sy, { 1.0f, 0.95f, 0.85f, 1.0f } );
	return p;
}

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
	// hwW x hwH is the padded hardware texture every picture is uploaded into.
	bool Init( int hardwareWidth, int hardwareHeight )
	{
		hwW = hardwareWidth;
		hwH = hardwareHeight;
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

		// The padding is white: a shader that reads past the picture's edge
		// (the Difference edge-clamp trap) makes the edge glow and fails.
		std::vector< std::uint8_t > white( size_t( hwW ) * hwH * 4, 255 );
		glGenTextures( 1, &inputTex );
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, hwW, hwH, 0, GL_RGBA, GL_UNSIGNED_BYTE, white.data() );

		glGenTextures( 1, &outTex );
		glBindTexture( GL_TEXTURE_2D, outTex );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, hwW, hwH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glBindTexture( GL_TEXTURE_2D, 0 );

		glGenFramebuffers( 1, &hostFbo );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outTex, 0 );
		if( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE )
			return false;

		plugin.SetClockForTests( [ this ] { return now; } );
		FFGLViewportStruct vp = { 0, 0, 320, 180 };
		return plugin.InitGL( &vp ) == FF_SUCCESS;
	}

	~Harness()
	{
		if( ctx )
		{
			plugin.DeInitGL();
			CGLSetCurrentContext( nullptr );
			CGLDestroyContext( ctx );
		}
	}

	void Upload( const Picture& p )
	{
		// Picture rows are top-down, GL rows bottom-up.
		input.assign( size_t( p.w ) * p.h * 4, 0 );
		for( int i = 0; i < p.w * p.h; ++i )
		{
			const Rgba& c  = p.px[ ( p.h - 1 - i / p.w ) * p.w + i % p.w ];
			input[ i * 4 + 0 ] = std::uint8_t( std::lround( c.r * c.a * 255.0f ) );// premultiplied, like Arena
			input[ i * 4 + 1 ] = std::uint8_t( std::lround( c.g * c.a * 255.0f ) );
			input[ i * 4 + 2 ] = std::uint8_t( std::lround( c.b * c.a * 255.0f ) );
			input[ i * 4 + 3 ] = std::uint8_t( std::lround( c.a * 255.0f ) );
		}
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, p.w, p.h, GL_RGBA, GL_UNSIGNED_BYTE, input.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
	}

	// One host frame: advance time, bind the host FBO, call ProcessOpenGL.
	bool Frame( const Picture& p, double dt, bool read = true, bool upload = true )
	{
		now += dt;
		w = p.w;
		h = p.h;
		if( upload )
			Upload( p );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, w, h );
		glClearColor( 1, 0, 1, 1 );// magenta: anything not drawn shows up
		glClear( GL_COLOR_BUFFER_BIT );

		FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( w ), static_cast< FFUInt32 >( h ), static_cast< FFUInt32 >( hwW ), static_cast< FFUInt32 >( hwH ), inputTex };
		FFGLTextureStruct*  list = &tex;
		ProcessOpenGLStruct gl   = { 1, &list, hostFbo };
		if( timing )
		{
			if( query == 0 )
				glGenQueries( 1, &query );
			glBeginQuery( GL_TIME_ELAPSED, query );
		}
		const bool ok = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS;
		if( timing )
		{
			glEndQuery( GL_TIME_ELAPSED );
			GLuint64 ns = 0;
			glGetQueryObjectui64v( query, GL_QUERY_RESULT, &ns );// waits for the GPU
			gpuNs += static_cast< double >( ns );
		}

		GLint fbo = -1, vpNow[ 4 ] = {};
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &fbo );
		glGetIntegerv( GL_VIEWPORT, vpNow );
		hostStateKept = hostStateKept && fbo == static_cast< GLint >( hostFbo ) && vpNow[ 0 ] == 0 && vpNow[ 1 ] == 0 && vpNow[ 2 ] == w && vpNow[ 3 ] == h;
		glError       = glError || glGetError() != GL_NO_ERROR;

		if( read )
		{
			pixels.assign( size_t( w ) * h * 4, 0 );
			glReadPixels( 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
		}
		return ok;
	}

	// Picture coordinates are top-down (y = 0 at the top), GL rows bottom-up.
	float At( int x, int y, int c ) const { return pixels[ ( size_t( h - 1 - y ) * w + x ) * 4 + c ] / 255.0f; }
	float In( int x, int y, int c ) const { return input[ ( size_t( h - 1 - y ) * w + x ) * 4 + c ] / 255.0f; }
	float Delta( int x, int y, int c ) const { return At( x, y, c ) - In( x, y, c ); }
	// Largest |output - input| over a box, any channel.
	float MaxDelta( int x0, int y0, int bw, int bh ) const
	{
		float m = 0.0f;
		for( int y = y0; y < y0 + bh; ++y )
			for( int x = x0; x < x0 + bw; ++x )
				for( int c = 0; c < 4; ++c )
					m = std::max( m, std::fabs( Delta( x, y, c ) ) );
		return m;
	}
	bool SameAsInput() const { return pixels == input; }
	// Mean and standard deviation of output - input, one channel, over a box.
	void DeltaStats( int x0, int y0, int bw, int bh, int c, double& mean, double& sd ) const
	{
		double s = 0.0, s2 = 0.0;
		for( int y = y0; y < y0 + bh; ++y )
			for( int x = x0; x < x0 + bw; ++x )
			{
				const double d = Delta( x, y, c );
				s += d;
				s2 += d * d;
			}
		const double n = double( bw ) * bh;
		mean           = s / n;
		sd             = std::sqrt( std::max( s2 / n - mean * mean, 0.0 ) );
	}
	void Save( const std::string& name ) const { WritePng( std::string( TEST_OUT_DIR ) + "/" + name, pixels, w, h ); }
	// A 1:1 crop, picture coordinates (top-down), to judge detail at real scale.
	void SaveCrop( const std::string& name, int x0, int y0, int cw, int ch ) const
	{
		std::vector< std::uint8_t > crop( size_t( cw ) * ch * 4 );
		for( int y = 0; y < ch; ++y )// GL order: crop row 0 is its bottom row
		{
			const int src = h - 1 - ( y0 + ch - 1 - y );
			std::copy( pixels.begin() + ( size_t( src ) * w + x0 ) * 4, pixels.begin() + ( size_t( src ) * w + x0 + cw ) * 4, crop.begin() + size_t( y ) * cw * 4 );
		}
		WritePng( std::string( TEST_OUT_DIR ) + "/" + name, crop, cw, ch );
	}
	void Set( unsigned int index, float value ) { plugin.SetFloatParameter( index, value ); }
	void Finish() { glFinish(); }

	FilmPlugin                  plugin;
	std::vector< std::uint8_t > pixels, input;
	double                      now           = 100.0;
	int                         w = 0, h = 0;
	bool                        hostStateKept = true;
	bool                        glError       = false;
	bool                        timing        = false;// GPU-time ProcessOpenGL alone with a GL_TIME_ELAPSED query
	double                      gpuNs         = 0.0;

private:
	GLuint        query    = 0;
	CGLContextObj ctx      = nullptr;
	GLuint        inputTex = 0, outTex = 0, hostFbo = 0;
	int           hwW = 0, hwH = 0;
};

// Parameter indices, as the panel shows them.
enum : unsigned int
{
	P_GRAIN = 0,
	P_GRAIN_SIZE,
	P_GRAIN_COLOR,
	P_THRESHOLD,
	P_GLOW,
	P_GLOW_SIZE,
	P_HALATION,
	P_HALATION_SIZE,
	P_HALATION_HUE,
	P_TRAILS,
	P_UNIT,
	P_MIX
};

void AllOff( Harness& h )
{
	h.Set( P_GRAIN, 0.0f );
	h.Set( P_GLOW, 0.0f );
	h.Set( P_HALATION, 0.0f );
	h.Set( P_TRAILS, 0.0f );
	h.Set( P_MIX, 100.0f );
}

void Defaults( Harness& h )
{
	h.Set( P_GRAIN, 30.0f );
	h.Set( P_GRAIN_SIZE, 1.5f );
	h.Set( P_GRAIN_COLOR, 15.0f );
	h.Set( P_THRESHOLD, 0.65f );
	h.Set( P_GLOW, 30.0f );
	h.Set( P_GLOW_SIZE, 50.0f );
	h.Set( P_HALATION, 40.0f );
	h.Set( P_HALATION_SIZE, 35.0f );
	h.Set( P_HALATION_HUE, 35.0f );
	h.Set( P_TRAILS, 0.15f );
	h.Set( P_UNIT, 1.0f );
	h.Set( P_MIX, 100.0f );
}

constexpr Rgba kWhite = { 1.0f, 1.0f, 1.0f, 1.0f };
constexpr Rgba kBlack = { 0.0f, 0.0f, 0.0f, 1.0f };
}// namespace

static void TestPlugin()
{
	Harness h;
	if( !h.Init( 512, 256 ) )
	{
		std::printf( "FAIL could not create a GL context / init the plugin\n" );
		++failures;
		return;
	}
	const double dt = 1.0 / 60.0;
	FilmPlugin&  pl = h.plugin;

	// -- Defaults are what the panel says, and the label names the unit --
	CHECK_NEAR( pl.GetFloatParameter( P_GRAIN ), 30.0, 1e-6 );
	CHECK_NEAR( pl.GetFloatParameter( P_GRAIN_SIZE ), 1.5, 1e-6 );
	CHECK_NEAR( pl.GetFloatParameter( P_THRESHOLD ), 0.65, 1e-6 );
	CHECK_NEAR( pl.GetFloatParameter( P_GLOW ), 30.0, 1e-6 );
	CHECK_NEAR( pl.GetFloatParameter( P_HALATION ), 40.0, 1e-6 );
	CHECK_NEAR( pl.GetFloatParameter( P_TRAILS ), 0.15, 1e-6 );
	CHECK_NEAR( pl.GetFloatParameter( P_UNIT ), 1.0, 1e-6 );
	CHECK_NEAR( pl.GetFloatParameter( P_MIX ), 100.0, 1e-6 );
	CHECK( pl.GetParamDisplayName( P_TRAILS ) == "Trails (seconds)" );
	// Every ranged default sits inside its own range and was not clamped to
	// 0..1 by SetParamInfo (the AddRangedParam fix).
	for( unsigned int i = 0; i <= P_MIX; ++i )
	{
		if( i == P_UNIT )
			continue;
		const RangeStruct r = pl.GetParamRange( i );
		CHECK( pl.GetFloatParameter( i ) >= r.min && pl.GetFloatParameter( i ) <= r.max );
	}

	// -- Setters clamp, never fail --
	CHECK( pl.SetFloatParameter( P_GRAIN_SIZE, 99.0f ) == FF_SUCCESS );
	CHECK_NEAR( pl.GetFloatParameter( P_GRAIN_SIZE ), 4.0, 1e-6 );
	pl.SetFloatParameter( P_GLOW, -5.0f );
	CHECK_NEAR( pl.GetFloatParameter( P_GLOW ), 0.0, 1e-6 );
	pl.SetFloatParameter( P_TRAILS, NAN );
	CHECK_NEAR( pl.GetFloatParameter( P_TRAILS ), 0.0, 1e-6 );
	pl.SetFloatParameter( P_UNIT, 2.0f );
	CHECK( pl.GetParamDisplayName( P_TRAILS ) == "Trails (beats)" );
	pl.SetFloatParameter( P_UNIT, 0.0f );
	CHECK( pl.GetParamDisplayName( P_TRAILS ) == "Trails (frames)" );
	CHECK( pl.SetFloatParameter( 77, 1.0f ) == FF_SUCCESS );
	CHECK( pl.SetTextParameter( 3, "x" ) == FF_SUCCESS );
	Defaults( h );

	const Picture look = LookPicture( 320, 180 );

	// -- Defaults on the look picture: a snapshot, and nothing undrawn --
	for( int i = 0; i < 6; ++i )
		CHECK( h.Frame( look, dt ) );
	h.Save( "01_defaults.png" );
	{
		bool magenta = false;
		for( size_t i = 0; i < h.pixels.size(); i += 4 )
			magenta = magenta || ( h.pixels[ i ] == 255 && h.pixels[ i + 1 ] == 0 && h.pixels[ i + 2 ] == 255 );
		CHECK( !magenta );
		// Defaults are "tasteful": the picture's average brightness moves by
		// under 4 %, the black block stays black.
		double inSum = 0.0, outSum = 0.0;
		for( size_t i = 0; i < h.pixels.size(); i += 4 )
		{
			inSum += h.input[ i ] + h.input[ i + 1 ] + h.input[ i + 2 ];
			outSum += h.pixels[ i ] + h.pixels[ i + 1 ] + h.pixels[ i + 2 ];
		}
		// (the glow is light added, so a little brighter is right)
		std::printf( "  defaults: mean brightness %+.2f %%\n", 100.0 * ( outSum - inSum ) / inSum );
		CHECK( std::fabs( outSum - inSum ) / inSum < 0.04 );
		CHECK( h.MaxDelta( 12, 150, 40, 18 ) < 0.02f );
	}
	AllOff( h );
	h.Frame( look, dt );
	h.Save( "00_input.png" );
	Defaults( h );

	// -- Everything off: bit-exact passthrough --
	AllOff( h );
	CHECK( h.Frame( look, dt ) );
	CHECK( h.SameAsInput() );

	// -- Mix 0 with everything on: bit-exact input --
	Defaults( h );
	h.Set( P_GRAIN, 100.0f );
	h.Set( P_GLOW, 100.0f );
	h.Set( P_HALATION, 100.0f );
	h.Set( P_MIX, 0.0f );
	h.Frame( look, dt );
	CHECK( h.SameAsInput() );

	// -- Grain: zero mean, the advertised strength at any size, black and
	//    white untouched, mono vs colour, 24 patterns a second --
	AllOff( h );
	h.Set( P_GRAIN, 100.0f );
	h.Set( P_GRAIN_COLOR, 0.0f );
	h.Set( P_GRAIN_SIZE, 1.0f );
	const Picture grey( 320, 180, { 0.5f, 0.5f, 0.5f, 1.0f } );
	h.Frame( grey, dt );
	double mean = 0.0, sd = 0.0;
	h.DeltaStats( 0, 0, 320, 180, 1, mean, sd );
	CHECK( std::fabs( mean ) < 0.003 );// the grain does not shift brightness
	CHECK_NEAR( sd, filmmath::kGrainSigmaAtFull, 0.012 );
	{
		bool mono = true;
		for( int x = 0; x < 320; x += 7 )
			mono = mono && h.At( x, 90, 0 ) == h.At( x, 90, 1 ) && h.At( x, 90, 1 ) == h.At( x, 90, 2 );
		CHECK( mono );
	}
	h.Save( "02_grain_size1_mono.png" );
	h.Set( P_GRAIN_SIZE, 3.0f );
	h.Frame( grey, 0.0 );// same instant: same pattern seed
	double mean3 = 0.0, sd3 = 0.0;
	h.DeltaStats( 0, 0, 320, 180, 1, mean3, sd3 );
	CHECK( std::fabs( mean3 ) < 0.006 );
	CHECK_NEAR( sd3, filmmath::kGrainSigmaAtFull, 0.02 );// same strength, bigger clumps
	{
		// Bigger clumps: neighbouring pixels correlate at size 3, not at size 1.
		double c3 = 0.0;
		for( int y = 0; y < 180; ++y )
			for( int x = 0; x < 319; ++x )
				c3 += h.Delta( x, y, 1 ) * h.Delta( x + 1, y, 1 );
		c3 /= 180.0 * 319.0 * sd3 * sd3;
		CHECK( c3 > 0.5 );
	}
	h.Save( "03_grain_size3.png" );
	h.Set( P_GRAIN_SIZE, 1.0f );
	h.Frame( grey, 0.0 );
	{
		double c1 = 0.0;
		for( int y = 0; y < 180; ++y )
			for( int x = 0; x < 319; ++x )
				c1 += h.Delta( x, y, 1 ) * h.Delta( x + 1, y, 1 );
		c1 /= 180.0 * 319.0 * sd * sd;
		CHECK( std::fabs( c1 ) < 0.05 );
	}
	h.Set( P_GRAIN_COLOR, 100.0f );
	h.Frame( grey, 0.0 );
	{
		int differ = 0;
		for( int x = 0; x < 320; ++x )
			differ += h.At( x, 90, 0 ) != h.At( x, 90, 2 );
		CHECK( differ > 200 );
		double m = 0.0, s = 0.0;
		h.DeltaStats( 0, 0, 320, 180, 0, m, s );
		CHECK( std::fabs( m ) < 0.003 );
		CHECK_NEAR( s, filmmath::kGrainSigmaAtFull, 0.012 );
	}
	// Black and white stay exactly black and white at full grain: an LED
	// wall's black does not fizz.
	h.Frame( Picture( 320, 180, kBlack ), 0.0 );
	CHECK( h.SameAsInput() );
	h.Frame( Picture( 320, 180, kWhite ), 0.0 );
	CHECK( h.SameAsInput() );
	// Time: the pattern holds within one 1/24 s and changes on the next.
	h.now = 200.0 + 0.1 / 24.0;
	h.Frame( grey, 0.0 );
	const std::vector< std::uint8_t > first = h.pixels;
	h.Frame( grey, 0.5 / 24.0 );// still the same 24th of a second (a 48 fps frame later)
	CHECK( h.pixels == first );
	h.Frame( grey, 0.5 / 24.0 );
	CHECK( h.pixels != first );
	// Frame-rate independent: a 30 fps and a 144 fps run land on the same
	// pattern at the same instant.
	{
		h.now = 300.0;
		for( int i = 0; i < 30; ++i )
			h.Frame( grey, 1.0 / 30.0, false );
		h.Frame( grey, 0.0 );
		const std::vector< std::uint8_t > at30 = h.pixels;
		h.now = 300.0;
		for( int i = 0; i < 144; ++i )
			h.Frame( grey, 1.0 / 144.0, false );
		h.Frame( grey, 0.0 );
		CHECK( h.pixels == at30 );
	}
	// Grain 0 alone is bit-exact.
	h.Set( P_GRAIN, 0.0f );
	h.Frame( grey, dt );
	CHECK( h.SameAsInput() );

	// -- Glow: only above Threshold --
	AllOff( h );
	h.Set( P_THRESHOLD, 0.65f );
	h.Set( P_GLOW, 100.0f );
	Picture greyOnly( 320, 180 );
	greyOnly.Rect( 40, 60, 60, 60, { 0.5f, 0.5f, 0.5f, 1.0f } );
	h.Frame( greyOnly, dt );
	CHECK( h.SameAsInput() );// 0.5 is below 0.65 - knee: nothing glows
	h.Set( P_THRESHOLD, 0.3f );
	h.Frame( greyOnly, dt );
	CHECK( h.Delta( 104, 90, 1 ) > 0.03f );// now the grey square glows past its edge
	h.Set( P_THRESHOLD, 0.65f );
	Picture hot = greyOnly;
	hot.Rect( 220, 60, 50, 50, kWhite );
	h.Frame( hot, dt );
	h.Save( "04_glow_only.png" );
	CHECK( h.Delta( 275, 85, 1 ) > 0.05f );  // 5 px right of the white square
	CHECK( h.Delta( 245, 115, 1 ) > 0.05f ); // 5 px below it
	CHECK( h.MaxDelta( 0, 0, 20, 180 ) < 0.012f );// the far left edge is ~untouched
	// Glow keeps the light's colour: neutral white glows neutral.
	CHECK( std::fabs( h.Delta( 275, 85, 0 ) - h.Delta( 275, 85, 2 ) ) < 0.01f );
	// A wider Glow Size reaches further.
	const float nearDefault = h.Delta( 290, 85, 1 );
	h.Set( P_GLOW_SIZE, 100.0f );
	h.Frame( hot, dt );
	CHECK( h.Delta( 290, 85, 1 ) > nearDefault + 0.01f );
	h.Set( P_GLOW_SIZE, 50.0f );

	// -- Halation: warm, around highlights, not on them --
	AllOff( h );
	h.Set( P_HALATION, 100.0f );
	Picture lamp( 320, 180, { 0.05f, 0.05f, 0.05f, 1.0f } );
	lamp.Rect( 220, 60, 50, 50, kWhite );
	lamp.Rect( 30, 40, 90, 100, { 0.9f, 0.9f, 0.9f, 1.0f } );// big, bright, not clipped
	h.Frame( lamp, dt );
	h.Save( "05_halation_only.png" );
	{
		const float dr = h.Delta( 273, 85, 0 ), dg = h.Delta( 273, 85, 1 ), db = h.Delta( 273, 85, 2 );
		CHECK( dr > 0.05f );         // a visible fringe just outside the hot square
		CHECK( dr > dg && dg >= db ); // red-orange
		CHECK( dr > 2.0f * dg );      // red-dominant, not white bloom
	}
	CHECK( h.MaxDelta( 160, 0, 30, 180 ) < 0.012f );           // nothing in the dark gap far from both
	CHECK( std::fabs( h.Delta( 75, 90, 0 ) ) < 0.02f );       // the middle of the bright patch is not tinted
	CHECK( h.Delta( 123, 90, 0 ) > 0.03f );                    // but its outside edge is
	{
		h.Set( P_HALATION_HUE, 0.0f );
		h.Frame( lamp, dt );
		const float redRatio = h.Delta( 273, 85, 1 ) / h.Delta( 273, 85, 0 );
		h.Set( P_HALATION_HUE, 100.0f );
		h.Frame( lamp, dt );
		const float orangeRatio = h.Delta( 273, 85, 1 ) / h.Delta( 273, 85, 0 );
		CHECK( orangeRatio > redRatio + 0.2f );
		h.Set( P_HALATION_HUE, 35.0f );
	}

	// -- Transparency: off = untouched (grain too), glow spills light AND
	//    alpha past an opaque logo's edge, colour never above alpha --
	{
		AllOff( h );
		h.Set( P_GRAIN, 100.0f );
		Picture logo( 320, 180, { 0.0f, 0.0f, 0.0f, 0.0f } );
		logo.Rect( 120, 60, 60, 40, { 0.5f, 0.5f, 0.5f, 0.5f } );// half-transparent grey: below Threshold
		logo.Rect( 200, 60, 40, 40, kWhite );
		h.Frame( logo, dt );
		CHECK( h.MaxDelta( 0, 0, 100, 180 ) == 0.0f );// fully transparent: no grain, nothing
		h.Set( P_GLOW, 100.0f );
		h.Frame( logo, dt );
		CHECK( h.At( 245, 80, 3 ) > 0.05f );           // 5 px outside the white square: light with alpha
		bool premultiplied = true;
		for( size_t i = 0; i < h.pixels.size(); i += 4 )
			premultiplied = premultiplied && h.pixels[ i ] <= h.pixels[ i + 3 ] && h.pixels[ i + 1 ] <= h.pixels[ i + 3 ] && h.pixels[ i + 2 ] <= h.pixels[ i + 3 ];
		CHECK( premultiplied );
	}

	// -- The padded texture's (white) padding never leaks in at the edges --
	AllOff( h );
	h.Set( P_GLOW, 100.0f );
	h.Set( P_HALATION, 100.0f );
	h.Set( P_GLOW_SIZE, 100.0f );
	h.Set( P_HALATION_SIZE, 100.0f );
	h.Set( P_TRAILS, 1.0f );
	h.Frame( Picture( 320, 180 ), dt );
	h.Frame( Picture( 320, 180 ), dt );
	CHECK( h.SameAsInput() );
	h.Set( P_GLOW_SIZE, 50.0f );
	h.Set( P_HALATION_SIZE, 35.0f );

	// -- Trails: decay time, fps independence, units, a still picture untouched --
	AllOff( h );
	h.Set( P_TRAILS, 0.5f );
	h.Set( P_UNIT, 1.0f );
	auto squareAt = []( int x ) {
		Picture p( 320, 180, kBlack );
		p.Rect( x, 70, 30, 30, kWhite );
		return p;
	};
	for( int i = 0; i < 5; ++i )
		h.Frame( squareAt( 40 ), dt );
	CHECK( h.SameAsInput() );// still: max( input, its own highlights ) == input
	h.Frame( look, 1.0 );// after a gap: the square's afterimage is gone
	h.Frame( look, dt );
	CHECK( h.MaxDelta( 0, 0, 320, 180 ) <= 1.5f / 255.0f );// same on a real picture, up to half-float rounding
	for( int i = 0; i < 5; ++i )
		h.Frame( squareAt( 40 ), dt );
	h.Frame( squareAt( 200 ), dt );// moved away; the old place starts to fade
	int frames = 0;
	for( ; frames < 14; ++frames )// 15 frames after leaving = 0.25 s
		h.Frame( squareAt( 200 ), dt );
	CHECK_NEAR( h.At( 55, 85, 0 ), 0.1, 0.012 );
	for( ; frames < 29; ++frames )
		h.Frame( squareAt( 200 ), dt );
	CHECK_NEAR( h.At( 55, 85, 0 ), 0.01, 0.006 );
	h.Save( "06_trail_faded.png" );
	// 30 fps: the same time, the same fade.
	for( int i = 0; i < 4; ++i )
		h.Frame( squareAt( 40 ), 1.0 / 30.0 );
	h.Frame( squareAt( 200 ), 1.0 / 30.0 );
	for( int i = 0; i < 7; ++i )// 8 frames after leaving = 0.267 s
		h.Frame( squareAt( 200 ), 1.0 / 30.0 );
	CHECK_NEAR( h.At( 55, 85, 0 ), std::pow( 0.01, ( 8.0 / 30.0 ) / 0.5 ), 0.015 );
	// Beats: 1 beat at 60 BPM = 1 s; 0.5 s after leaving, 10 %.
	h.Set( P_UNIT, 2.0f );
	h.Set( P_TRAILS, 1.0f );
	pl.SetBeatInfo( 60.0f, 0.0f );
	h.Frame( squareAt( 40 ), dt );
	h.Frame( squareAt( 200 ), dt );
	for( int i = 0; i < 29; ++i )
		h.Frame( squareAt( 200 ), dt );
	CHECK_NEAR( h.At( 55, 85, 0 ), 0.1, 0.015 );
	pl.SetBeatInfo( 120.0f, 0.0f );
	// Frames: Trails 4 frames -> 1 % after exactly 4 frames, whatever dt.
	h.Set( P_UNIT, 0.0f );
	h.Set( P_TRAILS, 4.0f );
	h.Frame( squareAt( 40 ), 0.1 );
	h.Frame( squareAt( 200 ), 0.001 );
	for( int i = 0; i < 3; ++i )
		h.Frame( squareAt( 200 ), 0.2 );
	CHECK_NEAR( h.At( 55, 85, 0 ), 0.01, 0.006 );
	h.Set( P_UNIT, 1.0f );
	// After a gap (layer stopped) there is no afterimage of the old picture.
	h.Set( P_TRAILS, 2.0f );
	h.Frame( squareAt( 40 ), dt );
	h.Frame( squareAt( 40 ), dt );
	h.Frame( squareAt( 200 ), 2.0 );
	CHECK( h.SameAsInput() );
	// Trails switched off and on again: no stale afterimage from before.
	h.Frame( squareAt( 40 ), dt );
	h.Set( P_TRAILS, 0.0f );
	h.Frame( squareAt( 200 ), dt );
	CHECK( h.SameAsInput() );
	h.Set( P_TRAILS, 2.0f );
	h.Frame( squareAt( 200 ), dt );
	CHECK( h.SameAsInput() );
	// A resize resets too: a 240x135 picture shows no trail of the 320x180 one.
	h.Frame( squareAt( 40 ), dt );
	{
		Picture small( 240, 135, kBlack );
		small.Rect( 200, 10, 20, 20, kWhite );
		CHECK( h.Frame( small, dt ) );
		CHECK( h.SameAsInput() );
		h.Set( P_GLOW, 50.0f );
		CHECK( h.Frame( small, dt ) );// the pyramid was rebuilt for the new size
		CHECK( h.Delta( 195, 20, 1 ) > 0.02f );
		h.Set( P_GLOW, 0.0f );
	}

	// -- A trail strip for the eye: a white square and the orange lamp crossing --
	Defaults( h );
	h.Set( P_TRAILS, 0.4f );
	for( int x = 0; x <= 260; x += 5 )
	{
		Picture p = look;
		p.Rect( x, 100, 18, 18, kWhite );
		h.Frame( p, dt );
	}
	h.Save( "07_defaults_trails_moving.png" );

	// -- Strong settings, for the eye --
	h.Set( P_GRAIN, 60.0f );
	h.Set( P_GRAIN_SIZE, 2.0f );
	h.Set( P_GLOW, 60.0f );
	h.Set( P_HALATION, 80.0f );
	h.Set( P_HALATION_SIZE, 60.0f );
	h.Set( P_TRAILS, 0.0f );
	h.Frame( look, 1.0 );
	h.Save( "08_strong.png" );
	Defaults( h );

	// -- Host state, GL errors --
	CHECK( h.hostStateKept );
	CHECK( !h.glError );
}

// BPM ne sme tiho ostati na privzetih 120: plugin enkrat zapiše, če Beats teče
// brez SetBeatInfo, in enkrat, ko prava vrednost pride.
static void TestBpmLog()
{
	Harness h;
	if( !h.Init( 512, 256 ) )
	{
		std::printf( "FAIL could not init the plugin (BPM log)\n" );
		++failures;
		return;
	}
	Logs().clear();
	const Picture still;
	h.Frame( still, 1.0 / 60.0, false );
	CHECK( !Logged( "has sent no BPM" ) );// Seconds: no reason to complain
	h.Set( P_UNIT, 2.0f );
	for( int i = 0; i < 130; ++i )
		h.Frame( still, 1.0 / 60.0, false );
	CHECK( Logged( "Unit is Beats but the host has sent no BPM" ) );
	CHECK( !Logged( "from the host (used as" ) );
	h.plugin.SetBeatInfo( 128.0f, 0.0f );
	h.Frame( still, 1.0 / 60.0, false );
	CHECK( Logged( "bpm 128.00 from the host (used as 128.0)" ) );
}

// ---------------------------------------------------------------------------
// 3. 1080p: a look snapshot at real scale, and GPU time per frame
// ---------------------------------------------------------------------------
static void TestFullHd()
{
	Harness h;
	// 1920x1080 inside a padded texture, like Arena's.
	if( !h.Init( 2048, 1088 ) )
	{
		std::printf( "FAIL could not init the 1080p harness\n" );
		++failures;
		return;
	}
	Defaults( h );
	const Picture look = LookPicture( 1920, 1080 );
	for( int i = 0; i < 5; ++i )
		h.Frame( look, 1.0 / 60.0 );
	h.Save( "10_defaults_1080p.png" );
	h.SaveCrop( "11_defaults_1080p_crop.png", 380, 160, 640, 420 );
	{
		// Profile left of the disc (centre 630,372, radius 132): glow+halation only.
		h.Set( P_GRAIN, 0.0f );
		h.Set( P_TRAILS, 0.0f );
		h.Frame( look, 1.0 / 60.0 );
		std::printf( "  1080p profile left of disc, dR/dG/dB at distance:" );
		for( int d : { 2, 6, 12, 25, 50, 100, 200, 300 } )
			std::printf( " %d:%.3f/%.3f/%.3f", d, h.Delta( 497 - d, 372, 0 ), h.Delta( 497 - d, 372, 1 ), h.Delta( 497 - d, 372, 2 ) );
		std::printf( "\n" );
		Defaults( h );
	}

	CHECK( h.hostStateKept );
	CHECK( !h.glError );
}

// ---------------------------------------------------------------------------
// 4. GPU time per frame and per stage at the user's composition sizes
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

void MaxEverything( Harness& h )
{
	h.Set( P_GRAIN, 100.0f );
	h.Set( P_GRAIN_SIZE, 4.0f );
	h.Set( P_GRAIN_COLOR, 100.0f );
	h.Set( P_GLOW, 100.0f );
	h.Set( P_GLOW_SIZE, 100.0f );
	h.Set( P_HALATION, 100.0f );
	h.Set( P_HALATION_SIZE, 100.0f );
	h.Set( P_TRAILS, 4.0f );
}
}// namespace

// Median GPU time of ProcessOpenGL (a GL_TIME_ELAPSED query around it) and of
// each stage (GL_TIMESTAMP marks compiled in with -DFILM_PASS_TIMING), the
// picture uploaded once. Medians, because the GPU is shared with whatever
// else runs on this machine; a mean is dragged by the neighbours.
static void TestPerformance( int width, int height, double budgetMs, double passBudgetMs = 0.5 )
{
	Harness h;
	if( !h.Init( width, height ) )
	{
		std::printf( "FAIL could not init the %dx%d harness\n", width, height );
		++failures;
		return;
	}
	const Picture look = LookPicture( width, height );
	CHECK( h.Frame( look, 1.0 / 60.0 ) );

	// Kaj je profil zares naredil: zgornje meje časa same ne dokažejo, da je
	// plugin sploh tekel. Kontrolna vsota izhoda (FNV-1a) je za primerjavo dveh
	// gradenj z --perf: ista vsota = isto delo na istem zaporedju sličic.
	struct Profile
	{
		double        fastest   = 0.0;// p20 of the non-zero frames, ms
		size_t        nonZero   = 0;  // frames with a measured GPU time
		size_t        differing = 0;  // output pixels that are not the input
		std::uint64_t checksum  = 0;
	};
	int           processFailures = 0;
	std::uint64_t allChecksums    = 1469598103934665603ull;

	auto profile = [ & ]( const char* label ) {
		for( int i = 0; i < 60; ++i )// warm-up: the GPU clocks up under load
			if( !h.Frame( look, 1.0 / 60.0, false, false ) )
				++processFailures;
		h.Finish();
		// Whole frame and stages in separate runs: GL_TIME_ELAPSED queries
		// cannot nest.
		std::vector< double > total, stage[ 4 ];
		h.timing = true;
		for( int i = 0; i < 200; ++i )
		{
			h.gpuNs = 0.0;
			if( !h.Frame( look, 1.0 / 60.0, false, false ) )
				++processFailures;
			total.push_back( h.gpuNs / 1e6 );
		}
		h.timing = false;
#ifdef FILM_PASS_TIMING
		h.plugin.stageTimingEnabled = true;
		for( int i = 0; i < 200; ++i )
		{
			if( !h.Frame( look, 1.0 / 60.0, false, false ) )
				++processFailures;
			double ms[ FilmPlugin::kTimedStages ] = {};
			if( h.plugin.ReadStageTimesForTests( ms ) )
				for( int k = 0; k < FilmPlugin::kTimedStages; ++k )
					stage[ k ].push_back( ms[ k ] );
		}
		h.plugin.stageTimingEnabled = false;
#endif
		const double tm = Median( total );
		// The checks gate on the 20th percentile of the non-zero frames: close
		// to the shader's own cost. A median moves with whatever else this
		// machine's GPU is doing (Arena, other test runs) and made the suite
		// red for reasons not in Film; the bare minimum is no better, because
		// Apple's GL sometimes reports 0 ns for a frame whose work it
		// attributed elsewhere.
		std::vector< double > nonZero;
		for( double t : total )
			if( t > 0.0 )
				nonZero.push_back( t );
		std::sort( nonZero.begin(), nonZero.end() );
		Profile result;
		result.fastest = nonZero.empty() ? 0.0 : nonZero[ nonZero.size() / 5 ];
		result.nonZero = nonZero.size();

		// One more frame, read back: the output against the input, and its checksum.
		if( !h.Frame( look, 1.0 / 60.0, true, false ) )
			++processFailures;
		std::uint64_t sum = 1469598103934665603ull;
		for( size_t i = 0; i < h.pixels.size(); ++i )
		{
			sum = ( sum ^ h.pixels[ i ] ) * 1099511628211ull;
			if( i % 4 == 0 && h.pixels.size() == h.input.size() &&
			    ( h.pixels[ i ] != h.input[ i ] || h.pixels[ i + 1 ] != h.input[ i + 1 ] || h.pixels[ i + 2 ] != h.input[ i + 2 ] ) )
				++result.differing;
		}
		result.checksum = sum;
		allChecksums    = ( allChecksums ^ sum ) * 1099511628211ull;

		std::printf( "  %4dx%-4d %-14s total %.3f ms | highlights %.3f  down %.3f  up %.3f  output %.3f | p20 %.3f | %zu px differ, out %016llx\n",
		             width, height, label, tm, Median( stage[ 0 ] ), Median( stage[ 1 ] ), Median( stage[ 2 ] ), Median( stage[ 3 ] ), result.fastest,
		             result.differing, static_cast< unsigned long long >( result.checksum ) );
		return result;
	};

	AllOff( h );
	profile( "(warm-up)" );
	const Profile off = profile( "all off" );
	Defaults( h );
	const Profile defaults = profile( "defaults" );
	MaxEverything( h );
	const Profile maxed = profile( "maximum" );
	h.Set( P_MIX, 0.0f );
	const Profile mixZero = profile( "max, Mix 0" );
	AllOff( h );
	h.Set( P_GRAIN, 30.0f );
	profile( "grain only" );
	AllOff( h );
	h.Set( P_TRAILS, 0.15f );
	profile( "trails only" );
	AllOff( h );
	h.Set( P_GLOW, 30.0f );
	profile( "glow only" );
	AllOff( h );
	h.Set( P_HALATION, 40.0f );
	profile( "halation only" );

	CHECK( off.fastest < passBudgetMs );
	CHECK( defaults.fastest < budgetMs );
	CHECK( maxed.fastest < budgetMs );
	CHECK( mixZero.fastest < passBudgetMs );
	// Spodnje meje: plugin je res tekel in res kaj naredil.
	CHECK( processFailures == 0 );
	CHECK( defaults.nonZero > 0 && defaults.fastest > 0.0 );
	CHECK( maxed.nonZero > 0 && maxed.fastest > 0.0 );
	CHECK( defaults.differing > 0 );
	CHECK( maxed.differing > 0 );
	CHECK( mixZero.differing == 0 );// Mix 0 is the input, bit-exact
	std::printf( "  %4dx%-4d output checksum over all profiles: %016llx (compare A/B builds with --perf)\n",
	             width, height, static_cast< unsigned long long >( allChecksums ) );
	CHECK( h.hostStateKept );
	CHECK( !h.glError );
}

int main( int argc, char** argv )
{
	// --perf: only the timing section (used to compare builds side by side).
	// Še vedno preveri, da je plugin tekel (Process, izhod ni vhod, Mix 0 je
	// vhod) in izpiše kontrolno vsoto izhoda, da se vidi, ali A in B delata isto.
	const bool perfOnly = argc > 1 && std::string( argv[ 1 ] ) == "--perf";
	FFGLLog::SetLogCallback( CaptureLog );
	if( !perfOnly )
	{
		TestMath();
		TestPlugin();
		TestBpmLog();
		TestFullHd();
	}
	TestPerformance( 1920, 1080, 2.0 );
	TestPerformance( 2048, 768, 2.0 );
	TestPerformance( 1536, 1024, 2.0 );
	TestPerformance( 3840, 2160, 8.0, 2.0 );// 4K: 4x piksli, 4x proračuni
	std::printf( "Film tests: %d checks, %d failure(s)\n", checks, failures );
	return failures == 0 ? 0 : 1;
}
