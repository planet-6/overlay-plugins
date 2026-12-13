// Tests for P6 Overlay Point, no Resolume and no window:
//
//   1. PointMath, the CPU decisions (grid, camera, draw order, colour, the
//      orbit clock).
//   2. The REAL LumaPointsPlugin class with its real shaders, run offscreen in
//      a CGL context the way Arena runs it: a host FBO bound with deliberately
//      non-default GL state (a program, a VAO, depth test, an odd blend func),
//      a padded input texture with yellow padding, ProcessOpenGL once per
//      frame, time driven by SetClockForTests.
//   3. PNG snapshots of a non-symmetric "face" picture to build/tests/.
//   4. GPU time per frame (GL_TIME_ELAPSED) at 1920x1080 and 2048x768 against
//      a plain copy pass measured in the same run.
//
// Run via tools/run_tests.sh (everything) or tools/bench.sh (timing only, at
// Release flags).
#include "LumaPointsPlugin.h"
#include "PointMath.h"

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3ext.h>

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

// Parameter indices, as the panel shows them.
enum : unsigned int
{
	P_DENSITY = 0,
	P_POINT_SIZE,
	P_SIZE_BY_LUMA,
	P_SHAPE,
	P_DEPTH,
	P_INVERT,
	P_THRESHOLD,
	P_JITTER,
	P_TILT,
	P_ROTATE,
	P_ORBIT,
	P_ORBIT_PERIOD,
	P_ORBIT_RANGE,
	P_UNIT,
	P_ZOOM,
	P_FOV,
	P_COLOR,
	P_TINT_HUE,
	P_TINT_SAT,
	P_TINT_BRI,
	P_TINT_ALPHA,
	P_BLEND,
	P_GLOW,
	P_BACKGROUND,
	P_CLIP_LEVEL,
	P_MIX,
	P_COUNT
};

// ---------------------------------------------------------------------------
// 1. PointMath
// ---------------------------------------------------------------------------
static void TestMath()
{
	using namespace pointmath;

	CHECK( ColumnCount( 200.0f ) == 200 );
	CHECK( ColumnCount( 36.6f ) == 37 );
	CHECK( ColumnCount( 0.0f ) == 16 );
	CHECK( ColumnCount( 5000.0f ) == 480 );
	CHECK( ColumnCount( NAN ) == 16 );
	CHECK( RowCount( 200, 1920, 1080 ) == 113 );
	CHECK( RowCount( 32, 320, 180 ) == 18 );
	CHECK( RowCount( 480, 2048, 768 ) == 180 );
	CHECK( RowCount( 480, 100, 1000 ) == kMaxRows );
	CHECK( RowCount( 20, 0, 0 ) == 1 );
	CHECK_NEAR( CellCentre( 0, 10 ), 0.05, 1e-6 );
	CHECK_NEAR( CellCentre( 9, 10 ), 0.95, 1e-6 );

	CHECK_NEAR( FocalLength( 90.0f ), 1.0, 1e-5 );
	CHECK_NEAR( FocalLength( 40.0f ), 1.0 / std::tan( 20.0 * 3.14159265358979 / 180.0 ), 1e-5 );
	CHECK_NEAR( FocalLength( 500.0f ), FocalLength( kMaxFov ), 1e-6 );

	float r = 0, g = 0, b = 0;
	HsbToRgb( 0.0f, 1.0f, 1.0f, r, g, b );
	CHECK( r == 1.0f && g == 0.0f && b == 0.0f );
	HsbToRgb( 1.0f / 3.0f, 1.0f, 1.0f, r, g, b );
	CHECK_NEAR( g, 1.0, 1e-5 );
	CHECK_NEAR( r + b, 0.0, 1e-5 );
	CHECK_NEAR( Luma( 1, 1, 1 ), 1.0, 1e-6 );
	CHECK_NEAR( SizeFactor( 0.25f, 1.0f ), 0.5, 1e-6 );
	CHECK_NEAR( SizeFactor( 0.25f, 0.0f ), 1.0, 1e-6 );
	CHECK_NEAR( SizeFactor( 0.0f, 1.0f ), 0.0, 1e-6 );
	CHECK_NEAR( SizeFactor( 1.0f, 0.5f ), 1.0, 1e-6 );

	// Depth 0, face on: (u, v) lands exactly on its pixel, whatever the FOV.
	Camera cam;
	cam.aspect = 2.0f;
	for( float fovDeg : { 10.0f, 40.0f, 90.0f } )
	{
		cam.fovDeg    = fovDeg;
		ScreenPoint p = Project( 0.25f, 0.75f, 1.0f, cam, 200, 100 );
		CHECK_NEAR( p.x, 50.0, 1e-3 );
		CHECK_NEAR( p.y, 75.0, 1e-3 );
		CHECK_NEAR( p.scale, 1.0, 1e-5 );
	}
	// Depth: at FOV 90 the camera is 1 unit away; Depth 25 % brings a white
	// point 0.5 units forward, halfway, so it is drawn twice as far from the
	// centre and twice as big.
	cam.fovDeg    = 90.0f;
	cam.depthFrac = 0.25f;
	ScreenPoint p = Project( 0.75f, 0.5f, 1.0f, cam, 200, 100 );
	CHECK_NEAR( p.w, 0.5, 1e-5 );
	CHECK_NEAR( p.scale, 2.0, 1e-5 );
	CHECK_NEAR( p.x, 100.0 + 2.0 * 50.0, 1e-3 );
	// Black does not move.
	CHECK_NEAR( Project( 0.75f, 0.5f, 0.0f, cam, 200, 100 ).x, 150.0, 1e-3 );
	// Seen from the side (Rotate 90) the depth becomes a sideways offset, and
	// the picture's own x becomes distance.
	cam.rotateDeg = 90.0f;
	p             = Project( 0.5f, 0.5f, 1.0f, cam, 200, 100 );
	CHECK_NEAR( p.x, 100.0 + 0.5 / 2.0 * 1.0 / 1.0 * 0.5 * 200.0, 1e-3 );
	CHECK_NEAR( Project( 0.5f, 0.5f, 0.0f, cam, 200, 100 ).x, 100.0, 1e-3 );
	// Too close to the camera: dropped.
	cam.rotateDeg = 0.0f;
	cam.depthFrac = 0.5f;
	CHECK( !Project( 0.5f, 0.5f, 1.0f, cam, 200, 100 ).visible );
	CHECK( Project( 0.5f, 0.5f, 0.9f, cam, 200, 100 ).visible );
	// Tilt leans the top away: the top row shrinks toward the centre.
	cam.depthFrac = 0.0f;
	cam.tiltDeg   = 40.0f;
	CHECK( Project( 1.0f, 0.95f, 0.0f, cam, 200, 100 ).x < Project( 1.0f, 0.05f, 0.0f, cam, 200, 100 ).x );

	// Far points first: tilted back, the top is far; turned right, the left
	// side is far.
	DrawOrder o = FarFirst( 30.0f, 0.0f, 16.0f / 9.0f );
	CHECK( !o.columnsMajor && o.flipY );
	o = FarFirst( -30.0f, 0.0f, 16.0f / 9.0f );
	CHECK( !o.columnsMajor && !o.flipY );
	o = FarFirst( 5.0f, 60.0f, 16.0f / 9.0f );
	CHECK( o.columnsMajor && o.flipX );
	o = FarFirst( 5.0f, -60.0f, 16.0f / 9.0f );
	CHECK( o.columnsMajor && !o.flipX );
	// ...and the order agrees with Project(): the first column drawn is the farther one.
	{
		Camera c;
		c.rotateDeg = 60.0f;
		c.tiltDeg   = 5.0f;
		const float wLeft  = Project( 0.0f, 0.5f, 0.0f, c, 200, 100 ).w;
		const float wRight = Project( 1.0f, 0.5f, 0.0f, c, 200, 100 ).w;
		CHECK( ( wRight > wLeft ) == FarFirst( 5.0f, 60.0f, 2.0f ).flipX );
	}

	// The clock.
	CHECK( UnitFromIndex( 0 ) == Unit::Frames );
	CHECK( UnitFromIndex( 1 ) == Unit::Seconds );
	CHECK( UnitFromIndex( 2 ) == Unit::Beats );
	CHECK( UnitFromIndex( 7 ) == Unit::Seconds );
	CHECK( std::strcmp( UnitLabel( Unit::Beats ), "beats" ) == 0 );
	CHECK( SanitizeBpm( NAN ) == kDefaultBpm );
	CHECK( SanitizeBpm( -5.0f ) == kDefaultBpm );
	CHECK( SanitizeBpm( 5000.0f ) == kMaxBpm );
	CHECK_NEAR( PhaseStep( 4.0, Unit::Seconds, 1.0 / 60.0, 120.0f ), 1.0 / 240.0, 1e-12 );
	CHECK_NEAR( PhaseStep( 2.0, Unit::Beats, 0.5, 120.0f ), 0.5, 1e-12 );// 2 beats at 120 = 1 s
	CHECK_NEAR( PhaseStep( 2.0, Unit::Beats, 0.5, NAN ), 0.5, 1e-12 );   // a broken BPM reads as 120
	CHECK_NEAR( PhaseStep( 10.0, Unit::Frames, 99.0, 120.0f ), 0.1, 1e-12 );
	CHECK( PhaseStep( 0.0, Unit::Seconds, 0.1, 120.0f ) == 0.0 );
	CHECK( PhaseStep( NAN, Unit::Seconds, 0.1, 120.0f ) == 0.0 );
	CHECK_NEAR( WrapPhase( 1.25 ), 0.25, 1e-12 );
	CHECK_NEAR( WrapPhase( -0.25 ), 0.75, 1e-12 );
	CHECK( WrapPhase( NAN ) == 0.0 );
	CHECK( ClampFrameSeconds( -1.0, 5.0 ) == 0.0 );
	CHECK( ClampFrameSeconds( 1.0, 30.0 ) == kMaxFrameSeconds );
	CHECK( ClampFrameSeconds( 2.0, 1.0 ) == 0.0 );
	float tiltOut = 10.0f, rotOut = 5.0f;
	OrbitAngles( Orbit::Swing, 0.25, 30.0f, tiltOut, rotOut );
	CHECK_NEAR( rotOut, 35.0, 1e-4 );
	CHECK_NEAR( tiltOut, 10.0, 1e-4 );
	tiltOut = 10.0f, rotOut = 5.0f;
	OrbitAngles( Orbit::Swing, 0.125, 30.0f, tiltOut, rotOut );
	CHECK_NEAR( tiltOut, 20.0, 1e-4 );// a third of the range up, at the eighth
	tiltOut = 10.0f, rotOut = 5.0f;
	OrbitAngles( Orbit::Swing, 0.0, 30.0f, tiltOut, rotOut );
	CHECK( tiltOut == 10.0f && rotOut == 5.0f );// phase 0 is the static view
	OrbitAngles( Orbit::Spin, 0.25, 30.0f, tiltOut, rotOut );
	CHECK_NEAR( rotOut, 95.0, 1e-4 );
	tiltOut = 1.0f, rotOut = 2.0f;
	OrbitAngles( Orbit::Off, 0.3, 30.0f, tiltOut, rotOut );
	CHECK( tiltOut == 1.0f && rotOut == 2.0f );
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
	Picture( int w_, int h_, Rgba fill = { 0, 0, 0, 1 } ) :
		w( w_ ), h( h_ ), px( w_ * h_, fill ) {}
	// Picture coordinates are top-down (y = 0 at the top).
	void Rect( int x0, int y0, int rw, int rh, Rgba c )
	{
		for( int y = y0; y < y0 + rh; ++y )
			for( int x = x0; x < x0 + rw; ++x )
				if( x >= 0 && y >= 0 && x < w && y < h )
					px[ y * w + x ] = c;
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

int NextPow2( int v )
{
	int p = 1;
	while( p < v )
		p *= 2;
	return p;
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
	if( CGLChoosePixelFormat( attrs, &pix, &npix ) != kCGLNoError || CGLCreateContext( pix, nullptr, &ctx ) != kCGLNoError )
		return nullptr;
	CGLDestroyPixelFormat( pix );
	CGLSetCurrentContext( ctx );
	return ctx;
}


class Harness
{
public:
	Harness( int w, int h ) :
		W( w ), H( h ), HW( NextPow2( w + 1 ) ), HH( NextPow2( h + 1 ) )
	{
		plugin.SetClockForTests( [ this ]() { return now; } );
	}

	bool Init()
	{
		// The picture lives in a bigger "hardware" texture, like Arena's, with
		// garish padding: anything that reads past MaxUV shows up.
		glGenTextures( 1, &inputTex );
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		std::vector< std::uint8_t > pad( HW * HH * 4, 0 );
		for( size_t i = 0; i < pad.size(); i += 4 )
			pad[ i ] = pad[ i + 1 ] = pad[ i + 3 ] = 255;// yellow, opaque
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, HW, HH, 0, GL_RGBA, GL_UNSIGNED_BYTE, pad.data() );

		glGenTextures( 1, &outTex );
		glBindTexture( GL_TEXTURE_2D, outTex );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glGenTextures( 1, &hostTex );
		glBindTexture( GL_TEXTURE_2D, hostTex );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glBindTexture( GL_TEXTURE_2D, 0 );

		glGenFramebuffers( 1, &hostFbo );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outTex, 0 );
		if( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE )
			return false;
		glViewport( 0, 0, W, H );

		// Host state that is NOT the FFGL default, so "restored" means
		// restored and not merely reset to 0.
		glGenVertexArrays( 1, &hostVao );
		const char* vs = "#version 410 core\nvoid main(){ gl_Position = vec4( 0.0 ); }";
		const char* fs = "#version 410 core\nout vec4 c; void main(){ c = vec4( 1.0 ); }";
		if( !hostProgram.Compile( vs, fs ) )
			return false;

		FFGLViewportStruct vp = { 0, 0, static_cast< FFUInt32 >( W ), static_cast< FFUInt32 >( H ) };
		return plugin.InitGL( &vp ) == FF_SUCCESS;
	}

	void Upload( const Picture& p )
	{
		uploaded.assign( W * H * 4, 0 );
		for( int i = 0; i < W * H; ++i )
		{
			Rgba c = p.px[ ( H - 1 - i / W ) * W + i % W ];// top-down -> GL bottom-up
			c.r    = std::min( std::max( c.r, 0.0f ), 1.0f );// a byte wraps, it does not clamp
			c.g    = std::min( std::max( c.g, 0.0f ), 1.0f );
			c.b    = std::min( std::max( c.b, 0.0f ), 1.0f );
			uploaded[ i * 4 + 0 ] = std::uint8_t( std::lround( c.r * c.a * 255.0f ) );// premultiplied, like Arena
			uploaded[ i * 4 + 1 ] = std::uint8_t( std::lround( c.g * c.a * 255.0f ) );
			uploaded[ i * 4 + 2 ] = std::uint8_t( std::lround( c.b * c.a * 255.0f ) );
			uploaded[ i * 4 + 3 ] = std::uint8_t( std::lround( c.a * 255.0f ) );
		}
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, uploaded.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
	}

	void SetHostState()
	{
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, W, H );
		glUseProgram( hostProgram.GetGLID() );
		glBindVertexArray( hostVao );
		glActiveTexture( GL_TEXTURE0 );
		glBindTexture( GL_TEXTURE_2D, hostTex );
		glActiveTexture( GL_TEXTURE1 );
		glEnable( GL_DEPTH_TEST );
		glDepthFunc( GL_GREATER );
		glDepthMask( GL_FALSE );
		glEnable( GL_BLEND );
		glBlendFunc( GL_SRC_ALPHA, GL_ONE );
		glEnable( GL_CULL_FACE );
		glCullFace( GL_FRONT );// would cut every one of our quads if left on
		glClearColor( 0.25f, 0.5f, 0.75f, 1.0f );
	}

	bool HostStateKept()
	{
		GLint     fbo = -1, vp[ 4 ] = {}, prog = -1, vao = -1, unit = -1, tex0 = -1, depthFunc = -1, src = -1, dst = -1;
		GLboolean depthMask = GL_TRUE;
		GLfloat   clear[ 4 ] = {};
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &fbo );
		glGetIntegerv( GL_VIEWPORT, vp );
		glGetIntegerv( GL_CURRENT_PROGRAM, &prog );
		glGetIntegerv( GL_VERTEX_ARRAY_BINDING, &vao );
		glGetIntegerv( GL_ACTIVE_TEXTURE, &unit );
		glActiveTexture( GL_TEXTURE0 );
		glGetIntegerv( GL_TEXTURE_BINDING_2D, &tex0 );
		glActiveTexture( static_cast< GLenum >( unit ) );
		glGetIntegerv( GL_DEPTH_FUNC, &depthFunc );
		glGetBooleanv( GL_DEPTH_WRITEMASK, &depthMask );
		glGetIntegerv( GL_BLEND_SRC_RGB, &src );
		glGetIntegerv( GL_BLEND_DST_RGB, &dst );
		glGetFloatv( GL_COLOR_CLEAR_VALUE, clear );
		return fbo == static_cast< GLint >( hostFbo ) && vp[ 2 ] == W && vp[ 3 ] == H &&
		       prog == static_cast< GLint >( hostProgram.GetGLID() ) && vao == static_cast< GLint >( hostVao ) &&
		       unit == GL_TEXTURE1 && tex0 == static_cast< GLint >( hostTex ) &&
		       glIsEnabled( GL_DEPTH_TEST ) && depthFunc == GL_GREATER && depthMask == GL_FALSE &&
		       glIsEnabled( GL_BLEND ) && src == GL_SRC_ALPHA && dst == GL_ONE && glIsEnabled( GL_CULL_FACE ) &&
		       clear[ 0 ] == 0.25f && clear[ 2 ] == 0.75f;
	}

	// One host frame: the clock advanced by dt, host state set, ProcessOpenGL,
	// host state checked, read back. (The plugin's first frame takes no step,
	// and it honours at most 0.25 s per frame.)
	bool Frame( const Picture& p, double dt = 1.0 / 60.0 )
	{
		Upload( p );
		return FrameNoUpload( dt );
	}
	bool FrameNoUpload( double dt = 1.0 / 60.0 )
	{
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, W, H );
		glDisable( GL_BLEND );
		glDisable( GL_CULL_FACE );
		glClearColor( 1, 0, 1, 1 );// magenta: anything not drawn shows up
		glClear( GL_COLOR_BUFFER_BIT );
		SetHostState();

		FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( W ), static_cast< FFUInt32 >( H ), static_cast< FFUInt32 >( HW ), static_cast< FFUInt32 >( HH ), inputTex };
		FFGLTextureStruct*  list = &tex;
		ProcessOpenGLStruct gl   = { 1, &list, hostFbo };
		now += dt;
		const bool          ok   = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS;

		hostStateKept = hostStateKept && HostStateKept();
		glError       = glError || glGetError() != GL_NO_ERROR;

		glUseProgram( 0 );
		glBindVertexArray( 0 );
		glDisable( GL_DEPTH_TEST );
		glDisable( GL_BLEND );
		glDisable( GL_CULL_FACE );
		pixels.assign( W * H * 4, 0 );
		glReadPixels( 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
		return ok;
	}

	// GL coordinates here: y = 0 at the BOTTOM, like the plugin's rows.
	float At( int x, int y, int channel ) const
	{
		if( x < 0 || y < 0 || x >= W || y >= H )
			return 0.0f;
		return pixels[ ( y * W + x ) * 4 + channel ] / 255.0f;
	}
	float Max( int x, int y ) const
	{
		return std::max( At( x, y, 0 ), std::max( At( x, y, 1 ), At( x, y, 2 ) ) );
	}
	float MaxIn( int x0, int y0, int w, int h ) const
	{
		float m = 0.0f;
		for( int y = y0; y < y0 + h; ++y )
			for( int x = x0; x < x0 + w; ++x )
				m = std::max( m, Max( x, y ) );
		return m;
	}
	double Sum() const
	{
		double s = 0.0;
		for( int y = 0; y < H; ++y )
			for( int x = 0; x < W; ++x )
				s += Max( x, y );
		return s;
	}

	struct Blob
	{
		double x = 0, y = 0;// brightness-weighted centre, GL px (pixel centres at +0.5)
		double sum   = 0;   // total brightness: a fully covered disc of radius r sums to pi r^2
		int    count = 0;
		float  r = 0, g = 0, b = 0;// brightest pixel's colour
	};
	// Connected bright regions (4-neighbour flood fill above `threshold`).
	std::vector< Blob > Blobs( float threshold = 0.02f ) const
	{
		std::vector< Blob >  blobs;
		std::vector< char >  seen( W * H, 0 );
		std::vector< int >   stack;
		for( int start = 0; start < W * H; ++start )
		{
			if( seen[ start ] || Max( start % W, start / W ) <= threshold )
				continue;
			Blob  blob;
			float best = -1.0f;
			stack.assign( 1, start );
			seen[ start ] = 1;
			while( !stack.empty() )
			{
				const int i = stack.back();
				stack.pop_back();
				const int   x = i % W, y = i / W;
				const float v = Max( x, y );
				blob.sum += v;
				blob.x += v * ( x + 0.5 );
				blob.y += v * ( y + 0.5 );
				++blob.count;
				if( v > best )
				{
					best   = v;
					blob.r = At( x, y, 0 ), blob.g = At( x, y, 1 ), blob.b = At( x, y, 2 );
				}
				const int nx[ 4 ] = { x - 1, x + 1, x, x };
				const int ny[ 4 ] = { y, y, y - 1, y + 1 };
				for( int k = 0; k < 4; ++k )
				{
					if( nx[ k ] < 0 || ny[ k ] < 0 || nx[ k ] >= W || ny[ k ] >= H )
						continue;
					const int j = ny[ k ] * W + nx[ k ];
					if( !seen[ j ] && Max( nx[ k ], ny[ k ] ) > threshold )
					{
						seen[ j ] = 1;
						stack.push_back( j );
					}
				}
			}
			blob.x /= blob.sum;
			blob.y /= blob.sum;
			blobs.push_back( blob );
		}
		return blobs;
	}
	// The blob nearest (x, y), or nullptr if none is within `tol` px.
	static const Blob* Nearest( const std::vector< Blob >& blobs, double x, double y, double tol )
	{
		const Blob* best  = nullptr;
		double      bestD = tol;
		for( const Blob& b : blobs )
		{
			const double d = std::hypot( b.x - x, b.y - y );
			if( d <= bestD )
				bestD = d, best = &b;
		}
		return best;
	}

	void Save( const std::string& name ) const
	{
		WritePng( std::string( TEST_OUT_DIR ) + "/" + name, pixels, W, H );
	}
	void Set( unsigned int index, float value )
	{
		plugin.SetFloatParameter( index, value );
	}
	void Release()
	{
		plugin.DeInitGL();
		hostProgram.FreeGLResources();
		glDeleteTextures( 1, &inputTex );
		glDeleteTextures( 1, &outTex );
		glDeleteTextures( 1, &hostTex );
		glDeleteFramebuffers( 1, &hostFbo );
		glDeleteVertexArrays( 1, &hostVao );
	}

	const int                   W, H, HW, HH;
	LumaPointsPlugin            plugin;
	std::vector< std::uint8_t > pixels;
	std::vector< std::uint8_t > uploaded;
	bool                        hostStateKept = true;
	bool                        glError       = false;
	double                      now           = 0.0;
	GLuint                      inputTex = 0, outTex = 0, hostTex = 0, hostFbo = 0, hostVao = 0;
	ffglex::FFGLShader          hostProgram;
};

// A deliberately non-symmetric picture: a lit gradient, a "face" off to the
// left with eyes and a crooked mouth, a bright triangle at the right and a
// row of bars of rising brightness at the bottom.
Picture FacePicture( int w, int h )
{
	Picture p( w, h );
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
		{
			const float fx = static_cast< float >( x ) / w, fy = static_cast< float >( y ) / h;
			Rgba        c  = { 0.08f + 0.25f * fx, 0.05f + 0.1f * fy, 0.25f - 0.2f * fx, 1.0f };
			// Head: an ellipse left of centre with a soft falloff.
			const float hx = ( fx - 0.36f ) / 0.2f, hy = ( fy - 0.45f ) / 0.33f;
			const float d  = std::sqrt( hx * hx + hy * hy );
			if( d < 1.0f )
			{
				const float shade = 0.55f + 0.45f * std::sqrt( 1.0f - d * d ) - 0.25f * hx;
				c                 = { 0.95f * shade, 0.78f * shade, 0.62f * shade, 1.0f };
				// Eyes, mouth.
				auto in = [ & ]( float cx, float cy, float rx, float ry ) {
					const float ex = ( fx - cx ) / rx, ey = ( fy - cy ) / ry;
					return ex * ex + ey * ey < 1.0f;
				};
				if( in( 0.30f, 0.37f, 0.035f, 0.03f ) || in( 0.43f, 0.36f, 0.035f, 0.035f ) )
					c = { 0.05f, 0.05f, 0.08f, 1.0f };
				if( fy > 0.58f && fy < 0.62f + 0.06f * ( fx - 0.3f ) && fx > 0.3f && fx < 0.46f )
					c = { 0.5f, 0.08f, 0.1f, 1.0f };
			}
			// A bright triangle, top right.
			if( fx > 0.66f && fx < 0.92f && fy > 0.12f && fy < 0.12f + ( fx - 0.66f ) * 1.6f )
				c = { 1.0f, 0.95f, 0.4f, 1.0f };
			// Bars of rising brightness, bottom right.
			if( fy > 0.78f && fy < 0.9f && fx > 0.6f && fx < 0.96f )
			{
				const int   bar = static_cast< int >( ( fx - 0.6f ) / 0.06f );
				const float v   = 0.15f + 0.17f * bar;
				if( std::fmod( fx - 0.6f, 0.06f ) < 0.045f )
					c = { v * 0.4f, v, v * 0.9f, 1.0f };
			}
			p.px[ y * w + x ] = c;
		}
	return p;
}

// Face on, nothing moving, every point drawn white at a fixed size: geometry
// checks start from here.
void Neutral( Harness& h )
{
	h.Set( P_ORBIT, 0.0f );
	h.Set( P_TILT, 0.0f );
	h.Set( P_ROTATE, 0.0f );
	h.Set( P_ZOOM, 100.0f );
	h.Set( P_FOV, 40.0f );
	h.Set( P_DEPTH, 0.0f );
	h.Set( P_INVERT, 0.0f );
	h.Set( P_THRESHOLD, 0.0f );
	h.Set( P_JITTER, 0.0f );
	h.Set( P_SIZE_BY_LUMA, 0.0f );
	h.Set( P_SHAPE, 0.0f );
	h.Set( P_COLOR, 1.0f );// White
	h.Set( P_BLEND, 0.0f );
	h.Set( P_GLOW, 0.0f );
	h.Set( P_BACKGROUND, 0.0f );
	h.Set( P_MIX, 100.0f );
	h.Set( P_POINT_SIZE, 4.0f );
	h.Set( P_DENSITY, 32.0f );
}

pointmath::Camera CameraOf( const Harness& h, float depthPct, float tiltDeg, float rotateDeg )
{
	pointmath::Camera c;
	c.aspect    = static_cast< float >( h.W ) / static_cast< float >( h.H );
	c.fovDeg    = 40.0f;
	c.depthFrac = depthPct / 100.0f;
	c.tiltDeg   = tiltDeg;
	c.rotateDeg = rotateDeg;
	return c;
}

// Runs frames until the orbit phase reaches `target` (in [0, 1), forward),
// in steps the plugin honours whole.
void AdvanceTo( Harness& h, const Picture& p, double target, double periodSeconds )
{
	h.Frame( p, 0.0 );
	for( int guard = 0; guard < 1000; ++guard )
	{
		double remaining = target - h.plugin.OrbitPhaseForTests();
		if( remaining < -1e-12 )
			remaining += 1.0;
		if( remaining <= 1e-12 )
			break;
		h.Frame( p, std::min( remaining * periodSeconds, 0.25 ) );
	}
}

float FloatDefault( LumaPointsPlugin& p, unsigned int index )
{
	FFMixed d = p.GetParamDefault( index );
	float   f = 0.0f;
	std::memcpy( &f, &d.UIntValue, sizeof( f ) );
	return f;
}
}// namespace

static void TestParameters()
{
	LumaPointsPlugin p;
	// Defaults are what the panel says, and the declared default is the real
	// value past SetParamInfo's 0..1 clamp (what the host shows and echoes).
	const float expected[ P_COUNT ] = { 160, 4, 50, 0, 30, 0, 8, 0, 10, 0, 1, 8, 30, 1, 100, 40, 0, 0.55f, 0.7f, 1, 1, 0, 40, 0, 20, 100 };
	for( unsigned int i = 0; i < P_COUNT; ++i )
	{
		CHECK_NEAR( p.GetFloatParameter( i ), expected[ i ], 1e-6 );
		CHECK_NEAR( FloatDefault( p, i ), expected[ i ], 1e-6 );
	}
	CHECK( p.GetParamType( P_DENSITY ) == FF_TYPE_STANDARD );// a count, but a slider
	CHECK( p.GetParamType( P_ORBIT_PERIOD ) == FF_TYPE_STANDARD );
	CHECK( p.GetParamType( P_UNIT ) == FF_TYPE_OPTION );
	CHECK( p.GetParamType( P_SHAPE ) == FF_TYPE_OPTION );
	CHECK( p.GetParamType( P_TINT_HUE ) == FF_TYPE_HUE );
	CHECK( p.GetParamType( P_TINT_ALPHA ) == FF_TYPE_ALPHA );
	CHECK( p.GetParamType( P_INVERT ) == FF_TYPE_BOOLEAN );
	CHECK( p.GetParamType( P_MIX ) == FF_TYPE_STANDARD );
	CHECK( std::string( p.GetParamName( P_MIX ) ) == "Mix" );// Mix is the last control
	CHECK( p.GetParamRange( P_DEPTH ).max == 100.0f );
	CHECK( p.GetParamRange( P_ROTATE ).min == -180.0f );

	// The Orbit Period label follows the Unit.
	CHECK( p.GetParamDisplayName( P_ORBIT_PERIOD ) == "Orbit Period (seconds)" );
	p.SetFloatParameter( P_UNIT, 2 );
	CHECK( p.GetParamDisplayName( P_ORBIT_PERIOD ) == "Orbit Period (beats)" );
	p.SetFloatParameter( P_UNIT, 0 );
	CHECK( p.GetParamDisplayName( P_ORBIT_PERIOD ) == "Orbit Period (frames)" );

	// Setters clamp, never fail, and NaN keeps the previous value.
	CHECK( p.SetFloatParameter( 99, 1.0f ) == FF_SUCCESS );
	CHECK( p.SetTextParameter( 0, "x" ) == FF_SUCCESS );
	CHECK( p.SetTextParameter( 99, nullptr ) == FF_SUCCESS );
	p.SetFloatParameter( P_DENSITY, 9999.0f );
	CHECK_NEAR( p.GetFloatParameter( P_DENSITY ), 480.0, 1e-6 );
	p.SetFloatParameter( P_DENSITY, NAN );
	CHECK_NEAR( p.GetFloatParameter( P_DENSITY ), 480.0, 1e-6 );
	p.SetFloatParameter( P_DENSITY, 100.4f );
	CHECK_NEAR( p.GetFloatParameter( P_DENSITY ), 100.4, 1e-5 );// stored raw, rounded where used
	p.SetFloatParameter( P_DEPTH, -3.0f );
	CHECK_NEAR( p.GetFloatParameter( P_DEPTH ), 0.0, 1e-6 );
	p.SetFloatParameter( P_ROTATE, 500.0f );
	CHECK_NEAR( p.GetFloatParameter( P_ROTATE ), 180.0, 1e-6 );
	p.SetFloatParameter( P_COLOR, 7.0f );
	CHECK_NEAR( p.GetFloatParameter( P_COLOR ), 3.0, 1e-6 );
	p.SetFloatParameter( P_SHAPE, NAN );
	CHECK_NEAR( p.GetFloatParameter( P_SHAPE ), 0.0, 1e-6 );
	p.SetFloatParameter( P_BLEND, 1.4f );
	CHECK_NEAR( p.GetFloatParameter( P_BLEND ), 1.0, 1e-6 );
	p.SetFloatParameter( P_UNIT, -2.0f );
	CHECK_NEAR( p.GetFloatParameter( P_UNIT ), 0.0, 1e-6 );
}

static void TestPlugin()
{
	Harness h( 320, 180 );
	if( !h.Init() )
	{
		std::printf( "FAIL could not create a GL context / init the plugin\n" );
		++failures;
		return;
	}
	const int W = h.W, H = h.H;

	// -- Vsaka lokacija uniforme, shranjena ob InitGL, je veljavna (ni -1) --
	// -1 bi pomenil, da glUniform tiho ne naredi nic. Namenoma neuporabljenih
	// imen ni; ce se kdaj pojavi, ga dodaj v kUnused z razlogom.
	{
		const std::vector< std::string > kUnused = {};
		int                              missing = 0;
		for( const auto& u : h.plugin.UniformLocationsForTests() )
		{
			const std::string key = std::string( u.shader ) + "/" + u.name;
			if( u.location < 0 && std::find( kUnused.begin(), kUnused.end(), key ) == kUnused.end() )
			{
				std::printf( "  uniform %s: location -1\n", key.c_str() );
				++missing;
			}
		}
		CHECK( missing == 0 );
		CHECK( h.plugin.UniformLocationsForTests().size() == 40 );
	}

	// -- The default look renders, opaque, with nothing left undrawn --
	const Picture face = FacePicture( W, H );
	CHECK( h.Frame( face ) );
	bool anyMagenta = false;
	for( int i = 0; i < W * H; ++i )
		anyMagenta = anyMagenta || ( h.pixels[ i * 4 ] == 255 && h.pixels[ i * 4 + 1 ] == 0 && h.pixels[ i * 4 + 2 ] == 255 );
	CHECK( !anyMagenta );
	CHECK_NEAR( h.At( 3, 3, 3 ), 1.0, 0.01 );
	CHECK( h.pixels != h.uploaded );// a cloud, not the picture
	// 160 across a 320 x 180 frame.
	CHECK( h.plugin.PointCountForTests() == 160 * 90 );

	// -- Grid: count and spacing --
	Neutral( h );
	Picture white( W, H, { 1, 1, 1, 1 } );
	h.Frame( white );
	h.Save( "t1_grid.png" );
	{
		const std::vector< Harness::Blob > blobs = h.Blobs( 0.1f );
		CHECK( blobs.size() == 32 * 18 );
		CHECK( h.plugin.PointCountForTests() == 32 * 18 );
		// Cell centres: 10 px apart, the first at (5, 5), the last at (315, 175).
		double worst = 0.0;
		for( int r = 0; r < 18; ++r )
			for( int c = 0; c < 32; ++c )
			{
				const Harness::Blob* b = Harness::Nearest( blobs, 5.0 + 10.0 * c, 5.0 + 10.0 * r, 3.0 );
				worst                  = std::max( worst, b ? std::hypot( b->x - ( 5.0 + 10.0 * c ), b->y - ( 5.0 + 10.0 * r ) ) : 99.0 );
			}
		CHECK_NEAR( worst, 0.0, 0.05 );
		// The edge points read the picture, not the yellow padding past MaxUV.
		h.Set( P_COLOR, 0.0f );
		h.Frame( white );
		const Harness::Blob* corner = Harness::Nearest( h.Blobs( 0.1f ), 315.0, 175.0, 2.0 );
		CHECK( corner != nullptr && corner->b > 0.95f );
		h.Set( P_COLOR, 1.0f );
	}
	h.Set( P_DENSITY, 47.0f );// odd count: rows follow the aspect
	h.Frame( white );
	CHECK( h.Blobs( 0.1f ).size() == 47u * 26u );

	// -- Point size in px: a disc of diameter d sums to pi d^2 / 4 --
	h.Set( P_DENSITY, 16.0f );// 20 px apart
	for( float d : { 3.0f, 6.0f, 10.0f, 16.0f } )
	{
		h.Set( P_POINT_SIZE, d );
		h.Frame( white );
		const Harness::Blob* b = Harness::Nearest( h.Blobs( 0.001f ), 170.0, 90.0, 1.0 );
		CHECK( b != nullptr );
		if( b )
			CHECK_NEAR( b->sum, 3.14159265 * d * d / 4.0, 0.03 * 3.14159265 * d * d / 4.0 + 0.3 );
		// Coverage summed along the pixel row just above the centre (y 90..91,
		// centre line 0.5 px off the disc's): the chord 2 sqrt( r^2 - 0.25 ).
		float across = 0.0f;
		for( int x = 160; x < 180; ++x )
			across += h.Max( x, 90 );
		CHECK_NEAR( across, 2.0 * std::sqrt( d * d / 4.0 - 0.25 ), 0.25 );
	}
	h.Save( "t2_size16.png" );
	// Square: exactly d x d.
	h.Set( P_SHAPE, 1.0f );
	h.Set( P_POINT_SIZE, 10.0f );
	h.Frame( white );
	{
		const Harness::Blob* b = Harness::Nearest( h.Blobs( 0.001f ), 170.0, 90.0, 1.0 );
		CHECK( b != nullptr && std::fabs( b->sum - 100.0 ) < 1.5 );
	}
	// Soft: a Gaussian, same centre, no hard rim.
	h.Set( P_SHAPE, 2.0f );
	h.Frame( white );
	{
		const Harness::Blob* b = Harness::Nearest( h.Blobs( 0.001f ), 170.0, 90.0, 1.0 );
		CHECK( b != nullptr && std::fabs( b->x - 170.0 ) < 0.05 && b->sum > 30.0 && b->sum < 50.0 );
		CHECK( h.Max( 170, 90 ) > 0.9f && h.Max( 175, 90 ) < 0.5f && h.Max( 175, 90 ) > 0.05f );
	}
	h.Set( P_SHAPE, 0.0f );
	// Below a pixel the point stays one pixel and fades.
	h.Set( P_POINT_SIZE, 0.5f );
	h.Frame( white );
	{
		const Harness::Blob* b = Harness::Nearest( h.Blobs( 0.001f ), 170.0, 90.0, 1.0 );
		CHECK( b != nullptr && b->sum > 0.25 && b->sum < 0.6 );
	}

	// -- Size by Brightness: luma 0.25 at 100 % halves the diameter --
	h.Set( P_POINT_SIZE, 8.0f );
	h.Set( P_SIZE_BY_LUMA, 100.0f );
	h.Frame( Picture( W, H, { 0.25f, 0.25f, 0.25f, 1 } ) );
	{
		const Harness::Blob* b = Harness::Nearest( h.Blobs( 0.001f ), 170.0, 90.0, 1.0 );
		const double         d = 8.0 * std::sqrt( 64.0 / 255.0 );
		CHECK( b != nullptr && std::fabs( b->sum - 3.14159265 * d * d / 4.0 ) < 0.6 );
	}
	h.Set( P_SIZE_BY_LUMA, 0.0f );

	// -- Threshold drops dark points --
	{
		Picture halves( W, H, { 0.1f, 0.1f, 0.1f, 1 } );
		halves.Rect( 160, 0, 160, H, { 1, 1, 1, 1 } );
		h.Set( P_POINT_SIZE, 4.0f );
		h.Set( P_THRESHOLD, 20.0f );
		h.Frame( halves );
		CHECK( h.MaxIn( 0, 0, 158, H ) == 0.0f );
		CHECK( h.MaxIn( 162, 0, 158, H ) > 0.9f );
		h.Save( "t3_threshold.png" );
		h.Set( P_THRESHOLD, 5.0f );
		h.Frame( halves );
		CHECK( h.MaxIn( 0, 0, 158, H ) > 0.9f );// White colour: the 0.1 points are back
		h.Set( P_THRESHOLD, 0.0f );
	}

	// -- A white square comes forward by Depth: every one of its points lands
	//    where the CPU camera says, face on and seen from the side --
	{
		Picture square( W, H, { 0, 0, 0, 1 } );
		square.Rect( 200, 40, 60, 60, { 1, 1, 1, 1 } );// cells 20..25 across, GL rows 8..13
		h.Set( P_DENSITY, 32.0f );
		h.Set( P_POINT_SIZE, 3.0f );
		h.Set( P_COLOR, 0.0f );// Source: black points are invisible
		for( float rot : { 0.0f, 90.0f, -35.0f } )
			for( float tilt : { 0.0f, 25.0f } )
			{
				h.Set( P_DEPTH, 25.0f );
				h.Set( P_ROTATE, rot );
				h.Set( P_TILT, tilt );
				h.Frame( square );
				if( rot == 90.0f && tilt == 0.0f )
					h.Save( "t4_square_side.png" );
				const std::vector< Harness::Blob > blobs = h.Blobs( 0.05f );
				const pointmath::Camera            cam   = CameraOf( h, 25.0f, tilt, rot );
				double                             worst = 0.0;
				int                                found = 0;
				for( int r = 8; r <= 13; ++r )
					for( int c = 20; c <= 25; ++c )
					{
						const pointmath::ScreenPoint s =
							pointmath::Project( pointmath::CellCentre( c, 32 ), pointmath::CellCentre( r, 18 ), 1.0f, cam, W, H );
						const Harness::Blob* b = Harness::Nearest( blobs, s.x, s.y, 2.5 );
						found += b ? 1 : 0;
						if( b )
							worst = std::max( worst, std::hypot( b->x - s.x, b->y - s.y ) );
					}
				if( rot == 0.0f )
				{
					CHECK( found == 36 );
					CHECK( blobs.size() == 36u );
					CHECK_NEAR( worst, 0.0, 0.15 );
				}
				else
				{
					// Seen from the side the square's columns stack up and merge;
					// the blobs still centre on the projected positions' groups.
					CHECK( found > 0 );
					CHECK( worst < 2.5 );
				}
			}
		// Face on, the white points are drawn bigger by exactly the camera's
		// scale: area ratio = scale^2.
		h.Set( P_ROTATE, 0.0f );
		h.Set( P_TILT, 0.0f );
		h.Set( P_DEPTH, 0.0f );
		h.Frame( square );
		const double flat = h.Sum();
		h.Set( P_DEPTH, 25.0f );
		h.Frame( square );
		const double scale = pointmath::Project( 0.5f, 0.5f, 1.0f, CameraOf( h, 25.0f, 0, 0 ), W, H ).scale;
		CHECK_NEAR( h.Sum() / flat, scale * scale, 0.04 * scale * scale );
		CHECK( scale > 1.2 );

		// Side view, depth only: the flat picture collapses onto the centre
		// line and the white square stands out of it by Depth.
		h.Set( P_ROTATE, 90.0f );
		h.Set( P_COLOR, 1.0f );
		h.Frame( square );
		const pointmath::ScreenPoint flatAt = pointmath::Project( 0.1f, 0.5f, 0.0f, CameraOf( h, 25.0f, 0, 90 ), W, H );
		const pointmath::ScreenPoint outAt  = pointmath::Project( pointmath::CellCentre( 22, 32 ), 0.5f, 1.0f, CameraOf( h, 25.0f, 0, 90 ), W, H );
		CHECK_NEAR( flatAt.x, 160.0, 1e-3 );
		CHECK( outAt.x > 190.0 );
		CHECK( h.MaxIn( 158, 60, 4, 60 ) > 0.9f );                                  // the flat sheet, edge on
		CHECK( h.MaxIn( static_cast< int >( outAt.x ) - 3, 60, 6, 60 ) > 0.9f );       // the square, out in front
		CHECK( h.MaxIn( 168, 0, static_cast< int >( outAt.x ) - 175, H ) == 0.0f );    // nothing between

		// Invert: now the square stays flat and the black comes forward.
		h.Set( P_ROTATE, 0.0f );
		h.Set( P_INVERT, 1.0f );
		h.Set( P_COLOR, 0.0f );
		h.Frame( square );
		{
			// Source colour: the black points that came forward are invisible;
			// the white square (drive 0 now) sits exactly on the flat grid.
			const std::vector< Harness::Blob > blobs = h.Blobs( 0.05f );
			const Harness::Blob* b = Harness::Nearest( blobs, 5.0 + 10.0 * 22, 5.0 + 10.0 * 10, 2.0 );
			CHECK( blobs.size() == 36u );
			CHECK( b != nullptr && std::hypot( b->x - 225.0, b->y - 105.0 ) < 0.1 );
		}
		h.Set( P_COLOR, 1.0f );
		h.Frame( square );
		{
			const std::vector< Harness::Blob > blobs = h.Blobs( 0.05f );
			// Drawn white: the black around the square has moved outward.
			const Harness::Blob* b = Harness::Nearest( blobs, 5.0 + 10.0 * 22, 5.0 + 10.0 * 10, 2.0 );
			CHECK( b != nullptr && std::hypot( b->x - 225.0, b->y - 105.0 ) < 0.1 );
			const pointmath::ScreenPoint s = pointmath::Project( pointmath::CellCentre( 8, 32 ), pointmath::CellCentre( 5, 18 ), 1.0f, CameraOf( h, 25.0f, 0, 0 ), W, H );
			const Harness::Blob* far = Harness::Nearest( blobs, s.x, s.y, 0.3 );
			CHECK( far != nullptr );
			CHECK( std::hypot( s.x - 85.0, s.y - 55.0 ) > 10.0 );// it really moved
		}
		h.Set( P_INVERT, 0.0f );
		h.Set( P_DEPTH, 0.0f );
	}

	// -- Transparent input: nothing to draw, nothing lifts --
	{
		h.Set( P_COLOR, 1.0f );
		h.Frame( Picture( W, H, { 1, 1, 1, 0 } ) );
		CHECK( h.MaxIn( 0, 0, W, H ) == 0.0f );
		CHECK( h.plugin.PointCountForTests() == 32 * 18 );// submitted, then dropped on the GPU
		h.Set( P_BACKGROUND, 2.0f );
		h.Frame( Picture( W, H, { 1, 1, 1, 0 } ) );
		CHECK( h.At( 100, 100, 3 ) == 0.0f );
		h.Set( P_BACKGROUND, 0.0f );
	}

	// -- Colour modes --
	{
		h.Set( P_DENSITY, 16.0f );
		h.Set( P_POINT_SIZE, 10.0f );
		Picture grey( W, H, { 0.5f, 0.2f, 0.1f, 1 } );
		h.Set( P_COLOR, 0.0f );
		h.Frame( grey );
		CHECK_NEAR( h.At( 170, 90, 0 ), 0.5, 0.01 );
		CHECK_NEAR( h.At( 170, 90, 1 ), 0.2, 0.01 );
		h.Set( P_COLOR, 3.0f );// Luma
		h.Frame( grey );
		const float l = pointmath::Luma( 128 / 255.f, 51 / 255.f, 26 / 255.f );
		CHECK_NEAR( h.At( 170, 90, 0 ), l, 0.01 );
		CHECK_NEAR( h.At( 170, 90, 2 ), l, 0.01 );
		h.Set( P_COLOR, 2.0f );// Tint: hue 1/3 = green
		h.Set( P_TINT_HUE, 1.0f / 3.0f );
		h.Set( P_TINT_SAT, 1.0f );
		h.Set( P_TINT_BRI, 1.0f );
		h.Frame( grey );
		CHECK( h.At( 170, 90, 1 ) > 0.98f && h.At( 170, 90, 0 ) < 0.02f && h.At( 170, 90, 2 ) < 0.02f );
		// Tint Alpha 50 %: premultipliciran odtenek s polovicno pokritostjo. Na
		// crnem ozadju pol zelene, na prozornem tudi alfa pol.
		h.Set( P_TINT_ALPHA, 0.5f );
		CHECK( h.Frame( grey ) );
		CHECK_NEAR( h.At( 170, 90, 1 ), 0.5, 0.02 );
		CHECK( h.At( 170, 90, 0 ) < 0.02f );
		h.Set( P_BACKGROUND, 2.0f );
		CHECK( h.Frame( grey ) );
		CHECK_NEAR( h.At( 170, 90, 3 ), 0.5, 0.02 );
		CHECK_NEAR( h.At( 170, 90, 1 ), 0.5, 0.02 );
		h.Set( P_BACKGROUND, 0.0f );
		h.Set( P_TINT_ALPHA, 1.0f );
		// Clip background at 50 %: the clip between the points.
		h.Set( P_BACKGROUND, 1.0f );
		h.Set( P_CLIP_LEVEL, 50.0f );
		h.Frame( grey );
		CHECK_NEAR( h.At( 160, 80, 0 ), 0.25, 0.01 );
		CHECK_NEAR( h.At( 160, 80, 3 ), 1.0, 0.01 );
		h.Set( P_BACKGROUND, 0.0f );
		// Glow: light between the points that was black without it.
		h.Set( P_COLOR, 1.0f );
		h.Frame( grey );
		const float dark = h.Max( 160, 80 );
		h.Set( P_GLOW, 100.0f );
		h.Frame( grey );
		CHECK( dark == 0.0f && h.Max( 160, 80 ) > 0.1f );
		h.Set( P_GLOW, 0.0f );
	}

	// -- Additive vs Solid: overlapping points add up, or the nearest wins --
	{
		h.Set( P_DENSITY, 32.0f );// 10 px apart
		h.Set( P_POINT_SIZE, 16.0f );
		h.Set( P_COLOR, 0.0f );
		h.Frame( Picture( W, H, { 0.4f, 0.4f, 0.4f, 1 } ) );
		CHECK( h.Max( 160, 85 ) > 0.75f );// two 0.4 points overlap
		h.Set( P_BLEND, 1.0f );
		h.Frame( Picture( W, H, { 0.4f, 0.4f, 0.4f, 1 } ) );
		CHECK( h.MaxIn( 100, 60, 120, 60 ) < 0.42f );
		// Stripes: white (near) and dark grey (far) columns. Face on the grid
		// is drawn left to right, so at the boundary white | grey the far grey
		// point is drawn AFTER the near white one; only the depth test keeps
		// it from painting over.
		Picture stripes( W, H, { 0.3f, 0.3f, 0.3f, 1 } );
		for( int c = 0; c < 32; c += 2 )
			stripes.Rect( c * 10 + 10, 0, 10, H, { 1, 1, 1, 1 } );// odd columns white
		h.Set( P_DEPTH, 2.0f );
		h.Frame( stripes );
		h.Save( "t5_solid_stripes.png" );
		CHECK( h.Max( 159, 85 ) > 0.95f && h.Max( 160, 85 ) > 0.95f );// col 15 white | col 16 grey
		CHECK( h.Max( 169, 85 ) > 0.95f && h.Max( 170, 85 ) > 0.95f );// col 16 grey | col 17 white
		CHECK_NEAR( h.Max( 165, 85 ), 0.3, 0.02 );                     // the grey point itself
		h.Set( P_BLEND, 0.0f );
		h.Set( P_DEPTH, 0.0f );
	}

	// -- Jitter: points move off the grid, by a fixed amount (no crawl) --
	{
		h.Set( P_POINT_SIZE, 3.0f );
		h.Set( P_COLOR, 1.0f );
		h.Set( P_JITTER, 60.0f );
		h.Frame( white );
		const std::vector< std::uint8_t > first = h.pixels;
		const std::vector< Harness::Blob > blobs = h.Blobs( 0.05f );
		h.Frame( white );
		CHECK( first == h.pixels );
		double moved = 0.0, worst = 0.0;
		int    n     = 0;
		for( const Harness::Blob& b : blobs )
		{
			if( b.count > 30 )
				continue;// two jittered points touching
			const double gx = std::floor( b.x / 10.0 ) * 10.0 + 5.0, gy = std::floor( b.y / 10.0 ) * 10.0 + 5.0;
			const double d  = std::hypot( b.x - gx, b.y - gy );
			moved += d, worst = std::max( worst, d ), ++n;
		}
		CHECK( n > 400 && moved / n > 0.8 );
		// Within its own neighbourhood: +-0.3 spacing across plus the
		// perspective of +-0.6 spacing of depth jitter, ~5 px at the frame edge.
		CHECK( worst < 8.0 );
		h.Save( "t6_jitter.png" );
		h.Set( P_JITTER, 0.0f );
	}

	// -- Zoom scales positions and sizes about the centre --
	{
		h.Set( P_DENSITY, 16.0f );
		h.Set( P_POINT_SIZE, 6.0f );
		h.Set( P_ZOOM, 200.0f );
		h.Frame( white );
		const Harness::Blob* b = Harness::Nearest( h.Blobs( 0.01f ), 160.0 + 2.0 * 10.0, 90.0, 0.3 );// cell (8, 4) at (170, 90) -> (180, 90)
		CHECK( b != nullptr && std::fabs( b->sum - 3.14159265 * 36.0 ) < 3.0 );
		h.Set( P_ZOOM, 100.0f );
	}

	// -- Density changing every frame: the map is resized on the render thread --
	for( int i = 0; i < 12; ++i )
	{
		h.Set( P_DENSITY, 16.0f + 39.0f * i );
		h.Frame( face );
	}
	CHECK( h.plugin.PointCountForTests() == 445 * pointmath::RowCount( 445, W, H ) );

	// -- Mix 0 is the input, bit for bit (premultiplied, with alpha) --
	{
		Picture alpha = FacePicture( W, H );
		for( int y = 0; y < H; ++y )
			for( int x = 0; x < W; ++x )
				alpha.px[ y * W + x ].a = 0.3f + 0.7f * static_cast< float >( x ) / W;
		h.Set( P_MIX, 0.0f );
		h.Frame( alpha );
		CHECK( h.pixels == h.uploaded );
		CHECK( h.plugin.PointCountForTests() == 0 );
		h.Set( P_MIX, 100.0f );
	}

	CHECK( h.hostStateKept );
	CHECK( !h.glError );
	h.Release();
}

// -- The orbit clock, through the real plugin --
static void TestOrbit()
{
	// Phase after `frames` frames `dt` apart (the first frame has no step).
	auto run = []( float period, int unit, float bpm, int frames, double dt ) {
		Harness h( 64, 36 );
		if( !h.Init() )
			return -1.0;
		h.Set( P_ORBIT, 2.0f );
		h.Set( P_ORBIT_PERIOD, period );
		h.Set( P_UNIT, static_cast< float >( unit ) );
		h.plugin.SetBeatInfo( bpm, 0.0f );
		const Picture p( 64, 36, { 1, 1, 1, 1 } );
		h.Upload( p );
		for( int i = 0; i <= frames; ++i )
			h.FrameNoUpload( dt );
		const double phase = h.plugin.OrbitPhaseForTests();
		CHECK( h.hostStateKept && !h.glError );
		h.Release();
		return phase;
	};
	// Seconds: a quarter of a 4 s period after 1 s, at 60, 30 and 144 fps.
	CHECK_NEAR( run( 4.0f, 1, 120.0f, 60, 1.0 / 60.0 ), 0.25, 1e-9 );
	CHECK_NEAR( run( 4.0f, 1, 120.0f, 30, 1.0 / 30.0 ), 0.25, 1e-9 );
	CHECK_NEAR( run( 4.0f, 1, 120.0f, 144, 1.0 / 144.0 ), 0.25, 1e-9 );
	// Beats: 2 beats at 120 BPM is 1 s, so half a period after 0.5 s; at
	// 60 BPM it is 2 s, half a period after 1 s, at 60 and 120 fps.
	CHECK_NEAR( run( 2.0f, 2, 120.0f, 30, 1.0 / 60.0 ), 0.5, 1e-9 );
	CHECK_NEAR( run( 2.0f, 2, 60.0f, 60, 1.0 / 60.0 ), 0.5, 1e-9 );
	CHECK_NEAR( run( 2.0f, 2, 60.0f, 120, 1.0 / 120.0 ), 0.5, 1e-9 );
	CHECK_NEAR( run( 2.0f, 2, NAN, 30, 1.0 / 60.0 ), 0.5, 1e-9 );// broken BPM reads as 120
	// Frames ignore time.
	CHECK_NEAR( run( 10.0f, 0, 120.0f, 5, 1.0 / 60.0 ), 0.5, 1e-9 );
	CHECK_NEAR( run( 10.0f, 0, 120.0f, 5, 1.0 / 10.0 ), 0.5, 1e-9 );
	// Period 0 freezes; a hitch moves at most a quarter second.
	CHECK_NEAR( run( 0.0f, 1, 120.0f, 50, 1.0 / 60.0 ), 0.0, 1e-12 );
	CHECK_NEAR( run( 1.0f, 1, 120.0f, 1, 30.0 ), 0.25, 1e-9 );

	Harness h( 320, 180 );
	if( !h.Init() )
		return;
	const Picture face = FacePicture( 320, 180 );
	Neutral( h );
	h.Set( P_DENSITY, 64.0f );
	h.Set( P_COLOR, 0.0f );
	h.Set( P_DEPTH, 30.0f );

	// Changing the period changes the speed, never the position: the step
	// across the change is the new period's step, not a jump.
	h.Set( P_ORBIT, 2.0f );
	h.Set( P_ORBIT_PERIOD, 4.0f );
	for( int i = 0; i < 30; ++i )
		h.Frame( face );
	double before = h.plugin.OrbitPhaseForTests();
	CHECK_NEAR( before, 29.0 / 60.0 / 4.0, 1e-9 );
	h.Set( P_ORBIT_PERIOD, 1.0f );
	h.Frame( face );
	CHECK_NEAR( h.plugin.OrbitPhaseForTests() - before, 1.0 / 60.0, 1e-9 );
	before = h.plugin.OrbitPhaseForTests();
	h.Set( P_UNIT, 2.0f );// 1 beat at 120 BPM = 0.5 s
	h.plugin.SetBeatInfo( 120.0f, 0.0f );
	h.Frame( face );
	CHECK_NEAR( h.plugin.OrbitPhaseForTests() - before, 1.0 / 60.0 / 0.5, 1e-9 );

	// The picture follows the phase: Swing at a quarter period is exactly the
	// static view turned by Range.
	h.Set( P_UNIT, 1.0f );
	h.Set( P_ORBIT_PERIOD, 4.0f );
	h.Set( P_ORBIT, 1.0f );
	h.Set( P_ORBIT_RANGE, 30.0f );
	h.Set( P_TILT, 10.0f );
	// Run to exactly phase 0.25 (plus whole periods): dt chosen so one frame lands there.
	AdvanceTo( h, face, 0.25, 4.0 );
	const double atPhase = h.plugin.OrbitPhaseForTests();
	CHECK_NEAR( atPhase, 0.25, 1e-6 );
	const std::vector< std::uint8_t > swung = h.pixels;
	h.Save( "t7_swing_quarter.png" );
	h.Set( P_ORBIT, 0.0f );
	h.Set( P_ROTATE, 30.0f );
	h.Frame( face, 0.0 );
	int differ = 0;
	for( size_t i = 0; i < swung.size(); ++i )
		differ += std::abs( static_cast< int >( swung[ i ] ) - static_cast< int >( h.pixels[ i ] ) ) > 2 ? 1 : 0;
	CHECK( differ < 20 );

	// Spin at a quarter turn with Depth 0: the flat picture is edge on, a
	// vertical line through the centre.
	h.Set( P_ROTATE, 0.0f );
	h.Set( P_TILT, 0.0f );
	h.Set( P_DEPTH, 0.0f );
	h.Set( P_ORBIT, 2.0f );
	h.Set( P_COLOR, 1.0f );
	h.Frame( face, 0.0 );// phase is still 0.25
	CHECK_NEAR( h.plugin.OrbitPhaseForTests(), 0.25, 1e-6 );
	CHECK( h.MaxIn( 156, 10, 8, 160 ) > 0.9f );
	CHECK( h.MaxIn( 0, 0, 150, 180 ) == 0.0f && h.MaxIn( 170, 0, 150, 180 ) == 0.0f );

	// Mix 0 keeps the clock running.
	h.Set( P_MIX, 0.0f );
	before = h.plugin.OrbitPhaseForTests();
	h.Frame( face, 0.25 );
	h.Frame( face, 0.25 );
	CHECK_NEAR( h.plugin.OrbitPhaseForTests() - before, 0.125, 1e-9 );
	CHECK( h.hostStateKept && !h.glError );
	h.Release();
}

// ---------------------------------------------------------------------------
// 3. Snapshots
// ---------------------------------------------------------------------------
static void Snapshots()
{
	Harness h( 960, 540 );
	if( !h.Init() )
		return;
	const Picture face = FacePicture( h.W, h.H );
	h.Set( P_MIX, 0.0f );
	h.Frame( face, 0.0 );
	h.Save( "s0_input_mix0.png" );
	h.Set( P_MIX, 100.0f );

	// Defaults, at four points of the default 8 s swing.
	for( int i = 0; i < 4; ++i )
	{
		AdvanceTo( h, face, 0.25 * i, 8.0 );
		char name[ 64 ];
		std::snprintf( name, sizeof( name ), "s1_default_phase%d.png", i );
		h.Save( name );
	}

	h.Set( P_ORBIT, 0.0f );
	h.Set( P_ROTATE, 35.0f );
	h.Set( P_TILT, 20.0f );
	h.Set( P_BLEND, 1.0f );
	h.Frame( face, 0.0 );
	h.Save( "s2_solid_turned.png" );

	h.Set( P_BLEND, 0.0f );
	h.Set( P_COLOR, 2.0f );
	h.Set( P_SHAPE, 2.0f );
	h.Set( P_GLOW, 70.0f );
	h.Set( P_DENSITY, 260.0f );
	h.Set( P_JITTER, 70.0f );
	h.Set( P_ROTATE, -40.0f );
	h.Set( P_DEPTH, 40.0f );
	h.Frame( face, 0.0 );
	h.Save( "s3_tint_soft_jitter.png" );

	h.Set( P_COLOR, 0.0f );
	h.Set( P_SHAPE, 0.0f );
	h.Set( P_GLOW, 30.0f );
	h.Set( P_DENSITY, 120.0f );
	h.Set( P_JITTER, 0.0f );
	h.Set( P_POINT_SIZE, 5.0f );
	h.Set( P_ROTATE, 75.0f );
	h.Set( P_TILT, 10.0f );
	h.Set( P_DEPTH, 50.0f );
	h.Frame( face, 0.0 );
	h.Save( "s4_side_view.png" );

	h.Set( P_DENSITY, 200.0f );
	h.Set( P_POINT_SIZE, 3.0f );
	h.Set( P_ROTATE, 20.0f );
	h.Set( P_TILT, 15.0f );
	h.Set( P_DEPTH, 25.0f );
	h.Set( P_INVERT, 1.0f );
	h.Set( P_BACKGROUND, 1.0f );
	h.Frame( face, 0.0 );
	h.Save( "s5_invert_clipbg.png" );

	h.Set( P_INVERT, 0.0f );
	h.Set( P_BACKGROUND, 0.0f );
	h.Set( P_DENSITY, 480.0f );
	h.Set( P_POINT_SIZE, 1.5f );
	h.Set( P_THRESHOLD, 25.0f );
	h.Set( P_ROTATE, -25.0f );
	h.Set( P_TILT, 35.0f );
	h.Set( P_DEPTH, 35.0f );
	h.Frame( face, 0.0 );
	h.Save( "s6_dense_threshold.png" );
	CHECK( h.hostStateKept && !h.glError );
	h.Release();
}

// ---------------------------------------------------------------------------
// 4. GPU time. Frames are submitted back to back like a host does, one
//    GL_TIME_ELAPSED query each, read after the batch so nothing stalls; the
//    configurations are interleaved in rounds so that whatever else is using
//    the GPU (Arena, other tests) lands on all of them alike. The baseline is
//    Mix 0, which is exactly one full-frame copy pass.
// ---------------------------------------------------------------------------
// Delez pikslov, kjer je kateri koli od R, G, B nad 32/255: izhod, ki je le
// pobrisan na crno, ima 0, zato "izhod ni vhod" sam ni dovolj.
static double LitFraction( const std::vector< std::uint8_t >& rgba )
{
	size_t lit = 0;
	for( size_t i = 0; i + 3 < rgba.size(); i += 4 )
		if( std::max( rgba[ i ], std::max( rgba[ i + 1 ], rgba[ i + 2 ] ) ) > 32 )
			++lit;
	return rgba.empty() ? 0.0 : static_cast< double >( lit ) / static_cast< double >( rgba.size() / 4 );
}

static void TimingAt( int w, int hgt )
{
	Harness    h( w, hgt );
	const bool inited = h.Init();
	CHECK( inited );// brez tega bi meritev tiho izostala
	if( !inited )
		return;
	const Picture face = FacePicture( h.W, h.H );
	h.Upload( face );

	FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( w ), static_cast< FFUInt32 >( hgt ), static_cast< FFUInt32 >( h.HW ), static_cast< FFUInt32 >( h.HH ), h.inputTex };
	FFGLTextureStruct*  list = &tex;
	ProcessOpenGLStruct gl   = { 1, &list, h.hostFbo };

	struct Config
	{
		const char* label;
		std::vector< std::pair< unsigned int, float > > set;
		std::vector< double > gpu;
		std::vector< double > wall;// ms per frame over a batch, glFinish at both ends
	};
	std::vector< Config > configs = {
		{ "copy pass (Mix 0) baseline", { { P_MIX, 0.0f } }, {} },
		{ "defaults (160 across, glow 40)", {}, {} },
		{ "defaults, glow 0", { { P_GLOW, 0.0f } }, {} },
		{ "solid", { { P_BLEND, 1.0f } }, {} },
		{ "480 across", { { P_DENSITY, 480.0f } }, {} },
		{ "480 across, size 6, solid", { { P_DENSITY, 480.0f }, { P_POINT_SIZE, 6.0f }, { P_BLEND, 1.0f } }, {} },
		{ "160 across, size 16 soft", { { P_POINT_SIZE, 16.0f }, { P_SHAPE, 2.0f } }, {} },
	};
	LumaPointsPlugin defaults;
	const int        frames = 40, rounds = 5;
	std::vector< GLuint > queries( frames );
	glGenQueries( frames, queries.data() );
	// Vsak ProcessOpenGL mora uspeti (cas neuspelega klica ni cas efekta), in
	// privzete nastavitve (configs[ 1 ]) morajo dati izhod, ki ni vhod.
	bool ok           = true;
	bool   defaultsSeen = false, defaultsChanged = false;
	double defaultsLit  = 0.0;
	for( int round = 0; round < rounds; ++round )
		for( Config& c : configs )
		{
			for( unsigned int i = 0; i < P_COUNT; ++i )
				h.plugin.SetFloatParameter( i, defaults.GetFloatParameter( i ) );
			for( const auto& kv : c.set )
				h.plugin.SetFloatParameter( kv.first, kv.second );
			glBindFramebuffer( GL_FRAMEBUFFER, h.hostFbo );
			glViewport( 0, 0, w, hgt );
			for( int i = 0; i < 5; ++i )
				ok = h.plugin.ProcessOpenGL( &gl ) == FF_SUCCESS && ok;
			glFinish();
			const auto t0 = std::chrono::steady_clock::now();
			for( int i = 0; i < frames; ++i )
			{
				glBeginQuery( GL_TIME_ELAPSED, queries[ i ] );
				ok = h.plugin.ProcessOpenGL( &gl ) == FF_SUCCESS && ok;
				h.now += 1.0 / 60.0;
				glEndQuery( GL_TIME_ELAPSED );
			}
			glFinish();
			if( &c == &configs[ 1 ] && round == rounds - 1 )
			{
				std::vector< std::uint8_t > out( static_cast< size_t >( w ) * hgt * 4 );
				glBindFramebuffer( GL_FRAMEBUFFER, h.hostFbo );
				glReadPixels( 0, 0, w, hgt, GL_RGBA, GL_UNSIGNED_BYTE, out.data() );
				defaultsSeen    = true;
				defaultsChanged = out != h.uploaded;
				defaultsLit     = LitFraction( out );
			}
			c.wall.push_back( std::chrono::duration< double, std::milli >( std::chrono::steady_clock::now() - t0 ).count() / frames );
			for( int i = 0; i < frames; ++i )
			{
				GLuint64 ns = 0;
				glGetQueryObjectui64v( queries[ i ], GL_QUERY_RESULT, &ns );
				c.gpu.push_back( static_cast< double >( ns ) / 1e6 );
			}
		}
	glDeleteQueries( frames, queries.data() );
	CHECK( ok );
	CHECK( defaultsSeen && defaultsChanged );
	// in tocke so res narisane (ne le pobrisan FBO)
	std::printf( "  %dx%d defaults: %.1f %% of the pixels lit\n", w, hgt, defaultsLit * 100.0 );
	CHECK( defaultsLit > 0.01 );

	auto pct = []( std::vector< double > v, double q ) {
		std::sort( v.begin(), v.end() );
		return v.empty() ? 0.0 : v[ static_cast< size_t >( q * ( v.size() - 1 ) ) ];
	};
	const double baseP10 = pct( configs[ 0 ].gpu, 0.1 ), baseMed = pct( configs[ 0 ].gpu, 0.5 );
	const double baseWall = pct( configs[ 0 ].wall, 0.5 );
	std::printf( "  %dx%d  GPU ms/frame (GL_TIME_ELAPSED)  p10  median | minus copy p10 median | wall ms/frame (batch) median, minus copy\n", w, hgt );
	for( const Config& c : configs )
		std::printf( "    %-32s %5.2f  %6.2f |  %5.2f  %5.2f | %5.2f  %5.2f\n", c.label, pct( c.gpu, 0.1 ), pct( c.gpu, 0.5 ),
		             pct( c.gpu, 0.1 ) - baseP10, pct( c.gpu, 0.5 ) - baseMed, pct( c.wall, 0.5 ), pct( c.wall, 0.5 ) - baseWall );

#ifdef LUMAPOINTS_PROFILE
	// Per pass, at the defaults (stalling queries: test builds only).
	for( unsigned int i = 0; i < P_COUNT; ++i )
		h.plugin.SetFloatParameter( i, defaults.GetFloatParameter( i ) );
	std::vector< double > pass[ LumaPointsPlugin::kProfilePassCount ];
	h.plugin.profilePasses = true;
	bool profileOk         = true;
	for( int i = 0; i < 30; ++i )
	{
		profileOk = h.plugin.ProcessOpenGL( &gl ) == FF_SUCCESS && profileOk;
		for( int p = 0; p < LumaPointsPlugin::kProfilePassCount; ++p )
			pass[ p ].push_back( h.plugin.passMs[ p ] );
	}
	h.plugin.profilePasses = false;
	CHECK( profileOk );
	std::printf( "    per pass at defaults (median): map %.3f  points %.3f  glow %.3f  output %.3f\n",
	             pct( pass[ 0 ], 0.5 ), pct( pass[ 1 ], 0.5 ), pct( pass[ 2 ], 0.5 ), pct( pass[ 3 ], 0.5 ) );
#endif

	if( w == 1920 )
	{
		for( unsigned int i = 0; i < P_COUNT; ++i )
			h.plugin.SetFloatParameter( i, defaults.GetFloatParameter( i ) );
		h.Set( P_ORBIT, 0.0f );
		h.Set( P_ROTATE, 22.0f );
		h.Frame( face, 0.0 );
		h.Save( "s7_1080p.png" );
	}
	h.Release();
}

// Globinski medpomnilnik obstaja le za Solid: Additive ga ne ustvari, prvi
// Solid ga ustvari med tekom, in Solid po preklopu iz Additive da isto sliko
// bit za bitom kot primerek, ki je bil Solid od zacetka. Nazaj na Additive
// ostane medpomnilnik (brez ponovnih alokacij) in slika je enaka prvi.
static void TestDepthOnlyForSolid()
{
	Picture stripes( 320, 180, { 0.3f, 0.3f, 0.3f, 1 } );
	for( int c = 0; c < 32; c += 2 )
		stripes.Rect( c * 10 + 10, 0, 10, 180, { 1, 1, 1, 1 } );
	auto setup = []( Harness& h, float blendValue ) {
		Neutral( h );
		h.Set( P_DENSITY, 32.0f );
		h.Set( P_POINT_SIZE, 16.0f );
		h.Set( P_COLOR, 0.0f );
		h.Set( P_DEPTH, 2.0f );
		h.Set( P_GLOW, 40.0f );
		h.Set( P_BLEND, blendValue );
	};
	Harness a( 320, 180 ), b( 320, 180 );
	if( !a.Init() || !b.Init() )
	{
		std::printf( "FAIL could not init the depth-buffer harnesses\n" );
		++failures;
		return;
	}
	setup( a, 0.0f );
	CHECK( a.Frame( stripes ) );
	const std::vector< std::uint8_t > additive = a.pixels;
	CHECK( !a.plugin.HasDepthBufferForTests() );
	a.Set( P_BLEND, 1.0f );
	CHECK( a.Frame( stripes ) );
	CHECK( a.plugin.HasDepthBufferForTests() );
	setup( b, 1.0f );
	CHECK( b.Frame( stripes ) );
	CHECK( b.plugin.HasDepthBufferForTests() );
	CHECK( a.pixels == b.pixels );
	CHECK( a.pixels != additive );
	a.Set( P_BLEND, 0.0f );
	CHECK( a.Frame( stripes ) );
	CHECK( a.plugin.HasDepthBufferForTests() );
	CHECK( a.pixels == additive );
	a.Release();
	b.Release();
}

// Brez velikosti: 1920x1080 in 2048x768. `bench WxH ...` (tools/bench.sh)
// meri katere koli velikosti, npr. 3840x2160.
static void Timing( int argc = 0, char** argv = nullptr )
{
	bool any = false;
	for( int i = 2; i < argc; ++i )
	{
		int w = 0, hgt = 0;
		if( std::sscanf( argv[ i ], "%dx%d", &w, &hgt ) == 2 && w > 0 && hgt > 0 )
		{
			TimingAt( w, hgt );
			any = true;
		}
	}
	if( any )
		return;
	TimingAt( 1920, 1080 );
	TimingAt( 2048, 768 );
}

// Look development: `test_lumapoints look out.png index=value ...` renders one
// 1920x1080 frame of the face picture with those parameters (Orbit Off unless
// set) into build/tests/out.png.
static int Look( int argc, char** argv )
{
	Harness h( 1920, 1080 );
	if( !h.Init() )
		return 1;
	h.Set( P_ORBIT, 0.0f );
	for( int i = 3; i < argc; ++i )
	{
		unsigned int index = 0;
		float        value = 0.0f;
		if( std::sscanf( argv[ i ], "%u=%f", &index, &value ) == 2 )
			h.Set( index, value );
	}
	h.Frame( FacePicture( h.W, h.H ), 0.0 );
	h.Save( argv[ 2 ] );
	h.Release();
	return 0;
}

int main( int argc, char** argv )
{
	if( argc > 2 && std::strcmp( argv[ 1 ], "look" ) == 0 )
		return MakeContext() ? Look( argc, argv ) : 1;
	const bool benchOnly = argc > 1 && std::strcmp( argv[ 1 ], "bench" ) == 0;
	if( !benchOnly )
		TestMath();
	if( MakeContext() == nullptr )
	{
		std::printf( "FAIL no GL context\n" );
		return 1;
	}
	if( !benchOnly )
	{
		TestParameters();
		TestPlugin();
		TestOrbit();
		TestDepthOnlyForSolid();
		Snapshots();
	}
	Timing( benchOnly ? argc : 0, argv );
	std::printf( "LumaPoints tests: %d checks, %d failure(s)\n", checks, failures );
	return failures == 0 ? 0 : 1;
}
