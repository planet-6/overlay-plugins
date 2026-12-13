// Tests for P6 Overlay Lines, no Resolume and no window:
//
//   1. LineMath, the CPU decisions (row / sample counts, the camera, colour).
//   2. The REAL LumaLinesPlugin class with its real shaders, run offscreen in
//      a CGL context the way Arena runs it: a host FBO bound with deliberately
//      non-default GL state (a program, a VAO, depth test, an odd blend func),
//      a padded input texture, ProcessOpenGL once per frame.
//   3. PNG snapshots of a non-symmetric "face" picture to build/tests/.
//   4. GPU time per frame at 1920x1080 (GL_TIME_ELAPSED).
//
// Run via tools/run_tests.sh.
#include "LineMath.h"
#include "LumaLinesPlugin.h"

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3ext.h>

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
	P_LINES = 0,
	P_HEIGHT,
	P_THICKNESS,
	P_TILT,
	P_ROTATE,
	P_ZOOM,
	P_SMOOTHING,
	P_INVERT,
	P_HIDDEN,
	P_COLOR,
	P_TINT_HUE,
	P_TINT_SAT,
	P_TINT_BRI,
	P_TINT_ALPHA,
	P_GLOW,
	P_BACKGROUND,
	P_CLIP_LEVEL,
	P_MIX
};

// ---------------------------------------------------------------------------
// 1. LineMath
// ---------------------------------------------------------------------------
static void TestMath()
{
	using namespace linemath;

	CHECK( RowCount( 100.0f ) == 100 );
	CHECK( RowCount( 36.6f ) == 37 );
	CHECK( RowCount( 0.0f ) == 8 );
	CHECK( RowCount( 5000.0f ) == 480 );
	CHECK( RowCount( NAN ) == 8 );
	CHECK( SampleCount( 1920 ) == 960 );
	CHECK( SampleCount( 10 ) == kMinSamples );
	CHECK( SampleCount( 8000 ) == kMaxSamples );

	float r = 0, g = 0, b = 0;
	HsbToRgb( 0.0f, 1.0f, 1.0f, r, g, b );
	CHECK( r == 1.0f && g == 0.0f && b == 0.0f );
	HsbToRgb( 1.0f / 3.0f, 1.0f, 1.0f, r, g, b );
	CHECK_NEAR( g, 1.0, 1e-5 );
	CHECK_NEAR( r + b, 0.0, 1e-5 );
	HsbToRgb( 0.5f, 0.0f, 0.4f, r, g, b );
	CHECK( r == 0.4f && g == 0.4f && b == 0.4f );
	CHECK_NEAR( Luma( 1, 1, 1 ), 1.0, 1e-6 );

	// Tilt 0, Zoom 1: row r is at (r + 0.5) / rows of the height, u spans the width.
	Camera cam;
	cam.aspect = 2.0f;
	ScreenPoint p = Project( 0.5f, RowV( 3, 10 ), 0.0f, cam, 200, 100 );
	CHECK_NEAR( p.y, 35.0, 1e-3 );
	CHECK_NEAR( p.x, 100.0, 1e-3 );
	CHECK_NEAR( Project( 0.0f, 0.5f, 0.0f, cam, 200, 100 ).x, 0.0, 1e-3 );
	CHECK_NEAR( Project( 1.0f, 0.5f, 0.0f, cam, 200, 100 ).x, 200.0, 1e-3 );
	// Lift: full lift moves a point up by liftFrac of the height.
	cam.liftFrac = 0.1f;
	CHECK_NEAR( Project( 0.5f, 0.5f, 1.0f, cam, 200, 100 ).y, 60.0, 1e-3 );
	// Tilted back: the top row recedes (narrower), the lift of a far point is
	// smaller on screen than of a near one.
	cam.tiltDeg       = 40.0f;
	const float topW  = Project( 1.0f, 0.95f, 0.0f, cam, 200, 100 ).x - Project( 0.0f, 0.95f, 0.0f, cam, 200, 100 ).x;
	const float botW  = Project( 1.0f, 0.05f, 0.0f, cam, 200, 100 ).x - Project( 0.0f, 0.05f, 0.0f, cam, 200, 100 ).x;
	const float farL  = Project( 0.5f, 0.9f, 1.0f, cam, 200, 100 ).y - Project( 0.5f, 0.9f, 0.0f, cam, 200, 100 ).y;
	const float nearL = Project( 0.5f, 0.1f, 1.0f, cam, 200, 100 ).y - Project( 0.5f, 0.1f, 0.0f, cam, 200, 100 ).y;
	CHECK( topW < botW );
	CHECK( farL < nearL );
	CHECK( farL > 0.0f );
	// Lift never moves a point sideways (it keeps its depth).
	CHECK_NEAR( Project( 0.2f, 0.7f, 1.0f, cam, 200, 100 ).x, Project( 0.2f, 0.7f, 0.0f, cam, 200, 100 ).x, 1e-3 );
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
		W( w ), H( h ), HW( NextPow2( w + 1 ) ), HH( NextPow2( h + 1 ) ) {}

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
		std::vector< std::uint8_t >& bytes = uploaded;// shranjeno za primerjavo z izhodom
		bytes.assign( W * H * 4, 0 );
		for( int i = 0; i < W * H; ++i )
		{
			Rgba c = p.px[ ( H - 1 - i / W ) * W + i % W ];// top-down -> GL bottom-up
			c.r    = std::min( std::max( c.r, 0.0f ), 1.0f );// a byte wraps, it does not clamp
			c.g    = std::min( std::max( c.g, 0.0f ), 1.0f );
			c.b    = std::min( std::max( c.b, 0.0f ), 1.0f );
			bytes[ i * 4 + 0 ] = std::uint8_t( std::lround( c.r * c.a * 255.0f ) );// premultiplied, like Arena
			bytes[ i * 4 + 1 ] = std::uint8_t( std::lround( c.g * c.a * 255.0f ) );
			bytes[ i * 4 + 2 ] = std::uint8_t( std::lround( c.b * c.a * 255.0f ) );
			bytes[ i * 4 + 3 ] = std::uint8_t( std::lround( c.a * 255.0f ) );
		}
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, bytes.data() );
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
		       glIsEnabled( GL_BLEND ) && src == GL_SRC_ALPHA && dst == GL_ONE &&
		       clear[ 0 ] == 0.25f && clear[ 2 ] == 0.75f;
	}

	// One host frame: host state set, ProcessOpenGL, host state checked, read back.
	bool Frame( const Picture& p )
	{
		Upload( p );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, W, H );
		glDisable( GL_BLEND );
		glClearColor( 1, 0, 1, 1 );// magenta: anything not drawn shows up
		glClear( GL_COLOR_BUFFER_BIT );
		SetHostState();

		FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( W ), static_cast< FFUInt32 >( H ), static_cast< FFUInt32 >( HW ), static_cast< FFUInt32 >( HH ), inputTex };
		FFGLTextureStruct*  list = &tex;
		ProcessOpenGLStruct gl   = { 1, &list, hostFbo };
		const bool          ok   = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS;

		hostStateKept = hostStateKept && HostStateKept();
		glError       = glError || glGetError() != GL_NO_ERROR;

		glUseProgram( 0 );
		glBindVertexArray( 0 );
		glDisable( GL_DEPTH_TEST );
		glDisable( GL_BLEND );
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
	// Centres (brightness-weighted, GL y) of the lines crossing column x.
	std::vector< float > LinesAt( int x, float threshold = 0.25f ) const
	{
		std::vector< float > centres;
		int                  y = 0;
		while( y < H )
		{
			if( Max( x, y ) <= threshold )
			{
				++y;
				continue;
			}
			float sum = 0.0f, weighted = 0.0f;
			while( y < H && Max( x, y ) > threshold * 0.2f )
			{
				sum += Max( x, y );
				weighted += Max( x, y ) * ( y + 0.5f );
				++y;
			}
			centres.push_back( weighted / sum );
		}
		return centres;
	}
	// Sum of brightness down a column between y0 and y1: a line's width in px.
	float ColumnSum( int x, int y0, int y1 ) const
	{
		float s = 0.0f;
		for( int y = y0; y < y1; ++y )
			s += Max( x, y );
		return s;
	}
	bool HasLineNear( int x, float y, float tol = 1.0f ) const
	{
		for( float c : LinesAt( x ) )
			if( std::fabs( c - y ) <= tol )
				return true;
		return false;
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
	}

	const int                   W, H, HW, HH;
	LumaLinesPlugin             plugin;
	std::vector< std::uint8_t > pixels, uploaded;
	bool                        hostStateKept = true;
	bool                        glError       = false;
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

void Neutral( Harness& h )
{
	// Face-on, no glow, show every line, white: geometry checks.
	h.Set( P_TILT, 0.0f );
	h.Set( P_ROTATE, 0.0f );
	h.Set( P_ZOOM, 100.0f );
	h.Set( P_GLOW, 0.0f );
	h.Set( P_HIDDEN, 1.0f );
	h.Set( P_COLOR, 0.0f );
	h.Set( P_THICKNESS, 1.0f );
	h.Set( P_SMOOTHING, 0.0f );
	h.Set( P_INVERT, 0.0f );
	h.Set( P_BACKGROUND, 0.0f );
	h.Set( P_MIX, 100.0f );
	h.Set( P_HEIGHT, 10.0f );
}
}// namespace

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
		CHECK( h.plugin.UniformLocationsForTests().size() == 38 );
	}

	// -- Defaults are what the panel says --
	CHECK_NEAR( h.plugin.GetFloatParameter( P_LINES ), 100.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_HEIGHT ), 10.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_THICKNESS ), 1.5, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_TILT ), 30.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_HIDDEN ), 0.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MIX ), 100.0, 1e-6 );
	// Setters clamp and never fail.
	CHECK( h.plugin.SetFloatParameter( 99, 1.0f ) == FF_SUCCESS );
	CHECK( h.plugin.SetTextParameter( 0, "x" ) == FF_SUCCESS );
	h.Set( P_LINES, 9999.0f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_LINES ), 480.0, 1e-6 );
	h.Set( P_HEIGHT, -3.0f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_HEIGHT ), 0.0, 1e-6 );
	h.Set( P_COLOR, 7.0f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_COLOR ), 3.0, 1e-6 );
	h.Set( P_LINES, NAN );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_LINES ), 8.0, 1e-6 );

	// -- The default look renders, opaque, with nothing left undrawn --
	h.Set( P_LINES, 100.0f );
	h.Set( P_HEIGHT, 10.0f );
	h.Set( P_COLOR, 0.0f );
	CHECK( h.Frame( FacePicture( W, H ) ) );
	bool anyMagenta = false;
	for( int i = 0; i < W * H; ++i )
		anyMagenta = anyMagenta || ( h.pixels[ i * 4 ] == 255 && h.pixels[ i * 4 + 1 ] == 0 && h.pixels[ i * 4 + 2 ] == 255 );
	CHECK( !anyMagenta );
	CHECK_NEAR( h.At( 3, 3, 3 ), 1.0, 0.01 );

	// -- Black input: flat, evenly spaced lines, as many as Lines --
	Neutral( h );
	const Picture black( W, H );
	for( float n : { 20.0f, 37.0f, 8.0f } )
	{
		h.Set( P_LINES, n );
		CHECK( h.Frame( black ) );
		const int                  rows = static_cast< int >( n );
		const std::vector< float > c    = h.LinesAt( W / 3 );
		CHECK( static_cast< int >( c.size() ) == rows );
		if( static_cast< int >( c.size() ) == rows )
			for( int r = 0; r < rows; ++r )
				CHECK_NEAR( c[ r ], linemath::RowV( r, rows ) * H, 0.6 );
		// The same at the far left and right: lines run edge to edge.
		CHECK( static_cast< int >( h.LinesAt( 1 ).size() ) == rows );
		CHECK( static_cast< int >( h.LinesAt( W - 2 ).size() ) == rows );
	}
	h.Save( "t1_black_flat.png" );

	// -- A white square lifts the lines crossing it by Height % of the frame --
	h.Set( P_LINES, 20.0f );// spacing 9 px
	Picture square( W, H );
	// GL rows 45..135 (picture y = H - 135 .. H - 45), u 0.3..0.7.
	square.Rect( 96, H - 135, 128, 90, { 1, 1, 1, 1 } );
	CHECK( h.Frame( square ) );
	h.Save( "t2_square_lift.png" );
	const float lift = 0.10f * H;// 18 px
	for( int r = 6; r <= 13; ++r )
	{
		const float base = linemath::RowV( r, 20 ) * H;
		CHECK( h.HasLineNear( 160, base + lift ) );// inside: lifted
		CHECK( h.HasLineNear( 30, base ) );        // outside: flat
	}
	// Height scales the lift.
	h.Set( P_HEIGHT, 20.0f );
	CHECK( h.Frame( square ) );
	CHECK( h.HasLineNear( 160, linemath::RowV( 7, 20 ) * H + 0.2f * H ) );
	h.Set( P_HEIGHT, 10.0f );

	// -- Hidden lines: row 15 is flat at x = 160 (above the square) and lies
	// inside row 14's lifted ridge: shown with Show, hidden with Hide. Height
	// 12 % (21.6 px), not 10: a lift of exactly two spacings would put row 13's
	// ridge on row 15's flat line and the check could not tell them apart --
	const float row15 = linemath::RowV( 15, 20 ) * H;
	h.Set( P_HEIGHT, 12.0f );
	CHECK( h.Frame( square ) );
	CHECK( h.HasLineNear( 160, row15 ) );
	h.Set( P_HIDDEN, 0.0f );
	CHECK( h.Frame( square ) );
	CHECK( !h.HasLineNear( 160, row15, 2.0f ) );
	CHECK( h.HasLineNear( 30, row15 ) );                                         // not behind anything there
	CHECK( h.HasLineNear( 160, linemath::RowV( 14, 20 ) * H + 0.12f * H ) );    // the ridge itself stays
	CHECK( h.HasLineNear( 160, linemath::RowV( 9, 20 ) * H + 0.12f * H ) );     // and every ridge in front of it
	h.Save( "t3_square_hidden.png" );
	h.Set( P_HIDDEN, 1.0f );
	h.Set( P_HEIGHT, 10.0f );

	// -- Invert: the dark parts lift, the white square stays flat --
	h.Set( P_INVERT, 1.0f );
	CHECK( h.Frame( square ) );
	CHECK( h.HasLineNear( 160, linemath::RowV( 8, 20 ) * H ) );
	CHECK( h.HasLineNear( 30, linemath::RowV( 8, 20 ) * H + lift ) );
	h.Set( P_INVERT, 0.0f );
	// A transparent clip lifts nothing, inverted or not.
	const Picture clear( W, H, { 0, 0, 0, 0 } );
	h.Set( P_INVERT, 1.0f );
	CHECK( h.Frame( clear ) );
	CHECK( h.HasLineNear( 160, linemath::RowV( 8, 20 ) * H ) );
	h.Set( P_INVERT, 0.0f );

	// -- Thickness is the drawn width in px --
	h.Set( P_LINES, 8.0f );// spacing 22.5 px
	for( float t : { 1.0f, 3.0f, 6.0f, 10.0f } )
	{
		h.Set( P_THICKNESS, t );
		CHECK( h.Frame( black ) );
		const float centre = linemath::RowV( 3, 8 ) * H;
		CHECK_NEAR( h.ColumnSum( 100, static_cast< int >( centre - 11 ), static_cast< int >( centre + 11 ) ), t, 0.35 );
	}
	h.Save( "t4_thick10.png" );
	// Below 1 px the line keeps one pixel and fades instead.
	h.Set( P_THICKNESS, 0.5f );
	CHECK( h.Frame( black ) );
	CHECK_NEAR( h.ColumnSum( 100, static_cast< int >( linemath::RowV( 3, 8 ) * H ) - 11, static_cast< int >( linemath::RowV( 3, 8 ) * H ) + 11 ), 0.5, 0.05 );
	CHECK( h.MaxIn( 100, 0, 1, H ) < 0.51f );
	h.Set( P_THICKNESS, 1.0f );

	// -- Colour modes, on a red square (2 px lines: a whole pixel is covered) --
	h.Set( P_LINES, 20.0f );
	h.Set( P_THICKNESS, 2.0f );
	Picture red( W, H );
	red.Rect( 96, H - 135, 128, 90, { 1, 0, 0, 1 } );
	const int   ry      = static_cast< int >( linemath::RowV( 8, 20 ) * H + 0.10f * 0.2126f * H );// red lifts by its luma
	auto        lineMax = [ & ]( int channel ) {
        float m = 0.0f;
        for( int y = ry - 2; y <= ry + 2; ++y )
            m = std::max( m, h.At( 160, y, channel ) );
        return m;
	};
	h.Set( P_COLOR, 0.0f );// White
	CHECK( h.Frame( red ) );
	CHECK( lineMax( 0 ) > 0.95f && lineMax( 1 ) > 0.95f && lineMax( 2 ) > 0.95f );
	h.Set( P_COLOR, 1.0f );// Source
	CHECK( h.Frame( red ) );
	CHECK( lineMax( 0 ) > 0.95f );
	CHECK( lineMax( 1 ) < 0.05f );
	h.Set( P_COLOR, 2.0f );// Luma
	CHECK( h.Frame( red ) );
	CHECK_NEAR( lineMax( 1 ), 0.2126, 0.03 );
	CHECK_NEAR( lineMax( 0 ), lineMax( 2 ), 0.01 );
	h.Set( P_COLOR, 3.0f );// Tint: pure blue
	h.Set( P_TINT_HUE, 2.0f / 3.0f );
	h.Set( P_TINT_SAT, 1.0f );
	h.Set( P_TINT_BRI, 1.0f );
	CHECK( h.Frame( red ) );
	CHECK( lineMax( 2 ) > 0.95f );
	CHECK( lineMax( 0 ) < 0.05f );
	// Tint Alpha 50 %: premultiplicirana crta s polovicno pokritostjo. Na crnem
	// ozadju pol modre, na prozornem tudi alfa pol.
	h.Set( P_TINT_ALPHA, 0.5f );
	CHECK( h.Frame( red ) );
	CHECK_NEAR( lineMax( 2 ), 0.5, 0.03 );
	CHECK( lineMax( 0 ) < 0.05f );
	h.Set( P_BACKGROUND, 2.0f );
	CHECK( h.Frame( red ) );
	CHECK_NEAR( lineMax( 3 ), 0.5, 0.03 );
	CHECK_NEAR( lineMax( 2 ), 0.5, 0.03 );
	h.Set( P_BACKGROUND, 0.0f );
	h.Set( P_TINT_ALPHA, 1.0f );
	h.Set( P_COLOR, 0.0f );
	h.Set( P_THICKNESS, 1.0f );

	// -- Background: Black is opaque black, Clip shows the clip dimmed, Transparent is empty --
	const Picture grey( W, H, { 0.6f, 0.6f, 0.6f, 1.0f } );
	const int     gapY = static_cast< int >( ( linemath::RowV( 4, 20 ) + linemath::RowV( 5, 20 ) ) * 0.5f * H + 0.06f * H );
	CHECK( h.Frame( grey ) );
	CHECK( h.Max( 200, gapY ) < 0.02f );
	CHECK_NEAR( h.At( 200, gapY, 3 ), 1.0, 0.01 );
	h.Set( P_BACKGROUND, 1.0f );
	h.Set( P_CLIP_LEVEL, 50.0f );
	CHECK( h.Frame( grey ) );
	CHECK_NEAR( h.At( 200, gapY, 0 ), 0.3, 0.02 );
	CHECK_NEAR( h.At( 200, gapY, 3 ), 1.0, 0.01 );
	h.Set( P_BACKGROUND, 2.0f );
	CHECK( h.Frame( grey ) );
	CHECK( h.At( 200, gapY, 3 ) < 0.01f );
	CHECK( h.HasLineNear( 200, linemath::RowV( 8, 20 ) * H + 0.06f * H, 1.5f ) );
	h.Set( P_BACKGROUND, 0.0f );

	// -- Glow lights the dark next to a line, and only with Glow > 0 --
	h.Set( P_LINES, 8.0f );
	CHECK( h.Frame( black ) );
	const int off = static_cast< int >( linemath::RowV( 3, 8 ) * H ) + 5;
	CHECK( h.Max( 100, off ) < 0.01f );
	h.Set( P_GLOW, 100.0f );
	CHECK( h.Frame( black ) );
	CHECK( h.Max( 100, off ) > 0.02f );
	h.Set( P_GLOW, 0.0f );

	// -- Smoothing spreads a sharp step along the line --
	h.Set( P_LINES, 20.0f );
	CHECK( h.Frame( square ) );
	const float sharpEdge = h.LinesAt( 92 ).size();
	h.Set( P_SMOOTHING, 16.0f );
	CHECK( h.Frame( square ) );
	// 4 px outside the square the line has already started to rise.
	CHECK( !h.HasLineNear( 92, linemath::RowV( 8, 20 ) * H, 0.5f ) );
	CHECK( sharpEdge > 0 );
	h.Set( P_SMOOTHING, 0.0f );

	// -- Tilt / Rotate / Zoom put flat lines where the CPU camera says --
	struct View
	{
		float tilt, rotate, zoom;
	};
	for( View v : { View{ 30.0f, 0.0f, 100.0f }, View{ 55.0f, 20.0f, 100.0f }, View{ 20.0f, -30.0f, 150.0f } } )
	{
		h.Set( P_TILT, v.tilt );
		h.Set( P_ROTATE, v.rotate );
		h.Set( P_ZOOM, v.zoom );
		CHECK( h.Frame( black ) );
		linemath::Camera cam;
		cam.aspect    = static_cast< float >( W ) / H;
		cam.tiltDeg   = v.tilt;
		cam.rotateDeg = v.rotate;
		cam.zoom      = v.zoom / 100.0f;
		for( int r : { 2, 9, 16 } )
		{
			// Walk along the row until the projected point is on screen at an integer x.
			for( float u = 0.3f; u <= 0.7f; u += 0.2f )
			{
				const linemath::ScreenPoint p = linemath::Project( u, linemath::RowV( r, 20 ), 0.0f, cam, W, H );
				if( p.x < 2 || p.x > W - 3 || p.y < 2 || p.y > H - 3 )
					continue;
				// The column at round(x): the line there is within a pixel of p.y
				// plus the slope over the sub-pixel offset.
				CHECK( h.HasLineNear( static_cast< int >( p.x ), p.y, 1.5f ) );
			}
		}
	}
	h.Save( "t5_tilt_rotate_zoom.png" );
	Neutral( h );

	// -- Lines can change every frame (the map is rebuilt on the render thread) --
	for( float n : { 20.0f, 37.0f, 20.0f } )
	{
		h.Set( P_LINES, n );
		CHECK( h.Frame( black ) );
		CHECK( static_cast< int >( h.LinesAt( 50 ).size() ) == static_cast< int >( n ) );
	}

	// -- Mix 0 is the untouched input --
	h.Set( P_MIX, 0.0f );
	const Picture face = FacePicture( W, H );
	CHECK( h.Frame( face ) );
	{
		int worst = 0;
		for( int y = 0; y < H; ++y )
			for( int x = 0; x < W; ++x )
			{
				const Rgba& c = face.px[ ( H - 1 - y ) * W + x ];
				worst         = std::max( worst, std::abs( h.pixels[ ( y * W + x ) * 4 ] - static_cast< int >( std::lround( std::min( c.r, 1.0f ) * 255.0f ) ) ) );
			}
		CHECK( worst <= 1 );
	}
	h.Set( P_MIX, 100.0f );

	// -- Host state, GL errors --
	CHECK( h.hostStateKept );
	CHECK( !h.glError );

	h.Release();
}

// Luma map: razvite zanke (TapsV 2..5) morajo dati natanko isto mapo kot
// splosna zanka. Enakost drzi `precise` v senclniku; ce bi jo kdaj prevajalnik
// (posodobitev macOS) razbil, se to pokaze tu, ne sele kot drobna razlika v
// Areni. Pri 640x360 da Lines 20 / 50 / 60 / 100 TapsV 5 / 4 / 3 / 2
// (ceil( 0.5 / Lines * 360 ), omejeno na 2..5); Smoothing spreminja TapsU.
static void TestMapTapPaths()
{
	Harness h( 640, 360 );
	if( !h.Init() )
	{
		std::printf( "FAIL map-path harness\n" );
		++failures;
		return;
	}
	const Picture face = FacePicture( h.W, h.H );
	auto readMap = [ & ]() {
		std::vector< std::uint16_t > m( static_cast< size_t >( h.plugin.MapSamplesForTests() ) * h.plugin.MapRowsForTests() * 4 );
		glBindTexture( GL_TEXTURE_2D, h.plugin.LumaMapForTests() );
		glGetTexImage( GL_TEXTURE_2D, 0, GL_RGBA, GL_HALF_FLOAT, m.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
		return m;
	};
	int compared = 0;
	for( float lines : { 20.0f, 50.0f, 60.0f, 100.0f } )
		for( float smoothing : { 0.0f, 2.0f, 32.0f } )
		{
			h.Set( P_LINES, lines );
			h.Set( P_SMOOTHING, smoothing );
			h.plugin.generalMapLoopForTests = false;
			CHECK( h.Frame( face ) );
			const std::vector< std::uint16_t > unrolled = readMap();
			const std::vector< std::uint8_t >  pixels   = h.pixels;
			h.plugin.generalMapLoopForTests = true;
			CHECK( h.Frame( face ) );
			const std::vector< std::uint16_t > general = readMap();
			h.plugin.generalMapLoopForTests = false;
			CHECK( !unrolled.empty() && unrolled == general );
			CHECK( pixels == h.pixels );
			++compared;
		}
	CHECK( compared == 12 );
	CHECK( !h.glError );
	h.Release();
}

// ---------------------------------------------------------------------------
// 3. Snapshots for the eye
// ---------------------------------------------------------------------------
static void Snapshots()
{
	Harness h( 640, 360 );
	if( !h.Init() )
	{
		std::printf( "FAIL snapshot harness\n" );
		++failures;
		return;
	}
	const Picture face = FacePicture( h.W, h.H );

	h.Set( P_MIX, 0.0f );
	h.Frame( face );
	h.Save( "s0_input.png" );
	h.Set( P_MIX, 100.0f );

	h.Frame( face );
	h.Save( "s1_default.png" );

	h.Set( P_COLOR, 1.0f );
	h.Set( P_LINES, 160.0f );
	h.Set( P_HEIGHT, 14.0f );
	h.Frame( face );
	h.Save( "s2_source_160.png" );

	h.Set( P_LINES, 60.0f );
	h.Set( P_TILT, 0.0f );
	h.Set( P_COLOR, 0.0f );
	h.Set( P_THICKNESS, 2.0f );
	h.Frame( face );
	h.Save( "s3_flat_tilt0.png" );

	h.Set( P_TILT, 45.0f );
	h.Set( P_ROTATE, 25.0f );
	h.Set( P_COLOR, 3.0f );
	h.Set( P_LINES, 90.0f );
	h.Set( P_HEIGHT, 18.0f );
	h.Set( P_GLOW, 60.0f );
	h.Frame( face );
	h.Save( "s4_tint_rotate.png" );

	h.Set( P_HIDDEN, 1.0f );
	h.Frame( face );
	h.Save( "s5_tint_rotate_show.png" );

	h.Set( P_HIDDEN, 0.0f );
	h.Set( P_ROTATE, 0.0f );
	h.Set( P_TILT, 30.0f );
	h.Set( P_COLOR, 1.0f );
	h.Set( P_INVERT, 1.0f );
	h.Set( P_BACKGROUND, 1.0f );
	h.Set( P_GLOW, 30.0f );
	h.Frame( face );
	h.Save( "s6_invert_clipbg.png" );

	h.Release();
}

// ---------------------------------------------------------------------------
// 4. GPU time (GL_TIME_ELAPSED medians), per pass and total, and the CPU time
//    of the ProcessOpenGL call itself (what the host's render thread pays).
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

static double Median( std::vector< double > v )
{
	std::sort( v.begin(), v.end() );
	return v.empty() ? 0.0 : v[ v.size() / 2 ];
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
	GLuint query = 0;
	glGenQueries( 1, &query );

	FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( w ), static_cast< FFUInt32 >( hgt ), static_cast< FFUInt32 >( h.HW ), static_cast< FFUInt32 >( h.HH ), h.inputTex };
	FFGLTextureStruct*  list = &tex;
	ProcessOpenGLStruct gl   = { 1, &list, h.hostFbo };

	std::printf( "  %dx%d                              map  skirts  lines   glow  output |  total GPU  CPU call\n", w, hgt );
	// Vsak ProcessOpenGL mora uspeti: cas neuspelega klica ni cas efekta.
	auto measure = [ & ]( const char* label ) {
		glBindFramebuffer( GL_FRAMEBUFFER, h.hostFbo );
		glViewport( 0, 0, w, hgt );
		const int frames = 41;
		bool      ok     = true;
		h.plugin.profilePasses = false;
		for( int i = 0; i < 5; ++i )
			ok = h.plugin.ProcessOpenGL( &gl ) == FF_SUCCESS && ok;
		glFinish();
		std::vector< double > total, cpu;
		for( int i = 0; i < frames; ++i )
		{
			glBeginQuery( GL_TIME_ELAPSED, query );
			const auto t0 = std::chrono::steady_clock::now();
			ok            = h.plugin.ProcessOpenGL( &gl ) == FF_SUCCESS && ok;
			const auto t1 = std::chrono::steady_clock::now();
			glEndQuery( GL_TIME_ELAPSED );
			GLuint64 ns = 0;
			glGetQueryObjectui64v( query, GL_QUERY_RESULT, &ns );
			total.push_back( static_cast< double >( ns ) / 1e6 );
			cpu.push_back( std::chrono::duration< double, std::milli >( t1 - t0 ).count() );
		}
		h.plugin.profilePasses = true;
		std::vector< double > pass[ LumaLinesPlugin::kProfilePassCount ];
		for( int i = 0; i < frames; ++i )
		{
			ok = h.plugin.ProcessOpenGL( &gl ) == FF_SUCCESS && ok;
			for( int p = 0; p < LumaLinesPlugin::kProfilePassCount; ++p )
				pass[ p ].push_back( h.plugin.passMs[ p ] );
		}
		h.plugin.profilePasses = false;
		CHECK( ok );
		std::printf( "  %-32s %5.2f  %6.2f %6.2f %6.2f  %6.2f |  %6.2f ms  %5.3f ms\n", label,
		             Median( pass[ 0 ] ), Median( pass[ 1 ] ), Median( pass[ 2 ] ), Median( pass[ 3 ] ), Median( pass[ 4 ] ),
		             Median( total ), Median( cpu ) );
	};

	measure( "default (100, hide, glow 30)" );
	{
		// Privzete nastavitve: izmerjena je bila prava pot, izhod ni vhod.
		std::vector< std::uint8_t > out( static_cast< size_t >( w ) * hgt * 4 );
		glBindFramebuffer( GL_FRAMEBUFFER, h.hostFbo );
		glReadPixels( 0, 0, w, hgt, GL_RGBA, GL_UNSIGNED_BYTE, out.data() );
		CHECK( out != h.uploaded );
		// in na crnem ozadju so res narisane crte (ne le pobrisan FBO)
		const double lit = LitFraction( out );
		std::printf( "  defaults: %.1f %% of the pixels lit\n", lit * 100.0 );
		CHECK( lit > 0.01 );
	}
	h.Set( P_LINES, 240.0f );
	measure( "240 lines" );
	h.Set( P_LINES, 480.0f );
	measure( "480 lines" );
	h.Set( P_HIDDEN, 1.0f );
	measure( "480 lines, show" );
	h.Set( P_HIDDEN, 0.0f );
	h.Set( P_LINES, 100.0f );
	h.Set( P_GLOW, 0.0f );
	measure( "default, glow 0" );
	h.Set( P_GLOW, 30.0f );
	h.Set( P_MIX, 0.0f );
	measure( "default, mix 0" );
	h.Set( P_MIX, 100.0f );

	if( w == 1920 )
	{
		h.Frame( face );
		h.Save( "s7_1080p.png" );
	}
	glDeleteQueries( 1, &query );
	h.Release();
}

static void Timing()
{
	TimingAt( 1920, 1080 );
	TimingAt( 2048, 768 );
	TimingAt( 1536, 1024 );
}

int main()
{
	TestMath();
	if( MakeContext() == nullptr )
	{
		std::printf( "FAIL no GL context\n" );
		return 1;
	}
	TestPlugin();
	TestMapTapPaths();
	Snapshots();
	Timing();
	std::printf( "LumaLines tests: %d checks, %d failure(s)\n", checks, failures );
	return failures == 0 ? 0 : 1;
}
