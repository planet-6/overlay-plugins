#include "PixelSortPlugin.h"
#include "SortMath.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <dlfcn.h>
#include <fstream>
#include <sstream>
#include <string>

using namespace ffglex;

namespace
{
// Panel order = index order (root CLAUDE.md of the slice plugins: "append,
// don't insert"). This list is append-only from its first release.
constexpr unsigned int PT_LOW        = 0;
constexpr unsigned int PT_HIGH       = 1;
constexpr unsigned int PT_MASK_BY    = 2;
constexpr unsigned int PT_SORT_BY    = 3;
constexpr unsigned int PT_ANGLE      = 4;
constexpr unsigned int PT_REVERSE    = 5;
constexpr unsigned int PT_LENGTH     = 6;
constexpr unsigned int PT_RANDOMNESS = 7;
constexpr unsigned int PT_FEATHER    = 8;
constexpr unsigned int PT_MODE       = 9;
constexpr unsigned int PT_SETTLE     = 10;
constexpr unsigned int PT_UNIT       = 11;
constexpr unsigned int PT_MIX        = 12;

// Ranges are what a show actually uses, because a Resolume slider is dragged,
// not typed: a wider range only buys a coarser mouse.
constexpr float kBandMin     = 0.0f;// Low / High: the Mask By channel, 0..1
constexpr float kBandMax     = 1.0f;
constexpr float kAngleMin    = 0.0f;// degrees; 0 right, 90 down, 180 left, 270 up
constexpr float kAngleMax    = 360.0f;
constexpr float kLengthMin   = 8.0f;// px; below 8 the sort is invisible
constexpr float kLengthMax   = static_cast< float >( sortmath::kMaxCellLength );
constexpr float kFeatherMin  = 0.0f;// px
constexpr float kFeatherMax  = 64.0f;
// Settle: one range for three units (FFGL has no range-change event, so it
// cannot follow Unit) -- SlitScan's 0..16: 0.5-4 s, 1-8 beats and 4-16
// frames all sit on a draggable stretch. 0 = the whole sort every frame.
constexpr float kSettleMin   = 0.0f;
constexpr float kSettleMax   = 16.0f;
constexpr float kPercentMin  = 0.0f;
constexpr float kPercentMax  = 100.0f;

// Texture units. Every sampler a program declares is bound to a real texture
// on every draw: an unused sampler left on texture 0 makes Apple's GL log
// "unloadable texture" and take a slower path.
constexpr int kUnitA = 0;
constexpr int kUnitB = 1;
constexpr int kUnitC = 2;

const char* const kUniformNames[] = {
	"PictureSize", "WorkCenter", "Dir", "Across", "WorkWidth", "WorkHeight", "CellLength", "Randomness",
	"Low", "High", "MaskBy", "SortBy", "Reverse", "Jitter", "Reset", "Parity", "Phases", "RunLength", "Final",
	"Feather", "Mix"
};

// Mapa s shaderji. Razvojna gradnja bere izvorno mapo (PIXELSORT_SHADER_DIR),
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
	return PIXELSORT_SHADER_DIR;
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

int RoundToInt( float value )
{
	return static_cast< int >( std::lround( value ) );
}

float Clamp( float value, float lo, float hi )
{
	// NaN from a broken OSC message lands on lo rather than poisoning a shader.
	if( !std::isfinite( value ) )
		return lo;
	return std::min( std::max( value, lo ), hi );
}

int ClampOption( float value, int count, int fallback )
{
	if( !std::isfinite( value ) )
		return fallback;
	return std::min( std::max( RoundToInt( value ), 0 ), count - 1 );
}

// The host's framebuffer, viewport and blend state, read ONCE per frame and
// put back before the output pass (and on any early return) -- Painting's
// pattern from the 2026-12-02 review.
class HostState
{
public:
	HostState()
	{
		glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo );
		glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &readFbo );
		glGetIntegerv( GL_VIEWPORT, viewport );
		blendWasOn = glIsEnabled( GL_BLEND );
		if( blendWasOn )
			glDisable( GL_BLEND );// our passes overwrite, they never blend
	}
	~HostState() { Restore(); }
	void Restore()
	{
		if( restored )
			return;
		restored = true;
		glBindFramebuffer( GL_DRAW_FRAMEBUFFER, static_cast< GLuint >( drawFbo ) );
		glBindFramebuffer( GL_READ_FRAMEBUFFER, static_cast< GLuint >( readFbo ) );
		glViewport( viewport[ 0 ], viewport[ 1 ], viewport[ 2 ], viewport[ 3 ] );
		if( blendWasOn )
			glEnable( GL_BLEND );
	}

private:
	GLint     drawFbo = 0, readFbo = 0;
	GLint     viewport[ 4 ] = { 0, 0, 0, 0 };
	GLboolean blendWasOn    = GL_FALSE;
	bool      restored      = false;
};

void BindTexture( int unit, GLuint texture )
{
	glActiveTexture( GL_TEXTURE0 + unit );
	glBindTexture( GL_TEXTURE_2D, texture );
}

// Leaves units 0..2 empty and unit 0 active, as the SDK's scoped bindings would.
void UnbindTextures()
{
	for( int unit = kUnitC; unit >= kUnitA; --unit )
		BindTexture( unit, 0 );
}

GLuint MakeTexture( int width, int height, GLint internalFormat, GLenum format, GLenum type )
{
	GLuint texture = 0;
	glGenTextures( 1, &texture );
	glBindTexture( GL_TEXTURE_2D, texture );
	// NEAREST: every read is a texelFetch of one packed group, never filtered.
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, internalFormat, width, height, 0, format, type, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	return texture;
}

}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< PixelSortPlugin >,
	"P6PS",                                    // Plugin unique ID (max 4 chars) -- never change it
	"P6 Overlay Sort",                           // Plugin name (max 16 chars)
	2,                                         // API major version
	1,                                         // API minor version
	1,                                         // Plugin major version
	0,                                         // Plugin minor version
	FF_EFFECT,                                 // Plugin type
	"Pixel sorting: bright runs pulled into streaks",// Description
	"Planet 6 -- github.com/planet-6"          // About
);

// A ranged parameter speaks REAL units in both directions (root CLAUDE.md of
// the Advanced Output plugins: "SetParamRange means the parameter speaks REAL
// units"). SetParamInfo clamps a FF_TYPE_STANDARD default into 0..1, so a
// default outside that window is written back afterwards -- the SDK's own
// workaround for its own clamp.
void PixelSortPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

PixelSortPlugin::PixelSortPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	AddRangedParam( PT_LOW, "Low", low, kBandMin, kBandMax );
	AddRangedParam( PT_HIGH, "High", high, kBandMin, kBandMax );

	SetParamInfo( PT_MASK_BY, "Mask By", FF_TYPE_OPTION, static_cast< float >( maskBy ) );
	SetParamElements( PT_MASK_BY, { "Luma", "Hue", "Saturation" }, { 0.0f, 1.0f, 2.0f }, false );
	SetParamInfo( PT_SORT_BY, "Sort By", FF_TYPE_OPTION, static_cast< float >( sortBy ) );
	SetParamElements( PT_SORT_BY, { "Luma", "Hue", "Saturation" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_ANGLE, "Angle", angle, kAngleMin, kAngleMax );
	SetParamInfo( PT_REVERSE, "Reverse", FF_TYPE_BOOLEAN, reverse ? 1.0f : 0.0f );
	AddRangedParam( PT_LENGTH, "Length", length, kLengthMin, kLengthMax );
	AddRangedParam( PT_RANDOMNESS, "Randomness", randomness, kPercentMin, kPercentMax );
	AddRangedParam( PT_FEATHER, "Feather", feather, kFeatherMin, kFeatherMax );

	SetParamInfo( PT_MODE, "Mode", FF_TYPE_OPTION, static_cast< float >( mode ) );
	SetParamElements( PT_MODE, { "Sort", "Progressive" }, { 0.0f, 1.0f }, false );
	AddRangedParam( PT_SETTLE, "Settle", settle, kSettleMin, kSettleMax );
	SetParamInfo( PT_UNIT, "Unit", FF_TYPE_OPTION, static_cast< float >( unitIndex ) );
	SetParamElements( PT_UNIT, { "Frames", "Seconds", "Beats" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_MIX, "Mix", mix, kPercentMin, kPercentMax );

	UpdateSettleDisplay();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "PixelSort: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

PixelSortPlugin::~PixelSortPlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "PixelSort: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

void PixelSortPlugin::SetClockForTests( std::function< double() > clock )
{
	testClock = std::move( clock );
}

bool PixelSortPlugin::ParamVisibleForTests( unsigned int index )
{
	ParamInfo* info = FindParamInfo( index );
	return info != nullptr && info->visibleInUI;
}

std::string PixelSortPlugin::ParamLabelForTests( unsigned int index )
{
	ParamInfo* info = FindParamInfo( index );
	return info == nullptr ? std::string() : info->displayName;
}

GLint PixelSortPlugin::UniformLocationForTests( int program, int uniform ) const
{
	const Program* const programs[ kProgramsForTests ] = { &keyProgram, &wallsProgram, &initProgram, &mergeProgram,
		                                                   &reseedProgram, &stepProgram, &outputProgram, &copyProgram };
	if( program < 0 || program >= kProgramsForTests || uniform < 0 || uniform >= U_COUNT )
		return -2;
	return programs[ program ]->Location( static_cast< Uniform >( uniform ) );
}

const char* PixelSortPlugin::UniformNameForTests( int uniform )
{
	return uniform >= 0 && uniform < U_COUNT ? kUniformNames[ uniform ] : nullptr;
}

double PixelSortPlugin::NowSeconds() const
{
	if( testClock )
		return testClock();
	static const auto origin = std::chrono::steady_clock::now();
	return std::chrono::duration< double >( std::chrono::steady_clock::now() - origin ).count();
}

// The label says what the number means ("Settle (beats)"), and Settle / Unit
// only show while they do something (Progressive). Both calls only flag a
// pending host event, so they are safe from a setter on the host's input thread.
void PixelSortPlugin::UpdateSettleDisplay()
{
	SetParamDisplayName( PT_SETTLE, std::string( "Settle (" ) + sortmath::UnitLabel( sortmath::UnitFromIndex( unitIndex ) ) + ")", true );
	SetParamVisibility( PT_SETTLE, mode == 1, true );
	SetParamVisibility( PT_UNIT, mode == 1, true );
}

// ---- Program: FFGLShader with every uniform location cached at Compile ----

bool PixelSortPlugin::Program::Compile( const std::string& vert, const std::string& frag )
{
	if( !shader.Compile( vert.c_str(), frag.c_str() ) )
		return false;
	for( int i = 0; i < U_COUNT; ++i )
		location[ i ] = glGetUniformLocation( shader.GetGLID(), kUniformNames[ i ] );// -1 when unused: glUniform ignores it
	return true;
}

void PixelSortPlugin::Program::Free()
{
	shader.FreeGLResources();
}

void PixelSortPlugin::Program::Sampler( const char* name, int unit )
{
	glUniform1i( glGetUniformLocation( shader.GetGLID(), name ), unit );
}

// ---- GL lifetime ----

FFResult PixelSortPlugin::InitGL( const FFGLViewportStruct* vp )
{
	static_assert( sizeof( kUniformNames ) / sizeof( kUniformNames[ 0 ] ) == U_COUNT, "one name per Uniform" );

	const std::string common = LoadShaderFile( "pixelsort_common.glsl" );
	const std::string vert   = kGLSLVersion + LoadShaderFile( "pixelsort.vert" );
	auto              frag   = [ & ]( const char* file, const char* defines = "" ) {
		return std::string( kGLSLVersion ) + defines + common + LoadShaderFile( file );
	};
	const char*       walls      = "#define WALLS 1\n";// the bitmask helpers, pixelsort_common.glsl
	const std::string keyFrag    = frag( "pixelsort_key.frag" );
	const std::string wallsFrag  = frag( "pixelsort_walls.frag" );
	const std::string initFrag   = frag( "pixelsort_init.frag", walls );
	const std::string mergeFrag  = frag( "pixelsort_merge.frag" );
	const std::string reseedFrag = frag( "pixelsort_reseed.frag" );
	const std::string stepFrag   = frag( "pixelsort_step.frag" );
	const std::string outputFrag = frag( "pixelsort_output.frag", walls );
	const std::string copyFrag   = frag( "pixelsort_copy.frag" );

	{
		char buf[ 320 ];
		std::snprintf( buf, sizeof( buf ), "PixelSort: InitGL -- common %zu, key %zu, walls %zu, init %zu, merge %zu, reseed %zu, step %zu, output %zu bytes, viewport %ux%u",
		               common.size(), keyFrag.size(), wallsFrag.size(), initFrag.size(), mergeFrag.size(), reseedFrag.size(), stepFrag.size(), outputFrag.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !keyProgram.Compile( vert, keyFrag ) ||
	    !wallsProgram.Compile( vert, wallsFrag ) ||
	    !initProgram.Compile( vert, initFrag ) ||
	    !mergeProgram.Compile( vert, mergeFrag ) ||
	    !reseedProgram.Compile( vert, reseedFrag ) ||
	    !stepProgram.Compile( vert, stepFrag ) ||
	    !outputProgram.Compile( vert, outputFrag ) ||
	    !copyProgram.Compile( vert, copyFrag ) )
	{
		FFGLLog::LogToHost( "PixelSort: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "PixelSort: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}

	// Sampler units never change: set once here, not every frame.
	GLint previousProgram = 0;
	glGetIntegerv( GL_CURRENT_PROGRAM, &previousProgram );
	glUseProgram( keyProgram.Id() );
	keyProgram.Sampler( "InputTexture", kUnitA );
	glUseProgram( wallsProgram.Id() );
	wallsProgram.Sampler( "KeyTexture", kUnitA );
	glUseProgram( initProgram.Id() );
	initProgram.Sampler( "KeyTexture", kUnitA );
	initProgram.Sampler( "WallTexture", kUnitB );
	glUseProgram( mergeProgram.Id() );
	mergeProgram.Sampler( "SortTexture", kUnitA );
	glUseProgram( reseedProgram.Id() );
	reseedProgram.Sampler( "KeyTexture", kUnitA );
	reseedProgram.Sampler( "PreviousState", kUnitB );
	glUseProgram( stepProgram.Id() );
	stepProgram.Sampler( "StateTexture", kUnitA );
	glUseProgram( outputProgram.Id() );
	outputProgram.Sampler( "InputTexture", kUnitA );
	outputProgram.Sampler( "StateTexture", kUnitB );
	outputProgram.Sampler( "WallTexture", kUnitC );
	glUseProgram( copyProgram.Id() );
	copyProgram.Sampler( "InputTexture", kUnitA );
	glUseProgram( static_cast< GLuint >( previousProgram ) );

	FFGLLog::LogToHost( "PixelSort: InitGL OK" );
	return CFFGLPlugin::InitGL( vp );
}

FFResult PixelSortPlugin::DeInitGL()
{
	ReleaseBuffers();
#ifdef PIXELSORT_PROFILE
	if( passQueries[ 0 ] != 0 )
		glDeleteQueries( kPasses, passQueries );
	passQueries[ 0 ] = 0;
#endif
	keyProgram.Free();
	wallsProgram.Free();
	initProgram.Free();
	mergeProgram.Free();
	reseedProgram.Free();
	stepProgram.Free();
	outputProgram.Free();
	copyProgram.Free();
	quad.Release();
	needReset   = true;
	lastSeconds = -1.0;
	return FF_SUCCESS;
}

PixelSortPlugin::Target PixelSortPlugin::MakeTarget( int width, GLint internalFormat, GLenum format, GLenum type )
{
	Target target;
	target.texture = MakeTexture( width, texHeight, internalFormat, format, type );
	glGenFramebuffers( 1, &target.fbo );
	glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0 );
	return target;
}

// Sized on the render thread only, once per picture size, at the extent the
// widest Angle needs: turning Angle never reallocates.
bool PixelSortPlugin::EnsureBuffers( int width, int height )
{
	if( width == pictureWidth && height == pictureHeight && keys.texture != 0 )
		return true;

	ReleaseBuffers();
	if( width <= 0 || height <= 0 )
		return false;

	// Everything bound or cleared below is put back: this runs inside the
	// host's frame.
	GLint   drawFbo = 0, readFbo = 0, viewport[ 4 ] = {};
	GLfloat clear[ 4 ] = {};
	glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo );
	glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &readFbo );
	glGetIntegerv( GL_VIEWPORT, viewport );
	glGetFloatv( GL_COLOR_CLEAR_VALUE, clear );
	glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );

	texWidth  = sortmath::MaxWorkWidth( width, height ) / 4;
	texHeight = sortmath::MaxWorkHeight( width, height );
	wallWidth = ( texWidth + 7 ) / 8;

	keys  = MakeTarget( texWidth, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT );
	walls = MakeTarget( wallWidth, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT );
	for( Target& t : packed )
	{
		t = MakeTarget( texWidth, GL_RGBA32UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT );
		// Fresh memory is undefined. 1024 = State format "offset 0, wall":
		// whatever reads a texel before it is written sees an unsorted pixel.
		const GLuint unsorted[ 4 ] = { 1024u, 1024u, 1024u, 1024u };
		glViewport( 0, 0, texWidth, texHeight );
		glClearBufferuiv( GL_COLOR, 0, unsorted );
	}

	glBindFramebuffer( GL_DRAW_FRAMEBUFFER, static_cast< GLuint >( drawFbo ) );
	glBindFramebuffer( GL_READ_FRAMEBUFFER, static_cast< GLuint >( readFbo ) );
	glViewport( viewport[ 0 ], viewport[ 1 ], viewport[ 2 ], viewport[ 3 ] );
	glClearColor( clear[ 0 ], clear[ 1 ], clear[ 2 ], clear[ 3 ] );

	pictureWidth  = width;
	pictureHeight = height;
	stateCurrent  = 0;
	needReset     = true;
	++allocations;

	char buf[ 192 ];
	std::snprintf( buf, sizeof( buf ), "PixelSort: buffers %dx%d texels, walls %d wide (picture %dx%d, allocation #%d)",
	               texWidth, texHeight, wallWidth, width, height, allocations );
	FFGLLog::LogToHost( buf );
	return true;
}

void PixelSortPlugin::ReleaseBuffers()
{
	for( Target* t : { &keys, &walls, &packed[ 0 ], &packed[ 1 ] } )
	{
		if( t->fbo != 0 )
			glDeleteFramebuffers( 1, &t->fbo );
		if( t->texture != 0 )
			glDeleteTextures( 1, &t->texture );
		*t = Target();
	}
	pictureWidth = pictureHeight = 0;
	texWidth = texHeight = wallWidth = 0;
}

void PixelSortPlugin::Draw( GLuint fbo, int width )
{
	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	glViewport( 0, 0, width, workHeight );
	quad.Draw();
}

// The exact sort, as a merge sort of every cell on a composite key (see
// pixelsort_init.frag): runs of 16 first, then log2( cell / 16 ) merges. The
// last pass writes State format. Returns the packed[] index holding it.
// Expects the keys and the wall bitmask of this frame, and the common
// uniforms set on initProgram and mergeProgram.
int PixelSortPlugin::ExactSort( int cell )
{
	const int groups = workGroupsNow;
	int       passes = 0;
	for( int run = 16; run < cell; run *= 2 )
		++passes;

	Stamp( 2 );
	glUseProgram( initProgram.Id() );
	BindTexture( kUnitA, keys.texture );
	BindTexture( kUnitB, walls.texture );
	initProgram.Set( U_FINAL, passes == 0 ? 1 : 0 );
	Draw( packed[ 0 ].fbo, groups );
	int current = 0;

	Stamp( 3 );
	glUseProgram( mergeProgram.Id() );
	int run = 16;
	for( int i = 0; i < passes; ++i, run *= 2 )
	{
		BindTexture( kUnitA, packed[ current ].texture );
		mergeProgram.Set( U_RUN_LENGTH, run );
		mergeProgram.Set( U_FINAL, i == passes - 1 ? 1 : 0 );
		Draw( packed[ 1 - current ].fbo, groups );
		current = 1 - current;
	}
	return current;
}

void PixelSortPlugin::Stamp( int pass )
{
#ifdef PIXELSORT_PROFILE
	if( !profilePasses )
		return;
	if( passQueries[ 0 ] == 0 )
		glGenQueries( kPasses, passQueries );
	if( openPass >= 0 )
		glEndQuery( GL_TIME_ELAPSED );
	openPass = -1;
	if( pass < kPasses )
	{
		glBeginQuery( GL_TIME_ELAPSED, passQueries[ pass ] );
		openPass = pass;
		begun |= 1 << pass;
		return;
	}
	for( int i = 0; i < kPasses; ++i )
	{
		GLuint64 ns = 0;
		if( begun & ( 1 << i ) )
			glGetQueryObjectui64v( passQueries[ i ], GL_QUERY_RESULT, &ns );
		passMs[ i ] = static_cast< double >( ns ) / 1e6;
	}
	begun = 0;
#else
	( void )pass;
#endif
}

// ---- The frame ----

FFResult PixelSortPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "PixelSort: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
		               pGL ? static_cast< int >( pGL->numInputTextures ) : -1,
		               currentViewport.width, currentViewport.height );
		FFGLLog::LogToHost( buf );
	}

	if( pGL == nullptr || pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	const FFGLTextureStruct& input  = *pGL->inputTextures[ 0 ];
	const int                width  = static_cast< int >( input.Width );
	const int                height = static_cast< int >( input.Height );
	// One read of each parameter: the setters run on the host's input thread.
	const float mixNow     = mix;
	const int   modeNow    = mode;
	const float featherNow = feather;
	const float settleNow  = settle;
	const float randomNow  = randomness / 100.0f;

	// ---- Time ----
	const double now = NowSeconds();
	if( sortmath::ShouldReset( lastSeconds, now ) )
		needReset = true;
	const double frameSeconds = sortmath::ClampFrameSeconds( lastSeconds, now );
	lastSeconds               = now;

	// ---- Mix 0: the input, untouched, for the price of one copy ----
	// Progressive's state is marked stale, so when Mix comes back up the sort
	// grows again from the picture of that moment.
	if( mixNow <= 0.0f )
	{
		needReset = true;
		glUseProgram( copyProgram.Id() );
		BindTexture( kUnitA, input.Handle );
		copyProgram.Set( U_PICTURE_SIZE, static_cast< float >( width ), static_cast< float >( height ) );
		quad.Draw();
		UnbindTextures();
		glUseProgram( 0 );
		return FF_SUCCESS;
	}

	if( !EnsureBuffers( width, height ) )
		return FF_FAIL;

	const sortmath::Geometry geo  = sortmath::MakeGeometry( width, height, angle );
	const int                cell = sortmath::CellLength( length );
	workGroupsNow                 = geo.groups;
	workHeight                    = geo.workHeight;
	const int wallGroups          = ( geo.groups + 7 ) / 8;

	HostState host;// saved once; restored before the output pass

	// The uniforms every pass shares (pixelsort_common.glsl).
	auto setCommon = [ & ]( const Program& p ) {
		p.Set( U_PICTURE_SIZE, static_cast< float >( width ), static_cast< float >( height ) );
		p.Set( U_WORK_CENTER, geo.centerU, geo.centerV );
		p.Set( U_DIR, geo.dirX, geo.dirY );
		p.Set( U_ACROSS, geo.acrossX, geo.acrossY );
		p.Set( U_WORK_WIDTH, geo.workWidth );
		p.Set( U_WORK_HEIGHT, geo.workHeight );
		p.Set( U_CELL_LENGTH, cell );
		p.Set( U_RANDOMNESS, randomNow );
	};

	// ---- 1. Keys of this frame, four pixels per texel, -1 = wall ----
	Stamp( 0 );
	glUseProgram( keyProgram.Id() );
	BindTexture( kUnitA, input.Handle );
	setCommon( keyProgram );
	keyProgram.Set( U_LOW, low );
	keyProgram.Set( U_HIGH, high );
	keyProgram.Set( U_MASK_BY, maskBy );
	keyProgram.Set( U_SORT_BY, sortBy );
	keyProgram.Set( U_REVERSE, reverse ? 1 : 0 );
	keyProgram.Set( U_JITTER, randomNow * sortmath::kThresholdJitter );
	Draw( keys.fbo, geo.groups );

	// ---- 2. Wall bitmask: the exact sort and Feather need it ----
	const bool instant = modeNow == 1 && settleNow <= 0.0f;
	if( modeNow == 0 || instant || featherNow > 0.0f )
	{
		Stamp( 1 );
		glUseProgram( wallsProgram.Id() );
		BindTexture( kUnitA, keys.texture );
		setCommon( wallsProgram );
		Draw( walls.fbo, wallGroups );
	}

	int phases = 0;
	int final  = 0;// the packed[] texture holding this frame's offsets (State format)
	if( modeNow == 0 || instant )
	{
		glUseProgram( initProgram.Id() );
		setCommon( initProgram );
		glUseProgram( mergeProgram.Id() );
		setCommon( mergeProgram );
		final = ExactSort( cell );
	}
	if( modeNow == 1 )
	{
		if( lastMode != 1 )
			needReset = true;// entering Progressive: grow from the unsorted picture
		if( !instant )
			phases = sortmath::PhasesThisFrame( cell, sortmath::SettleFraction( settleNow, sortmath::UnitFromIndex( unitIndex ), frameSeconds, bpm ),
			                                    phaseCarry, kMaxPhasesPerFrame );

		// ---- 3. Carry last frame's permutation onto this frame ----
		// Settle 0: the exact sort's offsets become the carried permutation,
		// so turning Settle up later continues from the sorted picture.
		const int from = instant ? final : stateCurrent;
		const int to   = 1 - from;
		Stamp( 4 );
		glUseProgram( reseedProgram.Id() );
		BindTexture( kUnitA, keys.texture );
		BindTexture( kUnitB, packed[ from ].texture );
		setCommon( reseedProgram );
		reseedProgram.Set( U_RESET, needReset && !instant ? 1 : 0 );
		Draw( packed[ to ].fbo, geo.groups );
		stateCurrent = to;
		if( needReset )
		{
			phaseCarry  = 0.0;
			phaseParity = 0;// the same phases from the same start give the same picture
		}

		// ---- 4. Odd-even phases, up to 8 per pass ----
		Stamp( 5 );
		glUseProgram( stepProgram.Id() );
		setCommon( stepProgram );
		for( int done = 0; done < phases; done += kPhasesPerPass )
		{
			const int n    = std::min( kPhasesPerPass, phases - done );
			const int next = 1 - stateCurrent;
			BindTexture( kUnitA, packed[ stateCurrent ].texture );
			stepProgram.Set( U_PARITY, phaseParity );
			stepProgram.Set( U_PHASES, n );
			Draw( packed[ next ].fbo, geo.groups );
			stateCurrent = next;
			phaseParity  = ( phaseParity + n ) & 1;
			totalPhases += n;
		}
		final = stateCurrent;
	}
	needReset       = false;
	lastMode        = modeNow;
	phasesLastFrame = phases;

	// ---- 5. Output, into whatever the host has bound ----
	Stamp( 6 );
	host.Restore();
	glUseProgram( outputProgram.Id() );
	BindTexture( kUnitA, input.Handle );
	BindTexture( kUnitB, packed[ final ].texture );
	BindTexture( kUnitC, walls.texture );// read only while Feather > 0, but never left on texture 0
	setCommon( outputProgram );
	outputProgram.Set( U_FEATHER, featherNow );
	outputProgram.Set( U_MIX, mixNow / 100.0f );
	quad.Draw();
	Stamp( kPasses );

	UnbindTextures();
	glUseProgram( 0 );

	if( !loggedFirstRender )
	{
		loggedFirstRender = true;
		char buf[ 400 ];
		std::snprintf( buf, sizeof( buf ),
		               "PixelSort: first render -- tex %ux%u (hw %ux%u), work %dx%d (%d groups) | low %.2f high %.2f maskBy %d sortBy %d angle %.1f reverse %d length %.0f (cell %d) randomness %.0f feather %.1f mode %d settle %.2f %s (bpm %.1f) mix %.0f",
		               input.Width, input.Height, input.HardwareWidth, input.HardwareHeight, geo.workWidth, geo.workHeight, geo.groups,
		               low, high, maskBy, sortBy, angle, reverse ? 1 : 0, length, cell, randomness, featherNow, modeNow,
		               settleNow, sortmath::UnitLabel( sortmath::UnitFromIndex( unitIndex ) ), sortmath::SanitizeBpm( bpm ), mixNow );
		FFGLLog::LogToHost( buf );
	}

	return FF_SUCCESS;
}

FFResult PixelSortPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	// Real units in, already inside the declared range; clamped anyway because
	// MIDI/OSC and old compositions are not trusted. Every case only stores a
	// scalar: this runs on the host's input thread, and anything GL is left
	// for the render thread to notice.
	switch( dwIndex )
	{
	case PT_LOW:
		low = Clamp( value, kBandMin, kBandMax );
		break;
	case PT_HIGH:
		high = Clamp( value, kBandMin, kBandMax );
		break;
	case PT_MASK_BY:
		maskBy = ClampOption( value, 3, 0 );
		break;
	case PT_SORT_BY:
		sortBy = ClampOption( value, 3, 0 );
		break;
	case PT_ANGLE:
		angle = Clamp( value, kAngleMin, kAngleMax );
		break;
	case PT_REVERSE:
		reverse = std::isfinite( value ) && value > 0.5f;
		break;
	case PT_LENGTH:
		length = Clamp( value, kLengthMin, kLengthMax );
		break;
	case PT_RANDOMNESS:
		randomness = Clamp( value, kPercentMin, kPercentMax );
		break;
	case PT_FEATHER:
		feather = Clamp( value, kFeatherMin, kFeatherMax );
		break;
	case PT_MODE:
		mode = ClampOption( value, 2, 0 );
		UpdateSettleDisplay();
		break;
	case PT_SETTLE:
		settle = Clamp( value, kSettleMin, kSettleMax );
		break;
	case PT_UNIT:
		unitIndex = ClampOption( value, 3, 1 );
		UpdateSettleDisplay();
		break;
	case PT_MIX:
		mix = Clamp( value, kPercentMin, kPercentMax );
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the instance before InitGL on any
		// failing setter, silently.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "PixelSort: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult PixelSortPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "PixelSort: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float PixelSortPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_LOW:
		return low;
	case PT_HIGH:
		return high;
	case PT_MASK_BY:
		return static_cast< float >( maskBy );
	case PT_SORT_BY:
		return static_cast< float >( sortBy );
	case PT_ANGLE:
		return angle;
	case PT_REVERSE:
		return reverse ? 1.0f : 0.0f;
	case PT_LENGTH:
		return length;
	case PT_RANDOMNESS:
		return randomness;
	case PT_FEATHER:
		return feather;
	case PT_MODE:
		return static_cast< float >( mode );
	case PT_SETTLE:
		return settle;
	case PT_UNIT:
		return static_cast< float >( unitIndex );
	case PT_MIX:
		return mix;
	}
	return 0.0f;
}
