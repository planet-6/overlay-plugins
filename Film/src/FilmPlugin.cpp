#include "FilmPlugin.h"
#include "FilmMath.h"

#include <ffglex/FFGLScopedFBOBinding.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

using namespace ffglex;

#ifdef FILM_PASS_TIMING
#define FILM_MARK( n ) MarkStage( n )
#else
#define FILM_MARK( n ) ( (void)0 )
#endif

namespace
{
// Panel order = index order (root CLAUDE.md of the slice plugins: "append,
// don't insert"). This list is append-only from its first release.
constexpr unsigned int PT_GRAIN         = 0;
constexpr unsigned int PT_GRAIN_SIZE    = 1;
constexpr unsigned int PT_GRAIN_COLOR   = 2;
constexpr unsigned int PT_THRESHOLD     = 3;
constexpr unsigned int PT_GLOW          = 4;
constexpr unsigned int PT_GLOW_SIZE     = 5;
constexpr unsigned int PT_HALATION      = 6;
constexpr unsigned int PT_HALATION_SIZE = 7;
constexpr unsigned int PT_HALATION_HUE  = 8;
constexpr unsigned int PT_TRAILS        = 9;
constexpr unsigned int PT_UNIT          = 10;
constexpr unsigned int PT_MIX           = 11;

// Ranges are what a show actually uses, because a Resolume slider is dragged,
// not typed: a wider range only buys a coarser mouse.
constexpr float kPercentMin   = 0.0f;
constexpr float kPercentMax   = 100.0f;
constexpr float kGrainSizeMin = 1.0f;// px: below one pixel grain is just aliasing
constexpr float kGrainSizeMax = 4.0f;// px: past four it reads as blotches, not grain
constexpr float kThresholdMin = 0.0f;// luma; 0 = everything glows (a Pro-Mist diffusion look)
constexpr float kThresholdMax = 1.0f;
constexpr float kTrailsMin    = 0.0f;// 0 = no afterimage
constexpr float kTrailsMax    = 4.0f;// "slight" trails: past 4 s / beats it is a feedback effect, not film

std::string LoadShaderFile( const char* filename )
{
	std::ostringstream path;
	path << FILM_SHADER_DIR << "/" << filename;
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
	// NaN from a broken OSC message lands on lo rather than in the shader.
	if( !std::isfinite( value ) )
		return lo;
	return std::min( std::max( value, lo ), hi );
}

GLuint MakeTexture( int width, int height, GLint internalFormat, GLenum type )
{
	GLuint texture = 0;
	glGenTextures( 1, &texture );
	Scoped2DTextureBinding binding( texture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, internalFormat, width, height, 0, GL_RGBA, type, nullptr );
	return texture;
}

}// namespace

// Vsi prehodi sličice izven zaslona tečejo v enem obsegu OffscreenPasses: ta
// enkrat shrani gostiteljev draw/read FBO, viewport in mešanje, mešanje
// izklopi in ob koncu obsega vse vrne, da izhodni prehod riše natanko tja,
// kamor gostitelj pričakuje. Target() veže enega od naših FBO-jev in nastavi
// viewport.
//
// One scope per frame rather than Difference's one OffscreenTarget per pass:
// Film runs up to 13 offscreen passes, and per pass that was four state
// queries plus binding the host FBO back in between our own passes.
//
// Vsak nabor ciljev ima svoj FBO s teksturami, pripetimi ob alokaciji (prej
// je en FBO na prehod pripenjal in odpenjal do tri teksture). V prehodu so
// le teksture, ki jih piše: nobena izklopljena priponka, ki bi jo gonilnik
// morda vseeno naložil in shranil. Vsak prehod prepiše
// vsak teksel svojih ciljev (zaslonski pravokotnik, brez mešanja), zato
// Target() cilje pobriše: ploščični GPU potem njihove stare vsebine ne
// nalaga iz pomnilnika. Barva brisanja je vseeno katera (gostiteljeva
// ostane); ClearTrails jo za brisanje sledi nastavi na 0.
class OffscreenPasses
{
public:
	explicit OffscreenPasses( GLuint firstFbo ) :
		fboScope( firstFbo, ScopedFBOBinding::RB_REVERT )
	{
		glGetIntegerv( GL_VIEWPORT, savedViewport );
		blendWasOn = glIsEnabled( GL_BLEND );
		if( blendWasOn )
			glDisable( GL_BLEND );
	}
	~OffscreenPasses()
	{
		fboScope.EndScope();
		glViewport( savedViewport[ 0 ], savedViewport[ 1 ], savedViewport[ 2 ], savedViewport[ 3 ] );
		if( blendWasOn )
			glEnable( GL_BLEND );
	}

	void Target( GLuint fbo, int width, int height )
	{
		glBindFramebuffer( GL_FRAMEBUFFER, fbo );
		glViewport( 0, 0, width, height );
		glClear( GL_COLOR_BUFFER_BIT );
	}

private:
	ScopedFBOBinding fboScope;
	GLint            savedViewport[ 4 ] = { 0, 0, 0, 0 };
	GLboolean        blendWasOn         = GL_FALSE;
};

namespace
{
// FBO s teksturami na izhodih 0..2 (0 = izhod brez teksture), pripetimi
// enkrat; glDrawBuffers vklopi natanko pripete. Vezava pred klicem se vrne.
GLuint MakeFbo( GLuint texture0, GLuint texture1 = 0, GLuint texture2 = 0 )
{
	GLuint fbo = 0;
	glGenFramebuffers( 1, &fbo );
	ScopedFBOBinding bind( fbo, ScopedFBOBinding::RB_REVERT );
	const GLuint textures[ 3 ] = { texture0, texture1, texture2 };
	GLenum       buffers[ 3 ]  = { GL_NONE, GL_NONE, GL_NONE };
	int          count         = 1;
	for( int i = 0; i < 3; ++i )
		if( textures[ i ] != 0 )
		{
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, textures[ i ], 0 );
			buffers[ i ] = GL_COLOR_ATTACHMENT0 + i;
			count        = i + 1;
		}
	glDrawBuffers( count, buffers );
	const GLenum status = glCheckFramebufferStatus( GL_FRAMEBUFFER );
	if( status != GL_FRAMEBUFFER_COMPLETE )
	{
		char warn[ 128 ];
		std::snprintf( warn, sizeof( warn ), "Film: WARNING framebuffer incomplete after allocation (status 0x%04x)", static_cast< unsigned >( status ) );
		FFGLLog::LogToHost( warn );
	}
	return fbo;
}
}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< FilmPlugin >,
	"P6FM",                                         // Plugin unique ID (max 4 chars) -- never change it
	"P6 Overlay Film",                                      // Plugin name (max 16 chars)
	2,                                              // API major version
	1,                                              // API minor version
	1,                                              // Plugin major version
	0,                                              // Plugin minor version
	FF_EFFECT,                                      // Plugin type
	"Analogue film: grain, glow, halation, light trails",// Description
	"Planet 6 -- github.com/planet-6"               // About
);

// A ranged parameter speaks REAL units in both directions (root CLAUDE.md of
// the Advanced Output plugins: "SetParamRange means the parameter speaks REAL
// units"). SetParamInfo clamps a FF_TYPE_STANDARD default into 0..1, so a
// default outside that window is written back afterwards -- the SDK's own
// workaround for its own clamp.
void FilmPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

FilmPlugin::FilmPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	AddRangedParam( PT_GRAIN, "Grain", grain, kPercentMin, kPercentMax );
	AddRangedParam( PT_GRAIN_SIZE, "Grain Size", grainSize, kGrainSizeMin, kGrainSizeMax );
	AddRangedParam( PT_GRAIN_COLOR, "Grain Color", grainColor, kPercentMin, kPercentMax );
	AddRangedParam( PT_THRESHOLD, "Threshold", threshold, kThresholdMin, kThresholdMax );
	AddRangedParam( PT_GLOW, "Glow", glow, kPercentMin, kPercentMax );
	AddRangedParam( PT_GLOW_SIZE, "Glow Size", glowSize, kPercentMin, kPercentMax );
	AddRangedParam( PT_HALATION, "Halation", halation, kPercentMin, kPercentMax );
	AddRangedParam( PT_HALATION_SIZE, "Halation Size", halationSize, kPercentMin, kPercentMax );
	AddRangedParam( PT_HALATION_HUE, "Halation Hue", halationHue, kPercentMin, kPercentMax );
	AddRangedParam( PT_TRAILS, "Trails", trails, kTrailsMin, kTrailsMax );

	SetParamInfo( PT_UNIT, "Unit", FF_TYPE_OPTION, static_cast< float >( unitIndex ) );
	SetParamElements( PT_UNIT, { "Frames", "Seconds", "Beats" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_MIX, "Mix", mix, kPercentMin, kPercentMax );

	UpdateTrailsDisplayName();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Film: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

FilmPlugin::~FilmPlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Film: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

// Toliko sličic z Unit = Beats brez SetBeatInfo, preden enkrat zapišemo, da
// teče na privzetih 120 BPM (kdaj Arena pošlje beat info, še ni izmerjeno).
static constexpr int kBpmMissingFrames = 120;

void FilmPlugin::SetBeatInfo( float newBpm, float newBarPhase )
{
	CFFGLPlugin::SetBeatInfo( newBpm, newBarPhase );
	beatInfoSeen.store( true, std::memory_order_release );
}

// BPM brez SetBeatInfo je tiho SDK-jevih 120. Enkrat zapiše prvo vrednost od
// gostitelja (in kaj iz nje naredi SanitizeBpm), in enkrat, če je Unit = Beats
// po kBpmMissingFrames sličicah še vedno brez nje. Na sličico le par primerjav.
void FilmPlugin::LogBpmOnce( bool beatsInUse )
{
	if( loggedBpmArrived )
		return;
	char buf[ 192 ];
	if( beatInfoSeen.load( std::memory_order_acquire ) )
	{
		loggedBpmArrived = true;
		std::snprintf( buf, sizeof( buf ), "Film: bpm %.2f from the host (used as %.1f)",
		               static_cast< double >( bpm ), static_cast< double >( filmmath::SanitizeBpm( bpm ) ) );
		FFGLLog::LogToHost( buf );
		return;
	}
	if( beatsInUse && !loggedBpmMissing && ++beatsFramesWithoutBpm >= kBpmMissingFrames )
	{
		loggedBpmMissing = true;
		std::snprintf( buf, sizeof( buf ), "Film: WARNING Unit is Beats but the host has sent no BPM after %d frames -- using the %.0f BPM fallback",
		               kBpmMissingFrames, static_cast< double >( filmmath::SanitizeBpm( bpm ) ) );
		FFGLLog::LogToHost( buf );
	}
}

void FilmPlugin::SetClockForTests( std::function< double() > clock )
{
	testClock = std::move( clock );
}

double FilmPlugin::NowSeconds() const
{
	if( testClock )
		return testClock();
	static const auto origin = std::chrono::steady_clock::now();
	return std::chrono::duration< double >( std::chrono::steady_clock::now() - origin ).count();
}

// The label says what the number means, like Delayer's "Delay (beats)".
// SetParamDisplayName only flags a pending host event, so it is safe from a
// setter on the host's input thread.
void FilmPlugin::UpdateTrailsDisplayName()
{
	SetParamDisplayName( PT_TRAILS, std::string( "Trails (" ) + filmmath::UnitLabel( filmmath::UnitFromIndex( unitIndex ) ) + ")", true );
}

FFResult FilmPlugin::InitGL( const FFGLViewportStruct* vp )
{
	const std::string vert   = kGLSLVersion + LoadShaderFile( "film.vert" );
	const std::string common = LoadShaderFile( "film_common.glsl" );
	auto              frag   = [ & ]( const char* file ) { return kGLSLVersion + common + LoadShaderFile( file ); };
	const std::string highlightFrag = frag( "film_highlights.frag" );
	const std::string downFrag      = frag( "film_down.frag" );
	const std::string upFrag        = frag( "film_up.frag" );
	const std::string outputFrag    = frag( "film_output.frag" );

	{
		char buf[ 320 ];
		std::snprintf( buf, sizeof( buf ), "Film: InitGL -- vert %zu, common %zu, highlights %zu, down %zu, up %zu, output %zu bytes, viewport %ux%u",
		               vert.size(), common.size(), highlightFrag.size(), downFrag.size(), upFrag.size(), outputFrag.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !highlightShader.Compile( vert.c_str(), highlightFrag.c_str() ) ||
	    !downShader.Compile( vert.c_str(), downFrag.c_str() ) ||
	    !upShader.Compile( vert.c_str(), upFrag.c_str() ) ||
	    !outputShader.Compile( vert.c_str(), outputFrag.c_str() ) )
	{
		FFGLLog::LogToHost( "Film: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "Film: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}
	CacheUniformLocations();

	FFGLLog::LogToHost( "Film: InitGL OK" );
	return CFFGLPlugin::InitGL( vp );
}

void FilmPlugin::CacheUniformLocations()
{
	auto loc = []( const FFGLShader& shader, const char* name ) { return glGetUniformLocation( shader.GetGLID(), name ); };

	// Sampler units never change: set once here, not every frame.
	{
		ScopedShaderBinding bind( highlightShader.GetGLID() );
		glUniform1i( loc( highlightShader, "InputTexture" ), 0 );
		glUniform1i( loc( highlightShader, "TrailTexture" ), 1 );
	}
	highlightLoc = { loc( highlightShader, "MaxUV" ), loc( highlightShader, "TexelSize" ), loc( highlightShader, "UseTrails" ),
		             loc( highlightShader, "Keep" ), loc( highlightShader, "Threshold" ), loc( highlightShader, "Knee" ) };
	{
		ScopedShaderBinding bind( downShader.GetGLID() );
		glUniform1i( loc( downShader, "SourceTexture" ), 0 );
	}
	downLoc = { loc( downShader, "SourceTexel" ) };
	{
		ScopedShaderBinding bind( upShader.GetGLID() );
		glUniform1i( loc( upShader, "DownTexture" ), 0 );
		glUniform1i( loc( upShader, "CoarseTexture" ), 1 );
	}
	upLoc = { loc( upShader, "CoarseTexel" ), loc( upShader, "Spread" ) };
	{
		ScopedShaderBinding bind( outputShader.GetGLID() );
		glUniform1i( loc( outputShader, "InputTexture" ), 0 );
		glUniform1i( loc( outputShader, "TrailTexture" ), 1 );
		glUniform1i( loc( outputShader, "CurrentTexture" ), 2 );
		glUniform1i( loc( outputShader, "BloomFine" ), 3 );
		glUniform1i( loc( outputShader, "BloomCoarse" ), 4 );
	}
	outputLoc = { loc( outputShader, "MaxUV" ), loc( outputShader, "PictureSize" ), loc( outputShader, "UseTrails" ),
		          loc( outputShader, "UseBloom" ), loc( outputShader, "CoarseTexel" ), loc( outputShader, "Spread" ),
		          loc( outputShader, "HasCoarse" ), loc( outputShader, "GlowGain" ), loc( outputShader, "HaloGain" ),
		          loc( outputShader, "HaloNorm" ), loc( outputShader, "HaloTint" ), loc( outputShader, "Threshold" ),
		          loc( outputShader, "Knee" ), loc( outputShader, "GrainSigma" ), loc( outputShader, "GrainSize" ),
		          loc( outputShader, "GrainColor" ), loc( outputShader, "GrainSeed" ), loc( outputShader, "Mix" ) };
}

bool FilmPlugin::EnsureBuffers( int width, int height )
{
	if( width == bufferWidth && height == bufferHeight && !down.empty() )
		return true;

	ReleaseBuffers();
	if( width <= 0 || height <= 0 )
		return false;

	auto makeTarget = [ & ]( int w, int h ) { return MakeTexture( w, h, GL_RGBA16F, GL_HALF_FLOAT ); };

	// Float pyramid too: the upsample sums up to seven levels, and 8-bit
	// levels would band visibly in a soft glow on an LED wall's dark ground.
	const int levels = filmmath::LevelCount( width, height );
	for( int k = 0; k < levels; ++k )
	{
		const int w = filmmath::LevelSize( width, k );
		const int h = filmmath::LevelSize( height, k );
		levelWidth.push_back( w );
		levelHeight.push_back( h );
		down.push_back( makeTarget( w, h ) );
		// up[0] is the output pass's job; it is never a texture.
		up.push_back( k >= 1 && k < levels - 1 ? makeTarget( w, h ) : 0 );
	}
	// The trail lives at level 0's size (half resolution), next to the
	// highlights it is compared with.
	trail[ 0 ]        = makeTarget( levelWidth[ 0 ], levelHeight[ 0 ] );
	trail[ 1 ]        = makeTarget( levelWidth[ 0 ], levelHeight[ 0 ] );
	currentHighlights = makeTarget( levelWidth[ 0 ], levelHeight[ 0 ] );

	// Prehod svetlih delov piše na izhode 0..2 sled (ping-pong), to sličico in
	// nivo 0; vsak nabor, ki ga uporablja, ima svoj FBO.
	for( int n = 0; n < 2; ++n )
	{
		highlightFbo[ n ]  = MakeFbo( trail[ n ], currentHighlights, down[ 0 ] );// Trails in Glow/Halation
		trailsOnlyFbo[ n ] = MakeFbo( trail[ n ], currentHighlights );
		trailClearFbo[ n ] = MakeFbo( trail[ n ] );
	}
	bloomOnlyFbo = MakeFbo( 0, 0, down[ 0 ] );
	downFbo.assign( down.size(), 0 );
	upFbo.assign( up.size(), 0 );
	for( size_t k = 1; k < down.size(); ++k )
		downFbo[ k ] = MakeFbo( down[ k ] );
	for( size_t k = 0; k < up.size(); ++k )
		if( up[ k ] != 0 )
			upFbo[ k ] = MakeFbo( up[ k ] );

	bufferWidth  = width;
	bufferHeight = height;
	needReset    = true;

	char buf[ 160 ];
	std::snprintf( buf, sizeof( buf ), "Film: buffers %dx%d, %d pyramid levels down to %dx%d",
	               width, height, levels, levelWidth.back(), levelHeight.back() );
	FFGLLog::LogToHost( buf );
	return true;
}

void FilmPlugin::ReleaseBuffers()
{
	auto release = []( GLuint& texture ) {
		if( texture != 0 )
			glDeleteTextures( 1, &texture );
		texture = 0;
	};
	auto releaseFbo = []( GLuint& fbo ) {
		if( fbo != 0 )
			glDeleteFramebuffers( 1, &fbo );
		fbo = 0;
	};
	for( int n = 0; n < 2; ++n )
	{
		releaseFbo( highlightFbo[ n ] );
		releaseFbo( trailsOnlyFbo[ n ] );
		releaseFbo( trailClearFbo[ n ] );
	}
	releaseFbo( bloomOnlyFbo );
	for( GLuint& fbo : downFbo )
		releaseFbo( fbo );
	for( GLuint& fbo : upFbo )
		releaseFbo( fbo );
	downFbo.clear();
	upFbo.clear();
	release( trail[ 0 ] );
	release( trail[ 1 ] );
	release( currentHighlights );
	for( GLuint& texture : down )
		release( texture );
	for( GLuint& texture : up )
		release( texture );
	down.clear();
	up.clear();
	levelWidth.clear();
	levelHeight.clear();
	bufferWidth  = 0;
	bufferHeight = 0;
}

// Called inside the frame's OffscreenPasses scope.
void FilmPlugin::ClearTrails( OffscreenPasses& passes )
{
	GLfloat savedClear[ 4 ] = { 0, 0, 0, 0 };
	glGetFloatv( GL_COLOR_CLEAR_VALUE, savedClear );
	glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
	for( int n = 0; n < 2; ++n )
		passes.Target( trailClearFbo[ n ], levelWidth[ 0 ], levelHeight[ 0 ] );// pobriše z 0
	glClearColor( savedClear[ 0 ], savedClear[ 1 ], savedClear[ 2 ], savedClear[ 3 ] );
}

void FilmPlugin::RenderPyramid( OffscreenPasses& passes, float glowSpread, float haloSpread )
{
	const int levels = static_cast< int >( down.size() );

	// ---- Down the pyramid ----
	if( levels > 1 )
	{
		ScopedShaderBinding     shaderBinding( downShader.GetGLID() );
		ScopedSamplerActivation activate0( 0 );
		for( int k = 1; k < levels; ++k )
		{
			passes.Target( downFbo[ k ], levelWidth[ k ], levelHeight[ k ] );
			Scoped2DTextureBinding bind0( down[ k - 1 ] );
			glUniform2f( downLoc.sourceTexel, 1.0f / static_cast< float >( levelWidth[ k - 1 ] ), 1.0f / static_cast< float >( levelHeight[ k - 1 ] ) );
			quad.Draw();
		}
	}
	FILM_MARK( 2 );

	// ---- Up the pyramid, summing every coarser level in, down to level 1.
	//      Level 0's step is done by the output pass (one half-res pass less). ----
	if( levels > 2 )
	{
		ScopedShaderBinding shaderBinding( upShader.GetGLID() );
		glUniform4f( upLoc.spread, glowSpread, glowSpread, glowSpread, haloSpread );
		GLuint coarse = down[ levels - 1 ];
		for( int k = levels - 2; k >= 1; --k )
		{
			passes.Target( upFbo[ k ], levelWidth[ k ], levelHeight[ k ] );
			ScopedSamplerActivation activate0( 0 );
			Scoped2DTextureBinding  bind0( down[ k ] );
			ScopedSamplerActivation activate1( 1 );
			Scoped2DTextureBinding  bind1( coarse );
			glUniform2f( upLoc.coarseTexel, 1.0f / static_cast< float >( levelWidth[ k + 1 ] ), 1.0f / static_cast< float >( levelHeight[ k + 1 ] ) );
			quad.Draw();
			coarse = up[ k ];
		}
	}
	FILM_MARK( 3 );
}

FFResult FilmPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Film: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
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
	if( !EnsureBuffers( width, height ) )
		return FF_FAIL;

	// Snapshot the parameters once: the setters run on the host's input thread
	// and a slider moving mid-frame must not give two passes two values. Plain
	// scalars, so a copy is enough -- nothing here is a container a setter
	// rebuilds, which is why Film needs no mutex.
	const float pGrain        = grain;
	const float pGrainSize    = grainSize;
	const float pGrainColor   = grainColor;
	const float pThreshold    = threshold;
	const float pGlow         = glow;
	const float pGlowSize     = glowSize;
	const float pHalation     = halation;
	const float pHalationSize = halationSize;
	const float pHalationHue  = halationHue;
	const float pTrails       = trails;
	const int   pUnit         = unitIndex;
	const float pMix          = mix;

	FILM_MARK( 0 );

	// ---- Time ----
	const double now = NowSeconds();
	if( filmmath::ShouldReset( lastSeconds, now ) )
		needReset = true;
	const double frameSeconds = filmmath::ClampFrameSeconds( lastSeconds, now );
	lastSeconds               = now;
	const double keep         = filmmath::DecayFactor( pTrails, filmmath::UnitFromIndex( pUnit ), frameSeconds, bpm );
	LogBpmOnce( filmmath::UnitFromIndex( pUnit ) == filmmath::Unit::Beats );

	// Mix 0 shows the input untouched, so nothing else needs to run: it is
	// treated like every effect at 0 (Trails restart clean when Mix comes back).
	const bool active    = pMix > 0.0f;
	const bool useTrails = active && pTrails > 0.0f;
	const bool useBloom  = active && ( pGlow > 0.0f || pHalation > 0.0f );
	const bool useGrain  = active && pGrain > 0.0f;

	const float glowSpread = filmmath::SpreadFromSize( pGlowSize );
	const float haloSpread = filmmath::SpreadFromSize( pHalationSize );
	const int   levels     = static_cast< int >( down.size() );

	// ---- 1 + 2. Our own passes, all in one offscreen scope ----
	const bool offscreen = useTrails || useBloom || needReset;
	if( offscreen )
	{
		OffscreenPasses passes( highlightFbo[ current ] );

		// After a gap, a resize, or Trails switched back on: no stale afterimage.
		if( needReset || ( useTrails && !trailsWereOn ) )
		{
			needReset = false;
			ClearTrails( passes );
		}

		// Trail, this frame's highlights and pyramid level 0, one half-res pass.
		if( useTrails || useBloom )
		{
			const int next = 1 - current;
			const GLuint target = useTrails ? ( useBloom ? highlightFbo[ next ] : trailsOnlyFbo[ next ] ) : bloomOnlyFbo;
			passes.Target( target, levelWidth[ 0 ], levelHeight[ 0 ] );
			ScopedShaderBinding     shaderBinding( highlightShader.GetGLID() );
			ScopedSamplerActivation activate0( 0 );
			Scoped2DTextureBinding  bind0( input.Handle );
			ScopedSamplerActivation activate1( 1 );
			Scoped2DTextureBinding  bind1( trail[ current ] );
			glUniform2f( highlightLoc.maxUV, maxUV.s, maxUV.t );
			glUniform2f( highlightLoc.texelSize, 1.0f / static_cast< float >( bufferWidth ), 1.0f / static_cast< float >( bufferHeight ) );
			glUniform1i( highlightLoc.useTrails, useTrails ? 1 : 0 );
			glUniform1f( highlightLoc.keep, static_cast< float >( keep ) );
			glUniform1f( highlightLoc.threshold, pThreshold );
			glUniform1f( highlightLoc.knee, filmmath::kKnee );
			quad.Draw();
			if( useTrails )
				current = next;
		}
		FILM_MARK( 1 );

		if( useBloom )
			RenderPyramid( passes, glowSpread, haloSpread );
	}
	trailsWereOn = useTrails;
#ifdef FILM_PASS_TIMING
	if( !offscreen )
		FILM_MARK( 1 );
	if( !useBloom )
	{
		FILM_MARK( 2 );
		FILM_MARK( 3 );
	}
#endif

	// ---- 3. Output, into whatever the host has bound ----
	{
		const float glowNorm = filmmath::PyramidNormalisation( glowSpread, levels );
		const float haloNorm = filmmath::PyramidNormalisation( haloSpread, levels );
		const auto  tint     = filmmath::HalationTint( pHalationHue );
		// Level 1 summed with everything coarser: up[1] when there are at
		// least three levels, the plain level 1 when there are two.
		const GLuint coarse = levels > 2 ? up[ 1 ] : ( levels == 2 ? down[ 1 ] : down[ 0 ] );

		ScopedShaderBinding     shaderBinding( outputShader.GetGLID() );
		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		ScopedSamplerActivation activate1( 1 );
		Scoped2DTextureBinding  bind1( trail[ current ] );
		ScopedSamplerActivation activate2( 2 );
		Scoped2DTextureBinding  bind2( currentHighlights );
		ScopedSamplerActivation activate3( 3 );
		Scoped2DTextureBinding  bind3( down[ 0 ] );
		ScopedSamplerActivation activate4( 4 );
		Scoped2DTextureBinding  bind4( coarse );

		glUniform2f( outputLoc.maxUV, maxUV.s, maxUV.t );
		glUniform2f( outputLoc.pictureSize, static_cast< float >( bufferWidth ), static_cast< float >( bufferHeight ) );
		glUniform1i( outputLoc.useTrails, useTrails ? 1 : 0 );
		glUniform1i( outputLoc.useBloom, useBloom ? 1 : 0 );
		glUniform2f( outputLoc.coarseTexel, levels > 1 ? 1.0f / static_cast< float >( levelWidth[ 1 ] ) : 0.0f, levels > 1 ? 1.0f / static_cast< float >( levelHeight[ 1 ] ) : 0.0f );
		glUniform4f( outputLoc.spread, glowSpread, glowSpread, glowSpread, haloSpread );
		glUniform1i( outputLoc.hasCoarse, levels > 1 ? 1 : 0 );
		glUniform1f( outputLoc.glowGain, pGlow / 100.0f * filmmath::kGlowGainAtFull * glowNorm );
		glUniform1f( outputLoc.haloGain, pHalation / 100.0f * filmmath::kHalationGainAtFull );
		glUniform1f( outputLoc.haloNorm, haloNorm );
		glUniform3f( outputLoc.haloTint, tint.r, tint.g, tint.b );
		glUniform1f( outputLoc.threshold, pThreshold );
		glUniform1f( outputLoc.knee, filmmath::kKnee );
		glUniform1f( outputLoc.grainSigma, useGrain ? filmmath::GrainSigma( pGrain ) : 0.0f );
		glUniform1f( outputLoc.grainSize, pGrainSize );
		glUniform1f( outputLoc.grainColor, pGrainColor / 100.0f );
		// The hash takes the seed's bits as they are; the int is only how a
		// uint reaches a GLSL 4.1 uniform.
		glUniform1i( outputLoc.grainSeed, static_cast< int >( filmmath::GrainSeed( now ) & 0x7fffffffu ) );
		glUniform1f( outputLoc.mix, active ? pMix / 100.0f : 0.0f );
		quad.Draw();
	}
	FILM_MARK( 4 );

	if( !loggedFirstRender )
	{
		loggedFirstRender = true;
		char buf[ 400 ];
		std::snprintf( buf, sizeof( buf ),
		               "Film: first render -- tex %ux%u (hw %ux%u), %d levels | grain %.0f size %.2f color %.0f | threshold %.2f glow %.0f/%.0f halation %.0f/%.0f hue %.0f | trails %.2f %s (keep %.4f, bpm %.1f) mix %.0f",
		               input.Width, input.Height, input.HardwareWidth, input.HardwareHeight, levels,
		               pGrain, pGrainSize, pGrainColor, pThreshold, pGlow, pGlowSize, pHalation, pHalationSize, pHalationHue,
		               pTrails, filmmath::UnitLabel( filmmath::UnitFromIndex( pUnit ) ), keep, filmmath::SanitizeBpm( bpm ), pMix );
		FFGLLog::LogToHost( buf );
	}

	return FF_SUCCESS;
}

#ifdef FILM_PASS_TIMING
// Mark n ends stage n-1 and begins stage n; mark kTimedStages only ends.
// GL_TIME_ELAPSED queries, one per stage, never nested (GL_TIMESTAMP via
// glQueryCounter reads back 0 on this Mac's GL, so it cannot be used).
void FilmPlugin::MarkStage( int mark )
{
	if( !stageTimingEnabled )
		return;
	if( stageQueries[ 0 ] == 0 )
		glGenQueries( kTimedStages, stageQueries );
	if( mark > 0 )
		glEndQuery( GL_TIME_ELAPSED );
	if( mark < kTimedStages )
		glBeginQuery( GL_TIME_ELAPSED, stageQueries[ mark ] );
}

bool FilmPlugin::ReadStageTimesForTests( double milliseconds[ kTimedStages ] )
{
	if( stageQueries[ 0 ] == 0 )
		return false;
	for( int i = 0; i < kTimedStages; ++i )
	{
		GLuint64 ns = 0;
		glGetQueryObjectui64v( stageQueries[ i ], GL_QUERY_RESULT, &ns );
		milliseconds[ i ] = static_cast< double >( ns ) / 1e6;
	}
	return true;
}
#endif

FFResult FilmPlugin::DeInitGL()
{
#ifdef FILM_PASS_TIMING
	if( stageQueries[ 0 ] != 0 )
		glDeleteQueries( kTimedStages, stageQueries );
	stageQueries[ 0 ] = 0;
#endif
	ReleaseBuffers();
	highlightShader.FreeGLResources();
	downShader.FreeGLResources();
	upShader.FreeGLResources();
	outputShader.FreeGLResources();
	quad.Release();
	needReset    = true;
	trailsWereOn = false;
	lastSeconds  = -1.0;
	return FF_SUCCESS;
}

FFResult FilmPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	// Real units in, already inside the declared range; clamped anyway because
	// MIDI/OSC and old compositions are not trusted.
	switch( dwIndex )
	{
	case PT_GRAIN:
		grain = Clamp( value, kPercentMin, kPercentMax );
		break;
	case PT_GRAIN_SIZE:
		grainSize = Clamp( value, kGrainSizeMin, kGrainSizeMax );
		break;
	case PT_GRAIN_COLOR:
		grainColor = Clamp( value, kPercentMin, kPercentMax );
		break;
	case PT_THRESHOLD:
		threshold = Clamp( value, kThresholdMin, kThresholdMax );
		break;
	case PT_GLOW:
		glow = Clamp( value, kPercentMin, kPercentMax );
		break;
	case PT_GLOW_SIZE:
		glowSize = Clamp( value, kPercentMin, kPercentMax );
		break;
	case PT_HALATION:
		halation = Clamp( value, kPercentMin, kPercentMax );
		break;
	case PT_HALATION_SIZE:
		halationSize = Clamp( value, kPercentMin, kPercentMax );
		break;
	case PT_HALATION_HUE:
		halationHue = Clamp( value, kPercentMin, kPercentMax );
		break;
	case PT_TRAILS:
		trails = Clamp( value, kTrailsMin, kTrailsMax );
		break;
	case PT_UNIT:
		unitIndex = std::isfinite( value ) ? std::min( std::max( RoundToInt( value ), 0 ), 2 ) : 1;
		UpdateTrailsDisplayName();
		break;
	case PT_MIX:
		mix = Clamp( value, kPercentMin, kPercentMax );
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the instance before InitGL on any
		// failing setter, silently.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "Film: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult FilmPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Film: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float FilmPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_GRAIN:
		return grain;
	case PT_GRAIN_SIZE:
		return grainSize;
	case PT_GRAIN_COLOR:
		return grainColor;
	case PT_THRESHOLD:
		return threshold;
	case PT_GLOW:
		return glow;
	case PT_GLOW_SIZE:
		return glowSize;
	case PT_HALATION:
		return halation;
	case PT_HALATION_SIZE:
		return halationSize;
	case PT_HALATION_HUE:
		return halationHue;
	case PT_TRAILS:
		return trails;
	case PT_UNIT:
		return static_cast< float >( unitIndex );
	case PT_MIX:
		return mix;
	}
	return 0.0f;
}
