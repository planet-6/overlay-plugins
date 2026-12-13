#include "DifferencePlugin.h"
#include "DiffMath.h"

#include <ffglex/FFGLScopedFBOBinding.h>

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
constexpr unsigned int PT_THRESHOLD = 0;
constexpr unsigned int PT_GAIN      = 1;
constexpr unsigned int PT_SOFTNESS  = 2;
constexpr unsigned int PT_DECAY     = 3;
constexpr unsigned int PT_UNIT      = 4;
constexpr unsigned int PT_OUTPUT    = 5;
constexpr unsigned int PT_MIX       = 6;

// Ranges are what a show actually uses, because a Resolume slider is dragged,
// not typed: a wider range only buys a coarser mouse.
constexpr float kThresholdMin = 0.0f;// fraction of full scale; video noise and
constexpr float kThresholdMax = 0.5f;// compression shimmer sit around 0.02-0.06
constexpr float kGainMin      = 1.0f;
constexpr float kGainMax      = 10.0f;
constexpr float kSoftnessMin  = 0.0f;// px of blur on the difference, before the threshold
constexpr float kSoftnessMax  = 8.0f;
constexpr float kDecayMin     = 0.0f;// 0 = only this frame's movement
constexpr float kDecayMax     = 8.0f;
constexpr float kMixMin       = 0.0f;
constexpr float kMixMax       = 100.0f;

// Mapa s shaderji. Razvojna gradnja bere izvorno mapo (DIFFERENCE_SHADER_DIR),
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
	return DIFFERENCE_SHADER_DIR;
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

// Sled v obliki, ki jo potrebuje izhod: RGBA16F za Difference, R16F za Clip in
// Mask. Enokanalna se bere kot ( r, r, r, 1 ) (preklop kanalov v teksturi):
// izhodni shader iz nje dobi isto masko max( r, g, b ) = r, prehod sledi pa
// ob menjavi v Difference sivo sled enake jakosti, brez posebnega prehoda.
GLuint MakeTrailTexture( int width, int height, bool rgb )
{
	if( rgb )
		return MakeTexture( width, height, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT );
	const GLuint           texture = MakeTexture( width, height, GL_R16F, GL_RED, GL_HALF_FLOAT );
	Scoped2DTextureBinding binding( texture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_RED );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED );
	return texture;
}

// Renders into one or two of our own textures: our FBO, our viewport, no
// blending. The host's FBO (ScopedFBOBinding RB_REVERT), viewport and blend
// state come back when it goes out of scope, so the output pass draws exactly
// where the host expects. glDrawBuffers is per-FBO state, so setting it on our
// own FBO touches nothing of the host's.
class OffscreenTarget
{
public:
	// FBO z že pripetimi cilji (in nastavljenim glDrawBuffers), pripetimi ob
	// alokaciji: na sličico nič pripenjanja in odpenjanja.
	OffscreenTarget( GLuint fixedFbo, int width, int height ) :
		fboScope( fixedFbo, ScopedFBOBinding::RB_REVERT ),
		hasSecond( false ),
		attached( false )
	{
		glGetIntegerv( GL_VIEWPORT, savedViewport );
		blendWasOn = glIsEnabled( GL_BLEND );
		if( blendWasOn )
			glDisable( GL_BLEND );
		glViewport( 0, 0, width, height );
	}
	OffscreenTarget( GLuint fbo, GLuint texture, int width, int height, GLuint second = 0 ) :
		fboScope( fbo, ScopedFBOBinding::RB_REVERT ),
		hasSecond( second != 0 ),
		attached( true )
	{
		glGetIntegerv( GL_VIEWPORT, savedViewport );
		blendWasOn = glIsEnabled( GL_BLEND );
		if( blendWasOn )
			glDisable( GL_BLEND );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0 );
		if( hasSecond )
		{
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, second, 0 );
			const GLenum both[ 2 ] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
			glDrawBuffers( 2, both );
		}
		glViewport( 0, 0, width, height );
	}
	~OffscreenTarget()
	{
		if( hasSecond )
		{
			const GLenum first = GL_COLOR_ATTACHMENT0;
			glDrawBuffers( 1, &first );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0 );
		}
		if( attached )
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0 );
		fboScope.EndScope();
		glViewport( savedViewport[ 0 ], savedViewport[ 1 ], savedViewport[ 2 ], savedViewport[ 3 ] );
		if( blendWasOn )
			glEnable( GL_BLEND );
	}

private:
	ScopedFBOBinding fboScope;
	bool             hasSecond;
	bool             attached;
	GLint            savedViewport[ 4 ] = { 0, 0, 0, 0 };
	GLboolean        blendWasOn         = GL_FALSE;
};

}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< DifferencePlugin >,
	"P6DF",                                         // Plugin unique ID (max 4 chars) -- never change it
	"P6 Overlay Diff",                                // Plugin name (max 16 chars)
	2,                                              // API major version
	1,                                              // API minor version
	1,                                              // Plugin major version
	0,                                              // Plugin minor version
	FF_EFFECT,                                      // Plugin type
	"Only what moves shows; still parts fade to black",// Description
	"Planet 6 -- github.com/planet-6"               // About
);

// A ranged parameter speaks REAL units in both directions (root CLAUDE.md of
// the Advanced Output plugins: "SetParamRange means the parameter speaks REAL
// units"). SetParamInfo clamps a FF_TYPE_STANDARD default into 0..1, so a
// default outside that window is written back afterwards -- the SDK's own
// workaround for its own clamp.
void DifferencePlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

DifferencePlugin::DifferencePlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	AddRangedParam( PT_THRESHOLD, "Threshold", threshold, kThresholdMin, kThresholdMax );
	AddRangedParam( PT_GAIN, "Gain", gain, kGainMin, kGainMax );
	AddRangedParam( PT_SOFTNESS, "Softness", softness, kSoftnessMin, kSoftnessMax );
	AddRangedParam( PT_DECAY, "Decay", decay, kDecayMin, kDecayMax );

	SetParamInfo( PT_UNIT, "Unit", FF_TYPE_OPTION, static_cast< float >( unitIndex ) );
	SetParamElements( PT_UNIT, { "Frames", "Seconds", "Beats" }, { 0.0f, 1.0f, 2.0f }, false );

	SetParamInfo( PT_OUTPUT, "Output", FF_TYPE_OPTION, static_cast< float >( output ) );
	SetParamElements( PT_OUTPUT, { "Clip", "Difference", "Mask" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_MIX, "Mix", mix, kMixMin, kMixMax );

	UpdateDecayDisplayName();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Difference: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

DifferencePlugin::~DifferencePlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Difference: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

// Toliko sličic z Unit = Beats brez SetBeatInfo, preden enkrat zapišemo, da
// teče na privzetih 120 BPM (kdaj Arena pošlje beat info, še ni izmerjeno).
static constexpr int kBpmMissingFrames = 120;

void DifferencePlugin::SetBeatInfo( float newBpm, float newBarPhase )
{
	CFFGLPlugin::SetBeatInfo( newBpm, newBarPhase );
	beatInfoSeen.store( true, std::memory_order_release );
}

// BPM brez SetBeatInfo je tiho SDK-jevih 120. Enkrat zapiše prvo vrednost od
// gostitelja (in kaj iz nje naredi SanitizeBpm), in enkrat, če je Unit = Beats
// po kBpmMissingFrames sličicah še vedno brez nje. Na sličico le par primerjav.
void DifferencePlugin::LogBpmOnce( bool beatsInUse )
{
	if( loggedBpmArrived )
		return;
	char buf[ 192 ];
	if( beatInfoSeen.load( std::memory_order_acquire ) )
	{
		loggedBpmArrived = true;
		std::snprintf( buf, sizeof( buf ), "Difference: bpm %.2f from the host (used as %.1f)",
		               static_cast< double >( bpm ), static_cast< double >( diffmath::SanitizeBpm( bpm ) ) );
		FFGLLog::LogToHost( buf );
		return;
	}
	if( beatsInUse && !loggedBpmMissing && ++beatsFramesWithoutBpm >= kBpmMissingFrames )
	{
		loggedBpmMissing = true;
		std::snprintf( buf, sizeof( buf ), "Difference: WARNING Unit is Beats but the host has sent no BPM after %d frames -- using the %.0f BPM fallback",
		               kBpmMissingFrames, static_cast< double >( diffmath::SanitizeBpm( bpm ) ) );
		FFGLLog::LogToHost( buf );
	}
}

void DifferencePlugin::SetClockForTests( std::function< double() > clock )
{
	testClock = std::move( clock );
}

double DifferencePlugin::NowSeconds() const
{
	if( testClock )
		return testClock();
	static const auto origin = std::chrono::steady_clock::now();
	return std::chrono::duration< double >( std::chrono::steady_clock::now() - origin ).count();
}

// The label says what the number means, like Delayer's "Delay (beats)".
// SetParamDisplayName only flags a pending host event, so it is safe from a
// setter on the host's input thread.
void DifferencePlugin::UpdateDecayDisplayName()
{
	SetParamDisplayName( PT_DECAY, std::string( "Decay (" ) + diffmath::UnitLabel( diffmath::UnitFromIndex( unitIndex ) ) + ")", true );
}

FFResult DifferencePlugin::InitGL( const FFGLViewportStruct* vp )
{
	const std::string vert = kGLSLVersion + LoadShaderFile( "difference.vert" );
	const std::string accumSource = LoadShaderFile( "difference_accum.frag" );
	const std::string accumFrag   = kGLSLVersion + accumSource;
	const std::string accumSingleFrag = std::string( kGLSLVersion ) + "#define SINGLE_CHANNEL\n" + accumSource;
	const std::string copyFrag   = kGLSLVersion + LoadShaderFile( "difference_copy.frag" );
	const std::string outputFrag = kGLSLVersion + LoadShaderFile( "difference_output.frag" );

	{
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Difference: InitGL -- vert %zu, accum %zu, copy %zu, output %zu bytes, viewport %ux%u",
		               vert.size(), accumFrag.size(), copyFrag.size(), outputFrag.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !accumShader.Compile( vert.c_str(), accumFrag.c_str() ) ||
	    !accumSingleShader.Compile( vert.c_str(), accumSingleFrag.c_str() ) ||
	    !copyShader.Compile( vert.c_str(), copyFrag.c_str() ) ||
	    !outputShader.Compile( vert.c_str(), outputFrag.c_str() ) )
	{
		FFGLLog::LogToHost( "Difference: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "Difference: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}
	glGenFramebuffers( 1, &fbo );

	// Constant uniforms (sampler units) are set once; the rest only have their
	// locations cached. ScopedShaderBinding because glUniform needs the program bound.
	// Obe različici prehoda sledi imata ista imena uniform.
	for( int single = 0; single < 2; ++single )
	{
		FFGLShader&     shader = single ? accumSingleShader : accumShader;
		AccumLocations& loc    = single ? accumSingleLoc : accumLoc;
		ScopedShaderBinding bind( shader.GetGLID() );
		shader.Set( "InputTexture", 0 );
		shader.Set( "PreviousTexture", 1 );
		shader.Set( "TrailTexture", 2 );
		loc.maxUV     = shader.FindUniform( "MaxUV" );
		loc.texelSize = shader.FindUniform( "TexelSize" );
		loc.threshold = shader.FindUniform( "Threshold" );
		loc.gain      = shader.FindUniform( "Gain" );
		loc.softness  = shader.FindUniform( "Softness" );
		loc.keep      = shader.FindUniform( "Keep" );
	}
	{
		ScopedShaderBinding bind( copyShader.GetGLID() );
		copyShader.Set( "InputTexture", 0 );
		copyLoc.maxUV = copyShader.FindUniform( "MaxUV" );
	}
	{
		ScopedShaderBinding bind( outputShader.GetGLID() );
		outputShader.Set( "InputTexture", 0 );
		outputShader.Set( "TrailTexture", 1 );
		outputLoc.maxUV      = outputShader.FindUniform( "MaxUV" );
		outputLoc.outputMode = outputShader.FindUniform( "OutputMode" );
		outputLoc.mix        = outputShader.FindUniform( "Mix" );
	}

	FFGLLog::LogToHost( "Difference: InitGL OK" );
	return CFFGLPlugin::InitGL( vp );
}

bool DifferencePlugin::EnsureBuffers( int width, int height, bool rgbTrail )
{
	if( width == bufferWidth && height == bufferHeight && previous[ 0 ] != 0 )
	{
		if( rgbTrail == trailIsRgb )
			switchFailed = false;// izhod je spet v obliki, ki jo sled ima
		else if( !switchFailed || switchFailedWantRgb != rgbTrail )
			SwitchTrailFormat( rgbTrail );
		return true;
	}

	ReleaseBuffers();
	switchFailed = false;
	if( width <= 0 || height <= 0 )
		return false;

	previous[ 0 ] = MakeTexture( width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE );
	previous[ 1 ] = MakeTexture( width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE );
	trail[ 0 ]    = MakeTrailTexture( width, height, rgbTrail );
	trail[ 1 ]    = MakeTrailTexture( width, height, rgbTrail );
	trailIsRgb    = rgbTrail;
	bufferWidth  = width;
	bufferHeight = height;
	needReset    = true;

	// Vsak ping-pong cilj prehoda sledi ima svoj FBO z obema izhodoma,
	// pripetima enkrat tukaj (in ob menjavi oblike sledi).
	glGenFramebuffers( 2, trailFbo );
	AttachTrails( true );

	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Difference: buffers %dx%d", width, height );
	FFGLLog::LogToHost( buf );
	return true;
}

// Izhod je preklopil med Difference in Clip/Mask: nova sled v potrebni obliki.
// Stara ostane do konca te sličice (retiredTrail[]), ker jo prehod sledi
// prebere še enkrat in tako prenese: iz barvne v enokanalno točno (max treh
// kanalov, isti biti, kot bi jih dala barvna sled), iz enokanalne v barvno kot
// sivo enake jakosti. Tako se sled ob menjavi nadaljuje, namesto da bi
// izginila. Le ob menjavi izhoda, nikoli na sličico.
//
// Če nova sled ne dobi pomnilnika (FBO z njo ni popoln), ostane stara oblika
// in z njo stara sled: izhod je pravilen (Difference iz enokanalne sledi
// pokaže sivo, Clip in Mask iz barvne točno), nikoli smeti. Glasno enkrat.
void DifferencePlugin::SwitchTrailFormat( bool rgbTrail )
{
	ReleaseRetiredTrails();
	const int    width    = failTrailAllocationForTests ? 0 : bufferWidth;
	const GLuint old[ 2 ] = { trail[ 0 ], trail[ 1 ] };
	for( int i = 0; i < 2; ++i )
		trail[ i ] = MakeTrailTexture( width, bufferHeight, rgbTrail );
	if( !AttachTrails( false ) )
	{
		glDeleteTextures( 2, trail );
		trail[ 0 ] = old[ 0 ];
		trail[ 1 ] = old[ 1 ];
		AttachTrails( true );
		switchFailed        = true;
		switchFailedWantRgb = rgbTrail;
		if( !loggedSwitchFailed )
		{
			loggedSwitchFailed = true;
			char buf[ 200 ];
			std::snprintf( buf, sizeof( buf ), "Difference: WARNING could not allocate the %s trail (%dx%d) -- keeping the %s trail; retried only when Output or size changes",
			               rgbTrail ? "colour" : "single-channel", bufferWidth, bufferHeight, rgbTrail ? "single-channel" : "colour" );
			FFGLLog::LogToHost( buf );
		}
		return;
	}
	retiredTrail[ 0 ] = old[ 0 ];
	retiredTrail[ 1 ] = old[ 1 ];
	trailIsRgb        = rgbTrail;
}

// trail[ i ] in previous[ i ] na FBO i. Enkraten pregled ob (re)alokaciji ali
// menjavi oblike, nikoli na sličico: nepopoln FBO bi tiho risal nikamor.
// Vrne, ali sta oba popolna.
bool DifferencePlugin::AttachTrails( bool warnIfIncomplete )
{
	bool complete = true;
	for( int i = 0; i < 2; ++i )
	{
		ScopedFBOBinding bind( trailFbo[ i ], ScopedFBOBinding::RB_REVERT );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, trail[ i ], 0 );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, previous[ i ], 0 );
		const GLenum both[ 2 ] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
		glDrawBuffers( 2, both );
		const GLenum status = glCheckFramebufferStatus( GL_FRAMEBUFFER );
		complete            = complete && status == GL_FRAMEBUFFER_COMPLETE;
		if( status != GL_FRAMEBUFFER_COMPLETE && warnIfIncomplete )
		{
			char warn[ 128 ];
			std::snprintf( warn, sizeof( warn ), "Difference: WARNING trail framebuffer incomplete (status 0x%04x)", static_cast< unsigned >( status ) );
			FFGLLog::LogToHost( warn );
		}
	}
	return complete;
}

void DifferencePlugin::ReleaseRetiredTrails()
{
	if( retiredTrail[ 0 ] != 0 || retiredTrail[ 1 ] != 0 )
		glDeleteTextures( 2, retiredTrail );
	retiredTrail[ 0 ] = 0;
	retiredTrail[ 1 ] = 0;
}

void DifferencePlugin::ReleaseBuffers()
{
	if( trailFbo[ 0 ] != 0 )
		glDeleteFramebuffers( 2, trailFbo );
	trailFbo[ 0 ] = 0;
	trailFbo[ 1 ] = 0;
	ReleaseRetiredTrails();
	glDeleteTextures( 2, previous );
	glDeleteTextures( 2, trail );
	previous[ 0 ] = 0;
	previous[ 1 ] = 0;
	trail[ 0 ]   = 0;
	trail[ 1 ]   = 0;
	bufferWidth  = 0;
	bufferHeight = 0;
}

void DifferencePlugin::ClearTrails()
{
	GLfloat savedClear[ 4 ] = { 0, 0, 0, 0 };
	glGetFloatv( GL_COLOR_CLEAR_VALUE, savedClear );
	glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
	for( GLuint texture : trail )
	{
		OffscreenTarget target( fbo, texture, bufferWidth, bufferHeight );
		glClear( GL_COLOR_BUFFER_BIT );
	}
	glClearColor( savedClear[ 0 ], savedClear[ 1 ], savedClear[ 2 ], savedClear[ 3 ] );
}

FFResult DifferencePlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Difference: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
		               pGL ? static_cast< int >( pGL->numInputTextures ) : -1,
		               currentViewport.width, currentViewport.height );
		FFGLLog::LogToHost( buf );
	}

	if( pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	const FFGLTextureStruct& input = *pGL->inputTextures[ 0 ];
	const FFGLTexCoords      maxUV = GetMaxGLTexCoords( input );
	const int                width  = static_cast< int >( input.Width );
	const int                height = static_cast< int >( input.Height );
	// Izhod preberemo enkrat: setter teče na drugi niti, sled in izhodni
	// prehod pa morata to sličico uporabiti isto obliko.
	const int outputMode = output;
	if( !EnsureBuffers( width, height, outputMode == 1 ) )
		return FF_FAIL;

	// ---- Time ----
	const double now = NowSeconds();
	if( diffmath::ShouldReset( lastSeconds, now ) )
		needReset = true;
	const double frameSeconds = diffmath::ClampFrameSeconds( lastSeconds, now );
	lastSeconds               = now;
	const double keep         = diffmath::DecayFactor( decay, diffmath::UnitFromIndex( unitIndex ), frameSeconds, bpm );
	LogBpmOnce( diffmath::UnitFromIndex( unitIndex ) == diffmath::Unit::Beats );

	// ---- Mix 0: the output is the input, so do none of the work ----
	// Only the output pass runs (with Mix 0 it is a straight copy). The history
	// is marked stale, so when Mix comes back up the trail starts clean instead
	// of differencing against a frame from whenever Mix went to 0.
	const bool bypass = mix <= 0.0f;
	if( bypass )
		needReset = true;

	// Po ponastavitvi (ali pri Mix 0) se stara sled ne bere: ClearTrails pobriše
	// novo. Staro obliko po menjavi izhoda zato spustimo takoj.
	if( needReset )
		ReleaseRetiredTrails();

	// ---- After a gap or a resize: this frame becomes "previous", no trail ----
	if( needReset && !bypass )
	{
		needReset = false;
		ClearTrails();
		OffscreenTarget         target( fbo, previous[ current ], bufferWidth, bufferHeight );
		ScopedShaderBinding     shaderBinding( copyShader.GetGLID() );
		ScopedSamplerActivation activateSampler( 0 );
		Scoped2DTextureBinding  textureBinding( input.Handle );
		glUniform2f( copyLoc.maxUV, maxUV.s, maxUV.t );
		quad.Draw();
	}

	// ---- 1. Difference against the previous frame, folded into the trail ----
	// One pass, two outputs: the new trail, and this frame copied as the next
	// frame's "previous". Both are ping-ponged, so nothing is read and written
	// at once. This used to be a separate copy pass -- a whole extra full-frame
	// read and write for nothing.
	const int next = 1 - current;
	if( !bypass )
	{
		// Brez glClear pred prehodom: prehod sicer prepiše vsak piksel obeh
		// ciljev, a brisanje na tem GPU ni pohitrilo ničesar (wall time,
		// 2026-12-13).
		OffscreenTarget target( trailFbo[ next ], bufferWidth, bufferHeight );
		// Barvna sled za Difference, le najmočnejši kanal za Clip in Mask.
		const FFGLShader&     shader = trailIsRgb ? accumShader : accumSingleShader;
		const AccumLocations& loc    = trailIsRgb ? accumLoc : accumSingleLoc;
		ScopedShaderBinding   shaderBinding( shader.GetGLID() );

		// Prva sličica po menjavi izhoda bere sled še v stari obliki.
		const GLuint lastTrail = retiredTrail[ current ] != 0 ? retiredTrail[ current ] : trail[ current ];
		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		ScopedSamplerActivation activate1( 1 );
		Scoped2DTextureBinding  bind1( previous[ current ] );
		ScopedSamplerActivation activate2( 2 );
		Scoped2DTextureBinding  bind2( lastTrail );

		glUniform2f( loc.maxUV, maxUV.s, maxUV.t );
		glUniform2f( loc.texelSize, 1.0f / static_cast< float >( bufferWidth ), 1.0f / static_cast< float >( bufferHeight ) );
		glUniform1f( loc.threshold, threshold );
		glUniform1f( loc.gain, gain );
		glUniform1f( loc.softness, softness );
		glUniform1f( loc.keep, static_cast< float >( keep ) );
		quad.Draw();
		current = next;
	}
	// Stara oblika je prenesena (ali ni bila potrebna): spustimo jo.
	ReleaseRetiredTrails();

	// ---- 2. Output, into whatever the host has bound ----
	if( bypass )
	{
		// Mix 0: izhodni shader bi vrnil mix( vhod, ..., 0 ) = vhod, a pri tem
		// prebral še celo RGBA16F sled (8 bajtov na piksel, pri 4K ~0.5 ms).
		// Kopija vhoda da iste bajte brez tega branja.
		ScopedShaderBinding     shaderBinding( copyShader.GetGLID() );
		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		glUniform2f( copyLoc.maxUV, maxUV.s, maxUV.t );
		quad.Draw();
	}
	else
	{
		ScopedShaderBinding shaderBinding( outputShader.GetGLID() );

		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		ScopedSamplerActivation activate1( 1 );
		Scoped2DTextureBinding  bind1( trail[ current ] );

		glUniform2f( outputLoc.maxUV, maxUV.s, maxUV.t );
		glUniform1i( outputLoc.outputMode, outputMode );
		glUniform1f( outputLoc.mix, mix / 100.0f );
		quad.Draw();
	}

	if( !loggedFirstRender )
	{
		loggedFirstRender = true;
		char buf[ 320 ];
		std::snprintf( buf, sizeof( buf ),
		               "Difference: first render -- tex %ux%u (hw %ux%u) | threshold %.3f gain %.2f softness %.1f decay %.2f %s (keep %.4f, bpm %.1f) output %d mix %.0f",
		               input.Width, input.Height, input.HardwareWidth, input.HardwareHeight,
		               threshold, gain, softness, decay, diffmath::UnitLabel( diffmath::UnitFromIndex( unitIndex ) ),
		               keep, diffmath::SanitizeBpm( bpm ), outputMode, mix );
		FFGLLog::LogToHost( buf );
	}

	return FF_SUCCESS;
}

FFResult DifferencePlugin::DeInitGL()
{
	ReleaseBuffers();
	if( fbo != 0 )
		glDeleteFramebuffers( 1, &fbo );
	fbo = 0;
	accumShader.FreeGLResources();
	accumSingleShader.FreeGLResources();
	copyShader.FreeGLResources();
	outputShader.FreeGLResources();
	quad.Release();
	needReset   = true;
	lastSeconds = -1.0;
	return FF_SUCCESS;
}

FFResult DifferencePlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	// Real units in, already inside the declared range; clamped anyway because
	// MIDI/OSC and old compositions are not trusted.
	switch( dwIndex )
	{
	case PT_THRESHOLD:
		threshold = std::min( std::max( value, kThresholdMin ), kThresholdMax );
		break;
	case PT_GAIN:
		gain = std::min( std::max( value, kGainMin ), kGainMax );
		break;
	case PT_SOFTNESS:
		softness = std::min( std::max( value, kSoftnessMin ), kSoftnessMax );
		break;
	case PT_DECAY:
		decay = std::min( std::max( value, kDecayMin ), kDecayMax );
		break;
	case PT_UNIT:
		unitIndex = std::min( std::max( RoundToInt( value ), 0 ), 2 );
		UpdateDecayDisplayName();
		break;
	case PT_OUTPUT:
		output = std::min( std::max( RoundToInt( value ), 0 ), 2 );
		break;
	case PT_MIX:
		mix = std::min( std::max( value, kMixMin ), kMixMax );
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the instance before InitGL on any
		// failing setter, silently.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "Difference: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult DifferencePlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Difference: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float DifferencePlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_THRESHOLD:
		return threshold;
	case PT_GAIN:
		return gain;
	case PT_SOFTNESS:
		return softness;
	case PT_DECAY:
		return decay;
	case PT_UNIT:
		return static_cast< float >( unitIndex );
	case PT_OUTPUT:
		return static_cast< float >( output );
	case PT_MIX:
		return mix;
	}
	return 0.0f;
}
