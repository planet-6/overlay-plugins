#include "DisplacePlugin.h"
#include "DisplaceMath.h"

#include <ffglex/FFGLScopedFBOBinding.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

using namespace ffglex;

namespace
{
// Panel order = index order (root CLAUDE.md of the slice plugins: "append,
// don't insert"). This list is append-only from its first release.
constexpr unsigned int PT_SOURCE    = 0;
constexpr unsigned int PT_AMOUNT    = 1;
constexpr unsigned int PT_SCALE     = 2;
constexpr unsigned int PT_DETAIL    = 3;
constexpr unsigned int PT_ANGLE     = 4;
constexpr unsigned int PT_PERIOD    = 5;
constexpr unsigned int PT_SMEAR     = 6;
constexpr unsigned int PT_UNIT      = 7;
constexpr unsigned int PT_DRIFT     = 8;
constexpr unsigned int PT_DIRECTION = 9;
constexpr unsigned int PT_EDGE      = 10;
constexpr unsigned int PT_MIX       = 11;

// Ranges are what a show actually uses, because a Resolume slider is dragged,
// not typed: a wider range only buys a coarser mouse.
constexpr float kAmountMin    = 0.0f;  // px. 200 px is already a tenth of a 1080p
constexpr float kAmountMax    = 200.0f;// frame: past that the picture is gone, not liquid
constexpr float kScaleMin     = 16.0f; // px. Below ~16 px the field is per-pixel
constexpr float kScaleMax     = 1024.0f;// jitter, the opposite of liquid
constexpr float kDetailMin    = 1.0f;  // octaves
constexpr float kDetailMax    = 5.0f;
constexpr float kAngleMin     = 0.0f;  // degrees, the whole circle: every value
constexpr float kAngleMax     = 360.0f;// is a different flow, none is wasted
constexpr float kPeriodMin    = 0.0f;  // 0 = frozen flow
constexpr float kPeriodMax    = 16.0f;
constexpr float kSmearMin     = 0.0f;  // 0 = no feedback
constexpr float kSmearMax     = 8.0f;
constexpr float kDriftMin     = 0.0f;  // Scale-widths per Period
constexpr float kDriftMax     = 2.0f;
constexpr float kDirectionMin = 0.0f;
constexpr float kDirectionMax = 360.0f;
constexpr float kMixMin       = 0.0f;
constexpr float kMixMax       = 100.0f;

// The field is computed at 1 / kFieldDivisor of the picture in each axis. It
// is smooth over Scale >= 16 px, so 4 px spacing interpolated bilinearly is
// exact to the eye and 16x cheaper than a full-resolution noise pass.
constexpr int kFieldDivisor = 4;

constexpr double kDegrees = 3.14159265358979323846 / 180.0;

std::string LoadShaderFile( const char* filename )
{
	std::ostringstream path;
	path << DISPLACE_SHADER_DIR << "/" << filename;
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

// Clamp, and a NaN from MIDI / OSC / a corrupt composition keeps the old value:
// std::min/std::max let a NaN straight through, and a NaN Amount turns the
// whole frame into NaN in a float buffer that never recovers.
float ClampParam( float value, float lo, float hi, float previous )
{
	if( !std::isfinite( value ) )
		return previous;
	return std::min( std::max( value, lo ), hi );
}

GLuint MakeTexture( int width, int height, GLint internalFormat, GLenum format, GLenum type, bool mipmapped )
{
	GLuint texture = 0;
	glGenTextures( 1, &texture );
	Scoped2DTextureBinding binding( texture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mipmapped ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, internalFormat, width, height, 0, format, type, nullptr );
	if( mipmapped )
		glGenerateMipmap( GL_TEXTURE_2D );// allocates the chain; refilled every frame
	return texture;
}

// FBO z eno teksturo, pripeto enkrat ob alokaciji teksture: prehod ga na
// sličico le veže, nič pripenjanja in odpenjanja.
GLuint MakeTargetFbo( GLuint texture )
{
	GLuint fbo = 0;
	glGenFramebuffers( 1, &fbo );
	ScopedFBOBinding bind( fbo, ScopedFBOBinding::RB_REVERT );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0 );
	const GLenum status = glCheckFramebufferStatus( GL_FRAMEBUFFER );
	if( status != GL_FRAMEBUFFER_COMPLETE )
	{
		char warn[ 128 ];
		std::snprintf( warn, sizeof( warn ), "Displace: WARNING framebuffer incomplete after allocation (status 0x%04x)", static_cast< unsigned >( status ) );
		FFGLLog::LogToHost( warn );
	}
	return fbo;
}

// Riše v eno od naših tekstur skozi njen FBO: naš viewport, brez mešanja.
// Gostiteljev FBO (ScopedFBOBinding RB_REVERT), viewport in mešanje se vrnejo
// ob koncu obsega, da izhodni prehod riše natanko tja, kamor gostitelj
// pričakuje. Prepisano iz Difference.
//
// Vsak prehod prepiše vsak teksel svojega cilja (zaslonski pravokotnik, brez
// mešanja), zato stara vsebina cilja ni nikoli potrebna: glClear pove
// ploščičnemu GPU, naj je ne nalaga iz pomnilnika (pri zgodovini Smear je to
// bilo 8 bajtov na piksel). Barva brisanja je vseeno katera, zato
// gostiteljeve ne spreminjamo.
class OffscreenTarget
{
public:
	OffscreenTarget( GLuint fbo, int width, int height ) :
		fboScope( fbo, ScopedFBOBinding::RB_REVERT )
	{
		glGetIntegerv( GL_VIEWPORT, savedViewport );
		blendWasOn = glIsEnabled( GL_BLEND );
		if( blendWasOn )
			glDisable( GL_BLEND );
		glViewport( 0, 0, width, height );
		glClear( GL_COLOR_BUFFER_BIT );
	}
	~OffscreenTarget()
	{
		fboScope.EndScope();
		glViewport( savedViewport[ 0 ], savedViewport[ 1 ], savedViewport[ 2 ], savedViewport[ 3 ] );
		if( blendWasOn )
			glEnable( GL_BLEND );
	}

private:
	ScopedFBOBinding fboScope;
	GLint            savedViewport[ 4 ] = { 0, 0, 0, 0 };
	GLboolean        blendWasOn         = GL_FALSE;
};

}// namespace

// Per-pass GPU timers for tools/test_displace.cpp; nothing in a Release build.
#ifdef DISPLACE_PROFILE
#define PROFILE_BEGIN( pass ) ProfileBegin( pass )
#define PROFILE_END( pass ) ProfileEnd( pass )
#else
#define PROFILE_BEGIN( pass )
#define PROFILE_END( pass )
#endif

static CFFGLPluginInfo PluginInfo(
	PluginFactory< DisplacePlugin >,
	"P6DP",                                     // Plugin unique ID (max 4 chars) -- never change it
	"P6 Overlay Fluid",                              // Plugin name (max 16 chars)
	2,                                          // API major version
	1,                                          // API minor version
	1,                                          // Plugin major version
	0,                                          // Plugin minor version
	FF_EFFECT,                                  // Plugin type
	"The picture flows like liquid: noise or luma displacement with smear",// Description
	"Planet 6 -- github.com/planet-6"           // About
);

// A ranged parameter speaks REAL units in both directions (root CLAUDE.md of
// the Advanced Output plugins: "SetParamRange means the parameter speaks REAL
// units"). SetParamInfo clamps a FF_TYPE_STANDARD default into 0..1, so a
// default outside that window is written back afterwards -- the SDK's own
// workaround for its own clamp.
void DisplacePlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

DisplacePlugin::DisplacePlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	SetParamInfo( PT_SOURCE, "Source", FF_TYPE_OPTION, static_cast< float >( source ) );
	SetParamElements( PT_SOURCE, { "Noise", "Luma" }, { 0.0f, 1.0f }, false );

	AddRangedParam( PT_AMOUNT, "Amount", amount, kAmountMin, kAmountMax );
	AddRangedParam( PT_SCALE, "Scale", scale, kScaleMin, kScaleMax );
	// Detail is a count but a slider: an FF_TYPE_INTEGER is drawn as an
	// un-draggable -/+ stepper. Fractions fade the last octave in.
	AddRangedParam( PT_DETAIL, "Detail", detail, kDetailMin, kDetailMax );
	AddRangedParam( PT_ANGLE, "Angle", angle, kAngleMin, kAngleMax );
	AddRangedParam( PT_PERIOD, "Period", period, kPeriodMin, kPeriodMax );
	AddRangedParam( PT_SMEAR, "Smear", smear, kSmearMin, kSmearMax );

	SetParamInfo( PT_UNIT, "Unit", FF_TYPE_OPTION, static_cast< float >( unitIndex ) );
	SetParamElements( PT_UNIT, { "Frames", "Seconds", "Beats" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_DRIFT, "Drift", drift, kDriftMin, kDriftMax );
	AddRangedParam( PT_DIRECTION, "Direction", direction, kDirectionMin, kDirectionMax );

	SetParamInfo( PT_EDGE, "Edge", FF_TYPE_OPTION, static_cast< float >( edge ) );
	SetParamElements( PT_EDGE, { "Mirror", "Clamp" }, { 0.0f, 1.0f }, false );

	AddRangedParam( PT_MIX, "Mix", mix, kMixMin, kMixMax );

	UpdateTimeDisplayNames();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Displace: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

DisplacePlugin::~DisplacePlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Displace: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

// Toliko sličic z Unit = Beats brez SetBeatInfo, preden enkrat zapišemo, da
// teče na privzetih 120 BPM (kdaj Arena pošlje beat info, še ni izmerjeno).
static constexpr int kBpmMissingFrames = 120;

void DisplacePlugin::SetBeatInfo( float newBpm, float newBarPhase )
{
	CFFGLPlugin::SetBeatInfo( newBpm, newBarPhase );
	beatInfoSeen.store( true, std::memory_order_release );
}

// BPM brez SetBeatInfo je tiho SDK-jevih 120. Enkrat zapiše prvo vrednost od
// gostitelja (in kaj iz nje naredi SanitizeBpm), in enkrat, če je Unit = Beats
// po kBpmMissingFrames sličicah še vedno brez nje. Na sličico le par primerjav.
void DisplacePlugin::LogBpmOnce( bool beatsInUse )
{
	if( loggedBpmArrived )
		return;
	char buf[ 192 ];
	if( beatInfoSeen.load( std::memory_order_acquire ) )
	{
		loggedBpmArrived = true;
		std::snprintf( buf, sizeof( buf ), "Displace: bpm %.2f from the host (used as %.1f)",
		               static_cast< double >( bpm ), static_cast< double >( displacemath::SanitizeBpm( bpm ) ) );
		FFGLLog::LogToHost( buf );
		return;
	}
	if( beatsInUse && !loggedBpmMissing && ++beatsFramesWithoutBpm >= kBpmMissingFrames )
	{
		loggedBpmMissing = true;
		std::snprintf( buf, sizeof( buf ), "Displace: WARNING Unit is Beats but the host has sent no BPM after %d frames -- using the %.0f BPM fallback",
		               kBpmMissingFrames, static_cast< double >( displacemath::SanitizeBpm( bpm ) ) );
		FFGLLog::LogToHost( buf );
	}
}

void DisplacePlugin::SetClockForTests( std::function< double() > clock )
{
	testClock = std::move( clock );
}

double DisplacePlugin::NowSeconds() const
{
	if( testClock )
		return testClock();
	static const auto origin = std::chrono::steady_clock::now();
	return std::chrono::duration< double >( std::chrono::steady_clock::now() - origin ).count();
}

// The labels say what the numbers mean, like Delayer's "Delay (beats)".
// SetParamDisplayName only flags a pending host event, so it is safe from a
// setter on the host's input thread.
void DisplacePlugin::UpdateTimeDisplayNames()
{
	const std::string unit = displacemath::UnitLabel( displacemath::UnitFromIndex( unitIndex ) );
	SetParamDisplayName( PT_PERIOD, "Period (" + unit + ")", true );
	SetParamDisplayName( PT_SMEAR, "Smear (" + unit + ")", true );
}

FFResult DisplacePlugin::InitGL( const FFGLViewportStruct* vp )
{
	const std::string common     = LoadShaderFile( "displace_common.glsl" );
	const std::string vert       = kGLSLVersion + LoadShaderFile( "displace.vert" );
	const std::string lumaFrag   = kGLSLVersion + LoadShaderFile( "displace_luma.frag" );
	const std::string fieldFrag  = kGLSLVersion + LoadShaderFile( "displace_field.frag" );
	const std::string flowFrag   = kGLSLVersion + common + LoadShaderFile( "displace_flow.frag" );
	const std::string outputFrag = kGLSLVersion + common + LoadShaderFile( "displace_output.frag" );

	{
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Displace: InitGL -- vert %zu, luma %zu, field %zu, flow %zu, output %zu bytes, viewport %ux%u",
		               vert.size(), lumaFrag.size(), fieldFrag.size(), flowFrag.size(), outputFrag.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !lumaShader.Compile( vert.c_str(), lumaFrag.c_str() ) ||
	    !fieldShader.Compile( vert.c_str(), fieldFrag.c_str() ) ||
	    !flowShader.Compile( vert.c_str(), flowFrag.c_str() ) ||
	    !outputShader.Compile( vert.c_str(), outputFrag.c_str() ) )
	{
		FFGLLog::LogToHost( "Displace: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "Displace: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}
	LookUpUniforms();

	FFGLLog::LogToHost( "Displace: InitGL OK" );
	return CFFGLPlugin::InitGL( vp );
}

namespace
{
// Uniform names, in the order of the U_* indices; looked up once at InitGL.
// A name the compiler optimised away comes back as -1, which glUniform*
// ignores -- the same as the SDK's Set() would.
enum
{
	UL_INPUT = 0,
	UL_MAXUV,
	UL_TEXEL,
};
const char* const kLumaUniformNames[] = { "InputTexture", "MaxUV", "TexelSize" };

enum
{
	UF_LUMA = 0,
	UF_SOURCE,
	UF_PICTURE,
	UF_AMOUNT,
	UF_SCALE,
	UF_DETAIL,
	UF_ANGLE,
	UF_PHASE,
	UF_DRIFT,
	UF_LUMALOD,
	UF_SPACING,
};
const char* const kFieldUniformNames[] = { "LumaTexture", "Source", "PictureSize", "Amount", "Scale", "Detail",
	                                       "Angle", "Phase", "DriftOffset", "LumaLod", "FieldSpacing" };

enum
{
	UW_INPUT = 0,
	UW_FIELD,
	UW_HISTORY,
	UW_MAXUV,
	UW_TEXEL,
	UW_EDGE,
	UW_KEEP,
	UW_ADVECT,
	UW_DRIFT,
};
const char* const kFlowUniformNames[] = { "InputTexture", "FieldTexture", "HistoryTexture", "MaxUV", "TexelSize",
	                                      "EdgeMode", "Keep", "AdvectGain", "DriftStep" };

enum
{
	UO_INPUT = 0,
	UO_FIELD,
	UO_HISTORY,
	UO_MAXUV,
	UO_TEXEL,
	UO_EDGE,
	UO_USEHISTORY,
	UO_MIX,
};
const char* const kOutputUniformNames[] = { "InputTexture", "FieldTexture", "HistoryTexture", "MaxUV", "TexelSize",
	                                        "EdgeMode", "UseHistory", "Mix" };

template< size_t N >
void LookUp( const ffglex::FFGLShader& shader, const char* const ( &names )[ N ], GLint* out )
{
	for( size_t i = 0; i < N; ++i )
		out[ i ] = glGetUniformLocation( shader.GetGLID(), names[ i ] );
}
}// namespace

void DisplacePlugin::LookUpUniforms()
{
	static_assert( sizeof( lumaUniforms ) / sizeof( GLint ) == sizeof( kLumaUniformNames ) / sizeof( char* ), "luma uniforms" );
	static_assert( sizeof( fieldUniforms ) / sizeof( GLint ) == sizeof( kFieldUniformNames ) / sizeof( char* ), "field uniforms" );
	static_assert( sizeof( flowUniforms ) / sizeof( GLint ) == sizeof( kFlowUniformNames ) / sizeof( char* ), "flow uniforms" );
	static_assert( sizeof( outputUniforms ) / sizeof( GLint ) == sizeof( kOutputUniformNames ) / sizeof( char* ), "output uniforms" );
	LookUp( lumaShader, kLumaUniformNames, lumaUniforms );
	LookUp( fieldShader, kFieldUniformNames, fieldUniforms );
	LookUp( flowShader, kFlowUniformNames, flowUniforms );
	LookUp( outputShader, kOutputUniformNames, outputUniforms );
}

// Only the field is allocated up front: it is the one buffer every mode uses.
// The luma chain and the smear history are made the first time their mode is
// switched on and then kept (until a resize or DeInitGL), so toggling Smear
// in a show never reallocates per frame -- and an instance at the defaults
// does not hold ~40 MB of 1080p float buffers it never touches, on a GPU Arena
// shares with every other layer.
bool DisplacePlugin::EnsureBuffers( int width, int height )
{
	if( width == bufferWidth && height == bufferHeight && fieldTexture != 0 )
		return true;

	ReleaseBuffers();
	if( width <= 0 || height <= 0 )
		return false;

	fieldWidth   = std::max( 1, ( width + kFieldDivisor - 1 ) / kFieldDivisor );
	fieldHeight  = std::max( 1, ( height + kFieldDivisor - 1 ) / kFieldDivisor );
	fieldTexture = MakeTexture( fieldWidth, fieldHeight, GL_RG32F, GL_RG, GL_FLOAT, false );
	fieldFbo     = MakeTargetFbo( fieldTexture );
	bufferWidth  = width;
	bufferHeight = height;
	historyValid = false;

	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Displace: buffers %dx%d, field %dx%d", width, height, fieldWidth, fieldHeight );
	FFGLLog::LogToHost( buf );
	return true;
}

// The luma chain starts at HALF resolution. Its full-resolution level was
// never read: the field samples level log2( Scale / 8 ) >= 1 (Scale >= 16).
// A bilinear tap at the centre of each 2x2 block is the same box average
// glGenerateMipmap would have made for level 1, so the result is unchanged
// and the pass writes, and the mip build reads, a quarter of the pixels.
void DisplacePlugin::EnsureLumaTexture()
{
	if( lumaTexture != 0 )
		return;
	lumaWidth   = std::max( 1, bufferWidth / 2 );
	lumaHeight  = std::max( 1, bufferHeight / 2 );
	lumaTexture = MakeTexture( lumaWidth, lumaHeight, GL_R16F, GL_RED, GL_HALF_FLOAT, true );
	lumaFbo     = MakeTargetFbo( lumaTexture );// le nivo 0, mipi se zgradijo iz njega
	// Mip levels of the chain: floor( log2( max side ) ) + 1.
	lumaLevels = 1;
	for( int side = std::max( lumaWidth, lumaHeight ); side > 1; side /= 2 )
		++lumaLevels;
}

void DisplacePlugin::EnsureHistoryTextures()
{
	if( history[ 0 ] != 0 )
		return;
	history[ 0 ] = MakeTexture( bufferWidth, bufferHeight, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, false );
	history[ 1 ] = MakeTexture( bufferWidth, bufferHeight, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, false );
	historyFbo[ 0 ] = MakeTargetFbo( history[ 0 ] );
	historyFbo[ 1 ] = MakeTargetFbo( history[ 1 ] );
	historyValid = false;
}

void DisplacePlugin::ReleaseBuffers()
{
	for( GLuint* target : { &lumaFbo, &fieldFbo, &historyFbo[ 0 ], &historyFbo[ 1 ] } )
	{
		if( *target != 0 )
			glDeleteFramebuffers( 1, target );
		*target = 0;
	}
	if( lumaTexture != 0 )
		glDeleteTextures( 1, &lumaTexture );
	if( fieldTexture != 0 )
		glDeleteTextures( 1, &fieldTexture );
	if( history[ 0 ] != 0 )
		glDeleteTextures( 2, history );
	lumaTexture  = 0;
	fieldTexture = 0;
	history[ 0 ] = 0;
	history[ 1 ] = 0;
	bufferWidth  = 0;
	bufferHeight = 0;
	fieldWidth   = 0;
	fieldHeight  = 0;
	lumaWidth    = 0;
	lumaHeight   = 0;
	lumaLevels   = 1;
	historyValid = false;
}

FFResult DisplacePlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Displace: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
		               pGL ? static_cast< int >( pGL->numInputTextures ) : -1,
		               currentViewport.width, currentViewport.height );
		FFGLLog::LogToHost( buf );
	}

	if( pGL == nullptr || pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	// Every parameter is a plain scalar written by the host's setter thread;
	// read each one once into a local so a frame uses one consistent value
	// throughout (no container is ever rebuilt by a setter, so no lock).
	const int   sourceNow    = source;
	const float amountNow    = amount;
	const float scaleNow     = scale;
	const float detailNow    = detail;
	const float angleNow     = angle;
	const float periodNow    = period;
	const float smearNow     = smear;
	const int   unitNow      = unitIndex;
	const float driftNow     = drift;
	const float directionNow = direction;
	const int   edgeNow      = edge;
	const float mixNow       = mix;

	const FFGLTextureStruct& input = *pGL->inputTextures[ 0 ];
	const FFGLTexCoords      maxUV = GetMaxGLTexCoords( input );
	const int                width  = static_cast< int >( input.Width );
	const int                height = static_cast< int >( input.Height );
	if( !EnsureBuffers( width, height ) )
		return FF_FAIL;

	// ---- Time ----
	// The clock runs even when nothing is drawn (below), so fading Mix back
	// up continues the flow where it would have been instead of restarting it.
	const displacemath::Unit unit = displacemath::UnitFromIndex( unitNow );
	const double             now  = NowSeconds();
	if( displacemath::ShouldReset( lastSeconds, now ) )
		historyValid = false;
	const double frameSeconds = displacemath::ClampFrameSeconds( lastSeconds, now );
	lastSeconds               = now;

	const double phaseStep = displacemath::PhaseStep( periodNow, unit, frameSeconds, bpm );
	LogBpmOnce( unit == displacemath::Unit::Beats );
	phase                  = displacemath::WrapPhase( phase + phaseStep );

	// Drift: the pattern travels Drift Scale-widths per Period along Direction.
	// driftStep is in Scale-widths; the noise offset accumulates it in lattice
	// cells (so it wraps with the lattice, seamlessly) and the smear history
	// gets the same distance in pixels, so both stream together.
	const double dirX      = std::cos( directionNow * kDegrees );
	const double dirY      = std::sin( directionNow * kDegrees );
	const double driftStep = static_cast< double >( driftNow ) * phaseStep;
	driftX                 = displacemath::WrapPhase( driftX + driftStep * displacemath::kCellsPerScale * dirX );
	driftY                 = displacemath::WrapPhase( driftY + driftStep * displacemath::kCellsPerScale * dirY );

	const bool smearOn = smearNow > 0.0f;

	// ---- Nothing to do: one pass straight to the host ----
	// Mix 0, or Amount 0 with no smear history to recover, is the input
	// exactly. Skipping the field / luma / smear passes skips more than their
	// own cost: every one of them leaves the host's framebuffer and comes back,
	// which on Apple's tile-based GPUs stores and reloads the host target
	// (~0.13 ms of the 0.16 ms default frame at 1080p).
	const bool bypass = mixNow <= 0.0f || ( amountNow <= 0.0f && !smearOn );

	const float texelW = 1.0f / static_cast< float >( bufferWidth );
	const float texelH = 1.0f / static_cast< float >( bufferHeight );

#ifdef DISPLACE_PROFILE
	if( profiling )
		ProfileCollect( profileFrame % kProfileRing );// the set we are about to reuse
#endif

	if( !bypass )
	{
		// ---- 1. Luma source: brightness into our half-res buffer, mips as the blur ----
		// LumaLod picks the level whose texels are an eighth of Scale (in
		// full-resolution terms, log2( Scale / 8 ); minus one for the half-res
		// chain); the B-spline sample over that level is then smooth on the
		// scale of a quarter of Scale, matching the central difference in the
		// field shader. Kept one level below the last, because the shader
		// blends level and level + 1.
		float lumaLod = 0.0f;
		if( sourceNow == 1 )
		{
			PROFILE_BEGIN( kPassLuma );
			EnsureLumaTexture();
			lumaLod = std::min( std::max( std::log2( scaleNow / 8.0f ) - 1.0f, 0.0f ), static_cast< float >( std::max( lumaLevels - 2, 0 ) ) );
			{
				OffscreenTarget         target( lumaFbo, lumaWidth, lumaHeight );
				ScopedShaderBinding     shaderBinding( lumaShader.GetGLID() );
				ScopedSamplerActivation activateSampler( 0 );
				Scoped2DTextureBinding  textureBinding( input.Handle );
				glUniform1i( lumaUniforms[ UL_INPUT ], 0 );
				glUniform2f( lumaUniforms[ UL_MAXUV ], maxUV.s, maxUV.t );
				glUniform2f( lumaUniforms[ UL_TEXEL ], texelW, texelH );
				quad.Draw();
			}
			{
				Scoped2DTextureBinding binding( lumaTexture );
				glGenerateMipmap( GL_TEXTURE_2D );
			}
			PROFILE_END( kPassLuma );
		}

		// ---- 2. The displacement field, px, at quarter resolution ----
		PROFILE_BEGIN( kPassField );
		{
			OffscreenTarget     target( fieldFbo, fieldWidth, fieldHeight );
			ScopedShaderBinding shaderBinding( fieldShader.GetGLID() );

			// In Noise mode the luma chain may not exist (allocated lazily) and is
			// never sampled, but the sampler still needs SOMETHING valid bound:
			// texture 0 makes Apple's GL log "unloadable ... using zero texture"
			// and take a fallback path. The input is a harmless stand-in (not
			// the field: that is this pass's render target).
			ScopedSamplerActivation activate0( 0 );
			Scoped2DTextureBinding  bind0( lumaTexture != 0 ? lumaTexture : input.Handle );

			glUniform1i( fieldUniforms[ UF_LUMA ], 0 );
			glUniform1i( fieldUniforms[ UF_SOURCE ], sourceNow );
			glUniform2f( fieldUniforms[ UF_PICTURE ], static_cast< float >( bufferWidth ), static_cast< float >( bufferHeight ) );
			glUniform1f( fieldUniforms[ UF_AMOUNT ], amountNow );
			glUniform1f( fieldUniforms[ UF_SCALE ], scaleNow );
			glUniform1f( fieldUniforms[ UF_DETAIL ], detailNow );
			glUniform1f( fieldUniforms[ UF_ANGLE ], static_cast< float >( angleNow * kDegrees ) );
			glUniform1f( fieldUniforms[ UF_PHASE ], static_cast< float >( phase ) );
			glUniform2f( fieldUniforms[ UF_DRIFT ], static_cast< float >( driftX ), static_cast< float >( driftY ) );
			glUniform1f( fieldUniforms[ UF_LUMALOD ], lumaLod );
			glUniform1f( fieldUniforms[ UF_SPACING ], static_cast< float >( bufferWidth ) / static_cast< float >( fieldWidth ) );
			quad.Draw();
		}
		PROFILE_END( kPassField );

		// ---- 3. Smear: warp the input and carry the history along the field ----
		if( smearOn )
		{
			PROFILE_BEGIN( kPassSmear );
			EnsureHistoryTextures();
			const double keep       = historyValid ? displacemath::SmearKeep( smearNow, unit, frameSeconds, bpm ) : 0.0;
			const double advectGain = displacemath::AdvectGain( smearNow, unit, frameSeconds, bpm );
			const int    next       = 1 - current;
			{
				OffscreenTarget     target( historyFbo[ next ], bufferWidth, bufferHeight );
				ScopedShaderBinding shaderBinding( flowShader.GetGLID() );

				ScopedSamplerActivation activate0( 0 );
				Scoped2DTextureBinding  bind0( input.Handle );
				ScopedSamplerActivation activate1( 1 );
				Scoped2DTextureBinding  bind1( fieldTexture );
				ScopedSamplerActivation activate2( 2 );
				Scoped2DTextureBinding  bind2( history[ current ] );

				glUniform1i( flowUniforms[ UW_INPUT ], 0 );
				glUniform1i( flowUniforms[ UW_FIELD ], 1 );
				glUniform1i( flowUniforms[ UW_HISTORY ], 2 );
				glUniform2f( flowUniforms[ UW_MAXUV ], maxUV.s, maxUV.t );
				glUniform2f( flowUniforms[ UW_TEXEL ], texelW, texelH );
				glUniform1i( flowUniforms[ UW_EDGE ], edgeNow );
				glUniform1f( flowUniforms[ UW_KEEP ], static_cast< float >( keep ) );
				glUniform1f( flowUniforms[ UW_ADVECT ], static_cast< float >( advectGain ) );
				const double driftPx = driftStep * static_cast< double >( scaleNow );
				glUniform2f( flowUniforms[ UW_DRIFT ], static_cast< float >( driftPx * dirX ), static_cast< float >( driftPx * dirY ) );
				quad.Draw();
			}
			current      = next;
			historyValid = true;
			PROFILE_END( kPassSmear );
		}
	}
	if( bypass || !smearOn )
	{
		// The history is not being kept up, so turning Smear on (or Mix back
		// up) later must start from the warped input, not from a stale picture.
		historyValid = false;
	}

	// ---- 4. Output, into whatever the host has bound ----
	PROFILE_BEGIN( kPassOutput );
	{
		ScopedShaderBinding shaderBinding( outputShader.GetGLID() );

		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		ScopedSamplerActivation activate1( 1 );
		Scoped2DTextureBinding  bind1( fieldTexture );
		ScopedSamplerActivation activate2( 2 );
		// Smear off: the history may not exist yet and is not sampled; bind a
		// valid stand-in rather than texture 0 (see the field pass).
		Scoped2DTextureBinding bind2( history[ current ] != 0 ? history[ current ] : fieldTexture );

		glUniform1i( outputUniforms[ UO_INPUT ], 0 );
		glUniform1i( outputUniforms[ UO_FIELD ], 1 );
		glUniform1i( outputUniforms[ UO_HISTORY ], 2 );
		glUniform2f( outputUniforms[ UO_MAXUV ], maxUV.s, maxUV.t );
		glUniform2f( outputUniforms[ UO_TEXEL ], texelW, texelH );
		glUniform1i( outputUniforms[ UO_EDGE ], edgeNow );
		glUniform1i( outputUniforms[ UO_USEHISTORY ], smearOn ? 1 : 0 );
		// Bypass draws through the shader's exact "Mix 0" path.
		glUniform1f( outputUniforms[ UO_MIX ], bypass ? 0.0f : mixNow / 100.0f );
		quad.Draw();
	}
	PROFILE_END( kPassOutput );
#ifdef DISPLACE_PROFILE
	if( profiling )
		++profileFrame;
#endif

	if( !loggedFirstRender )
	{
		loggedFirstRender = true;
		char buf[ 400 ];
		std::snprintf( buf, sizeof( buf ),
		               "Displace: first render -- tex %ux%u (hw %ux%u) | source %d amount %.1f scale %.0f detail %.2f angle %.0f period %.2f smear %.2f %s (bpm %.1f) drift %.2f dir %.0f edge %d mix %.0f",
		               input.Width, input.Height, input.HardwareWidth, input.HardwareHeight,
		               sourceNow, amountNow, scaleNow, detailNow, angleNow, periodNow, smearNow,
		               displacemath::UnitLabel( unit ), displacemath::SanitizeBpm( bpm ),
		               driftNow, directionNow, edgeNow, mixNow );
		FFGLLog::LogToHost( buf );
	}

	return FF_SUCCESS;
}

#ifdef DISPLACE_PROFILE
void DisplacePlugin::ProfileBegin( int pass )
{
	if( !profiling )
		return;
	GLuint& query = profileQueries[ profileFrame % kProfileRing ][ pass ];
	if( query == 0 )
		glGenQueries( 1, &query );
	glBeginQuery( GL_TIME_ELAPSED, query );
}

void DisplacePlugin::ProfileEnd( int pass )
{
	if( !profiling )
		return;
	glEndQuery( GL_TIME_ELAPSED );
	profileRan[ profileFrame % kProfileRing ][ pass ] = true;
}

void DisplacePlugin::ProfileCollect( int slot )
{
	for( int pass = 0; pass < kPassCount; ++pass )
	{
		if( !profileRan[ slot ][ pass ] )
			continue;
		GLuint64 ns = 0;
		glGetQueryObjectui64v( profileQueries[ slot ][ pass ], GL_QUERY_RESULT, &ns );
		profileResults[ pass ].push_back( static_cast< double >( ns ) * 1e-6 );
		profileRan[ slot ][ pass ] = false;
	}
}

std::vector< double > DisplacePlugin::TakeProfile( int pass )
{
	for( int slot = 0; slot < kProfileRing; ++slot )
		ProfileCollect( slot );
	std::vector< double > out;
	out.swap( profileResults[ pass ] );
	return out;
}
#endif

FFResult DisplacePlugin::DeInitGL()
{
#ifdef DISPLACE_PROFILE
	glDeleteQueries( kProfileRing * kPassCount, &profileQueries[ 0 ][ 0 ] );
	for( auto& set : profileQueries )
		for( GLuint& q : set )
			q = 0;
#endif
	ReleaseBuffers();
	lumaShader.FreeGLResources();
	fieldShader.FreeGLResources();
	flowShader.FreeGLResources();
	outputShader.FreeGLResources();
	quad.Release();
	lastSeconds = -1.0;
	return FF_SUCCESS;
}

FFResult DisplacePlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	// Real units in, already inside the declared range; clamped anyway because
	// MIDI/OSC and old compositions are not trusted.
	switch( dwIndex )
	{
	case PT_SOURCE:
		if( std::isfinite( value ) )
			source = std::min( std::max( RoundToInt( value ), 0 ), 1 );
		break;
	case PT_AMOUNT:
		amount = ClampParam( value, kAmountMin, kAmountMax, amount );
		break;
	case PT_SCALE:
		scale = ClampParam( value, kScaleMin, kScaleMax, scale );
		break;
	case PT_DETAIL:
		detail = ClampParam( value, kDetailMin, kDetailMax, detail );
		break;
	case PT_ANGLE:
		angle = ClampParam( value, kAngleMin, kAngleMax, angle );
		break;
	case PT_PERIOD:
		period = ClampParam( value, kPeriodMin, kPeriodMax, period );
		break;
	case PT_SMEAR:
		smear = ClampParam( value, kSmearMin, kSmearMax, smear );
		break;
	case PT_UNIT:
		if( std::isfinite( value ) )
			unitIndex = std::min( std::max( RoundToInt( value ), 0 ), 2 );
		UpdateTimeDisplayNames();
		break;
	case PT_DRIFT:
		drift = ClampParam( value, kDriftMin, kDriftMax, drift );
		break;
	case PT_DIRECTION:
		direction = ClampParam( value, kDirectionMin, kDirectionMax, direction );
		break;
	case PT_EDGE:
		if( std::isfinite( value ) )
			edge = std::min( std::max( RoundToInt( value ), 0 ), 1 );
		break;
	case PT_MIX:
		mix = ClampParam( value, kMixMin, kMixMax, mix );
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the instance before InitGL on any
		// failing setter, silently.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "Displace: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult DisplacePlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Displace: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float DisplacePlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_SOURCE:
		return static_cast< float >( source );
	case PT_AMOUNT:
		return amount;
	case PT_SCALE:
		return scale;
	case PT_DETAIL:
		return detail;
	case PT_ANGLE:
		return angle;
	case PT_PERIOD:
		return period;
	case PT_SMEAR:
		return smear;
	case PT_UNIT:
		return static_cast< float >( unitIndex );
	case PT_DRIFT:
		return drift;
	case PT_DIRECTION:
		return direction;
	case PT_EDGE:
		return static_cast< float >( edge );
	case PT_MIX:
		return mix;
	}
	return 0.0f;
}
