#include "DatamoshPlugin.h"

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
constexpr unsigned int PT_IFRAME     = 0;
constexpr unsigned int PT_REFRESH    = 1;
constexpr unsigned int PT_HEAL       = 2;
constexpr unsigned int PT_UNIT       = 3;
constexpr unsigned int PT_AMOUNT     = 4;
constexpr unsigned int PT_BLOOM      = 5;
constexpr unsigned int PT_BLEED      = 6;
constexpr unsigned int PT_THRESHOLD  = 7;
constexpr unsigned int PT_BLOCK_SIZE = 8;
constexpr unsigned int PT_MOTION     = 9;
constexpr unsigned int PT_MIX        = 10;

// Ranges are what a show actually uses, because a Resolume slider is dragged,
// not typed: a wider range only buys a coarser mouse.
constexpr float kRefreshMin   = 0.0f; // 0 = only the I-Frame button
constexpr float kRefreshMax   = 16.0f;// 16 beats = 4 bars; 16 s is already a long melt
constexpr float kHealMin      = 0.0f; // 0 = blocks never heal on their own
constexpr float kHealMax      = 16.0f;
constexpr float kAmountMin    = 0.0f; // % of the measured motion; 0 = the picture holds
constexpr float kAmountMax    = 200.0f;// 2x already tears the picture apart in a second
constexpr float kBloomMin     = 0.0f;
constexpr float kBloomMax     = 100.0f;
constexpr float kBleedMin     = 0.0f;
constexpr float kBleedMax     = 100.0f;
constexpr float kThresholdMin = 0.0f; // mean luma error of a block's best match, 0..1 scale.
constexpr float kThresholdMax = 0.2f; // Tracked motion (blur, grain included) sits under ~0.05
                                      // and new content above ~0.08, so the useful travel is
                                      // short; the top of the slider (0.2) means: never intra.
constexpr float kBlockMin     = 8.0f; // px. Under 8 the "blocks" are noise, not macroblocks;
constexpr float kBlockMax     = 64.0f;// over 64 the motion of one block is too coarse to read
constexpr float kMixMin       = 0.0f;
constexpr float kMixMax       = 100.0f;

// Uniform slots, per shader.
enum
{
	U_LUMA_SOURCE_SIZE = 0,
	U_LUMA_MAX_UV,
	U_LUMA_FROM_INPUT,
	U_LUMA_FACTOR,
};
enum
{
	U_MOTION_BLOCK_SIZE = 0,
	U_MOTION_Q_SIZE,
	U_MOTION_E_SIZE,
	U_MOTION_S_SIZE,
	U_MOTION_FRAME_SECONDS,
	U_MOTION_AMOUNT,
	U_MOTION_WHOLE,
	U_MOTION_RESET,
	U_MOTION_KEEP,
};
enum
{
	U_CUT_BLOCKS = 0,
};
enum
{
	U_MOSH_MAX_UV = 0,
	U_MOSH_PICTURE_SIZE,
	U_MOSH_BLOCK_SIZE,
	U_MOSH_BLOCK_GRID,
	U_MOSH_BLEED,
	U_MOSH_THRESHOLD,
	U_MOSH_HEAL,
	U_MOSH_SEED,
	U_MOSH_IFRAME,
	U_MOSH_SMOOTH,
};
enum
{
	U_OUT_MAX_UV = 0,
	U_OUT_MIX,
};

// Mapa s shaderji. Razvojna gradnja bere izvorno mapo (DATAMOSH_SHADER_DIR),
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
	return DATAMOSH_SHADER_DIR;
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

// Clamp, and a NaN from MIDI / OSC / a corrupt composition keeps the old value:
// std::min/std::max let a NaN straight through, and a NaN in a float feedback
// buffer never recovers.
float ClampParam( float value, float lo, float hi, float previous )
{
	if( !std::isfinite( value ) )
		return previous;
	return std::min( std::max( value, lo ), hi );
}

GLuint MakeTexture( int width, int height, GLint internalFormat, GLenum format, GLenum type )
{
	GLuint texture = 0;
	glGenTextures( 1, &texture );
	Scoped2DTextureBinding binding( texture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, internalFormat, width, height, 0, format, type, nullptr );
	return texture;
}

// A framebuffer with its colour attachments fixed for life (one, or up to three
// for an MRT pass, with glDrawBuffers -- per-FBO state, so set once here). The
// current binding is put back, so this is safe outside a frame as well.
GLuint MakeFramebuffer( GLuint first, GLuint second = 0, GLuint third = 0 )
{
	GLint previous = 0;
	glGetIntegerv( GL_FRAMEBUFFER_BINDING, &previous );
	GLuint framebuffer = 0;
	glGenFramebuffers( 1, &framebuffer );
	glBindFramebuffer( GL_FRAMEBUFFER, framebuffer );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, first, 0 );
	if( second != 0 )
	{
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, second, 0 );
		if( third != 0 )
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, third, 0 );
		const GLenum targets[ 3 ] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2 };
		glDrawBuffers( third != 0 ? 3 : 2, targets );
	}
	// Enkraten pregled ob (re)alokaciji, nikoli na sličico: nepopoln FBO bi
	// sicer tiho risal nikamor.
	const GLenum status = glCheckFramebufferStatus( GL_FRAMEBUFFER );
	if( status != GL_FRAMEBUFFER_COMPLETE )
	{
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "Datamosh: WARNING framebuffer incomplete after allocation (status 0x%04x)", static_cast< unsigned >( status ) );
		FFGLLog::LogToHost( buf );
	}
	glBindFramebuffer( GL_FRAMEBUFFER, static_cast< GLuint >( previous ) );
	return framebuffer;
}

// Zeroes every attachment of `framebuffer`. A freshly allocated float texture
// holds undefined memory, and one NaN in the remembered field would survive
// mix( v, NaN, 0 ) and spread through the history for good.
void ClearFramebuffer( GLuint framebuffer, int width, int height )
{
	GLfloat savedClear[ 4 ] = { 0, 0, 0, 0 };
	glGetFloatv( GL_COLOR_CLEAR_VALUE, savedClear );
	glBindFramebuffer( GL_FRAMEBUFFER, framebuffer );
	glViewport( 0, 0, width, height );
	glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
	glClear( GL_COLOR_BUFFER_BIT );
	glClearColor( savedClear[ 0 ], savedClear[ 1 ], savedClear[ 2 ], savedClear[ 3 ] );
}

// The host's render state, captured once per frame and given back once,
// right before the output pass draws into the host's FBO (LumaHeat's pattern
// after the 2026-12-02 review: nothing in between is the host's, so saving and
// restoring around every pass was waste).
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
			glDisable( GL_BLEND );
	}
	~HostState()
	{
		Restore();
	}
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

// The clear is not for the pixels (every pass overwrites its whole target): it
// tells Apple's tile-based GPU that the old contents are not needed, so it does
// not load them from memory first. About 7 % of the frame. The colour is
// irrelevant, so the host's clear colour is left alone.
void BindTarget( GLuint framebuffer, int width, int height )
{
	glBindFramebuffer( GL_FRAMEBUFFER, framebuffer );
	glViewport( 0, 0, width, height );
	glClear( GL_COLOR_BUFFER_BIT );
}

void SetSampler( const FFGLShader& shader, const char* name, int unit )
{
	glUniform1i( shader.FindUniform( name ), unit );
}

}// namespace

#ifdef DATAMOSH_PROFILE
#define PROFILE_BEGIN( pass ) ProfileBegin( pass )
#define PROFILE_END( pass ) ProfileEnd( pass )
#else
#define PROFILE_BEGIN( pass )
#define PROFILE_END( pass )
#endif

static CFFGLPluginInfo PluginInfo(
	PluginFactory< DatamoshPlugin >,
	"P6DM",                                         // Plugin unique ID (max 4 chars) -- never change it
	"P6 Overlay Mosh",                                // Plugin name (max 16 chars)
	2,                                              // API major version
	1,                                              // API minor version
	1,                                              // Plugin major version
	0,                                              // Plugin minor version
	FF_EFFECT,                                      // Plugin type
	"Datamosh: the picture melts into its own motion until the next I-frame",// Description
	"Planet 6 -- github.com/planet-6"               // About
);

// A ranged parameter speaks REAL units in both directions (root CLAUDE.md of
// the Advanced Output plugins: "SetParamRange means the parameter speaks REAL
// units"). SetParamInfo clamps a FF_TYPE_STANDARD default into 0..1, so a
// default outside that window is written back afterwards -- the SDK's own
// workaround for its own clamp.
void DatamoshPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

DatamoshPlugin::DatamoshPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	// A momentary button (FF_TYPE_EVENT, the SDK's own pattern in
	// vendor/ffgl/source/plugins/Events/FFGLEvents.cpp, Bumper's Next). The
	// setter only raises a flag; the I-frame happens in the next ProcessOpenGL,
	// on the render thread, where the GL work belongs.
	SetParamInfof( PT_IFRAME, "I-Frame", FF_TYPE_EVENT );
	AddRangedParam( PT_REFRESH, "Refresh", refresh, kRefreshMin, kRefreshMax );
	AddRangedParam( PT_HEAL, "Heal", heal, kHealMin, kHealMax );

	SetParamInfo( PT_UNIT, "Unit", FF_TYPE_OPTION, static_cast< float >( unitIndex ) );
	SetParamElements( PT_UNIT, { "Frames", "Seconds", "Beats" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_AMOUNT, "Amount", amount, kAmountMin, kAmountMax );
	AddRangedParam( PT_BLOOM, "Bloom", bloom, kBloomMin, kBloomMax );
	AddRangedParam( PT_BLEED, "Bleed", bleed, kBleedMin, kBleedMax );
	AddRangedParam( PT_THRESHOLD, "Threshold", threshold, kThresholdMin, kThresholdMax );
	AddRangedParam( PT_BLOCK_SIZE, "Block Size", blockSize, kBlockMin, kBlockMax );

	SetParamInfo( PT_MOTION, "Motion", FF_TYPE_OPTION, static_cast< float >( motion ) );
	SetParamElements( PT_MOTION, { "Blocks", "Smooth" }, { 0.0f, 1.0f }, false );

	AddRangedParam( PT_MIX, "Mix", mix, kMixMin, kMixMax );

	UpdateTimeDisplayNames();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Datamosh: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

DatamoshPlugin::~DatamoshPlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Datamosh: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

// Toliko sličic z Unit = Beats brez SetBeatInfo, preden enkrat zapišemo, da
// teče na privzetih 120 BPM (kdaj Arena pošlje beat info, še ni izmerjeno).
static constexpr int kBpmMissingFrames = 120;

void DatamoshPlugin::SetBeatInfo( float newBpm, float newBarPhase )
{
	CFFGLPlugin::SetBeatInfo( newBpm, newBarPhase );
	beatInfoSeen.store( true, std::memory_order_release );
}

// BPM brez SetBeatInfo je tiho SDK-jevih 120. Enkrat zapiše prvo vrednost od
// gostitelja (in kaj iz nje naredi SanitizeBpm), in enkrat, če je Unit = Beats
// po kBpmMissingFrames sličicah še vedno brez nje. Na sličico le par primerjav.
void DatamoshPlugin::LogBpmOnce( bool beatsInUse )
{
	if( loggedBpmArrived )
		return;
	char buf[ 192 ];
	if( beatInfoSeen.load( std::memory_order_acquire ) )
	{
		loggedBpmArrived = true;
		std::snprintf( buf, sizeof( buf ), "Datamosh: bpm %.2f from the host (used as %.1f)",
		               static_cast< double >( bpm ), static_cast< double >( moshmath::SanitizeBpm( bpm ) ) );
		FFGLLog::LogToHost( buf );
		return;
	}
	if( beatsInUse && !loggedBpmMissing && ++beatsFramesWithoutBpm >= kBpmMissingFrames )
	{
		loggedBpmMissing = true;
		std::snprintf( buf, sizeof( buf ), "Datamosh: WARNING Unit is Beats but the host has sent no BPM after %d frames -- using the %.0f BPM fallback",
		               kBpmMissingFrames, static_cast< double >( moshmath::SanitizeBpm( bpm ) ) );
		FFGLLog::LogToHost( buf );
	}
}

void DatamoshPlugin::SetClockForTests( std::function< double() > clock )
{
	testClock = std::move( clock );
}

double DatamoshPlugin::NowSeconds() const
{
	if( testClock )
		return testClock();
	static const auto origin = std::chrono::steady_clock::now();
	return std::chrono::duration< double >( std::chrono::steady_clock::now() - origin ).count();
}

// The labels say what the numbers mean, like Delayer's "Delay (beats)".
// SetParamDisplayName only flags a pending host event, so it is safe from a
// setter on the host's input thread.
void DatamoshPlugin::UpdateTimeDisplayNames()
{
	const std::string unit = moshmath::UnitLabel( moshmath::UnitFromIndex( unitIndex ) );
	SetParamDisplayName( PT_REFRESH, "Refresh (" + unit + ")", true );
	SetParamDisplayName( PT_HEAL, "Heal (" + unit + ")", true );
}

void DatamoshPlugin::LookUpUniforms()
{
	{
		ScopedShaderBinding bind( lumaShader.GetGLID() );
		SetSampler( lumaShader, "SourceTexture", 0 );
		lumaUniforms[ U_LUMA_SOURCE_SIZE ] = lumaShader.FindUniform( "SourceSize" );
		lumaUniforms[ U_LUMA_MAX_UV ]      = lumaShader.FindUniform( "MaxUV" );
		lumaUniforms[ U_LUMA_FROM_INPUT ]  = lumaShader.FindUniform( "FromInput" );
		lumaUniforms[ U_LUMA_FACTOR ]      = lumaShader.FindUniform( "Factor" );
	}
	{
		ScopedShaderBinding bind( motionShader.GetGLID() );
		SetSampler( motionShader, "QCur", 0 );
		SetSampler( motionShader, "QPrev", 1 );
		SetSampler( motionShader, "ECur", 2 );
		SetSampler( motionShader, "EPrev", 3 );
		SetSampler( motionShader, "SCur", 4 );
		SetSampler( motionShader, "SPrev", 5 );
		SetSampler( motionShader, "FieldPrev", 6 );
		SetSampler( motionShader, "PushPrev", 7 );
		motionUniforms[ U_MOTION_BLOCK_SIZE ] = motionShader.FindUniform( "BlockSize" );
		motionUniforms[ U_MOTION_Q_SIZE ]     = motionShader.FindUniform( "QSize" );
		motionUniforms[ U_MOTION_E_SIZE ]     = motionShader.FindUniform( "ESize" );
		motionUniforms[ U_MOTION_S_SIZE ]     = motionShader.FindUniform( "SSize" );
		motionUniforms[ U_MOTION_FRAME_SECONDS ] = motionShader.FindUniform( "FrameSeconds" );
		motionUniforms[ U_MOTION_AMOUNT ]     = motionShader.FindUniform( "Amount" );
		motionUniforms[ U_MOTION_RESET ]      = motionShader.FindUniform( "Reset" );
		motionUniforms[ U_MOTION_WHOLE ]      = motionShader.FindUniform( "Whole" );
		motionUniforms[ U_MOTION_KEEP ]       = motionShader.FindUniform( "Keep" );
	}
	{
		ScopedShaderBinding bind( cutShader.GetGLID() );
		SetSampler( cutShader, "InfoTexture", 0 );
		cutUniforms[ U_CUT_BLOCKS ]     = cutShader.FindUniform( "Blocks" );
	}
	{
		ScopedShaderBinding bind( moshShader.GetGLID() );
		SetSampler( moshShader, "InputTexture", 0 );
		SetSampler( moshShader, "PrevClipTexture", 1 );
		SetSampler( moshShader, "HistoryTexture", 2 );
		SetSampler( moshShader, "PushTexture", 3 );
		SetSampler( moshShader, "InfoTexture", 4 );
		SetSampler( moshShader, "CutTexture", 5 );
		moshUniforms[ U_MOSH_MAX_UV ]       = moshShader.FindUniform( "MaxUV" );
		moshUniforms[ U_MOSH_PICTURE_SIZE ] = moshShader.FindUniform( "PictureSize" );
		moshUniforms[ U_MOSH_BLOCK_SIZE ]   = moshShader.FindUniform( "BlockSize" );
		moshUniforms[ U_MOSH_BLOCK_GRID ]   = moshShader.FindUniform( "BlockGridSize" );
		moshUniforms[ U_MOSH_BLEED ]        = moshShader.FindUniform( "Bleed" );
		moshUniforms[ U_MOSH_THRESHOLD ]    = moshShader.FindUniform( "Threshold" );
		moshUniforms[ U_MOSH_HEAL ]         = moshShader.FindUniform( "HealProbability" );
		moshUniforms[ U_MOSH_SEED ]         = moshShader.FindUniform( "FrameSeed" );
		moshUniforms[ U_MOSH_IFRAME ]       = moshShader.FindUniform( "IFrame" );
		moshUniforms[ U_MOSH_SMOOTH ]       = moshShader.FindUniform( "Smooth" );
	}
	{
		ScopedShaderBinding bind( outputShader.GetGLID() );
		SetSampler( outputShader, "InputTexture", 0 );
		SetSampler( outputShader, "HistoryTexture", 1 );
		outputUniforms[ U_OUT_MAX_UV ] = outputShader.FindUniform( "MaxUV" );
		outputUniforms[ U_OUT_MIX ]    = outputShader.FindUniform( "Mix" );
	}
}

FFResult DatamoshPlugin::InitGL( const FFGLViewportStruct* vp )
{
	const std::string vert       = kGLSLVersion + LoadShaderFile( "datamosh.vert" );
	const std::string lumaFrag   = kGLSLVersion + LoadShaderFile( "datamosh_luma.frag" );
	const std::string motionFrag = kGLSLVersion + LoadShaderFile( "datamosh_motion.frag" );
	const std::string cutFrag    = kGLSLVersion + LoadShaderFile( "datamosh_cut.frag" );
	const std::string moshFrag   = kGLSLVersion + LoadShaderFile( "datamosh_mosh.frag" );
	const std::string outputFrag = kGLSLVersion + LoadShaderFile( "datamosh_output.frag" );

	{
		char buf[ 320 ];
		std::snprintf( buf, sizeof( buf ), "Datamosh: InitGL -- vert %zu, luma %zu, motion %zu, cut %zu, mosh %zu, output %zu bytes, viewport %ux%u",
		               vert.size(), lumaFrag.size(), motionFrag.size(), cutFrag.size(), moshFrag.size(), outputFrag.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !lumaShader.Compile( vert.c_str(), lumaFrag.c_str() ) ||
	    !motionShader.Compile( vert.c_str(), motionFrag.c_str() ) ||
	    !cutShader.Compile( vert.c_str(), cutFrag.c_str() ) ||
	    !moshShader.Compile( vert.c_str(), moshFrag.c_str() ) ||
	    !outputShader.Compile( vert.c_str(), outputFrag.c_str() ) )
	{
		FFGLLog::LogToHost( "Datamosh: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "Datamosh: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}
	LookUpUniforms();

	FFGLLog::LogToHost( "Datamosh: InitGL OK" );
	return CFFGLPlugin::InitGL( vp );
}

// Only called inside ProcessOpenGL, after HostState has captured the host's
// bindings.
bool DatamoshPlugin::EnsureBuffers( int width, int height )
{
	if( width == bufferWidth && height == bufferHeight && history[ 0 ] != 0 )
		return true;

	ReleaseBuffers();
	ReleaseBlocks();// the block grid depends on the picture size too
	if( width <= 0 || height <= 0 )
		return false;

	qWidth  = ( width + 3 ) / 4;
	qHeight = ( height + 3 ) / 4;
	eWidth  = ( qWidth + 1 ) / 2;
	eHeight = ( qHeight + 1 ) / 2;
	sWidth  = ( eWidth + 1 ) / 2;
	sHeight = ( eHeight + 1 ) / 2;
	for( int i = 0; i < 2; ++i )
	{
		history[ i ]  = MakeTexture( width, height, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT );
		clip[ i ]     = MakeTexture( width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE );
		moshFbo[ i ]  = MakeFramebuffer( history[ i ], clip[ i ] );
		lumaQ[ i ]    = MakeTexture( qWidth, qHeight, GL_R16F, GL_RED, GL_HALF_FLOAT );
		lumaE[ i ]    = MakeTexture( eWidth, eHeight, GL_R16F, GL_RED, GL_HALF_FLOAT );
		lumaS[ i ]    = MakeTexture( sWidth, sHeight, GL_R16F, GL_RED, GL_HALF_FLOAT );
		lumaQFbo[ i ] = MakeFramebuffer( lumaQ[ i ] );
		lumaEFbo[ i ] = MakeFramebuffer( lumaE[ i ] );
		lumaSFbo[ i ] = MakeFramebuffer( lumaS[ i ] );
	}
	cutTexture   = MakeTexture( 1, 1, GL_R16F, GL_RED, GL_HALF_FLOAT );
	cutFbo       = MakeFramebuffer( cutTexture );
	bufferWidth  = width;
	bufferHeight = height;
	needReset    = true;

	char buf[ 160 ];
	std::snprintf( buf, sizeof( buf ), "Datamosh: buffers %dx%d (motion search on %dx%d, %dx%d, %dx%d)", width, height, qWidth, qHeight, eWidth, eHeight, sWidth, sHeight );
	FFGLLog::LogToHost( buf );
	return true;
}

// Only called inside ProcessOpenGL, after HostState has captured the host's
// bindings (it clears the new field with our own FBO bound).
bool DatamoshPlugin::EnsureBlocks( int size )
{
	if( size == blockSizeInUse && field[ 0 ] != 0 )
		return true;

	ReleaseBlocks();
	blocksX        = ( bufferWidth + size - 1 ) / size;
	blocksY        = ( bufferHeight + size - 1 ) / size;
	blockSizeInUse = size;
	infoTexture    = MakeTexture( blocksX, blocksY, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT );
	for( int i = 0; i < 2; ++i )
	{
		// RGBA32F: the memory is fed back every frame; half floats step by 1/64 px
		// at 32 px and the bloom would creep.
		field[ i ]     = MakeTexture( blocksX, blocksY, GL_RGBA32F, GL_RGBA, GL_FLOAT );
		push[ i ]      = MakeTexture( blocksX, blocksY, GL_RGBA32F, GL_RGBA, GL_FLOAT );
		motionFbo[ i ] = MakeFramebuffer( field[ i ], infoTexture, push[ i ] );
		ClearFramebuffer( motionFbo[ i ], blocksX, blocksY );
	}
	currentField = 0;

	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Datamosh: block grid %dx%d of %d px", blocksX, blocksY, size );
	FFGLLog::LogToHost( buf );
	return true;
}

void DatamoshPlugin::ReleaseBuffers()
{
	glDeleteFramebuffers( 2, moshFbo );
	glDeleteFramebuffers( 2, lumaQFbo );
	glDeleteFramebuffers( 2, lumaEFbo );
	glDeleteFramebuffers( 2, lumaSFbo );
	glDeleteTextures( 2, history );
	glDeleteTextures( 2, clip );
	glDeleteTextures( 2, lumaQ );
	glDeleteTextures( 2, lumaE );
	glDeleteTextures( 2, lumaS );
	if( cutFbo != 0 )
		glDeleteFramebuffers( 1, &cutFbo );
	if( cutTexture != 0 )
		glDeleteTextures( 1, &cutTexture );
	for( int i = 0; i < 2; ++i )
		moshFbo[ i ] = lumaQFbo[ i ] = lumaEFbo[ i ] = lumaSFbo[ i ] = history[ i ] = clip[ i ] = lumaQ[ i ] = lumaE[ i ] = lumaS[ i ] = 0;
	cutFbo = cutTexture = 0;
	bufferWidth = bufferHeight = 0;
}

void DatamoshPlugin::ReleaseBlocks()
{
	glDeleteFramebuffers( 2, motionFbo );
	glDeleteTextures( 2, field );
	if( infoTexture != 0 )
		glDeleteTextures( 1, &infoTexture );
	glDeleteTextures( 2, push );
	push[ 0 ] = push[ 1 ] = 0;
	motionFbo[ 0 ] = motionFbo[ 1 ] = field[ 0 ] = field[ 1 ] = infoTexture = 0;
	blocksX = blocksY = blockSizeInUse = 0;
}

FFResult DatamoshPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );

	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Datamosh: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
		               pGL ? static_cast< int >( pGL->numInputTextures ) : -1,
		               currentViewport.width, currentViewport.height );
		FFGLLog::LogToHost( buf );
	}

	if( pGL == nullptr || pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	const FFGLTextureStruct& input  = *pGL->inputTextures[ 0 ];
	const FFGLTexCoords      maxUV  = GetMaxGLTexCoords( input );
	const int                width  = static_cast< int >( input.Width );
	const int                height = static_cast< int >( input.Height );
	if( width <= 0 || height <= 0 )
		return FF_FAIL;

	// ---- Time ----
	const double         now          = NowSeconds();
	const moshmath::Unit unit         = moshmath::UnitFromIndex( unitIndex );
	const float          safeBpm      = moshmath::SanitizeBpm( bpm );
	LogBpmOnce( unit == moshmath::Unit::Beats );
	if( moshmath::ShouldReset( lastSeconds, now ) )
		needReset = true;
	const double frameSeconds = moshmath::ClampFrameSeconds( lastSeconds, now );
	lastSeconds               = now;
	const bool phaseLive      = phaseTracker.Update( barPhase, frameSeconds );
	if( phaseLive && !loggedPhaseLive )
	{
		// Once per instance: what Arena's beat info looks like is still
		// unmeasured (plans/ROADMAP.md, the clock spike), so say when it arrives.
		loggedPhaseLive = true;
		char buf[ 160 ];
		std::snprintf( buf, sizeof( buf ), "Datamosh: Arena bar phase seen moving (%.3f, bpm %.1f) -- Refresh in beats follows the beat grid",
		               static_cast< double >( barPhase ), static_cast< double >( safeBpm ) );
		FFGLLog::LogToHost( buf );
	}
	// The clock runs every frame, Mix 0 or not, so the beat grid stays locked.
	const bool autoIFrame = refreshClock.Advance( refresh, unit, frameSeconds, safeBpm, barPhase, phaseLive );
	const bool manualIFrame = iFrameRequested;
	iFrameRequested         = false;

	// ---- Mix 0: the output is the input, so do none of the work ----
	// Only the output pass runs, as an exact copy. The history is marked stale:
	// when Mix comes back up the mosh starts from a clean I-frame instead of a
	// picture from whenever Mix went to 0.
	if( mix <= 0.0f )
	{
		needReset = true;
		ScopedShaderBinding     shaderBinding( outputShader.GetGLID() );
		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		// The unused sampler still gets a complete texture: Apple's driver
		// takes a slower path for a sampler left on texture 0.
		ScopedSamplerActivation activate1( 1 );
		Scoped2DTextureBinding  bind1( input.Handle );
		glUniform2f( outputUniforms[ U_OUT_MAX_UV ], maxUV.s, maxUV.t );
		glUniform1f( outputUniforms[ U_OUT_MIX ], 0.0f );
		quad.Draw();
		return FF_SUCCESS;
	}

	HostState host;// captured here, given back before the output pass

	if( !EnsureBuffers( width, height ) )
		return FF_FAIL;
	if( !EnsureBlocks( moshmath::BlockSizeFromParam( blockSize ) ) )
		return FF_FAIL;

	const bool reset  = needReset;
	const bool iFrame = reset || manualIFrame || autoIFrame;
	needReset         = false;
	if( iFrame )
	{
		++iFrameCount;
		refreshClock.Restart();
	}
	++frameCounter;

	const int next      = 1 - current;
	const int nextField = 1 - currentField;

	// ---- 1. Luma pyramid: 1/4, 1/8, 1/16 (this frame's slot) ----
	PROFILE_BEGIN( kPassLuma );
	{
		ScopedShaderBinding     shaderBinding( lumaShader.GetGLID() );
		ScopedSamplerActivation activate0( 0 );
		{
			BindTarget( lumaQFbo[ next ], qWidth, qHeight );
			Scoped2DTextureBinding bind0( input.Handle );
			glUniform2f( lumaUniforms[ U_LUMA_SOURCE_SIZE ], static_cast< float >( width ), static_cast< float >( height ) );
			glUniform2f( lumaUniforms[ U_LUMA_MAX_UV ], maxUV.s, maxUV.t );
			glUniform1i( lumaUniforms[ U_LUMA_FROM_INPUT ], 1 );
			glUniform1f( lumaUniforms[ U_LUMA_FACTOR ], 4.0f );
			quad.Draw();
		}
		glUniform2f( lumaUniforms[ U_LUMA_MAX_UV ], 1.0f, 1.0f );
		glUniform1i( lumaUniforms[ U_LUMA_FROM_INPUT ], 0 );
		glUniform1f( lumaUniforms[ U_LUMA_FACTOR ], 2.0f );
		{
			BindTarget( lumaEFbo[ next ], eWidth, eHeight );
			Scoped2DTextureBinding bind0( lumaQ[ next ] );
			glUniform2f( lumaUniforms[ U_LUMA_SOURCE_SIZE ], static_cast< float >( qWidth ), static_cast< float >( qHeight ) );
			quad.Draw();
		}
		{
			BindTarget( lumaSFbo[ next ], sWidth, sHeight );
			Scoped2DTextureBinding bind0( lumaE[ next ] );
			glUniform2f( lumaUniforms[ U_LUMA_SOURCE_SIZE ], static_cast< float >( eWidth ), static_cast< float >( eHeight ) );
			quad.Draw();
		}
	}
	PROFILE_END( kPassLuma );

	// ---- 2. Block motion: field (with Bloom's memory) + this frame's estimate ----
	// After a reset there is no usable last frame: this frame is compared with
	// itself, so every vector is 0, and the remembered field is dropped.
	PROFILE_BEGIN( kPassMotion );
	{
		const GLuint qPrev = reset ? lumaQ[ next ] : lumaQ[ current ];
		const GLuint ePrev = reset ? lumaE[ next ] : lumaE[ current ];
		const GLuint sPrev = reset ? lumaS[ next ] : lumaS[ current ];
		const double keep  = reset ? 0.0 : moshmath::BloomKeep( bloom / 100.0, frameSeconds );

		BindTarget( motionFbo[ nextField ], blocksX, blocksY );
		ScopedShaderBinding     shaderBinding( motionShader.GetGLID() );
		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( lumaQ[ next ] );
		ScopedSamplerActivation activate1( 1 );
		Scoped2DTextureBinding  bind1( qPrev );
		ScopedSamplerActivation activate2( 2 );
		Scoped2DTextureBinding  bind2( lumaE[ next ] );
		ScopedSamplerActivation activate3( 3 );
		Scoped2DTextureBinding  bind3( ePrev );
		ScopedSamplerActivation activate4( 4 );
		Scoped2DTextureBinding  bind4( lumaS[ next ] );
		ScopedSamplerActivation activate5( 5 );
		Scoped2DTextureBinding  bind5( sPrev );
		ScopedSamplerActivation activate6( 6 );
		Scoped2DTextureBinding  bind6( field[ currentField ] );
		ScopedSamplerActivation activate7( 7 );
		Scoped2DTextureBinding  bind7( push[ currentField ] );
		glUniform1i( motionUniforms[ U_MOTION_BLOCK_SIZE ], blockSizeInUse );
		glUniform2i( motionUniforms[ U_MOTION_Q_SIZE ], qWidth, qHeight );
		glUniform2i( motionUniforms[ U_MOTION_E_SIZE ], eWidth, eHeight );
		glUniform2i( motionUniforms[ U_MOTION_S_SIZE ], sWidth, sHeight );
		glUniform1f( motionUniforms[ U_MOTION_FRAME_SECONDS ], static_cast< float >( frameSeconds ) );
		glUniform1f( motionUniforms[ U_MOTION_AMOUNT ], amount / 100.0f );
		glUniform1i( motionUniforms[ U_MOTION_RESET ], reset ? 1 : 0 );
		glUniform1i( motionUniforms[ U_MOTION_WHOLE ], motion == 1 ? 0 : 1 );
		glUniform1f( motionUniforms[ U_MOTION_KEEP ], static_cast< float >( keep ) );
		quad.Draw();
		currentField = nextField;
	}
	PROFILE_END( kPassMotion );

	// ---- 3. Scene cut? (skipped on an I-frame, where nothing reads it) ----
	PROFILE_BEGIN( kPassCut );
	if( !iFrame )
	{
		BindTarget( cutFbo, 1, 1 );
		ScopedShaderBinding     shaderBinding( cutShader.GetGLID() );
		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( infoTexture );
		glUniform2i( cutUniforms[ U_CUT_BLOCKS ], blocksX, blocksY );
		quad.Draw();
	}
	PROFILE_END( kPassCut );

	// ---- 4. The mosh: last output pushed by the field, plus the residual ----
	PROFILE_BEGIN( kPassMosh );
	{
		const double healChance = moshmath::HealProbability( heal, unit, frameSeconds, safeBpm );

		BindTarget( moshFbo[ next ], bufferWidth, bufferHeight );
		ScopedShaderBinding     shaderBinding( moshShader.GetGLID() );
		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		ScopedSamplerActivation activate1( 1 );
		Scoped2DTextureBinding  bind1( clip[ current ] );
		ScopedSamplerActivation activate2( 2 );
		Scoped2DTextureBinding  bind2( history[ current ] );
		ScopedSamplerActivation activate3( 3 );
		Scoped2DTextureBinding  bind3( push[ currentField ] );
		ScopedSamplerActivation activate4( 4 );
		Scoped2DTextureBinding  bind4( infoTexture );
		ScopedSamplerActivation activate5( 5 );
		Scoped2DTextureBinding  bind5( cutTexture );
		glUniform2f( moshUniforms[ U_MOSH_MAX_UV ], maxUV.s, maxUV.t );
		glUniform2f( moshUniforms[ U_MOSH_PICTURE_SIZE ], static_cast< float >( width ), static_cast< float >( height ) );
		glUniform1f( moshUniforms[ U_MOSH_BLOCK_SIZE ], static_cast< float >( blockSizeInUse ) );
		glUniform2f( moshUniforms[ U_MOSH_BLOCK_GRID ], static_cast< float >( blocksX * blockSizeInUse ), static_cast< float >( blocksY * blockSizeInUse ) );
		glUniform1f( moshUniforms[ U_MOSH_BLEED ], bleed / 100.0f );
		// The top of the slider switches intra off altogether.
		glUniform1f( moshUniforms[ U_MOSH_THRESHOLD ], threshold >= kThresholdMax ? 1.0e9f : threshold );
		glUniform1f( moshUniforms[ U_MOSH_HEAL ], static_cast< float >( healChance ) );
		glUniform1i( moshUniforms[ U_MOSH_SEED ], frameCounter & 0xffff );
		glUniform1i( moshUniforms[ U_MOSH_IFRAME ], iFrame ? 1 : 0 );
		glUniform1i( moshUniforms[ U_MOSH_SMOOTH ], motion == 1 ? 1 : 0 );
		quad.Draw();
		current = next;
	}
	PROFILE_END( kPassMosh );

	// ---- 5. Output, into whatever the host has bound ----
	host.Restore();
	PROFILE_BEGIN( kPassOutput );
	{
		ScopedShaderBinding     shaderBinding( outputShader.GetGLID() );
		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		ScopedSamplerActivation activate1( 1 );
		Scoped2DTextureBinding  bind1( history[ current ] );
		glUniform2f( outputUniforms[ U_OUT_MAX_UV ], maxUV.s, maxUV.t );
		glUniform1f( outputUniforms[ U_OUT_MIX ], mix / 100.0f );
		quad.Draw();
	}
	PROFILE_END( kPassOutput );
#ifdef DATAMOSH_PROFILE
	ProfileCollect();
#endif

	if( !loggedFirstRender )
	{
		loggedFirstRender = true;
		char buf[ 400 ];
		std::snprintf( buf, sizeof( buf ),
		               "Datamosh: first render -- tex %ux%u (hw %ux%u) | refresh %.2f heal %.2f %s (bpm %.1f) amount %.0f bloom %.0f bleed %.0f threshold %.3f block %d motion %d mix %.0f",
		               input.Width, input.Height, input.HardwareWidth, input.HardwareHeight,
		               refresh, heal, moshmath::UnitLabel( unit ), safeBpm,
		               amount, bloom, bleed, threshold, blockSizeInUse, motion, mix );
		FFGLLog::LogToHost( buf );
	}

	return FF_SUCCESS;
}

#ifdef DATAMOSH_PROFILE
void DatamoshPlugin::ProfileBegin( int pass )
{
	if( !profiling )
		return;
	if( profileQueries[ pass ] == 0 )
		glGenQueries( 1, &profileQueries[ pass ] );
	glBeginQuery( GL_TIME_ELAPSED, profileQueries[ pass ] );
}

void DatamoshPlugin::ProfileEnd( int pass )
{
	if( !profiling )
		return;
	glEndQuery( GL_TIME_ELAPSED );
	profileRan[ pass ] = true;
}

void DatamoshPlugin::ProfileCollect()
{
	for( int pass = 0; pass < kPassCount; ++pass )
	{
		profileMs[ pass ] = 0.0;
		if( !profileRan[ pass ] )
			continue;
		GLuint64 ns = 0;
		glGetQueryObjectui64v( profileQueries[ pass ], GL_QUERY_RESULT, &ns );
		profileMs[ pass ]  = static_cast< double >( ns ) / 1e6;
		profileRan[ pass ] = false;
	}
}
#endif

FFResult DatamoshPlugin::DeInitGL()
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );
#ifdef DATAMOSH_PROFILE
	glDeleteQueries( kPassCount, profileQueries );
	for( GLuint& q : profileQueries )
		q = 0;
#endif
	ReleaseBuffers();
	ReleaseBlocks();
	lumaShader.FreeGLResources();
	motionShader.FreeGLResources();
	cutShader.FreeGLResources();
	moshShader.FreeGLResources();
	outputShader.FreeGLResources();
	quad.Release();
	needReset   = true;
	lastSeconds = -1.0;
	return FF_SUCCESS;
}

FFResult DatamoshPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );
	// Real units in, already inside the declared range; clamped anyway because
	// MIDI/OSC and old compositions are not trusted. Nothing here touches GL or
	// reallocates: Block Size is only stored, the grid follows on the render thread.
	switch( dwIndex )
	{
	case PT_IFRAME:
		// Arena sends 1 on press and 0 on release; only the press counts.
		if( std::isfinite( value ) && value != 0.0f )
			iFrameRequested = true;
		break;
	case PT_REFRESH:
		refresh = ClampParam( value, kRefreshMin, kRefreshMax, refresh );
		break;
	case PT_HEAL:
		heal = ClampParam( value, kHealMin, kHealMax, heal );
		break;
	case PT_UNIT:
		if( std::isfinite( value ) )
			unitIndex = std::min( std::max( RoundToInt( value ), 0 ), 2 );
		UpdateTimeDisplayNames();
		break;
	case PT_AMOUNT:
		amount = ClampParam( value, kAmountMin, kAmountMax, amount );
		break;
	case PT_BLOOM:
		bloom = ClampParam( value, kBloomMin, kBloomMax, bloom );
		break;
	case PT_BLEED:
		bleed = ClampParam( value, kBleedMin, kBleedMax, bleed );
		break;
	case PT_THRESHOLD:
		threshold = ClampParam( value, kThresholdMin, kThresholdMax, threshold );
		break;
	case PT_BLOCK_SIZE:
		blockSize = ClampParam( value, kBlockMin, kBlockMax, blockSize );
		break;
	case PT_MOTION:
		if( std::isfinite( value ) )
			motion = std::min( std::max( RoundToInt( value ), 0 ), 1 );
		break;
	case PT_MIX:
		mix = ClampParam( value, kMixMin, kMixMax, mix );
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the instance before InitGL on any
		// failing setter, silently.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "Datamosh: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult DatamoshPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Datamosh: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float DatamoshPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_IFRAME:
		return 0.0f;// a momentary button carries no state
	case PT_REFRESH:
		return refresh;
	case PT_HEAL:
		return heal;
	case PT_UNIT:
		return static_cast< float >( unitIndex );
	case PT_AMOUNT:
		return amount;
	case PT_BLOOM:
		return bloom;
	case PT_BLEED:
		return bleed;
	case PT_THRESHOLD:
		return threshold;
	case PT_BLOCK_SIZE:
		return blockSize;
	case PT_MOTION:
		return static_cast< float >( motion );
	case PT_MIX:
		return mix;
	}
	return 0.0f;
}
