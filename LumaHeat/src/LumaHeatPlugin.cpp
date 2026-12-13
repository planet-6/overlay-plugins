#include "LumaHeatPlugin.h"
#include "HeatMath.h"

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

// Per-pass GPU timing for tools/test_lumaheat.cpp only. The Release bundle is
// built without LUMAHEAT_PROFILE, so this compiles to nothing there: no timer
// queries and no hook check on the render path.
#ifdef LUMAHEAT_PROFILE
#define PROFILE_PASS( pass, begin ) \
	if( profileHook )              \
	profileHook( pass, begin )
#else
#define PROFILE_PASS( pass, begin )
#endif

namespace
{
// Panel order = index order (root CLAUDE.md of the slice plugins: "append,
// don't insert"). This list is append-only from its first release, and so is
// the Palette option list (heatmath::Palette).
constexpr unsigned int PT_PALETTE = 0;
constexpr unsigned int PT_LOW     = 1;
constexpr unsigned int PT_HIGH    = 2;
constexpr unsigned int PT_GAMMA   = 3;
constexpr unsigned int PT_BLUR    = 4;
constexpr unsigned int PT_NOISE   = 5;
constexpr unsigned int PT_MOTION  = 6;
constexpr unsigned int PT_DECAY   = 7;
constexpr unsigned int PT_UNIT    = 8;
constexpr unsigned int PT_MIX     = 9;

// Ranges are what a show actually uses, because a Resolume slider is dragged,
// not typed: a wider range only buys a coarser mouse.
constexpr float kLevelMin  = 0.0f;// luminance, 0..1 of full scale
constexpr float kLevelMax  = 1.0f;
constexpr float kGammaMin  = 0.25f;// 1 sits exactly in the middle of the travel,
constexpr float kGammaMax  = 1.75f;// so the neutral point is where the hand expects it
constexpr float kBlurMin   = 0.0f; // px radius; a 320x240 sensor blown up to 1080p is
constexpr float kBlurMax   = 32.0f;// ~4 px soft, 32 is "seen through fog"
constexpr float kNoiseMin  = 0.0f; // %
constexpr float kNoiseMax  = 100.0f;
constexpr float kMotionMin = 0.0f; // %: 100 = a moving part runs to the top of the palette
constexpr float kMotionMax = 100.0f;
constexpr float kDecayMin  = 0.0f; // 0 = only this frame's movement
constexpr float kDecayMax  = 8.0f;
constexpr float kMixMin    = 0.0f;
constexpr float kMixMax    = 100.0f;

// From this Blur on, the luminance work (blur, previous frame, motion heat)
// runs at half resolution. A thermal sensor is low-resolution anyway, the
// blur hides the difference, and it is what keeps the effect well under 1 ms
// at 1080p: the 13-tap blur at full resolution alone cost ~0.45 ms (measured
// on an M3 Pro, tools/test_lumaheat.cpp). Below it everything is full
// resolution, so Blur 0 is pixel-sharp.
constexpr float kHalfResBlur = 1.5f;

// Noise 100 % moves the heat by up to +-kNoiseAmplitude of the palette: enough
// to look like an uncooled sensor at its worst, not enough to drown the picture.
constexpr float kNoiseAmplitude = 0.15f;

// Motion: a change in (blurred) luminance below kMotionThreshold is shimmer,
// above it heat rises kMotionGain times as fast, so a change of ~0.2 of full
// scale already counts as full movement. Fixed on purpose: Difference exposes
// these; here the Motion amount is the one control a show needs.
constexpr float kMotionThreshold = 0.02f;
constexpr float kMotionGain      = 6.0f;

// Mapa s shaderji. Razvojna gradnja bere izvorno mapo (LUMAHEAT_SHADER_DIR),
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
	return LUMAHEAT_SHADER_DIR;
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
	// NaN from a broken OSC message becomes lo rather than poisoning a shader.
	if( !std::isfinite( value ) )
		return lo;
	return std::min( std::max( value, lo ), hi );
}

GLuint MakeTexture( int width, int height, GLint internalFormat, GLenum format, GLenum type, const void* pixels = nullptr )
{
	GLuint texture = 0;
	glGenTextures( 1, &texture );
	Scoped2DTextureBinding binding( texture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, internalFormat, width, height, 0, format, type, pixels );
	return texture;
}

// Uploads the palette texture with a known unpack state. A host may leave a
// pixel-unpack buffer bound or a row length set; glTexImage2D would then read
// from that buffer / with that stride instead of our pointer.
GLuint MakePaletteTexture()
{
	const std::vector< std::uint8_t > texels = heatmath::BuildPaletteTexture();

	GLint savedPbo = 0, savedAlignment = 4, savedRowLength = 0;
	glGetIntegerv( GL_PIXEL_UNPACK_BUFFER_BINDING, &savedPbo );
	glGetIntegerv( GL_UNPACK_ALIGNMENT, &savedAlignment );
	glGetIntegerv( GL_UNPACK_ROW_LENGTH, &savedRowLength );
	glBindBuffer( GL_PIXEL_UNPACK_BUFFER, 0 );
	glPixelStorei( GL_UNPACK_ALIGNMENT, 4 );
	glPixelStorei( GL_UNPACK_ROW_LENGTH, 0 );

	const GLuint texture = MakeTexture( heatmath::kPaletteWidth, heatmath::PaletteCount(), GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, texels.data() );

	glBindBuffer( GL_PIXEL_UNPACK_BUFFER, static_cast< GLuint >( savedPbo ) );
	glPixelStorei( GL_UNPACK_ALIGNMENT, savedAlignment );
	glPixelStorei( GL_UNPACK_ROW_LENGTH, savedRowLength );
	return texture;
}

// The host's render state, captured once per frame and given back once,
// right before the output pass draws into the host's FBO. Our own passes
// render into our own FBOs at the working resolution with blending off. (The
// first version saved and restored all of this around every pass, Difference's
// OffscreenTarget; once per frame is enough, as nothing in between is the
// host's.)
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

// A framebuffer with `texture` as its only colour attachment. The current
// binding is put back, so this is safe outside a frame as well.
GLuint MakeFramebuffer( GLuint texture )
{
	GLint previous = 0;
	glGetIntegerv( GL_FRAMEBUFFER_BINDING, &previous );
	GLuint framebuffer = 0;
	glGenFramebuffers( 1, &framebuffer );
	glBindFramebuffer( GL_FRAMEBUFFER, framebuffer );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0 );
	// Enkraten pregled ob (re)alokaciji, nikoli na sličico: nepopoln FBO bi
	// sicer tiho risal nikamor.
	const GLenum status = glCheckFramebufferStatus( GL_FRAMEBUFFER );
	if( status != GL_FRAMEBUFFER_COMPLETE )
	{
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "LumaHeat: WARNING framebuffer incomplete after allocation (status 0x%04x)", static_cast< unsigned >( status ) );
		FFGLLog::LogToHost( buf );
	}
	glBindFramebuffer( GL_FRAMEBUFFER, static_cast< GLuint >( previous ) );
	return framebuffer;
}

void SetSampler( const ffglex::FFGLShader& shader, const char* name, int unit )
{
	glUniform1i( shader.FindUniform( name ), unit );
}

}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< LumaHeatPlugin >,
	"P6LH",                                     // Plugin unique ID (max 4 chars) -- never change it
	"P6 Overlay Heat",                             // Plugin name (max 16 chars)
	2,                                          // API major version
	1,                                          // API minor version
	1,                                          // Plugin major version
	0,                                          // Plugin minor version
	FF_EFFECT,                                  // Plugin type
	"Thermal-camera look: a FLIR palette by brightness",// Description
	"Planet 6 -- github.com/planet-6"           // About
);

// A ranged parameter speaks REAL units in both directions (root CLAUDE.md of
// the Advanced Output plugins: "SetParamRange means the parameter speaks REAL
// units"). SetParamInfo clamps a FF_TYPE_STANDARD default into 0..1, so a
// default outside that window is written back afterwards -- the SDK's own
// workaround for its own clamp.
void LumaHeatPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

LumaHeatPlugin::LumaHeatPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	{
		std::vector< std::string > names;
		std::vector< float >       values;
		for( int i = 0; i < heatmath::PaletteCount(); ++i )
		{
			names.push_back( heatmath::PaletteName( i ) );
			values.push_back( static_cast< float >( i ) );
		}
		SetParamInfo( PT_PALETTE, "Palette", FF_TYPE_OPTION, static_cast< float >( palette ) );
		SetParamElements( PT_PALETTE, names, values, false );
	}

	AddRangedParam( PT_LOW, "Low", low, kLevelMin, kLevelMax );
	AddRangedParam( PT_HIGH, "High", high, kLevelMin, kLevelMax );
	AddRangedParam( PT_GAMMA, "Gamma", gamma, kGammaMin, kGammaMax );
	AddRangedParam( PT_BLUR, "Blur", blur, kBlurMin, kBlurMax );
	AddRangedParam( PT_NOISE, "Noise", noise, kNoiseMin, kNoiseMax );
	AddRangedParam( PT_MOTION, "Motion", motion, kMotionMin, kMotionMax );
	AddRangedParam( PT_DECAY, "Heat Decay", decay, kDecayMin, kDecayMax );

	SetParamInfo( PT_UNIT, "Unit", FF_TYPE_OPTION, static_cast< float >( unitIndex ) );
	SetParamElements( PT_UNIT, { "Frames", "Seconds", "Beats" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_MIX, "Mix", mix, kMixMin, kMixMax );

	UpdateDecayDisplayName();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "LumaHeat: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

LumaHeatPlugin::~LumaHeatPlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "LumaHeat: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

// Toliko sličic z Unit = Beats brez SetBeatInfo, preden enkrat zapišemo, da
// teče na privzetih 120 BPM (kdaj Arena pošlje beat info, še ni izmerjeno).
static constexpr int kBpmMissingFrames = 120;

void LumaHeatPlugin::SetBeatInfo( float newBpm, float newBarPhase )
{
	CFFGLPlugin::SetBeatInfo( newBpm, newBarPhase );
	beatInfoSeen.store( true, std::memory_order_release );
}

// BPM brez SetBeatInfo je tiho SDK-jevih 120. Enkrat zapiše prvo vrednost od
// gostitelja (in kaj iz nje naredi SanitizeBpm), in enkrat, če je Unit = Beats
// po kBpmMissingFrames sličicah še vedno brez nje. Na sličico le par primerjav.
void LumaHeatPlugin::LogBpmOnce( bool beatsInUse )
{
	if( loggedBpmArrived )
		return;
	char buf[ 192 ];
	if( beatInfoSeen.load( std::memory_order_acquire ) )
	{
		loggedBpmArrived = true;
		std::snprintf( buf, sizeof( buf ), "LumaHeat: bpm %.2f from the host (used as %.1f)",
		               static_cast< double >( bpm ), static_cast< double >( heatmath::SanitizeBpm( bpm ) ) );
		FFGLLog::LogToHost( buf );
		return;
	}
	if( beatsInUse && !loggedBpmMissing && ++beatsFramesWithoutBpm >= kBpmMissingFrames )
	{
		loggedBpmMissing = true;
		std::snprintf( buf, sizeof( buf ), "LumaHeat: WARNING Unit is Beats but the host has sent no BPM after %d frames -- using the %.0f BPM fallback",
		               kBpmMissingFrames, static_cast< double >( heatmath::SanitizeBpm( bpm ) ) );
		FFGLLog::LogToHost( buf );
	}
}

void LumaHeatPlugin::SetClockForTests( std::function< double() > clock )
{
	testClock = std::move( clock );
}

double LumaHeatPlugin::NowSeconds() const
{
	if( testClock )
		return testClock();
	static const auto origin = std::chrono::steady_clock::now();
	return std::chrono::duration< double >( std::chrono::steady_clock::now() - origin ).count();
}

// The label says what the number means, like Delayer's "Delay (beats)".
// SetParamDisplayName only flags a pending host event, so it is safe from a
// setter on the host's input thread.
void LumaHeatPlugin::UpdateDecayDisplayName()
{
	SetParamDisplayName( PT_DECAY, std::string( "Heat Decay (" ) + heatmath::UnitLabel( heatmath::UnitFromIndex( unitIndex ) ) + ")", true );
}

FFResult LumaHeatPlugin::InitGL( const FFGLViewportStruct* vp )
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );

	const std::string vert       = kGLSLVersion + LoadShaderFile( "lumaheat.vert" );
	const std::string blurFrag   = kGLSLVersion + LoadShaderFile( "lumaheat_blur.frag" );
	const std::string motionFrag = kGLSLVersion + LoadShaderFile( "lumaheat_motion.frag" );
	const std::string outputFrag = kGLSLVersion + LoadShaderFile( "lumaheat_output.frag" );
	const std::string copyFrag   = kGLSLVersion + LoadShaderFile( "lumaheat_copy.frag" );

	{
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "LumaHeat: InitGL -- vert %zu, blur %zu, motion %zu, output %zu bytes, viewport %ux%u, %d palettes",
		               vert.size(), blurFrag.size(), motionFrag.size(), outputFrag.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u, heatmath::PaletteCount() );
		FFGLLog::LogToHost( buf );
	}

	if( !blurShader.Compile( vert.c_str(), blurFrag.c_str() ) ||
	    !motionShader.Compile( vert.c_str(), motionFrag.c_str() ) ||
	    !outputShader.Compile( vert.c_str(), outputFrag.c_str() ) ||
	    !copyShader.Compile( vert.c_str(), copyFrag.c_str() ) )
	{
		FFGLLog::LogToHost( "LumaHeat: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "LumaHeat: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}
	paletteTexture = MakePaletteTexture();

	blurUniforms.fromInput   = blurShader.FindUniform( "FromInput" );
	blurUniforms.maxUV       = blurShader.FindUniform( "MaxUV" );
	blurUniforms.pixelSize   = blurShader.FindUniform( "PixelSize" );
	blurUniforms.clampTexel  = blurShader.FindUniform( "ClampTexel" );
	blurUniforms.direction   = blurShader.FindUniform( "Direction" );
	blurUniforms.radius      = blurShader.FindUniform( "Radius" );
	blurUniforms.tapsPerSide = blurShader.FindUniform( "TapsPerSide" );

	motionUniforms.threshold = motionShader.FindUniform( "Threshold" );
	motionUniforms.gain      = motionShader.FindUniform( "Gain" );
	motionUniforms.keep      = motionShader.FindUniform( "Keep" );

	outputUniforms.maxUV         = outputShader.FindUniform( "MaxUV" );
	outputUniforms.pictureSize   = outputShader.FindUniform( "PictureSize" );
	outputUniforms.paletteRow    = outputShader.FindUniform( "PaletteRow" );
	outputUniforms.paletteWidth  = outputShader.FindUniform( "PaletteWidth" );
	outputUniforms.low           = outputShader.FindUniform( "Low" );
	outputUniforms.high          = outputShader.FindUniform( "High" );
	outputUniforms.gamma         = outputShader.FindUniform( "Gamma" );
	outputUniforms.minLevelSpan  = outputShader.FindUniform( "MinLevelSpan" );
	outputUniforms.motionAmount  = outputShader.FindUniform( "MotionAmount" );
	outputUniforms.noiseAmount   = outputShader.FindUniform( "NoiseAmount" );
	outputUniforms.noiseCell     = outputShader.FindUniform( "NoiseCell" );
	outputUniforms.seed          = outputShader.FindUniform( "Seed" );
	outputUniforms.mix           = outputShader.FindUniform( "Mix" );
	outputUniforms.lumaFromInput = outputShader.FindUniform( "LumaFromInput" );

	// Sampler units are fixed per program: set once.
	{
		ScopedShaderBinding bind( blurShader.GetGLID() );
		SetSampler( blurShader, "SourceTexture", 0 );
	}
	{
		ScopedShaderBinding bind( motionShader.GetGLID() );
		SetSampler( motionShader, "LumaTexture", 0 );
		SetSampler( motionShader, "PreviousLumaTexture", 1 );
		SetSampler( motionShader, "TrailTexture", 2 );
		glUniform1f( motionUniforms.threshold, kMotionThreshold );
		glUniform1f( motionUniforms.gain, kMotionGain );
	}
	{
		ScopedShaderBinding bind( outputShader.GetGLID() );
		SetSampler( outputShader, "InputTexture", 0 );
		SetSampler( outputShader, "LumaTexture", 1 );
		SetSampler( outputShader, "TrailTexture", 2 );
		SetSampler( outputShader, "PaletteTexture", 3 );
		glUniform1f( outputUniforms.paletteWidth, static_cast< float >( heatmath::kPaletteWidth ) );
		glUniform1f( outputUniforms.minLevelSpan, heatmath::kMinLevelSpan );
	}
	{
		ScopedShaderBinding bind( copyShader.GetGLID() );
		SetSampler( copyShader, "InputTexture", 0 );
		copyMaxUV = copyShader.FindUniform( "MaxUV" );
	}

	FFGLLog::LogToHost( "LumaHeat: InitGL OK" );
	return CFFGLPlugin::InitGL( vp );
}

bool LumaHeatPlugin::EnsureBuffers( int width, int height )
{
	if( width == bufferWidth && height == bufferHeight && blurH != 0 )
		return true;

	ReleaseBuffers();
	if( width <= 0 || height <= 0 )
		return false;

	// Half floats: an 8-bit luminance would band in the blur and the levels
	// stretch, and an 8-bit trail never reaches zero (x * keep rounds back to x).
	blurH           = MakeTexture( width, height, GL_RG16F, GL_RG, GL_HALF_FLOAT );
	lumaFrames[ 0 ] = MakeTexture( width, height, GL_RG16F, GL_RG, GL_HALF_FLOAT );
	lumaFrames[ 1 ] = MakeTexture( width, height, GL_RG16F, GL_RG, GL_HALF_FLOAT );
	fboBlurH        = MakeFramebuffer( blurH );
	for( int i = 0; i < 2; ++i )
		fboLuma[ i ] = MakeFramebuffer( lumaFrames[ i ] );
	// Sledi gibanja (trail[]) nastanejo šele, ko je Motion prvič vklopljen
	// (EnsureTrail): pri privzetem Motion 0 jih ni treba držati v VRAM.
	bufferWidth     = width;
	bufferHeight    = height;
	needReset       = true;

	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "LumaHeat: buffers %dx%d", width, height );
	FFGLLog::LogToHost( buf );
	return true;
}

// Ob prvem vklopu Motion (in po vsaki ponovni alokaciji bufferjev). Takoj za
// tem vedno sledi ClearMotion: ob prvem vklopu je motionWasOn false, po
// ponovni alokaciji je needReset true. Zato je vsebina enaka kot prej, ko so
// sledi obstajale od začetka in bile ob vklopu pobrisane.
void LumaHeatPlugin::EnsureTrail()
{
	if( trail[ 0 ] != 0 )
		return;
	for( int i = 0; i < 2; ++i )
	{
		trail[ i ]    = MakeTexture( bufferWidth, bufferHeight, GL_R16F, GL_RED, GL_HALF_FLOAT );
		fboTrail[ i ] = MakeFramebuffer( trail[ i ] );
	}
}

void LumaHeatPlugin::ReleaseBuffers()
{
	if( fboBlurH != 0 )
		glDeleteFramebuffers( 1, &fboBlurH );
	glDeleteFramebuffers( 2, fboLuma );
	glDeleteFramebuffers( 2, fboTrail );
	if( blurH != 0 )
		glDeleteTextures( 1, &blurH );
	glDeleteTextures( 2, lumaFrames );
	glDeleteTextures( 2, trail );
	fboBlurH        = 0;
	fboLuma[ 0 ] = fboLuma[ 1 ] = 0;
	fboTrail[ 0 ] = fboTrail[ 1 ] = 0;
	blurH           = 0;
	lumaFrames[ 0 ] = lumaFrames[ 1 ] = 0;
	trail[ 0 ] = trail[ 1 ] = 0;
	bufferWidth             = 0;
	bufferHeight            = 0;
}

// Only called inside ProcessOpenGL, between HostState's capture and restore.
//
// Brez glClear pred prehodom: vsak prehod sicer prepiše vsak teksel cilja, a
// brisanje na tem GPU ni pohitrilo ničesar (wall time, 2026-12-13).
void LumaHeatPlugin::BindTarget( GLuint framebuffer ) const
{
	glBindFramebuffer( GL_FRAMEBUFFER, framebuffer );
	glViewport( 0, 0, bufferWidth, bufferHeight );
}

void LumaHeatPlugin::ClearMotion()
{
	GLfloat savedClear[ 4 ] = { 0, 0, 0, 0 };
	glGetFloatv( GL_COLOR_CLEAR_VALUE, savedClear );
	glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
	for( GLuint framebuffer : fboTrail )
	{
		BindTarget( framebuffer );
		glClear( GL_COLOR_BUFFER_BIT );
	}
	glClearColor( savedClear[ 0 ], savedClear[ 1 ], savedClear[ 2 ], savedClear[ 3 ] );
}

FFResult LumaHeatPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );

	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "LumaHeat: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
		               pGL ? static_cast< int >( pGL->numInputTextures ) : -1,
		               currentViewport.width, currentViewport.height );
		FFGLLog::LogToHost( buf );
	}

	if( pGL == nullptr || pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	const FFGLTextureStruct& input   = *pGL->inputTextures[ 0 ];
	const FFGLTexCoords      maxUV   = GetMaxGLTexCoords( input );
	const int                width   = static_cast< int >( input.Width );
	const int                height  = static_cast< int >( input.Height );
	const int                divisor = blur >= kHalfResBlur ? 2 : 1;
	if( width <= 0 || height <= 0 )
		return FF_FAIL;

	// Mix 0: izhod je vhod, zato ne delamo ničesar drugega (kot Difference,
	// Datamosh in Film). Tudi svetlost in gibanje se ustavita; ko se Mix vrne,
	// toplota gibanja začne na novo (prejšnja svetlost je zastarela, sled se
	// pobriše), namesto da bi primerjala s sličico izpred Mix 0.
	const bool bypass   = mix <= 0.0f;
	const bool noBlur   = blur < 0.01f;
	const bool motionOn = !bypass && motion > 0.0f;
	// With no blur and no motion the luminance needs no buffer at all: the
	// output pass takes it straight from the input. That skips a full-
	// resolution pass (~0.1 ms at 1080p) and leaves the buffers unallocated
	// until Blur or Motion is turned up.
	const bool lumaPass = !bypass && ( !noBlur || motionOn );

	// Crossing kHalfResBlur reallocates, which resets the motion heat once --
	// the same as a resize. Only visible with Motion up while Blur is animated
	// through 1.5 px.
	if( lumaPass && !EnsureBuffers( ( width + divisor - 1 ) / divisor, ( height + divisor - 1 ) / divisor ) )
		return FF_FAIL;

	// Blur offsets are in picture pixels whatever the working resolution, so
	// Blur means the same on screen either side of kHalfResBlur.
	const float pixelW = 1.0f / static_cast< float >( width );
	const float pixelH = 1.0f / static_cast< float >( height );
	// Taps per side: enough for about one per working texel, at most 6. At
	// half resolution a 4 px Blur needs 2, not 6 -- most of the saving.
	const int tapsPerSide = std::min( 6, std::max( 1, static_cast< int >( std::ceil( blur / static_cast< float >( divisor ) ) ) ) );

	// ---- Time ----
	const double now = NowSeconds();
	if( heatmath::ShouldReset( lastSeconds, now ) )
		needReset = true;
	const double frameSeconds = heatmath::ClampFrameSeconds( lastSeconds, now );
	lastSeconds               = now;
	const double keep         = heatmath::DecayFactor( decay, heatmath::UnitFromIndex( unitIndex ), frameSeconds, bpm );
	LogBpmOnce( heatmath::UnitFromIndex( unitIndex ) == heatmath::Unit::Beats );
	++frameCounter;

	HostState host;// captured here, given back before the output pass

	if( lumaPass )
	{
		// ---- 1. Luminance, blurred horizontally (reads the padded input) ----
		// With no blur this one pass writes straight into this frame's slot
		// and the vertical pass is skipped (Motion needs the luma, no blur).
		const int lumaNow = 1 - currentLuma;
		PROFILE_PASS( 0, true );
		{
			BindTarget( noBlur ? fboLuma[ lumaNow ] : fboBlurH );
			ScopedShaderBinding     shaderBinding( blurShader.GetGLID() );
			ScopedSamplerActivation activate0( 0 );
			Scoped2DTextureBinding  bind0( input.Handle );
			glUniform1i( blurUniforms.fromInput, 1 );
			glUniform2f( blurUniforms.maxUV, maxUV.s, maxUV.t );
			glUniform2f( blurUniforms.pixelSize, pixelW, pixelH );
			glUniform2f( blurUniforms.clampTexel, pixelW, pixelH );// the input: one picture pixel
			glUniform2f( blurUniforms.direction, 1.0f, 0.0f );
			glUniform1f( blurUniforms.radius, noBlur ? 0.0f : blur );
			glUniform1i( blurUniforms.tapsPerSide, tapsPerSide );
			quad.Draw();
		}
		PROFILE_PASS( 0, false );

		// ---- 2. ... and vertically, into this frame's slot ----
		PROFILE_PASS( 1, true );
		if( !noBlur )
		{
			BindTarget( fboLuma[ lumaNow ] );
			ScopedShaderBinding     shaderBinding( blurShader.GetGLID() );
			ScopedSamplerActivation activate0( 0 );
			Scoped2DTextureBinding  bind0( blurH );
			glUniform1i( blurUniforms.fromInput, 0 );
			glUniform2f( blurUniforms.maxUV, 1.0f, 1.0f );
			glUniform2f( blurUniforms.pixelSize, pixelW, pixelH );
			glUniform2f( blurUniforms.clampTexel, 1.0f / static_cast< float >( bufferWidth ), 1.0f / static_cast< float >( bufferHeight ) );
			glUniform2f( blurUniforms.direction, 0.0f, 1.0f );
			glUniform1f( blurUniforms.radius, blur );
			glUniform1i( blurUniforms.tapsPerSide, tapsPerSide );
			quad.Draw();
		}
		PROFILE_PASS( 1, false );
		currentLuma = lumaNow;
		// After a gap, a resize, or frames where the luma pass was skipped
		// there is no usable previous frame: compare this frame with itself,
		// so nothing "moved".
		const bool   noHistory    = needReset || previousLumaStale;
		const GLuint previousLuma = noHistory ? lumaFrames[ currentLuma ] : lumaFrames[ 1 - currentLuma ];

		// ---- 3. Motion heat (skipped entirely while Motion is 0) ----
		PROFILE_PASS( 2, true );
		if( motionOn )
		{
			EnsureTrail();
			if( noHistory || !motionWasOn )
				ClearMotion();// stale heat from before the gap / before Motion was turned up

			const int next = 1 - currentTrail;
			BindTarget( fboTrail[ next ] );
			ScopedShaderBinding     shaderBinding( motionShader.GetGLID() );
			ScopedSamplerActivation activate0( 0 );
			Scoped2DTextureBinding  bind0( lumaFrames[ currentLuma ] );
			ScopedSamplerActivation activate1( 1 );
			Scoped2DTextureBinding  bind1( previousLuma );
			ScopedSamplerActivation activate2( 2 );
			Scoped2DTextureBinding  bind2( trail[ currentTrail ] );
			glUniform1f( motionUniforms.keep, static_cast< float >( keep ) );
			quad.Draw();
			currentTrail = next;
		}
		PROFILE_PASS( 2, false );
		needReset         = false;
		previousLumaStale = false;
	}
	else
	{
		previousLumaStale = true;
	}
	motionWasOn = motionOn;

	// ---- 4. Output, into whatever the host has bound ----
	host.Restore();
	PROFILE_PASS( 3, true );
	if( bypass )
	{
		// Mix 0: kopija vhoda, isti bajti kot mix( vhod, ..., 0 ).
		ScopedShaderBinding     shaderBinding( copyShader.GetGLID() );
		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		glUniform2f( copyMaxUV, maxUV.s, maxUV.t );
		quad.Draw();
	}
	else
	{
		ScopedShaderBinding shaderBinding( outputShader.GetGLID() );

		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		// An unused sampler still gets a complete texture (the input): Apple's
		// driver logs "texture unloadable" for a sampler left on texture 0,
		// even in a branch that never reads it.
		ScopedSamplerActivation activate1( 1 );
		Scoped2DTextureBinding  bind1( lumaPass ? lumaFrames[ currentLuma ] : input.Handle );
		ScopedSamplerActivation activate2( 2 );
		Scoped2DTextureBinding  bind2( motionOn ? trail[ currentTrail ] : input.Handle );
		ScopedSamplerActivation activate3( 3 );
		Scoped2DTextureBinding  bind3( paletteTexture );

		glUniform1i( outputUniforms.lumaFromInput, lumaPass ? 0 : 1 );
		glUniform2f( outputUniforms.maxUV, maxUV.s, maxUV.t );
		glUniform2f( outputUniforms.pictureSize, static_cast< float >( width ), static_cast< float >( height ) );
		glUniform1f( outputUniforms.paletteRow, ( static_cast< float >( palette ) + 0.5f ) / static_cast< float >( heatmath::PaletteCount() ) );
		glUniform1f( outputUniforms.low, low );
		glUniform1f( outputUniforms.high, high );
		glUniform1f( outputUniforms.gamma, gamma );
		glUniform1f( outputUniforms.motionAmount, motionOn ? motion / 100.0f : 0.0f );
		glUniform1f( outputUniforms.noiseAmount, noise / 100.0f * kNoiseAmplitude );
		// Grain no finer than the blur: a soft sensor image under a sharp
		// per-pixel grain reads as video noise, not as a sensor.
		glUniform1f( outputUniforms.noiseCell, std::max( 1.0f, blur / 3.0f ) );
		glUniform1i( outputUniforms.seed, static_cast< int >( frameCounter & 0x7fffffffu ) );
		glUniform1f( outputUniforms.mix, mix / 100.0f );
		quad.Draw();
	}
	PROFILE_PASS( 3, false );

	if( !loggedFirstRender )
	{
		loggedFirstRender = true;
		char buf[ 320 ];
		std::snprintf( buf, sizeof( buf ),
		               "LumaHeat: first render -- tex %ux%u (hw %ux%u), work %dx%d | palette %s low %.2f high %.2f gamma %.2f blur %.1f noise %.0f motion %.0f decay %.2f %s (keep %.4f, bpm %.1f) mix %.0f",
		               input.Width, input.Height, input.HardwareWidth, input.HardwareHeight, bufferWidth, bufferHeight,
		               heatmath::PaletteName( palette ), low, high, gamma, blur, noise, motion, decay,
		               heatmath::UnitLabel( heatmath::UnitFromIndex( unitIndex ) ), keep, heatmath::SanitizeBpm( bpm ), mix );
		FFGLLog::LogToHost( buf );
	}

	return FF_SUCCESS;
}

FFResult LumaHeatPlugin::DeInitGL()
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );

	ReleaseBuffers();
	if( paletteTexture != 0 )
		glDeleteTextures( 1, &paletteTexture );
	paletteTexture = 0;
	blurShader.FreeGLResources();
	motionShader.FreeGLResources();
	outputShader.FreeGLResources();
	copyShader.FreeGLResources();
	quad.Release();
	needReset         = true;
	previousLumaStale = true;
	motionWasOn       = false;
	lastSeconds       = -1.0;
	return FF_SUCCESS;
}

FFResult LumaHeatPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );

	// Real units in, already inside the declared range; clamped anyway because
	// MIDI/OSC and old compositions are not trusted.
	switch( dwIndex )
	{
	case PT_PALETTE:
	{
		const int index = std::isfinite( value ) ? RoundToInt( value ) : 0;
		if( index < 0 || index >= heatmath::PaletteCount() )
		{
			char buf[ 128 ];
			std::snprintf( buf, sizeof( buf ), "LumaHeat: palette index %d out of range, clamped", index );
			FFGLLog::LogToHost( buf );
		}
		palette = std::min( std::max( index, 0 ), heatmath::PaletteCount() - 1 );
		break;
	}
	case PT_LOW:
		low = Clamp( value, kLevelMin, kLevelMax );
		break;
	case PT_HIGH:
		high = Clamp( value, kLevelMin, kLevelMax );
		break;
	case PT_GAMMA:
		gamma = Clamp( value, kGammaMin, kGammaMax );
		break;
	case PT_BLUR:
		blur = Clamp( value, kBlurMin, kBlurMax );
		break;
	case PT_NOISE:
		noise = Clamp( value, kNoiseMin, kNoiseMax );
		break;
	case PT_MOTION:
		motion = Clamp( value, kMotionMin, kMotionMax );
		break;
	case PT_DECAY:
		decay = Clamp( value, kDecayMin, kDecayMax );
		break;
	case PT_UNIT:
		unitIndex = std::min( std::max( std::isfinite( value ) ? RoundToInt( value ) : 1, 0 ), 2 );
		UpdateDecayDisplayName();
		break;
	case PT_MIX:
		mix = Clamp( value, kMixMin, kMixMax );
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the instance before InitGL on any
		// failing setter, silently.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "LumaHeat: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult LumaHeatPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );
	char                                    buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "LumaHeat: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float LumaHeatPlugin::GetFloatParameter( unsigned int index )
{
	// Scalars only: no lock (the Advanced Output plugins' rule).
	switch( index )
	{
	case PT_PALETTE:
		return static_cast< float >( palette );
	case PT_LOW:
		return low;
	case PT_HIGH:
		return high;
	case PT_GAMMA:
		return gamma;
	case PT_BLUR:
		return blur;
	case PT_NOISE:
		return noise;
	case PT_MOTION:
		return motion;
	case PT_DECAY:
		return decay;
	case PT_UNIT:
		return static_cast< float >( unitIndex );
	case PT_MIX:
		return mix;
	}
	return 0.0f;
}
