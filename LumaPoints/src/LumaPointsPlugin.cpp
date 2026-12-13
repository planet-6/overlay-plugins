#include "LumaPointsPlugin.h"
#include "PointMath.h"

#include <ffglex/FFGLScopedFBOBinding.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <dlfcn.h>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace ffglex;

namespace
{
// Panel order = index order (root CLAUDE.md of the slice plugins: "append,
// don't insert"). This list is append-only from its first release.
constexpr unsigned int PT_DENSITY      = 0;
constexpr unsigned int PT_POINT_SIZE   = 1;
constexpr unsigned int PT_SIZE_BY_LUMA = 2;
constexpr unsigned int PT_SHAPE        = 3;
constexpr unsigned int PT_DEPTH        = 4;
constexpr unsigned int PT_INVERT       = 5;
constexpr unsigned int PT_THRESHOLD    = 6;
constexpr unsigned int PT_JITTER       = 7;
constexpr unsigned int PT_TILT         = 8;
constexpr unsigned int PT_ROTATE       = 9;
constexpr unsigned int PT_ORBIT        = 10;
constexpr unsigned int PT_ORBIT_PERIOD = 11;
constexpr unsigned int PT_ORBIT_RANGE  = 12;
constexpr unsigned int PT_UNIT         = 13;
constexpr unsigned int PT_ZOOM         = 14;
constexpr unsigned int PT_FOV          = 15;
constexpr unsigned int PT_COLOR        = 16;
constexpr unsigned int PT_TINT_HUE     = 17;// Hue/Saturation/Brightness/Alpha, four consecutive:
constexpr unsigned int PT_TINT_SAT     = 18;// the only combination Resolume draws as one
constexpr unsigned int PT_TINT_BRI     = 19;// colour swatch (Outliner's ColorParam.h)
constexpr unsigned int PT_TINT_ALPHA   = 20;
constexpr unsigned int PT_BLEND        = 21;
constexpr unsigned int PT_GLOW         = 22;
constexpr unsigned int PT_BACKGROUND   = 23;
constexpr unsigned int PT_CLIP_LEVEL   = 24;
constexpr unsigned int PT_MIX          = 25;

// Ranges are what a show actually uses, because a Resolume slider is dragged,
// not typed: a wider range only buys a coarser mouse.
constexpr float kPointSizeMin   = 0.5f;  // px; below 1 the point fades instead of thinning
constexpr float kPointSizeMax   = 16.0f; // past this a dense grid is one blob
constexpr float kSizeByLumaMin  = 0.0f;
constexpr float kSizeByLumaMax  = 100.0f;
constexpr float kDepthMin       = 0.0f;  // % of frame height a white point comes forward
constexpr float kDepthMax       = 100.0f;// a white point halfway to a 90 degree lens
constexpr float kThresholdMin   = 0.0f;  // % luma
constexpr float kThresholdMax   = 100.0f;
constexpr float kJitterMin      = 0.0f;  // % of the grid spacing
constexpr float kJitterMax      = 100.0f;
constexpr float kTiltMin        = -90.0f;// +-90 = edge-on, from above or below
constexpr float kTiltMax        = 90.0f;
constexpr float kRotateMin      = -180.0f;// a cloud has no back face: all the way round
constexpr float kRotateMax      = 180.0f;
constexpr float kOrbitPeriodMin = 0.0f;  // 0 = frozen where it is
constexpr float kOrbitPeriodMax = 32.0f; // 32 beats = 8 bars
constexpr float kOrbitRangeMin  = 0.0f;  // degrees left and right, Swing
constexpr float kOrbitRangeMax  = 90.0f;
constexpr float kZoomMin        = 50.0f;
constexpr float kZoomMax        = 300.0f;
constexpr float kGlowMin        = 0.0f;
constexpr float kGlowMax        = 100.0f;
constexpr float kClipLevelMin   = 0.0f;
constexpr float kClipLevelMax   = 100.0f;
constexpr float kMixMin         = 0.0f;
constexpr float kMixMax         = 100.0f;

// Glow 100 % adds the blurred points at 2x: a cloud of 3 px dots carries far
// less light than LumaLines' continuous lines, so it needs more gain to bloom.
constexpr float kGlowGain = 2.0f;

// Mapa s shaderji. Razvojna gradnja bere izvorno mapo (LUMAPOINTS_SHADER_DIR),
// da se urejen shader pokaže brez ponovne gradnje. Izdajni bundle
// (P6_SHADERS_IN_BUNDLE) ima shaderje v Contents/Resources/shaders: pot
// najde prek lastne izvršljive datoteke, kjerkoli bundle leži.
std::string ShaderDir()
{
#ifdef P6_SHADERS_IN_BUNDLE
	Dl_info info{};
	if( dladdr( reinterpret_cast< const void* >( &ShaderDir ), &info ) == 0 || info.dli_fname == nullptr )
		return std::string();
	// dli_fname je .../X.bundle/Contents/MacOS/X: dve mapi navzgor je Contents.
	const std::string      binary   = info.dli_fname;
	const std::size_t      macos    = binary.rfind( '/' );
	const std::size_t      contents = ( macos == std::string::npos || macos == 0 ) ? std::string::npos : binary.rfind( '/', macos - 1 );
	if( contents == std::string::npos )
		return std::string();
	return binary.substr( 0, contents ) + "/Resources/shaders";
#else
	return LUMAPOINTS_SHADER_DIR;
#endif
}

std::string LoadShaderFile( const char* filename )
{
	std::ostringstream path;
	path << ShaderDir() << "/" << filename;
	std::ifstream      file( path.str() );
	std::ostringstream contents;
	contents << file.rdbuf();
	return contents.str();
}

const char kGLSLVersion[] = "#version 410 core\n";

constexpr float kPi = 3.14159265358979f;

int RoundToInt( float value )
{
	return static_cast< int >( std::lround( value ) );
}

// NaN from MIDI/OSC or a damaged composition keeps the previous value rather
// than snapping the control to an end of its range.
float ClampParam( float value, float lo, float hi, float previous )
{
	if( !std::isfinite( value ) )
		return previous;
	return std::min( std::max( value, lo ), hi );
}

int ClampChoice( float value, int count, int previous )
{
	if( !std::isfinite( value ) )
		return previous;
	return std::min( std::max( RoundToInt( value ), 0 ), count - 1 );
}

GLuint MakeTexture( int width, int height, GLint internalFormat, GLenum type, GLint filter )
{
	GLuint texture = 0;
	glGenTextures( 1, &texture );
	Scoped2DTextureBinding binding( texture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, internalFormat, width, height, 0, GL_RGBA, type, nullptr );
	return texture;
}

// Renders into one of our own textures: binds its FBO (attachments were set
// once in EnsureBuffers) and its viewport. The host's FBO comes back when it
// goes out of scope (ScopedFBOBinding RB_REVERT); the host's viewport, blend
// and depth state are put back by GLStateGuard at the end of the frame, so
// each pass only states what it needs instead of saving and restoring it.
class OffscreenTarget
{
public:
	OffscreenTarget( GLuint fbo, int width, int height ) :
		fboScope( fbo, ScopedFBOBinding::RB_REVERT )
	{
		glViewport( 0, 0, width, height );
	}
	~OffscreenTarget()
	{
		fboScope.EndScope();
	}

private:
	ScopedFBOBinding fboScope;
};

// Uniform indices into mapLoc / pointsLoc / blurLoc / outputLoc. The name
// tables below must list them in the same order.
enum
{
	UM_INPUT = 0,
	UM_MAX_UV,
	UM_TEXEL_SIZE,
	UM_COLS,
	UM_ROWS,
	UM_TAPS_U,
	UM_TAPS_V
};
const char* const kMapNames[] = { "InputTexture", "MaxUV", "TexelSize", "Cols", "Rows", "TapsU", "TapsV" };

enum
{
	UP_POINT_MAP = 0,
	UP_COLS,
	UP_ROWS,
	UP_COLUMNS_MAJOR,
	UP_FLIP_X,
	UP_FLIP_Y,
	UP_DEPTH,
	UP_TILT_CS,
	UP_YAW_CS,
	UP_ASPECT,
	UP_FOCAL,
	UP_NEAR_W,
	UP_DEPTH_RANGE,
	UP_ZOOM,
	UP_VIEWPORT_PX,
	UP_POINT_SIZE,
	UP_SIZE_BY_LUMA,
	UP_THRESHOLD,
	UP_JITTER,
	UP_INVERT,
	UP_COLOR_MODE,
	UP_TINT,
	UP_SHAPE
};
const char* const kPointsNames[] = { "PointMap", "Cols", "Rows", "ColumnsMajor", "FlipX", "FlipY", "Depth", "TiltCS",
	                                 "YawCS", "Aspect", "Focal", "NearW", "DepthRange", "Zoom", "ViewportPx", "PointSize",
	                                 "SizeByLuma", "Threshold", "Jitter", "Invert", "ColorMode", "Tint", "Shape" };

enum
{
	UB_SOURCE = 0,
	UB_STEP
};
const char* const kBlurNames[] = { "Source", "Step" };

enum
{
	UO_INPUT = 0,
	UO_POINTS,
	UO_GLOW,
	UO_MAX_UV,
	UO_BACKGROUND,
	UO_CLIP_LEVEL,
	UO_GLOW_GAIN,
	UO_MIX
};
const char* const kOutputNames[] = { "InputTexture", "PointsTexture", "GlowTexture", "MaxUV", "Background", "ClipLevel", "Glow", "Mix" };

template< int N >
void LoadLocations( GLint ( &loc )[ N ], const ffglex::FFGLShader& shader, const char* const ( &names )[ N ] )
{
	for( int i = 0; i < N; ++i )
		loc[ i ] = glGetUniformLocation( shader.GetGLID(), names[ i ] );
}

// Doda shranjene lokacije enega senclnika na seznam za testni kavelj.
template< int N >
void AppendLocations( std::vector< LumaPointsPlugin::UniformForTests >& out, const char* shader, const GLint ( &loc )[ N ],
                      const char* const ( &names )[ N ] )
{
	for( int i = 0; i < N; ++i )
		out.push_back( { shader, names[ i ], loc[ i ] } );
}

// One tap per ~2 input pixels of the cell, because linear filtering already
// averages the pixel pair between two taps (LumaLines' TapsFor).
int TapsFor( float cellPx )
{
	return std::min( std::max( static_cast< int >( std::ceil( cellPx * 0.5f ) ), 1 ), 5 );
}

// Everything the passes touch that the ffglex scoped helpers do not put back
// as they found it: they reset program, VAO, active unit and texture bindings
// to 0, which is FFGL's "default state" but not necessarily what the host had.
// Arena renders other effects after us in the same context, so the whole lot
// is saved once at the top of ProcessOpenGL and restored on every way out.
// (Copied from LumaLines' GLStateGuard.)
class GLStateGuard
{
public:
	GLStateGuard()
	{
		glGetIntegerv( GL_CURRENT_PROGRAM, &program );
		glGetIntegerv( GL_VERTEX_ARRAY_BINDING, &vao );
		glGetIntegerv( GL_ACTIVE_TEXTURE, &activeTexture );
		for( int i = 0; i < kUnits; ++i )
		{
			glActiveTexture( GL_TEXTURE0 + i );
			glGetIntegerv( GL_TEXTURE_BINDING_2D, &textures[ i ] );
		}
		glActiveTexture( static_cast< GLenum >( activeTexture ) );
		glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo );
		glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &readFbo );
		glGetIntegerv( GL_VIEWPORT, viewport );
		depthTest = glIsEnabled( GL_DEPTH_TEST );
		blend     = glIsEnabled( GL_BLEND );
		cullFace  = glIsEnabled( GL_CULL_FACE );
		scissor   = glIsEnabled( GL_SCISSOR_TEST );
		glGetBooleanv( GL_DEPTH_WRITEMASK, &depthMask );
		glGetBooleanv( GL_COLOR_WRITEMASK, colorMask );
		glGetIntegerv( GL_DEPTH_FUNC, &depthFunc );
		glGetIntegerv( GL_BLEND_SRC_RGB, &blendSrcRgb );
		glGetIntegerv( GL_BLEND_DST_RGB, &blendDstRgb );
		glGetIntegerv( GL_BLEND_SRC_ALPHA, &blendSrcAlpha );
		glGetIntegerv( GL_BLEND_DST_ALPHA, &blendDstAlpha );
		glGetIntegerv( GL_BLEND_EQUATION_RGB, &blendEqRgb );
		glGetIntegerv( GL_BLEND_EQUATION_ALPHA, &blendEqAlpha );
		glGetFloatv( GL_COLOR_CLEAR_VALUE, clearColor );
		glGetFloatv( GL_DEPTH_CLEAR_VALUE, &clearDepth );

		// A host that culls, scissors or masks colour would cut our passes.
		glDisable( GL_CULL_FACE );
		glDisable( GL_SCISSOR_TEST );
		glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	}
	~GLStateGuard()
	{
		glUseProgram( static_cast< GLuint >( program ) );
		glBindVertexArray( static_cast< GLuint >( vao ) );
		for( int i = 0; i < kUnits; ++i )
		{
			glActiveTexture( GL_TEXTURE0 + i );
			glBindTexture( GL_TEXTURE_2D, static_cast< GLuint >( textures[ i ] ) );
		}
		glActiveTexture( static_cast< GLenum >( activeTexture ) );
		glBindFramebuffer( GL_DRAW_FRAMEBUFFER, static_cast< GLuint >( drawFbo ) );
		glBindFramebuffer( GL_READ_FRAMEBUFFER, static_cast< GLuint >( readFbo ) );
		glViewport( viewport[ 0 ], viewport[ 1 ], viewport[ 2 ], viewport[ 3 ] );
		Toggle( GL_DEPTH_TEST, depthTest );
		Toggle( GL_BLEND, blend );
		Toggle( GL_CULL_FACE, cullFace );
		Toggle( GL_SCISSOR_TEST, scissor );
		glDepthMask( depthMask );
		glColorMask( colorMask[ 0 ], colorMask[ 1 ], colorMask[ 2 ], colorMask[ 3 ] );
		glDepthFunc( static_cast< GLenum >( depthFunc ) );
		glBlendFuncSeparate( static_cast< GLenum >( blendSrcRgb ), static_cast< GLenum >( blendDstRgb ),
		                     static_cast< GLenum >( blendSrcAlpha ), static_cast< GLenum >( blendDstAlpha ) );
		glBlendEquationSeparate( static_cast< GLenum >( blendEqRgb ), static_cast< GLenum >( blendEqAlpha ) );
		glClearColor( clearColor[ 0 ], clearColor[ 1 ], clearColor[ 2 ], clearColor[ 3 ] );
		glClearDepth( clearDepth );
	}

private:
	static void Toggle( GLenum cap, GLboolean on )
	{
		if( on )
			glEnable( cap );
		else
			glDisable( cap );
	}

	static constexpr int kUnits = 3;// every unit we bind anything to
	GLint     program = 0, vao = 0, activeTexture = GL_TEXTURE0;
	GLint     textures[ kUnits ] = { 0, 0, 0 };
	GLint     drawFbo = 0, readFbo = 0;
	GLint     viewport[ 4 ] = { 0, 0, 0, 0 };
	GLboolean depthTest = GL_FALSE, blend = GL_FALSE, cullFace = GL_FALSE, scissor = GL_FALSE;
	GLboolean depthMask = GL_TRUE;
	GLboolean colorMask[ 4 ] = { GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE };
	GLint     depthFunc = GL_LESS;
	GLint     blendSrcRgb = GL_ONE, blendDstRgb = GL_ZERO, blendSrcAlpha = GL_ONE, blendDstAlpha = GL_ZERO;
	GLint     blendEqRgb = GL_FUNC_ADD, blendEqAlpha = GL_FUNC_ADD;
	GLfloat   clearColor[ 4 ] = { 0, 0, 0, 0 };
	GLfloat   clearDepth      = 1.0f;
};

}// namespace

#ifdef LUMAPOINTS_PROFILE
#define PROFILE_BEGIN( pass )                                  \
	if( profilePasses )                                        \
	{                                                          \
		if( passQueries[ pass ] == 0 )                         \
			glGenQueries( 1, &passQueries[ pass ] );           \
		glBeginQuery( GL_TIME_ELAPSED, passQueries[ pass ] ); \
		passRan[ pass ] = true;                                \
	}
#define PROFILE_END()                \
	if( profilePasses )              \
		glEndQuery( GL_TIME_ELAPSED );
#else
#define PROFILE_BEGIN( pass )
#define PROFILE_END()
#endif

static CFFGLPluginInfo PluginInfo(
	PluginFactory< LumaPointsPlugin >,
	"P6LP",                                       // Plugin unique ID (max 4 chars) -- never change it
	"P6 Overlay Point",                            // Plugin name (max 16 chars)
	2,                                            // API major version
	1,                                            // API minor version
	1,                                            // Plugin major version
	0,                                            // Plugin minor version
	FF_EFFECT,                                    // Plugin type
	"The clip as a point cloud pushed into depth by its brightness",// Description
	"Planet 6 -- github.com/planet-6"             // About
);

// A ranged parameter speaks REAL units in both directions (root CLAUDE.md of
// the Advanced Output plugins: "SetParamRange means the parameter speaks REAL
// units"). SetParamInfo clamps a FF_TYPE_STANDARD default into 0..1, so a
// default outside that window is written back afterwards -- the SDK's own
// workaround for its own clamp.
void LumaPointsPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
{
	SetParamInfo( index, name, FF_TYPE_STANDARD, defaultValue );
	if( defaultValue < 0.0f || defaultValue > 1.0f )
	{
		ParamInfo* info = FindParamInfo( index );
		if( info != nullptr )
			info->defaultFloatVal = defaultValue;
	}
	SetParamRange( index, lo, hi );
}

std::vector< LumaPointsPlugin::UniformForTests > LumaPointsPlugin::UniformLocationsForTests() const
{
	std::vector< UniformForTests > all;
	AppendLocations( all, "map", mapLoc, kMapNames );
	AppendLocations( all, "points", pointsLoc, kPointsNames );
	AppendLocations( all, "blur", blurLoc, kBlurNames );
	AppendLocations( all, "output", outputLoc, kOutputNames );
	return all;
}

LumaPointsPlugin::LumaPointsPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	// A count, but a slider: FF_TYPE_INTEGER is a -/+ stepper in Arena.
	AddRangedParam( PT_DENSITY, "Density", density, pointmath::kMinDensity, pointmath::kMaxDensity );
	AddRangedParam( PT_POINT_SIZE, "Point Size", pointSize, kPointSizeMin, kPointSizeMax );
	AddRangedParam( PT_SIZE_BY_LUMA, "Size by Brightness", sizeByLuma, kSizeByLumaMin, kSizeByLumaMax );

	SetParamInfo( PT_SHAPE, "Shape", FF_TYPE_OPTION, static_cast< float >( shape ) );
	SetParamElements( PT_SHAPE, { "Round", "Square", "Soft" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_DEPTH, "Depth", depthPct, kDepthMin, kDepthMax );
	SetParamInfo( PT_INVERT, "Invert", FF_TYPE_BOOLEAN, invert ? 1.0f : 0.0f );
	AddRangedParam( PT_THRESHOLD, "Threshold", threshold, kThresholdMin, kThresholdMax );
	AddRangedParam( PT_JITTER, "Jitter", jitter, kJitterMin, kJitterMax );
	AddRangedParam( PT_TILT, "Tilt", tilt, kTiltMin, kTiltMax );
	AddRangedParam( PT_ROTATE, "Rotate", rotate, kRotateMin, kRotateMax );

	SetParamInfo( PT_ORBIT, "Orbit", FF_TYPE_OPTION, static_cast< float >( orbit ) );
	SetParamElements( PT_ORBIT, { "Off", "Swing", "Spin" }, { 0.0f, 1.0f, 2.0f }, false );
	AddRangedParam( PT_ORBIT_PERIOD, "Orbit Period", orbitPeriod, kOrbitPeriodMin, kOrbitPeriodMax );
	AddRangedParam( PT_ORBIT_RANGE, "Orbit Range", orbitRange, kOrbitRangeMin, kOrbitRangeMax );

	SetParamInfo( PT_UNIT, "Unit", FF_TYPE_OPTION, static_cast< float >( unitIndex ) );
	SetParamElements( PT_UNIT, { "Frames", "Seconds", "Beats" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_ZOOM, "Zoom", zoom, kZoomMin, kZoomMax );
	AddRangedParam( PT_FOV, "FOV", fov, pointmath::kMinFov, pointmath::kMaxFov );

	SetParamInfo( PT_COLOR, "Color", FF_TYPE_OPTION, static_cast< float >( colorMode ) );
	SetParamElements( PT_COLOR, { "Source", "White", "Tint", "Luma" }, { 0.0f, 1.0f, 2.0f, 3.0f }, false );

	SetParamInfo( PT_TINT_HUE, "Tint Hue", FF_TYPE_HUE, tintH );
	SetParamInfo( PT_TINT_SAT, "Tint Saturation", FF_TYPE_SATURATION, tintS );
	SetParamInfo( PT_TINT_BRI, "Tint Brightness", FF_TYPE_BRIGHTNESS, tintB );
	SetParamInfo( PT_TINT_ALPHA, "Tint Alpha", FF_TYPE_ALPHA, tintA );

	SetParamInfo( PT_BLEND, "Blend", FF_TYPE_OPTION, static_cast< float >( blend ) );
	SetParamElements( PT_BLEND, { "Additive", "Solid" }, { 0.0f, 1.0f }, false );

	AddRangedParam( PT_GLOW, "Glow", glowAmount, kGlowMin, kGlowMax );

	SetParamInfo( PT_BACKGROUND, "Background", FF_TYPE_OPTION, static_cast< float >( background ) );
	SetParamElements( PT_BACKGROUND, { "Black", "Clip", "Transparent" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_CLIP_LEVEL, "Clip Level", clipLevel, kClipLevelMin, kClipLevelMax );
	AddRangedParam( PT_MIX, "Mix", mix, kMixMin, kMixMax );

	UpdatePeriodDisplayName();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "LumaPoints: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

LumaPointsPlugin::~LumaPointsPlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "LumaPoints: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

void LumaPointsPlugin::SetClockForTests( std::function< double() > clock )
{
	testClock = std::move( clock );
}

double LumaPointsPlugin::NowSeconds() const
{
	if( testClock )
		return testClock();
	static const auto origin = std::chrono::steady_clock::now();
	return std::chrono::duration< double >( std::chrono::steady_clock::now() - origin ).count();
}

// The label says what the number means, like Delayer's "Delay (beats)".
// SetParamDisplayName only flags a pending host event, so it is safe from a
// setter on the host's input thread.
void LumaPointsPlugin::UpdatePeriodDisplayName()
{
	SetParamDisplayName( PT_ORBIT_PERIOD,
	                     std::string( "Orbit Period (" ) + pointmath::UnitLabel( pointmath::UnitFromIndex( unitIndex ) ) + ")", true );
}

FFResult LumaPointsPlugin::InitGL( const FFGLViewportStruct* vp )
{
	const std::string quadVert   = kGLSLVersion + LoadShaderFile( "lumapoints_quad.vert" );
	const std::string mapFrag    = kGLSLVersion + LoadShaderFile( "lumapoints_map.frag" );
	const std::string pointsVert = kGLSLVersion + LoadShaderFile( "lumapoints_points.vert" );
	const std::string pointsFrag = kGLSLVersion + LoadShaderFile( "lumapoints_points.frag" );
	const std::string blurFrag   = kGLSLVersion + LoadShaderFile( "lumapoints_blur.frag" );
	const std::string outputFrag = kGLSLVersion + LoadShaderFile( "lumapoints_output.frag" );

	{
		char buf[ 320 ];
		std::snprintf( buf, sizeof( buf ), "LumaPoints: InitGL -- quad %zu, map %zu, points %zu+%zu, blur %zu, output %zu bytes, viewport %ux%u",
		               quadVert.size(), mapFrag.size(), pointsVert.size(), pointsFrag.size(), blurFrag.size(), outputFrag.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !mapShader.Compile( quadVert.c_str(), mapFrag.c_str() ) ||
	    !pointsShader.Compile( pointsVert.c_str(), pointsFrag.c_str() ) ||
	    !blurShader.Compile( quadVert.c_str(), blurFrag.c_str() ) ||
	    !outputShader.Compile( quadVert.c_str(), outputFrag.c_str() ) )
	{
		FFGLLog::LogToHost( "LumaPoints: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "LumaPoints: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}
	LoadLocations( mapLoc, mapShader, kMapNames );
	LoadLocations( pointsLoc, pointsShader, kPointsNames );
	LoadLocations( blurLoc, blurShader, kBlurNames );
	LoadLocations( outputLoc, outputShader, kOutputNames );

	// Uniforms that never change live in the program object: set them once.
	{
		ScopedShaderBinding bind( mapShader.GetGLID() );
		glUniform1i( mapLoc[ UM_INPUT ], 0 );
	}
	{
		ScopedShaderBinding bind( pointsShader.GetGLID() );
		glUniform1i( pointsLoc[ UP_POINT_MAP ], 0 );
	}
	{
		ScopedShaderBinding bind( blurShader.GetGLID() );
		glUniform1i( blurLoc[ UB_SOURCE ], 0 );
	}
	{
		ScopedShaderBinding bind( outputShader.GetGLID() );
		glUniform1i( outputLoc[ UO_INPUT ], 0 );
		glUniform1i( outputLoc[ UO_POINTS ], 1 );
		glUniform1i( outputLoc[ UO_GLOW ], 2 );
	}

	glGenFramebuffers( 1, &mapFbo );
	glGenFramebuffers( 1, &pointsFbo );
	glGenFramebuffers( 1, &pointsFboNoDepth );
	glGenFramebuffers( 2, glowFbo );
	glGenVertexArrays( 1, &emptyVao );

	FFGLLog::LogToHost( "LumaPoints: InitGL OK" );
	return CFFGLPlugin::InitGL( vp );
}

// Runs on the render thread only. A Density change from the host's parameter
// thread just stores a float; the point map it implies is resized here on the
// next frame, so there is no buffer for two threads to fight over. Each
// texture is attached to its own FBO once, here, not every frame.
bool LumaPointsPlugin::EnsureBuffers( int width, int height, int cols, int rows, bool needDepth )
{
	if( width <= 0 || height <= 0 )
		return false;

	if( width != bufferWidth || height != bufferHeight || pointsTexture == 0 )
	{
		if( pointsTexture != 0 )
			glDeleteTextures( 1, &pointsTexture );
		glDeleteTextures( 2, glow );
		if( depthBuffer != 0 )
			glDeleteRenderbuffers( 1, &depthBuffer );
		depthBuffer = 0;

		pointsTexture = MakeTexture( width, height, GL_RGBA8, GL_UNSIGNED_BYTE, GL_LINEAR );
		const int gw = std::max( width / 2, 1 ), gh = std::max( height / 2, 1 );
		glow[ 0 ] = MakeTexture( gw, gh, GL_RGBA8, GL_UNSIGNED_BYTE, GL_LINEAR );
		glow[ 1 ] = MakeTexture( gw, gh, GL_RGBA8, GL_UNSIGNED_BYTE, GL_LINEAR );

		{
			ScopedFBOBinding bind( pointsFbo, ScopedFBOBinding::RB_REVERT );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, pointsTexture, 0 );
			// Globina se pripne spodaj, ko jo Solid prvic potrebuje.
			glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0 );
		}
		{
			ScopedFBOBinding bind( pointsFboNoDepth, ScopedFBOBinding::RB_REVERT );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, pointsTexture, 0 );
		}
		for( int i = 0; i < 2; ++i )
		{
			ScopedFBOBinding bind( glowFbo[ i ], ScopedFBOBinding::RB_REVERT );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, glow[ i ], 0 );
		}

		bufferWidth  = width;
		bufferHeight = height;
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "LumaPoints: buffers %dx%d", width, height );
		FFGLLog::LogToHost( buf );
	}

	// Globinski medpomnilnik le za Solid, ustvarjen ob prvi potrebi in nato
	// obdrzan (preklapljanje Blend ne sme vsakic znova alocirati). Additive,
	// privzeti nacin, ga nikoli ne potrebuje.
	if( needDepth && depthBuffer == 0 )
	{
		GLint savedRb = 0;
		glGetIntegerv( GL_RENDERBUFFER_BINDING, &savedRb );
		glGenRenderbuffers( 1, &depthBuffer );
		glBindRenderbuffer( GL_RENDERBUFFER, depthBuffer );
		glRenderbufferStorage( GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height );
		glBindRenderbuffer( GL_RENDERBUFFER, static_cast< GLuint >( savedRb ) );
		ScopedFBOBinding bind( pointsFbo, ScopedFBOBinding::RB_REVERT );
		glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depthBuffer );
	}

	if( cols != mapCols || rows != mapRows || pointMap == 0 )
	{
		if( pointMap != 0 )
			glDeleteTextures( 1, &pointMap );
		// Float: an 8-bit map quantises the depth into 256 visible layers at
		// large Depth. Read with texelFetch, so the filter never matters.
		pointMap = MakeTexture( cols, rows, GL_RGBA16F, GL_HALF_FLOAT, GL_NEAREST );
		{
			ScopedFBOBinding bind( mapFbo, ScopedFBOBinding::RB_REVERT );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, pointMap, 0 );
		}
		mapCols = cols;
		mapRows = rows;
	}
	return true;
}

void LumaPointsPlugin::ReleaseBuffers()
{
	if( pointMap != 0 )
		glDeleteTextures( 1, &pointMap );
	if( pointsTexture != 0 )
		glDeleteTextures( 1, &pointsTexture );
	glDeleteTextures( 2, glow );
	if( depthBuffer != 0 )
		glDeleteRenderbuffers( 1, &depthBuffer );
	pointMap = pointsTexture = depthBuffer = 0;
	glow[ 0 ] = glow[ 1 ] = 0;
	bufferWidth = bufferHeight = 0;
	mapCols = mapRows = 0;
}

FFResult LumaPointsPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "LumaPoints: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
		               pGL ? static_cast< int >( pGL->numInputTextures ) : -1,
		               currentViewport.width, currentViewport.height );
		FFGLLog::LogToHost( buf );
	}

	if( pGL == nullptr || pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	// Every parameter is a plain scalar written by the host's setter thread;
	// read each one once into a local so a frame uses one consistent value
	// throughout (no container is ever rebuilt by a setter, so no lock).
	const float densityNow    = density;
	const float pointSizeNow  = pointSize;
	const float sizeByLumaNow = sizeByLuma;
	const int   shapeNow      = shape;
	const float depthNow      = depthPct;
	const bool  invertNow     = invert;
	const float thresholdNow  = threshold;
	const float jitterNow     = jitter;
	const float tiltNow       = tilt;
	const float rotateNow     = rotate;
	const int   orbitNow      = orbit;
	const float periodNow     = orbitPeriod;
	const float rangeNow      = orbitRange;
	const int   unitNow       = unitIndex;
	const float zoomNow       = zoom;
	const float fovNow        = fov;
	const int   colorNow      = colorMode;
	const float tintHNow = tintH, tintSNow = tintS, tintBNow = tintB, tintANow = tintA;
	const int   blendNow      = blend;
	const float glowNow       = glowAmount;
	const int   backgroundNow = background;
	const float clipLevelNow  = clipLevel;
	const float mixNow        = mix;

	// ---- Time: the orbit clock runs even at Mix 0, so fading Mix back up
	// continues the orbit where it would have been instead of restarting it.
	// The first frame takes no step in any Unit (Frames would otherwise start
	// one frame in), so a fresh instance shows exactly the static view.
	const double now          = NowSeconds();
	const bool   firstFrame   = lastSeconds < 0.0;
	const double frameSeconds = pointmath::ClampFrameSeconds( lastSeconds, now );
	lastSeconds               = now;
	if( !firstFrame )
		orbitPhase = pointmath::WrapPhase(
			orbitPhase + pointmath::PhaseStep( periodNow, pointmath::UnitFromIndex( unitNow ), frameSeconds, bpm ) );

	GLStateGuard guard;
	glDisable( GL_BLEND );
	glDisable( GL_DEPTH_TEST );

	const FFGLTextureStruct& input = *pGL->inputTextures[ 0 ];
	const FFGLTexCoords      maxUV = GetMaxGLTexCoords( input );

	// Draw at the host's own output size: Point Size is in those pixels.
	GLint hostViewport[ 4 ] = { 0, 0, 0, 0 };
	glGetIntegerv( GL_VIEWPORT, hostViewport );
	const int width  = hostViewport[ 2 ] > 0 ? hostViewport[ 2 ] : static_cast< int >( input.Width );
	const int height = hostViewport[ 3 ] > 0 ? hostViewport[ 3 ] : static_cast< int >( input.Height );
	const int cols   = pointmath::ColumnCount( densityNow );
	const int rows   = pointmath::RowCount( cols, width, height );
	// Mix 0 shows the untouched input: none of the point work would be seen.
	const bool  drawPoints = mixNow > 0.0f;
	const float glowGain   = drawPoints ? glowNow / 100.0f * kGlowGain : 0.0f;
	const bool  solid      = blendNow == 1;
	if( !EnsureBuffers( width, height, cols, rows, drawPoints && solid ) )
		return FF_FAIL;

	float tiltView = tiltNow, rotateView = rotateNow;
	pointmath::OrbitAngles( pointmath::OrbitFromIndex( orbitNow ), orbitPhase, rangeNow, tiltView, rotateView );

	if( drawPoints )
	{
		// ---- 1. Point map: the picture averaged over every cell ----
		{
			OffscreenTarget         target( mapFbo, cols, rows );
			ScopedShaderBinding     shaderBinding( mapShader.GetGLID() );
			ScopedSamplerActivation activateSampler( 0 );
			Scoped2DTextureBinding  textureBinding( input.Handle );

			glUniform2f( mapLoc[ UM_MAX_UV ], maxUV.s, maxUV.t );
			glUniform2f( mapLoc[ UM_TEXEL_SIZE ], 1.0f / static_cast< float >( std::max( 1u, input.Width ) ),
			             1.0f / static_cast< float >( std::max( 1u, input.Height ) ) );
			glUniform1i( mapLoc[ UM_COLS ], cols );
			glUniform1i( mapLoc[ UM_ROWS ], rows );
			glUniform1i( mapLoc[ UM_TAPS_U ], TapsFor( static_cast< float >( input.Width ) / static_cast< float >( cols ) ) );
			glUniform1i( mapLoc[ UM_TAPS_V ], TapsFor( static_cast< float >( input.Height ) / static_cast< float >( rows ) ) );
			PROFILE_BEGIN( kProfileMap )
			quad.Draw();
			PROFILE_END()
		}

		// ---- 2. The cloud: one instanced quad per point ----
		{
			// Additive ne potrebuje globine: FBO brez nje, da se ne nalaga in shranjuje.
			OffscreenTarget target( solid ? pointsFbo : pointsFboNoDepth, width, height );
			glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
			glClearDepth( 1.0 );
			glDepthMask( GL_TRUE );
			glClear( solid ? ( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT ) : GL_COLOR_BUFFER_BIT );

			ScopedShaderBinding     shaderBinding( pointsShader.GetGLID() );
			ScopedSamplerActivation activateSampler( 0 );
			Scoped2DTextureBinding  textureBinding( pointMap );
			glBindVertexArray( emptyVao );

			float tr = 1.0f, tg = 1.0f, tb = 1.0f;
			pointmath::HsbToRgb( tintHNow, tintSNow, tintBNow, tr, tg, tb );
			const float alpha  = std::min( std::max( tintANow, 0.0f ), 1.0f );
			const float tiltR  = tiltView * kPi / 180.0f, yawR = rotateView * kPi / 180.0f;
			const float aspect = static_cast< float >( width ) / static_cast< float >( height );
			const float focal  = pointmath::FocalLength( fovNow );
			const pointmath::DrawOrder order = pointmath::FarFirst( tiltView, rotateView, aspect );

			glUniform1i( pointsLoc[ UP_COLS ], cols );
			glUniform1i( pointsLoc[ UP_ROWS ], rows );
			glUniform1i( pointsLoc[ UP_COLUMNS_MAJOR ], order.columnsMajor ? 1 : 0 );
			glUniform1i( pointsLoc[ UP_FLIP_X ], order.flipX ? 1 : 0 );
			glUniform1i( pointsLoc[ UP_FLIP_Y ], order.flipY ? 1 : 0 );
			glUniform1f( pointsLoc[ UP_DEPTH ], depthNow / 100.0f );
			glUniform2f( pointsLoc[ UP_TILT_CS ], std::cos( tiltR ), std::sin( tiltR ) );
			glUniform2f( pointsLoc[ UP_YAW_CS ], std::cos( yawR ), std::sin( yawR ) );
			glUniform1f( pointsLoc[ UP_ASPECT ], aspect );
			glUniform1f( pointsLoc[ UP_FOCAL ], focal );
			glUniform1f( pointsLoc[ UP_NEAR_W ], pointmath::kNearFraction * focal );
			// Every point lies within aspect (across), 1 (up) and 2 Depth plus
			// jitter (forward) of the centre, so this w range holds the cloud
			// at any orbit; 24-bit depth over it is far finer than a point.
			glUniform2f( pointsLoc[ UP_DEPTH_RANGE ], pointmath::kNearFraction * focal, focal + aspect + 4.0f );
			glUniform1f( pointsLoc[ UP_ZOOM ], zoomNow / 100.0f );
			glUniform2f( pointsLoc[ UP_VIEWPORT_PX ], static_cast< float >( width ), static_cast< float >( height ) );
			glUniform1f( pointsLoc[ UP_POINT_SIZE ], pointSizeNow );
			glUniform1f( pointsLoc[ UP_SIZE_BY_LUMA ], sizeByLumaNow / 100.0f );
			glUniform1f( pointsLoc[ UP_THRESHOLD ], thresholdNow / 100.0f );
			glUniform1f( pointsLoc[ UP_JITTER ], jitterNow / 100.0f );
			glUniform1i( pointsLoc[ UP_INVERT ], invertNow ? 1 : 0 );
			glUniform1i( pointsLoc[ UP_COLOR_MODE ], colorNow );
			glUniform4f( pointsLoc[ UP_TINT ], tr * alpha, tg * alpha, tb * alpha, alpha );
			glUniform1i( pointsLoc[ UP_SHAPE ], shapeNow );

			glEnable( GL_BLEND );
			glBlendEquationSeparate( GL_FUNC_ADD, GL_FUNC_ADD );
			if( solid )
			{
				// Depth-tested dots, premultiplied "over", farthest first: the
				// near side of the cloud hides the far side, the scan look.
				glEnable( GL_DEPTH_TEST );
				glDepthFunc( GL_LEQUAL );
				glDepthMask( GL_TRUE );
				glBlendFuncSeparate( GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA );
			}
			else
			{
				// Light: overlapping points add up, nothing hides anything,
				// order does not matter.
				glDisable( GL_DEPTH_TEST );
				glBlendFuncSeparate( GL_ONE, GL_ONE, GL_ONE, GL_ONE );
			}

			lastPointCount = cols * rows;
			PROFILE_BEGIN( kProfilePoints )
			glDrawArraysInstanced( GL_TRIANGLE_STRIP, 0, 4, static_cast< GLsizei >( lastPointCount ) );
			PROFILE_END()
			glDisable( GL_BLEND );
			glDisable( GL_DEPTH_TEST );
			glBindVertexArray( 0 );
		}

		// ---- 3. Glow: half-resolution Gaussian, across then up. Skipped at 0 ----
		if( glowGain > 0.0f )
		{
			const int gw = std::max( width / 2, 1 ), gh = std::max( height / 2, 1 );
			ScopedShaderBinding     shaderBinding( blurShader.GetGLID() );
			ScopedSamplerActivation activateSampler( 0 );
			PROFILE_BEGIN( kProfileGlow )
			{
				OffscreenTarget        target( glowFbo[ 0 ], gw, gh );
				Scoped2DTextureBinding textureBinding( pointsTexture );
				glUniform2f( blurLoc[ UB_STEP ], 2.0f / static_cast< float >( gw ), 0.0f );
				quad.Draw();
			}
			{
				OffscreenTarget        target( glowFbo[ 1 ], gw, gh );
				Scoped2DTextureBinding textureBinding( glow[ 0 ] );
				glUniform2f( blurLoc[ UB_STEP ], 0.0f, 2.0f / static_cast< float >( gh ) );
				quad.Draw();
			}
			PROFILE_END()
		}
	}
	else
		lastPointCount = 0;

	// ---- 4. Output, into whatever the host has bound ----
	{
		// Replace, not blend: the transparent background must reach the host
		// as transparent. The guard puts the host's blend state back after.
		glViewport( hostViewport[ 0 ], hostViewport[ 1 ], hostViewport[ 2 ], hostViewport[ 3 ] );
		glDisable( GL_BLEND );
		glDisable( GL_DEPTH_TEST );
		ScopedShaderBinding shaderBinding( outputShader.GetGLID() );

		// All three units get a real texture even when Glow is 0 or Mix is 0:
		// a sampler left on texture 0 makes Apple's GL log "unloadable
		// texture" and take a slower path.
		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		ScopedSamplerActivation activate1( 1 );
		Scoped2DTextureBinding  bind1( pointsTexture );
		ScopedSamplerActivation activate2( 2 );
		Scoped2DTextureBinding  bind2( glow[ 1 ] );

		glUniform2f( outputLoc[ UO_MAX_UV ], maxUV.s, maxUV.t );
		glUniform1i( outputLoc[ UO_BACKGROUND ], backgroundNow );
		glUniform1f( outputLoc[ UO_CLIP_LEVEL ], clipLevelNow / 100.0f );
		glUniform1f( outputLoc[ UO_GLOW_GAIN ], glowGain );
		glUniform1f( outputLoc[ UO_MIX ], mixNow / 100.0f );
		PROFILE_BEGIN( kProfileOutput )
		quad.Draw();
		PROFILE_END()
	}

#ifdef LUMAPOINTS_PROFILE
	if( profilePasses )
		for( int p = 0; p < kProfilePassCount; ++p )
		{
			GLuint64 ns = 0;
			if( passRan[ p ] )
				glGetQueryObjectui64v( passQueries[ p ], GL_QUERY_RESULT, &ns );
			passMs[ p ]  = static_cast< double >( ns ) / 1e6;
			passRan[ p ] = false;
		}
#endif

	if( !loggedFirstRender )
	{
		loggedFirstRender = true;
		char buf[ 448 ];
		std::snprintf( buf, sizeof( buf ),
		               "LumaPoints: first render -- tex %ux%u (hw %ux%u) out %dx%d | %d x %d points, size %.1f by-luma %.0f shape %d depth %.0f%% invert %d threshold %.0f jitter %.0f tilt %.0f rotate %.0f orbit %d period %.2f %s (bpm %.1f) range %.0f zoom %.0f fov %.0f color %d blend %d glow %.0f bg %d mix %.0f",
		               input.Width, input.Height, input.HardwareWidth, input.HardwareHeight, width, height,
		               cols, rows, pointSizeNow, sizeByLumaNow, shapeNow, depthNow, invertNow ? 1 : 0, thresholdNow, jitterNow,
		               tiltNow, rotateNow, orbitNow, periodNow, pointmath::UnitLabel( pointmath::UnitFromIndex( unitNow ) ),
		               pointmath::SanitizeBpm( bpm ), rangeNow, zoomNow, fovNow, colorNow, blendNow, glowNow, backgroundNow, mixNow );
		FFGLLog::LogToHost( buf );
	}

	return FF_SUCCESS;
}

FFResult LumaPointsPlugin::DeInitGL()
{
#ifdef LUMAPOINTS_PROFILE
	glDeleteQueries( kProfilePassCount, passQueries );
	for( GLuint& q : passQueries )
		q = 0;
#endif
	ReleaseBuffers();
	glDeleteFramebuffers( 1, &mapFbo );
	glDeleteFramebuffers( 1, &pointsFbo );
	glDeleteFramebuffers( 1, &pointsFboNoDepth );
	glDeleteFramebuffers( 2, glowFbo );
	mapFbo = pointsFbo = pointsFboNoDepth = glowFbo[ 0 ] = glowFbo[ 1 ] = 0;
	if( emptyVao != 0 )
		glDeleteVertexArrays( 1, &emptyVao );
	emptyVao = 0;
	mapShader.FreeGLResources();
	pointsShader.FreeGLResources();
	blurShader.FreeGLResources();
	outputShader.FreeGLResources();
	quad.Release();
	return FF_SUCCESS;
}

FFResult LumaPointsPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	// Real units in, already inside the declared range; clamped anyway because
	// MIDI/OSC and old compositions are not trusted. Every setter only stores a
	// scalar -- this runs on the host's input thread, not the render thread.
	switch( dwIndex )
	{
	case PT_DENSITY:
		density = ClampParam( value, pointmath::kMinDensity, pointmath::kMaxDensity, density );
		break;
	case PT_POINT_SIZE:
		pointSize = ClampParam( value, kPointSizeMin, kPointSizeMax, pointSize );
		break;
	case PT_SIZE_BY_LUMA:
		sizeByLuma = ClampParam( value, kSizeByLumaMin, kSizeByLumaMax, sizeByLuma );
		break;
	case PT_SHAPE:
		shape = ClampChoice( value, 3, shape );
		break;
	case PT_DEPTH:
		depthPct = ClampParam( value, kDepthMin, kDepthMax, depthPct );
		break;
	case PT_INVERT:
		invert = value > 0.5f;
		break;
	case PT_THRESHOLD:
		threshold = ClampParam( value, kThresholdMin, kThresholdMax, threshold );
		break;
	case PT_JITTER:
		jitter = ClampParam( value, kJitterMin, kJitterMax, jitter );
		break;
	case PT_TILT:
		tilt = ClampParam( value, kTiltMin, kTiltMax, tilt );
		break;
	case PT_ROTATE:
		rotate = ClampParam( value, kRotateMin, kRotateMax, rotate );
		break;
	case PT_ORBIT:
		orbit = ClampChoice( value, 3, orbit );
		break;
	case PT_ORBIT_PERIOD:
		orbitPeriod = ClampParam( value, kOrbitPeriodMin, kOrbitPeriodMax, orbitPeriod );
		break;
	case PT_ORBIT_RANGE:
		orbitRange = ClampParam( value, kOrbitRangeMin, kOrbitRangeMax, orbitRange );
		break;
	case PT_UNIT:
		unitIndex = ClampChoice( value, 3, unitIndex );
		UpdatePeriodDisplayName();
		break;
	case PT_ZOOM:
		zoom = ClampParam( value, kZoomMin, kZoomMax, zoom );
		break;
	case PT_FOV:
		fov = ClampParam( value, pointmath::kMinFov, pointmath::kMaxFov, fov );
		break;
	case PT_COLOR:
		colorMode = ClampChoice( value, 4, colorMode );
		break;
	case PT_TINT_HUE:
		tintH = ClampParam( value, 0.0f, 1.0f, tintH );
		break;
	case PT_TINT_SAT:
		tintS = ClampParam( value, 0.0f, 1.0f, tintS );
		break;
	case PT_TINT_BRI:
		tintB = ClampParam( value, 0.0f, 1.0f, tintB );
		break;
	case PT_TINT_ALPHA:
		tintA = ClampParam( value, 0.0f, 1.0f, tintA );
		break;
	case PT_BLEND:
		blend = ClampChoice( value, 2, blend );
		break;
	case PT_GLOW:
		glowAmount = ClampParam( value, kGlowMin, kGlowMax, glowAmount );
		break;
	case PT_BACKGROUND:
		background = ClampChoice( value, 3, background );
		break;
	case PT_CLIP_LEVEL:
		clipLevel = ClampParam( value, kClipLevelMin, kClipLevelMax, clipLevel );
		break;
	case PT_MIX:
		mix = ClampParam( value, kMixMin, kMixMax, mix );
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the instance before InitGL on any
		// failing setter, silently.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "LumaPoints: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult LumaPointsPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "LumaPoints: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float LumaPointsPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_DENSITY:
		return density;
	case PT_POINT_SIZE:
		return pointSize;
	case PT_SIZE_BY_LUMA:
		return sizeByLuma;
	case PT_SHAPE:
		return static_cast< float >( shape );
	case PT_DEPTH:
		return depthPct;
	case PT_INVERT:
		return invert ? 1.0f : 0.0f;
	case PT_THRESHOLD:
		return threshold;
	case PT_JITTER:
		return jitter;
	case PT_TILT:
		return tilt;
	case PT_ROTATE:
		return rotate;
	case PT_ORBIT:
		return static_cast< float >( orbit );
	case PT_ORBIT_PERIOD:
		return orbitPeriod;
	case PT_ORBIT_RANGE:
		return orbitRange;
	case PT_UNIT:
		return static_cast< float >( unitIndex );
	case PT_ZOOM:
		return zoom;
	case PT_FOV:
		return fov;
	case PT_COLOR:
		return static_cast< float >( colorMode );
	case PT_TINT_HUE:
		return tintH;
	case PT_TINT_SAT:
		return tintS;
	case PT_TINT_BRI:
		return tintB;
	case PT_TINT_ALPHA:
		return tintA;
	case PT_BLEND:
		return static_cast< float >( blend );
	case PT_GLOW:
		return glowAmount;
	case PT_BACKGROUND:
		return static_cast< float >( background );
	case PT_CLIP_LEVEL:
		return clipLevel;
	case PT_MIX:
		return mix;
	}
	return 0.0f;
}
