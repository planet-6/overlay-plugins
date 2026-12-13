#include "LumaLinesPlugin.h"
#include "LineMath.h"

#include <ffglex/FFGLScopedFBOBinding.h>

#include <algorithm>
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
constexpr unsigned int PT_LINES        = 0;
constexpr unsigned int PT_HEIGHT       = 1;
constexpr unsigned int PT_THICKNESS    = 2;
constexpr unsigned int PT_TILT         = 3;
constexpr unsigned int PT_ROTATE       = 4;
constexpr unsigned int PT_ZOOM         = 5;
constexpr unsigned int PT_SMOOTHING    = 6;
constexpr unsigned int PT_INVERT       = 7;
constexpr unsigned int PT_HIDDEN_LINES = 8;
constexpr unsigned int PT_COLOR        = 9;
constexpr unsigned int PT_TINT_HUE     = 10;// Hue/Saturation/Brightness/Alpha, four consecutive:
constexpr unsigned int PT_TINT_SAT     = 11;// the only combination Resolume draws as one
constexpr unsigned int PT_TINT_BRI     = 12;// colour swatch (Outliner's ColorParam.h)
constexpr unsigned int PT_TINT_ALPHA   = 13;
constexpr unsigned int PT_GLOW         = 14;
constexpr unsigned int PT_BACKGROUND   = 15;
constexpr unsigned int PT_CLIP_LEVEL   = 16;
constexpr unsigned int PT_MIX          = 17;

// Ranges are what a show actually uses, because a Resolume slider is dragged,
// not typed: a wider range only buys a coarser mouse.
constexpr float kHeightMin    = 0.0f;  // % of frame height; 10 already lifts a white
constexpr float kHeightMax    = 50.0f; // line over the next ten at 100 lines
constexpr float kThicknessMin = 0.5f;  // px; below 1 the line fades instead of thinning
constexpr float kThicknessMax = 12.0f;
constexpr float kTiltMin      = 0.0f;  // 0 = face on, the flat 2D scan look
constexpr float kTiltMax      = 75.0f; // past this the raster is nearly edge-on
constexpr float kRotateMin    = -60.0f;// past +-60 the near side swings out of the frame
constexpr float kRotateMax    = 60.0f;
constexpr float kZoomMin      = 50.0f;
constexpr float kZoomMax      = 200.0f;
constexpr float kSmoothingMin = 0.0f;  // px either side, along the line
constexpr float kSmoothingMax = 32.0f;
constexpr float kGlowMin      = 0.0f;
constexpr float kGlowMax      = 100.0f;
constexpr float kClipLevelMin = 0.0f;
constexpr float kClipLevelMax = 100.0f;
constexpr float kMixMin       = 0.0f;
constexpr float kMixMax       = 100.0f;

// Glow 100 % adds the blurred lines at 1.5x: enough for a white line to
// bloom into a soft halo without turning the frame into fog.
constexpr float kGlowGain = 1.5f;

// Mapa s shaderji. Razvojna gradnja bere izvorno mapo (LUMALINES_SHADER_DIR),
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
	return LUMALINES_SHADER_DIR;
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

float Clamp( float value, float lo, float hi )
{
	if( !std::isfinite( value ) )
		return lo;
	return std::min( std::max( value, lo ), hi );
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

// Uniform indices into mapLoc / linesLoc / blurLoc / outputLoc. The name
// tables below must list them in the same order.
enum
{
	UM_INPUT = 0,
	UM_MAX_UV,
	UM_TEXEL_SIZE,
	UM_SAMPLES,
	UM_ROWS,
	UM_SPAN_U,
	UM_SPAN_V,
	UM_TAPS_U,
	UM_TAPS_V,
	UM_GENERAL_LOOP
};
const char* const kMapNames[] = { "InputTexture", "MaxUV", "TexelSize", "Samples", "Rows", "SpanU", "SpanV", "TapsU", "TapsV", "GeneralLoop" };

enum
{
	UL_LUMA_MAP = 0,
	UL_SAMPLES,
	UL_ROWS,
	UL_PASS,
	UL_NEAR_FIRST,
	UL_LIFT,
	UL_TILT_CS,
	UL_YAW_CS,
	UL_ASPECT,
	UL_FOCAL,
	UL_PIVOT,
	UL_ZOOM,
	UL_VIEWPORT_PX,
	UL_HALF_WIDTH,
	UL_INVERT,
	UL_COLOR_MODE,
	UL_TINT,
	UL_THIN
};
const char* const kLinesNames[] = { "LumaMap", "Samples", "Rows", "Pass", "NearFirst", "Lift", "TiltCS", "YawCS", "Aspect",
	                                "Focal", "Pivot", "Zoom", "ViewportPx", "HalfWidth", "Invert", "ColorMode", "Tint", "Thin" };

enum
{
	UB_SOURCE = 0,
	UB_STEP
};
const char* const kBlurNames[] = { "Source", "Step" };

enum
{
	UO_INPUT = 0,
	UO_LINES,
	UO_GLOW,
	UO_MAX_UV,
	UO_BACKGROUND,
	UO_CLIP_LEVEL,
	UO_GLOW_GAIN,
	UO_MIX
};
const char* const kOutputNames[] = { "InputTexture", "LinesTexture", "GlowTexture", "MaxUV", "Background", "ClipLevel", "Glow", "Mix" };

template< int N >
void LoadLocations( GLint ( &loc )[ N ], const ffglex::FFGLShader& shader, const char* const ( &names )[ N ] )
{
	for( int i = 0; i < N; ++i )
		loc[ i ] = glGetUniformLocation( shader.GetGLID(), names[ i ] );
}

// Doda shranjene lokacije enega senclnika na seznam za testni kavelj.
template< int N >
void AppendLocations( std::vector< LumaLinesPlugin::UniformForTests >& out, const char* shader, const GLint ( &loc )[ N ],
                      const char* const ( &names )[ N ] )
{
	for( int i = 0; i < N; ++i )
		out.push_back( { shader, names[ i ], loc[ i ] } );
}

// Vertex budget per box of the luma map: one tap per ~2 input pixels across
// the box, because linear filtering already averages the pixel pair between
// two taps. The fixed 9 x 5 taps of the first version sampled a 6 px box nine
// times; at 480 lines the 2 px band five times.
int TapsFor( float boxPx, int lo, int hi )
{
	return std::min( std::max( static_cast< int >( std::ceil( boxPx * 0.5f ) ) + 1, lo ), hi );
}

// Everything the raster pass touches that the ffglex scoped helpers do not
// put back as they found it: they reset program, VAO, active unit and texture
// bindings to 0, which is FFGL's "default state" but not necessarily what the
// host had. Arena renders other effects after us in the same context, so the
// whole lot is saved once at the top of ProcessOpenGL and restored on every
// way out, early returns included.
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

#ifdef LUMALINES_PROFILE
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
	PluginFactory< LumaLinesPlugin >,
	"P6LL",                                             // Plugin unique ID (max 4 chars) -- never change it
	"P6 Overlay Lines",                                    // Plugin name (max 16 chars)
	2,                                                  // API major version
	1,                                                  // API minor version
	1,                                                  // Plugin major version
	0,                                                  // Plugin minor version
	FF_EFFECT,                                          // Plugin type
	"Rutt/Etra scan lines lifted by the picture's brightness",// Description
	"Planet 6 -- github.com/planet-6"                   // About
);

// A ranged parameter speaks REAL units in both directions (root CLAUDE.md of
// the Advanced Output plugins: "SetParamRange means the parameter speaks REAL
// units"). SetParamInfo clamps a FF_TYPE_STANDARD default into 0..1, so a
// default outside that window is written back afterwards -- the SDK's own
// workaround for its own clamp.
void LumaLinesPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

std::vector< LumaLinesPlugin::UniformForTests > LumaLinesPlugin::UniformLocationsForTests() const
{
	std::vector< UniformForTests > all;
	AppendLocations( all, "map", mapLoc, kMapNames );
	AppendLocations( all, "lines", linesLoc, kLinesNames );
	AppendLocations( all, "blur", blurLoc, kBlurNames );
	AppendLocations( all, "output", outputLoc, kOutputNames );
	return all;
}

LumaLinesPlugin::LumaLinesPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	// A count, but a slider: FF_TYPE_INTEGER is a -/+ stepper in Arena.
	AddRangedParam( PT_LINES, "Lines", lines, linemath::kMinLines, linemath::kMaxLines );
	AddRangedParam( PT_HEIGHT, "Height", heightPct, kHeightMin, kHeightMax );
	AddRangedParam( PT_THICKNESS, "Thickness", thickness, kThicknessMin, kThicknessMax );
	AddRangedParam( PT_TILT, "Tilt", tilt, kTiltMin, kTiltMax );
	AddRangedParam( PT_ROTATE, "Rotate", rotate, kRotateMin, kRotateMax );
	AddRangedParam( PT_ZOOM, "Zoom", zoom, kZoomMin, kZoomMax );
	AddRangedParam( PT_SMOOTHING, "Smoothing", smoothing, kSmoothingMin, kSmoothingMax );

	SetParamInfo( PT_INVERT, "Invert", FF_TYPE_BOOLEAN, invert ? 1.0f : 0.0f );

	SetParamInfo( PT_HIDDEN_LINES, "Hidden Lines", FF_TYPE_OPTION, static_cast< float >( hiddenLines ) );
	SetParamElements( PT_HIDDEN_LINES, { "Hide", "Show" }, { 0.0f, 1.0f }, false );

	SetParamInfo( PT_COLOR, "Color", FF_TYPE_OPTION, static_cast< float >( colorMode ) );
	SetParamElements( PT_COLOR, { "White", "Source", "Luma", "Tint" }, { 0.0f, 1.0f, 2.0f, 3.0f }, false );

	SetParamInfo( PT_TINT_HUE, "Tint Hue", FF_TYPE_HUE, tintH );
	SetParamInfo( PT_TINT_SAT, "Tint Saturation", FF_TYPE_SATURATION, tintS );
	SetParamInfo( PT_TINT_BRI, "Tint Brightness", FF_TYPE_BRIGHTNESS, tintB );
	SetParamInfo( PT_TINT_ALPHA, "Tint Alpha", FF_TYPE_ALPHA, tintA );

	AddRangedParam( PT_GLOW, "Glow", glowAmount, kGlowMin, kGlowMax );

	SetParamInfo( PT_BACKGROUND, "Background", FF_TYPE_OPTION, static_cast< float >( background ) );
	SetParamElements( PT_BACKGROUND, { "Black", "Clip", "Transparent" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_CLIP_LEVEL, "Clip Level", clipLevel, kClipLevelMin, kClipLevelMax );
	AddRangedParam( PT_MIX, "Mix", mix, kMixMin, kMixMax );

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "LumaLines: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

LumaLinesPlugin::~LumaLinesPlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "LumaLines: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

FFResult LumaLinesPlugin::InitGL( const FFGLViewportStruct* vp )
{
	const std::string quadVert   = kGLSLVersion + LoadShaderFile( "lumalines_quad.vert" );
	const std::string mapFrag    = kGLSLVersion + LoadShaderFile( "lumalines_map.frag" );
	const std::string linesVert  = kGLSLVersion + LoadShaderFile( "lumalines_lines.vert" );
	const std::string linesFrag  = kGLSLVersion + LoadShaderFile( "lumalines_lines.frag" );
	const std::string blurFrag   = kGLSLVersion + LoadShaderFile( "lumalines_blur.frag" );
	const std::string outputFrag = kGLSLVersion + LoadShaderFile( "lumalines_output.frag" );

	{
		char buf[ 320 ];
		std::snprintf( buf, sizeof( buf ), "LumaLines: InitGL -- quad %zu, map %zu, lines %zu+%zu, blur %zu, output %zu bytes, viewport %ux%u",
		               quadVert.size(), mapFrag.size(), linesVert.size(), linesFrag.size(), blurFrag.size(), outputFrag.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !mapShader.Compile( quadVert.c_str(), mapFrag.c_str() ) ||
	    !linesShader.Compile( linesVert.c_str(), linesFrag.c_str() ) ||
	    !blurShader.Compile( quadVert.c_str(), blurFrag.c_str() ) ||
	    !outputShader.Compile( quadVert.c_str(), outputFrag.c_str() ) )
	{
		FFGLLog::LogToHost( "LumaLines: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "LumaLines: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}
	LoadLocations( mapLoc, mapShader, kMapNames );
	LoadLocations( linesLoc, linesShader, kLinesNames );
	LoadLocations( blurLoc, blurShader, kBlurNames );
	LoadLocations( outputLoc, outputShader, kOutputNames );

	// Uniforms that never change live in the program object: set them once.
	{
		ScopedShaderBinding bind( mapShader.GetGLID() );
		glUniform1i( mapLoc[ UM_INPUT ], 0 );
	}
	{
		ScopedShaderBinding bind( linesShader.GetGLID() );
		glUniform1i( linesLoc[ UL_LUMA_MAP ], 0 );
		glUniform1f( linesLoc[ UL_FOCAL ], linemath::FocalLength() );
		glUniform1f( linesLoc[ UL_PIVOT ], linemath::kPivot );
	}
	{
		ScopedShaderBinding bind( blurShader.GetGLID() );
		glUniform1i( blurLoc[ UB_SOURCE ], 0 );
	}
	{
		ScopedShaderBinding bind( outputShader.GetGLID() );
		glUniform1i( outputLoc[ UO_INPUT ], 0 );
		glUniform1i( outputLoc[ UO_LINES ], 1 );
		glUniform1i( outputLoc[ UO_GLOW ], 2 );
	}

	glGenFramebuffers( 1, &mapFbo );
	glGenFramebuffers( 1, &linesFbo );
	glGenFramebuffers( 1, &linesFboNoDepth );
	glGenFramebuffers( 2, glowFbo );
	glGenVertexArrays( 1, &emptyVao );

	FFGLLog::LogToHost( "LumaLines: InitGL OK" );
	return CFFGLPlugin::InitGL( vp );
}

// Runs on the render thread only. A Lines change from the host's parameter
// thread just stores a float; the luma map it implies is resized here on the
// next frame, so there is no buffer for two threads to fight over. Each
// texture is attached to its own FBO once, here, not every frame.
bool LumaLinesPlugin::EnsureBuffers( int width, int height, int samples, int rows )
{
	if( width <= 0 || height <= 0 )
		return false;

	if( width != bufferWidth || height != bufferHeight || linesTexture == 0 )
	{
		if( linesTexture != 0 )
			glDeleteTextures( 1, &linesTexture );
		glDeleteTextures( 2, glow );
		if( depthBuffer != 0 )
			glDeleteRenderbuffers( 1, &depthBuffer );

		linesTexture = MakeTexture( width, height, GL_RGBA8, GL_UNSIGNED_BYTE, GL_LINEAR );
		const int gw = std::max( width / 2, 1 ), gh = std::max( height / 2, 1 );
		glow[ 0 ] = MakeTexture( gw, gh, GL_RGBA8, GL_UNSIGNED_BYTE, GL_LINEAR );
		glow[ 1 ] = MakeTexture( gw, gh, GL_RGBA8, GL_UNSIGNED_BYTE, GL_LINEAR );

		GLint savedRb = 0;
		glGetIntegerv( GL_RENDERBUFFER_BINDING, &savedRb );
		glGenRenderbuffers( 1, &depthBuffer );
		glBindRenderbuffer( GL_RENDERBUFFER, depthBuffer );
		// 16 bitov je dovolj in da enake rezultate testa: globina je indeks
		// vrstice (konstanten na vrstico), pri 480 vrsticah je razmik med
		// vrsticama ~130 enot D16, pol vrstice odmika crte ~65 enot. Polovica
		// pomnilnika in prenosa ob shranjevanju glede na 32-bitno globino.
		glRenderbufferStorage( GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, width, height );
		glBindRenderbuffer( GL_RENDERBUFFER, static_cast< GLuint >( savedRb ) );

		{
			ScopedFBOBinding bind( linesFbo, ScopedFBOBinding::RB_REVERT );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, linesTexture, 0 );
			glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depthBuffer );
		}
		{
			ScopedFBOBinding bind( linesFboNoDepth, ScopedFBOBinding::RB_REVERT );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, linesTexture, 0 );
		}
		for( int i = 0; i < 2; ++i )
		{
			ScopedFBOBinding bind( glowFbo[ i ], ScopedFBOBinding::RB_REVERT );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, glow[ i ], 0 );
		}

		bufferWidth  = width;
		bufferHeight = height;
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "LumaLines: buffers %dx%d", width, height );
		FFGLLog::LogToHost( buf );
	}

	if( samples != mapSamples || rows != mapRows || lumaMap == 0 )
	{
		if( lumaMap != 0 )
			glDeleteTextures( 1, &lumaMap );
		// Float: an 8-bit map quantises the lift into 256 visible terraces at
		// large Height. Read with texelFetch, so the filter never matters.
		lumaMap = MakeTexture( samples, rows, GL_RGBA16F, GL_HALF_FLOAT, GL_NEAREST );
		{
			ScopedFBOBinding bind( mapFbo, ScopedFBOBinding::RB_REVERT );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, lumaMap, 0 );
		}
		mapSamples = samples;
		mapRows    = rows;
	}
	return true;
}

void LumaLinesPlugin::ReleaseBuffers()
{
	if( lumaMap != 0 )
		glDeleteTextures( 1, &lumaMap );
	if( linesTexture != 0 )
		glDeleteTextures( 1, &linesTexture );
	glDeleteTextures( 2, glow );
	if( depthBuffer != 0 )
		glDeleteRenderbuffers( 1, &depthBuffer );
	lumaMap = linesTexture = depthBuffer = 0;
	glow[ 0 ] = glow[ 1 ] = 0;
	bufferWidth = bufferHeight = 0;
	mapSamples = mapRows = 0;
}

FFResult LumaLinesPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "LumaLines: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
		               pGL ? static_cast< int >( pGL->numInputTextures ) : -1,
		               currentViewport.width, currentViewport.height );
		FFGLLog::LogToHost( buf );
	}

	if( pGL == nullptr || pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	GLStateGuard guard;
	glDisable( GL_BLEND );
	glDisable( GL_DEPTH_TEST );

	const FFGLTextureStruct& input = *pGL->inputTextures[ 0 ];
	const FFGLTexCoords      maxUV = GetMaxGLTexCoords( input );

	// Draw at the host's own output size: Thickness is in those pixels.
	GLint hostViewport[ 4 ] = { 0, 0, 0, 0 };
	glGetIntegerv( GL_VIEWPORT, hostViewport );
	const int width   = hostViewport[ 2 ] > 0 ? hostViewport[ 2 ] : static_cast< int >( input.Width );
	const int height  = hostViewport[ 3 ] > 0 ? hostViewport[ 3 ] : static_cast< int >( input.Height );
	const int rows    = linemath::RowCount( lines );
	const int samples = linemath::SampleCount( width );
	if( !EnsureBuffers( width, height, samples, rows ) )
		return FF_FAIL;

	// Mix 0 shows the untouched input: none of the line work would be seen.
	const bool  drawLines = mix > 0.0f;
	const bool  hide      = hiddenLines == 0;
	const float glowGain  = drawLines ? glowAmount / 100.0f * kGlowGain : 0.0f;

	if( drawLines )
	{
		// ---- 1. Luma map: the picture averaged under every vertex ----
		{
			OffscreenTarget         target( mapFbo, samples, rows );
			ScopedShaderBinding     shaderBinding( mapShader.GetGLID() );
			ScopedSamplerActivation activateSampler( 0 );
			Scoped2DTextureBinding  textureBinding( input.Handle );

			const float spanU = 0.5f / static_cast< float >( samples - 1 ) + smoothing / static_cast< float >( width );
			const float spanV = 0.5f / static_cast< float >( rows );
			glUniform2f( mapLoc[ UM_MAX_UV ], maxUV.s, maxUV.t );
			glUniform2f( mapLoc[ UM_TEXEL_SIZE ], 1.0f / static_cast< float >( std::max( 1u, input.Width ) ),
			             1.0f / static_cast< float >( std::max( 1u, input.Height ) ) );
			glUniform1i( mapLoc[ UM_SAMPLES ], samples );
			glUniform1i( mapLoc[ UM_ROWS ], rows );
			glUniform1f( mapLoc[ UM_SPAN_U ], spanU );
			glUniform1f( mapLoc[ UM_SPAN_V ], spanV );
			// Box sizes in input pixels: across = 2 * spanU of the width, up = one band.
			glUniform1i( mapLoc[ UM_TAPS_U ], TapsFor( 2.0f * spanU * static_cast< float >( input.Width ), 2, 9 ) );
			// Up, taps sit at band-fraction centres, so one per 2 px of band.
			glUniform1i( mapLoc[ UM_TAPS_V ], std::min( std::max( static_cast< int >( std::ceil( spanV * static_cast< float >( input.Height ) ) ), 2 ), 5 ) );
			glUniform1i( mapLoc[ UM_GENERAL_LOOP ], generalMapLoopForTests ? 1 : 0 );
			PROFILE_BEGIN( kProfileMap )
			quad.Draw();
			PROFILE_END()
		}

		// ---- 2. The raster: skirts into depth, then the lines ----
		{
			// Show ne potrebuje globine: FBO brez nje, da se ne nalaga in shranjuje.
			OffscreenTarget target( hide ? linesFbo : linesFboNoDepth, width, height );
			glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
			glClearDepth( 1.0 );
			glDepthMask( GL_TRUE );
			glClear( hide ? ( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT ) : GL_COLOR_BUFFER_BIT );

			ScopedShaderBinding     shaderBinding( linesShader.GetGLID() );
			ScopedSamplerActivation activateSampler( 0 );
			Scoped2DTextureBinding  textureBinding( lumaMap );
			glBindVertexArray( emptyVao );

			float tr = 1.0f, tg = 1.0f, tb = 1.0f;
			linemath::HsbToRgb( tintH, tintS, tintB, tr, tg, tb );
			const float alpha = Clamp( tintA, 0.0f, 1.0f );
			const float tiltR = tilt * kPi / 180.0f, yawR = rotate * kPi / 180.0f;
			const float px    = std::max( thickness, 1.0f );

			glUniform1i( linesLoc[ UL_SAMPLES ], samples );
			glUniform1i( linesLoc[ UL_ROWS ], rows );
			glUniform1f( linesLoc[ UL_LIFT ], heightPct / 100.0f );
			glUniform2f( linesLoc[ UL_TILT_CS ], std::cos( tiltR ), std::sin( tiltR ) );
			glUniform2f( linesLoc[ UL_YAW_CS ], std::cos( yawR ), std::sin( yawR ) );
			glUniform1f( linesLoc[ UL_ASPECT ], static_cast< float >( width ) / static_cast< float >( height ) );
			glUniform1f( linesLoc[ UL_ZOOM ], zoom / 100.0f );
			glUniform2f( linesLoc[ UL_VIEWPORT_PX ], static_cast< float >( width ), static_cast< float >( height ) );
			glUniform1f( linesLoc[ UL_HALF_WIDTH ], px * 0.5f );
			glUniform1f( linesLoc[ UL_THIN ], std::min( thickness, 1.0f ) );
			glUniform1i( linesLoc[ UL_INVERT ], invert ? 1 : 0 );
			glUniform1i( linesLoc[ UL_COLOR_MODE ], colorMode );
			glUniform4f( linesLoc[ UL_TINT ], tr * alpha, tg * alpha, tb * alpha, alpha );

			// One strip for the whole raster: 2 vertices per sample plus the
			// two repeats that join one row to the next.
			const GLsizei vertices = static_cast< GLsizei >( rows ) * static_cast< GLsizei >( 2 * samples + 2 );
			if( hide )
			{
				// Depth only: the skirts must hide, never paint.
				glEnable( GL_DEPTH_TEST );
				glDepthFunc( GL_LESS );
				glColorMask( GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE );
				glUniform1i( linesLoc[ UL_PASS ], 0 );
				glUniform1i( linesLoc[ UL_NEAR_FIRST ], 1 );
				PROFILE_BEGIN( kProfileSkirts )
				glDrawArrays( GL_TRIANGLE_STRIP, 0, vertices );
				PROFILE_END()
				glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
				// LEQUAL: a line passes against its own skirt and fails only
				// against a nearer row's. No depth writes, so lines never cut
				// each other.
				glDepthFunc( GL_LEQUAL );
				glDepthMask( GL_FALSE );
			}

			// Premultiplied "over", farthest row first.
			glEnable( GL_BLEND );
			glBlendFuncSeparate( GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA );
			glBlendEquationSeparate( GL_FUNC_ADD, GL_FUNC_ADD );
			glUniform1i( linesLoc[ UL_PASS ], 1 );
			glUniform1i( linesLoc[ UL_NEAR_FIRST ], 0 );
			PROFILE_BEGIN( kProfileLines )
			glDrawArrays( GL_TRIANGLE_STRIP, 0, vertices );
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
				Scoped2DTextureBinding textureBinding( linesTexture );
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

	// ---- 4. Output, into whatever the host has bound ----
	{
		// Replace, not blend: the transparent background must reach the host
		// as transparent. The guard puts the host's blend state back after.
		glViewport( hostViewport[ 0 ], hostViewport[ 1 ], hostViewport[ 2 ], hostViewport[ 3 ] );
		glDisable( GL_BLEND );
		glDisable( GL_DEPTH_TEST );
		ScopedShaderBinding shaderBinding( outputShader.GetGLID() );

		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		ScopedSamplerActivation activate1( 1 );
		Scoped2DTextureBinding  bind1( linesTexture );
		ScopedSamplerActivation activate2( 2 );
		Scoped2DTextureBinding  bind2( glow[ 1 ] );

		glUniform2f( outputLoc[ UO_MAX_UV ], maxUV.s, maxUV.t );
		glUniform1i( outputLoc[ UO_BACKGROUND ], background );
		glUniform1f( outputLoc[ UO_CLIP_LEVEL ], clipLevel / 100.0f );
		glUniform1f( outputLoc[ UO_GLOW_GAIN ], glowGain );
		glUniform1f( outputLoc[ UO_MIX ], mix / 100.0f );
		PROFILE_BEGIN( kProfileOutput )
		quad.Draw();
		PROFILE_END()
	}

#ifdef LUMALINES_PROFILE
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
		char buf[ 384 ];
		std::snprintf( buf, sizeof( buf ),
		               "LumaLines: first render -- tex %ux%u (hw %ux%u) out %dx%d | lines %d x %d samples, height %.1f%% thickness %.1f tilt %.0f rotate %.0f zoom %.0f smoothing %.1f invert %d hidden %s color %d glow %.0f bg %d mix %.0f",
		               input.Width, input.Height, input.HardwareWidth, input.HardwareHeight, width, height,
		               rows, samples, heightPct, thickness, tilt, rotate, zoom, smoothing,
		               invert ? 1 : 0, hide ? "hide" : "show", colorMode, glowAmount, background, mix );
		FFGLLog::LogToHost( buf );
	}

	return FF_SUCCESS;
}

FFResult LumaLinesPlugin::DeInitGL()
{
#ifdef LUMALINES_PROFILE
	glDeleteQueries( kProfilePassCount, passQueries );
	for( GLuint& q : passQueries )
		q = 0;
#endif
	ReleaseBuffers();
	glDeleteFramebuffers( 1, &mapFbo );
	glDeleteFramebuffers( 1, &linesFbo );
	glDeleteFramebuffers( 1, &linesFboNoDepth );
	glDeleteFramebuffers( 2, glowFbo );
	mapFbo = linesFbo = linesFboNoDepth = glowFbo[ 0 ] = glowFbo[ 1 ] = 0;
	if( emptyVao != 0 )
		glDeleteVertexArrays( 1, &emptyVao );
	emptyVao = 0;
	mapShader.FreeGLResources();
	linesShader.FreeGLResources();
	blurShader.FreeGLResources();
	outputShader.FreeGLResources();
	quad.Release();
	return FF_SUCCESS;
}

FFResult LumaLinesPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	// Real units in, already inside the declared range; clamped anyway because
	// MIDI/OSC and old compositions are not trusted. Every setter only stores a
	// scalar -- this runs on the host's input thread, not the render thread.
	switch( dwIndex )
	{
	case PT_LINES:
		lines = Clamp( value, linemath::kMinLines, linemath::kMaxLines );
		break;
	case PT_HEIGHT:
		heightPct = Clamp( value, kHeightMin, kHeightMax );
		break;
	case PT_THICKNESS:
		thickness = Clamp( value, kThicknessMin, kThicknessMax );
		break;
	case PT_TILT:
		tilt = Clamp( value, kTiltMin, kTiltMax );
		break;
	case PT_ROTATE:
		rotate = Clamp( value, kRotateMin, kRotateMax );
		break;
	case PT_ZOOM:
		zoom = Clamp( value, kZoomMin, kZoomMax );
		break;
	case PT_SMOOTHING:
		smoothing = Clamp( value, kSmoothingMin, kSmoothingMax );
		break;
	case PT_INVERT:
		invert = value > 0.5f;
		break;
	case PT_HIDDEN_LINES:
		hiddenLines = std::min( std::max( RoundToInt( Clamp( value, 0.0f, 1.0f ) ), 0 ), 1 );
		break;
	case PT_COLOR:
		colorMode = std::min( std::max( RoundToInt( Clamp( value, 0.0f, 3.0f ) ), 0 ), 3 );
		break;
	case PT_TINT_HUE:
		tintH = Clamp( value, 0.0f, 1.0f );
		break;
	case PT_TINT_SAT:
		tintS = Clamp( value, 0.0f, 1.0f );
		break;
	case PT_TINT_BRI:
		tintB = Clamp( value, 0.0f, 1.0f );
		break;
	case PT_TINT_ALPHA:
		tintA = Clamp( value, 0.0f, 1.0f );
		break;
	case PT_GLOW:
		glowAmount = Clamp( value, kGlowMin, kGlowMax );
		break;
	case PT_BACKGROUND:
		background = std::min( std::max( RoundToInt( Clamp( value, 0.0f, 2.0f ) ), 0 ), 2 );
		break;
	case PT_CLIP_LEVEL:
		clipLevel = Clamp( value, kClipLevelMin, kClipLevelMax );
		break;
	case PT_MIX:
		mix = Clamp( value, kMixMin, kMixMax );
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the instance before InitGL on any
		// failing setter, silently.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "LumaLines: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult LumaLinesPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "LumaLines: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float LumaLinesPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_LINES:
		return lines;
	case PT_HEIGHT:
		return heightPct;
	case PT_THICKNESS:
		return thickness;
	case PT_TILT:
		return tilt;
	case PT_ROTATE:
		return rotate;
	case PT_ZOOM:
		return zoom;
	case PT_SMOOTHING:
		return smoothing;
	case PT_INVERT:
		return invert ? 1.0f : 0.0f;
	case PT_HIDDEN_LINES:
		return static_cast< float >( hiddenLines );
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
