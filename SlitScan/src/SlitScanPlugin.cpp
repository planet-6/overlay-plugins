#include "SlitScanPlugin.h"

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
constexpr unsigned int PT_DELAY    = 0;
constexpr unsigned int PT_UNIT     = 1;
constexpr unsigned int PT_MAP      = 2;
constexpr unsigned int PT_REVERSE  = 3;
constexpr unsigned int PT_CURVE    = 4;
constexpr unsigned int PT_STEPS    = 5;
constexpr unsigned int PT_CENTER_X = 6;
constexpr unsigned int PT_CENTER_Y = 7;
constexpr unsigned int PT_QUALITY  = 8;
constexpr unsigned int PT_MIX      = 9;

// Ranges are what a show actually uses, because a Resolume slider is dragged,
// not typed: a wider range only buys a coarser mouse.
//
// Delay: one range for three units, Delayer's 0..16 (FFGL has no
// range-change event, so it cannot follow Unit): 0.5-4 s, 1-8 beats and a few
// frames of wobble all sit on a draggable stretch of the slider.
constexpr float kDelayMin   = 0.0f;
constexpr float kDelayMax   = 16.0f;
constexpr float kCurveMin   = -1.0f;// exponent 4^-curve: 4 .. 0.25, linear at 0
constexpr float kCurveMax   = 1.0f;
constexpr float kStepsMin   = 0.0f; // < 2 = smooth; a count, but a slider (never FF_TYPE_INTEGER)
constexpr float kStepsMax   = 32.0f;
constexpr float kCenterMin  = 0.0f; // % of the picture
constexpr float kCenterMax  = 100.0f;
constexpr float kQualityMin = slit::kMinQualityPercent;
constexpr float kQualityMax = 100.0f;
constexpr float kMixMin     = 0.0f;
constexpr float kMixMax     = 100.0f;

constexpr int kMapCount = 5;

// A Quality change replaces the whole history (one copy of every frame held),
// so it waits until the value has stood still this long: dragging the slider
// must not reallocate hundreds of MB on every frame (Delayer's rule).
constexpr double kResizeSettleSeconds = 0.25;
// Po neuspeli alokaciji (VRAM poln) caka naslednji poskus brez zgodovine vsaj
// toliko, razmik se ob vsakem neuspehu podvoji do kRetryGapMaxSeconds: tudi
// LFO, ki Quality vsake pol sekunde postavi na novo vrednost, potem poskusi
// (in zapise) najvec enkrat na minuto.
constexpr double kRetryGapMinSeconds = 1.0;
constexpr double kRetryGapMaxSeconds = 60.0;

// Texture units: 0 input, 1 age table, 2 slot table, 3.. the history chunks.
constexpr int kAgeTableUnit  = 1;
constexpr int kSlotTableUnit = 2;
constexpr int kRingUnitBase  = 3;

// Mapa s shaderji. Razvojna gradnja bere izvorno mapo (SLITSCAN_SHADER_DIR),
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
	return SLITSCAN_SHADER_DIR;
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

double MegaBytes( std::uint64_t bytes )
{
	return static_cast< double >( bytes ) / ( 1024.0 * 1024.0 );
}

// Renders into one layer of one of our own array textures: our FBO, our
// viewport, no blending (a host that leaves blending on would otherwise blend
// each new frame into a recycled old one). The host's FBO (ScopedFBOBinding
// RB_REVERT), viewport and blend state come back when it goes out of scope,
// so the output pass draws exactly where the host expects. Difference's
// OffscreenTarget, for a texture layer.
class OffscreenLayerTarget
{
public:
	OffscreenLayerTarget( GLuint fbo, GLuint arrayTexture, int layer, int width, int height ) :
		fboScope( fbo, ScopedFBOBinding::RB_REVERT )
	{
		glGetIntegerv( GL_VIEWPORT, savedViewport );
		blendWasOn = glIsEnabled( GL_BLEND );
		if( blendWasOn )
			glDisable( GL_BLEND );
		glFramebufferTextureLayer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, arrayTexture, 0, layer );
		glViewport( 0, 0, width, height );
	}
	~OffscreenLayerTarget()
	{
		glFramebufferTextureLayer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0, 0, 0 );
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

GLuint MakeTableTexture( GLint internalFormat, GLenum format, int width )
{
	GLuint texture = 0;
	glGenTextures( 1, &texture );
	Scoped2DTextureBinding binding( texture );
	// Read with texelFetch only; NEAREST so the texture is complete without
	// relying on 32-bit float filtering.
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, internalFormat, width, 1, 0, format, GL_FLOAT, nullptr );
	return texture;
}
#ifdef SLITSCAN_PASS_TIMING
// One GL_TIME_ELAPSED query around a pass, read back immediately (a stall --
// which is why this exists only in the test build).
class PassTimer
{
public:
	PassTimer( bool on, double& out ) :
		enabled( on ), result( out )
	{
		if( !enabled )
			return;
		glGenQueries( 1, &query );
		glBeginQuery( GL_TIME_ELAPSED, query );
	}
	~PassTimer()
	{
		if( !enabled )
			return;
		glEndQuery( GL_TIME_ELAPSED );
		GLuint64 ns = 0;
		glGetQueryObjectui64v( query, GL_QUERY_RESULT, &ns );
		glDeleteQueries( 1, &query );
		result = static_cast< double >( ns ) / 1.0e6;
	}

private:
	bool    enabled;
	double& result;
	GLuint  query = 0;
};
#define SLITSCAN_TIME_PASS( index ) PassTimer passTimer##index( timePasses, passMs[ index ] )
#else
#define SLITSCAN_TIME_PASS( index ) \
	do                              \
	{                               \
	} while( 0 )
#endif
}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< SlitScanPlugin >,
	"P6SS",                                                   // Plugin unique ID (max 4 chars) -- never change it
	"P6 Overlay Slit",                                           // Plugin name (max 16 chars)
	2,                                                        // API major version
	1,                                                        // API minor version
	1,                                                        // Plugin major version
	0,                                                        // Plugin minor version
	FF_EFFECT,                                                // Plugin type
	"Every row, column, ring or brightness of the picture comes from a different moment",// Description
	"Planet 6 -- github.com/planet-6"                         // About
);

// A ranged parameter speaks REAL units in both directions (root CLAUDE.md of
// the Advanced Output plugins: "SetParamRange means the parameter speaks REAL
// units"). SetParamInfo clamps a FF_TYPE_STANDARD default into 0..1, so a
// default outside that window is written back afterwards -- the SDK's own
// workaround for its own clamp.
void SlitScanPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

SlitScanPlugin::SlitScanPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	AddRangedParam( PT_DELAY, "Delay", delay, kDelayMin, kDelayMax );

	SetParamInfo( PT_UNIT, "Unit", FF_TYPE_OPTION, static_cast< float >( unitIndex ) );
	SetParamElements( PT_UNIT, { "Frames", "Seconds", "Beats" }, { 0.0f, 1.0f, 2.0f }, false );

	SetParamInfo( PT_MAP, "Map", FF_TYPE_OPTION, static_cast< float >( mapIndex ) );
	SetParamElements( PT_MAP, { "Rows", "Columns", "Radius", "Angle", "Luma" }, { 0.0f, 1.0f, 2.0f, 3.0f, 4.0f }, false );

	SetParamInfo( PT_REVERSE, "Reverse", FF_TYPE_BOOLEAN, reverse ? 1.0f : 0.0f );
	AddRangedParam( PT_CURVE, "Curve", curve, kCurveMin, kCurveMax );
	AddRangedParam( PT_STEPS, "Steps", steps, kStepsMin, kStepsMax );
	AddRangedParam( PT_CENTER_X, "Center X", centerX, kCenterMin, kCenterMax );
	AddRangedParam( PT_CENTER_Y, "Center Y", centerY, kCenterMin, kCenterMax );
	AddRangedParam( PT_QUALITY, "Quality", quality, kQualityMin, kQualityMax );
	AddRangedParam( PT_MIX, "Mix", mix, kMixMin, kMixMax );

	UpdateDelayDisplayName();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "SlitScan: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

SlitScanPlugin::~SlitScanPlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "SlitScan: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

void SlitScanPlugin::SetClockForTests( std::function< double() > clock )
{
	testClock = std::move( clock );
}

double SlitScanPlugin::NowSeconds() const
{
	if( testClock )
		return testClock();
	static const auto origin = std::chrono::steady_clock::now();
	return std::chrono::duration< double >( std::chrono::steady_clock::now() - origin ).count();
}

std::uint64_t SlitScanPlugin::HistoryBytes() const
{
	return slit::FrameBytes( storageWidth, storageHeight ) * static_cast< std::uint64_t >( history.Capacity() );
}

// The label says what the number means, like Delayer's "Delay (beats)".
// SetParamDisplayName only flags a pending host event, so it is safe from a
// setter on the host's input thread.
void SlitScanPlugin::UpdateDelayDisplayName()
{
	SetParamDisplayName( PT_DELAY, std::string( "Delay (" ) + slit::UnitLabel( slit::UnitFromIndex( unitIndex ) ) + ")", true );
}

FFResult SlitScanPlugin::InitGL( const FFGLViewportStruct* vp )
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );
	const std::string vert        = kGLSLVersion + LoadShaderFile( "slitscan.vert" );
	const std::string frag        = kGLSLVersion + LoadShaderFile( "slitscan.frag" );
	const std::string captureFrag = kGLSLVersion + LoadShaderFile( "slitscan_capture.frag" );

	{
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "SlitScan: InitGL -- vert %zu, frag %zu, capture %zu bytes, viewport %ux%u",
		               vert.size(), frag.size(), captureFrag.size(), vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !shader.Compile( vert.c_str(), frag.c_str() ) || !captureShader.Compile( vert.c_str(), captureFrag.c_str() ) )
	{
		FFGLLog::LogToHost( "SlitScan: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "SlitScan: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}

	GLint layers = 0;
	glGetIntegerv( GL_MAX_ARRAY_TEXTURE_LAYERS, &layers );
	maxArrayLayers = layers > 0 ? static_cast< int >( layers ) : 256;// GL 4.1 guarantees >= 256

	ageTableTexture  = MakeTableTexture( GL_R32F, GL_RED, slit::kAgeTableSize );
	slotTableTexture = MakeTableTexture( GL_RG32F, GL_RG, slit::kMaxHistoryFrames );

	// Every Ring unit the shader declares gets SOME array texture, so an
	// unused sampler never reads an unbound/incomplete unit.
	const unsigned char black[ 4 ] = { 0, 0, 0, 0 };
	glGenTextures( 1, &dummyArray );
	glBindTexture( GL_TEXTURE_2D_ARRAY, dummyArray );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	glTexImage3D( GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, black );
	glBindTexture( GL_TEXTURE_2D_ARRAY, 0 );

	glGenFramebuffers( 1, &captureFbo );
	glGenFramebuffers( 1, &copyReadFbo );

	// Uniform locations once, not a glGetUniformLocation per uniform per
	// frame (FFGLShader::Set looks every name up). Samplers and the table
	// size never change, so they are set here once: uniforms are program
	// state and survive between frames.
	{
		ScopedShaderBinding bind( shader.GetGLID() );
		const GLuint        id = shader.GetGLID();
		loc.maxUV          = glGetUniformLocation( id, "MaxUV" );
		loc.pictureSize    = glGetUniformLocation( id, "PictureSize" );
		loc.historyFrames  = glGetUniformLocation( id, "HistoryFrames" );
		loc.ringHead       = glGetUniformLocation( id, "RingHead" );
		loc.ringLength     = glGetUniformLocation( id, "RingLength" );
		loc.mapMode        = glGetUniformLocation( id, "MapMode" );
		loc.reverse        = glGetUniformLocation( id, "Reverse" );
		loc.curveExponent  = glGetUniformLocation( id, "CurveExponent" );
		loc.steps          = glGetUniformLocation( id, "Steps" );
		loc.center         = glGetUniformLocation( id, "Center" );
		loc.mix            = glGetUniformLocation( id, "Mix" );
		glUniform1i( glGetUniformLocation( id, "InputTexture" ), 0 );
		glUniform1i( glGetUniformLocation( id, "AgeTable" ), kAgeTableUnit );
		glUniform1i( glGetUniformLocation( id, "SlotTable" ), kSlotTableUnit );
		glUniform1i( glGetUniformLocation( id, "AgeTableSize" ), slit::kAgeTableSize );
		char ringName[ 8 ] = "Ring0";
		for( int c = 0; c < slit::kMaxChunks; ++c )
		{
			ringName[ 4 ] = static_cast< char >( '0' + c );
			glUniform1i( glGetUniformLocation( id, ringName ), kRingUnitBase + c );
		}
	}
	{
		ScopedShaderBinding bind( captureShader.GetGLID() );
		captureMaxUVLoc = glGetUniformLocation( captureShader.GetGLID(), "MaxUV" );
		glUniform1i( glGetUniformLocation( captureShader.GetGLID(), "InputTexture" ), 0 );
	}
	tablesValid = false;

	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "SlitScan: InitGL OK -- GL_MAX_ARRAY_TEXTURE_LAYERS %d", maxArrayLayers );
	FFGLLog::LogToHost( buf );
	return CFFGLPlugin::InitGL( vp );
}

// Kaj to pomeni za efekt (koliko zgodovine ostane), zapise klicatelj z
// LogAllocationFailure, ko je nova globina znana.
GLuint SlitScanPlugin::CreateChunk( int layers, int width, int height )
{
	GLuint texture = 0;
	GLenum err     = GL_NO_ERROR;
	if( failChunkAllocationsForTests )
		err = GL_OUT_OF_MEMORY;// testni kavelj: kot da GL zavrne alokacijo
	else
	{
		while( glGetError() != GL_NO_ERROR )
		{
		}
		glGenTextures( 1, &texture );
		glBindTexture( GL_TEXTURE_2D_ARRAY, texture );
		glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		glTexImage3D( GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, width, height, layers, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glBindTexture( GL_TEXTURE_2D_ARRAY, 0 );
		err = glGetError();
		if( err != GL_NO_ERROR )
			glDeleteTextures( 1, &texture );
	}
	if( err != GL_NO_ERROR )
	{
		char buf[ 220 ];
		std::snprintf( buf, sizeof( buf ), "SlitScan: could not allocate %d history layers at %dx%d (%.0f MB), GL error 0x%x",
		               layers, width, height, MegaBytes( slit::FrameBytes( width, height ) * static_cast< std::uint64_t >( layers ) ), err );
		FFGLLog::LogToHost( buf );
		return 0;
	}
	return texture;
}

// Po neuspeli alokaciji (zapah allocationFailed, torej enkrat) pove dejansko
// globino zgodovine. Pri 0 slicicah efekt ne dela nic: izhod je vhod,
// nespremenjen, in to mora biti v logu jasno, ne "zakasnitev ostane, kot je".
void SlitScanPlugin::LogAllocationFailure( int neededFrames )
{
	const int held = history.Capacity();
	char      buf[ 400 ];
	if( held == 0 )
		std::snprintf( buf, sizeof( buf ),
		               "SlitScan: history allocation FAILED and no history is held (0 frames) -- the effect is INACTIVE, the output is the input unchanged. "
		               "Lower Quality or free VRAM; a Quality change retries after %.0f s at the earliest (doubling to %.0f s while it keeps failing), "
		               "an input size change at once.",
		               retryGapSeconds, kRetryGapMaxSeconds );
	else
		std::snprintf( buf, sizeof( buf ),
		               "SlitScan: history allocation failed -- the history stays at %d frame(s) (%.0f MB) of the %d needed (~%.2f s at %.0f fps); "
		               "the ramp is compressed onto those. A Quality or input size change retries.",
		               held, MegaBytes( HistoryBytes() ), neededFrames, held / static_cast< double >( std::max( fps.Fps(), 1.0f ) ), fps.Fps() );
	FFGLLog::LogToHost( buf );
}

// Po vsakem poskusu alokacije: neuspeh zapomni cas in podvoji razmik do
// naslednjega poskusa brez zgodovine (1, 2, 4 ... 60 s), uspeh ga izbrise.
void SlitScanPlugin::NoteAllocationResult( double now, bool failed )
{
	if( !failed )
	{
		retryGapSeconds = 0.0;
		return;
	}
	failedAllocationSeconds = now;
	retryGapSeconds         = retryGapSeconds <= 0.0 ? kRetryGapMinSeconds : std::min( retryGapSeconds * 2.0, kRetryGapMaxSeconds );
}

std::vector< SlitScanPlugin::UniformForTests > SlitScanPlugin::UniformLocationsForTests() const
{
	return { { "MaxUV", loc.maxUV }, { "PictureSize", loc.pictureSize }, { "HistoryFrames", loc.historyFrames },
		     { "RingHead", loc.ringHead }, { "RingLength", loc.ringLength }, { "MapMode", loc.mapMode },
		     { "Reverse", loc.reverse }, { "CurveExponent", loc.curveExponent }, { "Steps", loc.steps },
		     { "Center", loc.center }, { "Mix", loc.mix }, { "capture/MaxUV", captureMaxUVLoc } };
}

void SlitScanPlugin::FreeStorage()
{
	if( !chunkTextures.empty() )
		glDeleteTextures( static_cast< GLsizei >( chunkTextures.size() ), chunkTextures.data() );
	chunkTextures.clear();
	chunkSizes.clear();
	history.Reset();
	storageWidth       = 0;
	storageHeight      = 0;
	resizePendingSince = -1.0;
	allocationFailed   = false;
	lastClampLogged    = -1;
	// Nova velikost vhoda (ali DeInitGL): nov zacetek, brez odloga.
	failedAllocationSeconds = -1.0;
	retryGapSeconds         = 0.0;
}

void SlitScanPlugin::LogBudgetClampIfChanged( int neededFrames, int budgetFrames, float framesPerSecond )
{
	if( neededFrames <= budgetFrames )
	{
		lastClampLogged = -1;
		return;
	}
	if( lastClampLogged == budgetFrames )
		return;
	lastClampLogged = budgetFrames;
	const std::uint64_t perFrame = slit::FrameBytes( storageWidth, storageHeight );
	char                buf[ 400 ];
	std::snprintf( buf, sizeof( buf ),
	               "SlitScan: Delay needs %d frames of history at %dx%d (%.1f MB each = %.2f GB), over the %.0f GB per-instance budget -- "
	               "capped at %d frames (~%.2f s at %.0f fps); the ramp is compressed onto that. Lower Quality or Delay for the full delay.",
	               neededFrames, storageWidth, storageHeight, MegaBytes( perFrame ),
	               static_cast< double >( perFrame ) * neededFrames / ( 1024.0 * 1024.0 * 1024.0 ),
	               static_cast< double >( slit::kVramBudgetBytes ) / ( 1024.0 * 1024.0 * 1024.0 ),
	               budgetFrames, budgetFrames / static_cast< double >( framesPerSecond ), framesPerSecond );
	FFGLLog::LogToHost( buf );
}

// A new Quality: build a fresh set of chunks deep enough for what is held and
// what is needed, copy every kept frame across (scaled, one blit each) and
// free the old set -- no flush, the slit-scan carries on. Delayer's
// ReplaceStorage; debounced in UpdateStorage so it happens once per settled
// change, not per slider tick.
void SlitScanPlugin::ReplaceStorage( double now, int width, int height, int neededFrames )
{
	const int maxTotal = std::min( slit::kMaxChunks * maxArrayLayers, slit::kMaxHistoryFrames );
	const int budget   = slit::BudgetFrames( width, height, slit::kVramBudgetBytes, maxTotal );
	// Deep enough for the CURRENT Delay, not for everything held. Changed
	// from Delayer's max( needed, held ): a Quality change reallocates the
	// whole history anyway, so this is the one free moment to give back the
	// VRAM a longer Delay once took (4 s -> 1 s, then Quality touched: 574 ->
	// 303 MB at 1080p). Frames older than the Delay are never shown. At
	// Delay 0 what is held is kept, so capture keeps running and animating
	// Delay back up does not restart from a frozen frame.
	const int depth = neededFrames > 1 ? neededFrames : history.Size();

	std::vector< GLuint > newTextures;
	std::vector< int >    newSizes;
	int                   allocated = 0;
	bool                  failed    = false;
	for( ;; )
	{
		const int layers = slit::NextChunkLayers( static_cast< int >( newSizes.size() ), allocated, depth, budget, maxArrayLayers );
		if( layers <= 0 )
			break;
		const GLuint texture = CreateChunk( layers, width, height );
		if( texture == 0 )
		{
			failed = true;
			break;
		}
		newTextures.push_back( texture );
		newSizes.push_back( layers );
		allocated += layers;
	}

	const std::vector< int >                   oldSizes    = chunkSizes;
	const std::vector< GLuint >                oldTextures = chunkTextures;
	const int                                  oldWidth    = storageWidth;
	const int                                  oldHeight   = storageHeight;
	const std::vector< std::pair< int, int > > copies      = history.Migrate( allocated );

	if( !copies.empty() )
	{
		ScopedFBOBinding fboScope( 0, ScopedFBOBinding::RB_REVERT );
		for( const auto& copy : copies )
		{
			int oc = 0, ol = 0, nc = 0, nl = 0;
			if( !slit::LocateSlot( copy.first, oldSizes, oc, ol ) || !slit::LocateSlot( copy.second, newSizes, nc, nl ) )
				continue;
			glBindFramebuffer( GL_READ_FRAMEBUFFER, copyReadFbo );
			glFramebufferTextureLayer( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, oldTextures[ static_cast< size_t >( oc ) ], 0, ol );
			glBindFramebuffer( GL_DRAW_FRAMEBUFFER, captureFbo );
			glFramebufferTextureLayer( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, newTextures[ static_cast< size_t >( nc ) ], 0, nl );
			glBlitFramebuffer( 0, 0, oldWidth, oldHeight, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_LINEAR );
		}
		glBindFramebuffer( GL_READ_FRAMEBUFFER, copyReadFbo );
		glFramebufferTextureLayer( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0, 0, 0 );
		glBindFramebuffer( GL_DRAW_FRAMEBUFFER, captureFbo );
		glFramebufferTextureLayer( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0, 0, 0 );
	}

	if( !oldTextures.empty() )
		glDeleteTextures( static_cast< GLsizei >( oldTextures.size() ), oldTextures.data() );
	chunkTextures    = newTextures;
	chunkSizes       = newSizes;
	storageWidth     = width;
	storageHeight    = height;
	allocationFailed = failed;// po neuspehu ne poskusa vsak okvir znova
	lastClampLogged  = -1;

	char buf[ 240 ];
	std::snprintf( buf, sizeof( buf ), "SlitScan: history resized %dx%d -> %dx%d, %d frame(s) kept, %d chunk(s), capacity %d (%.0f MB)",
	               oldWidth, oldHeight, width, height, static_cast< int >( copies.size() ), static_cast< int >( newSizes.size() ),
	               allocated, MegaBytes( slit::FrameBytes( width, height ) * static_cast< std::uint64_t >( allocated ) ) );
	FFGLLog::LogToHost( buf );
	NoteAllocationResult( now, failed );
	if( failed )
		LogAllocationFailure( neededFrames );
}

void SlitScanPlugin::UpdateStorage( double now, int width, int height, int neededFrames )
{
	// A new INPUT size flushes: the frames held are of a different picture
	// (another aspect, another composition size), and stretching them into
	// the new one for up to Delay seconds looks like a bug, not an effect.
	// A Quality change keeps them (below).
	if( width != pictureWidth || height != pictureHeight )
	{
		if( pictureWidth != 0 )
		{
			char buf[ 200 ];
			std::snprintf( buf, sizeof( buf ), "SlitScan: input %dx%d -> %dx%d -- history (%d frame(s)) flushed and rebuilt",
			               pictureWidth, pictureHeight, width, height, history.Size() );
			FFGLLog::LogToHost( buf );
		}
		FreeStorage();
		pictureWidth  = width;
		pictureHeight = height;
	}

	int w = 0, h = 0;
	slit::HistorySize( width, height, quality, w, h );

	if( !chunkTextures.empty() && ( w != storageWidth || h != storageHeight ) )
	{
		// Keep playing from the old storage (it is sampled in normalised uv,
		// so a different resolution still lines up) until the value settles.
		if( resizePendingSince < 0.0 || w != pendingWidth || h != pendingHeight )
		{
			resizePendingSince = now;
			pendingWidth       = w;
			pendingHeight      = h;
		}
		if( now - resizePendingSince >= kResizeSettleSeconds )
		{
			ReplaceStorage( now, w, h, neededFrames );
			resizePendingSince = -1.0;
		}
		return;
	}
	if( chunkTextures.empty() && allocationFailed && ( w != storageWidth || h != storageHeight ) )
	{
		// Brez zgodovine ni kaj preseliti, a nova Quality vseeno ponovno
		// poskusi alokacijo, ki je prej spodletela (sicer bi efekt ostal
		// neaktiven do spremembe velikosti vhoda). Z istim odlogom kot zgoraj:
		// premikanje drsnika ali LFO da skoraj vsak okvir nov w, in vsak
		// poskus bi poklical glTexImage3D in zapisal log. Zapah se sprosti
		// sele, ko vrednost miruje kResizeSettleSeconds, torej najvec en
		// poskus na umirjeno vrednost.
		if( resizePendingSince < 0.0 || w != pendingWidth || h != pendingHeight )
		{
			resizePendingSince = now;
			pendingWidth       = w;
			pendingHeight      = h;
		}
		if( now - resizePendingSince < kResizeSettleSeconds )
			return;
		// In ne prej kot retryGapSeconds po zadnjem neuspehu (raste do 60 s):
		// stopnicast ali obcasno ustavljen LFO bi sicer vsako umirjeno vrednost
		// poskusil znova, ob polnem VRAM brez konca. Vrednost ostane "na
		// cakanju"; ko razmik mine in miruje, se poskusi. Ura nazaj (le v
		// testih) ne blokira.
		if( now >= failedAllocationSeconds && now - failedAllocationSeconds < retryGapSeconds )
			return;
		allocationFailed = false;
	}
	resizePendingSince = -1.0;
	if( chunkTextures.empty() )
	{
		storageWidth  = w;
		storageHeight = h;
	}

	const int maxTotal = std::min( slit::kMaxChunks * maxArrayLayers, slit::kMaxHistoryFrames );
	const int budget   = slit::BudgetFrames( w, h, slit::kVramBudgetBytes, maxTotal );
	LogBudgetClampIfChanged( neededFrames, budget, fps.Fps() );
	if( allocationFailed )
		return;

	// At most ONE new chunk a frame: raising Delay costs a chunk allocation,
	// never a copy, and a big jump spreads over a few frames.
	const int layers = slit::NextChunkLayers( static_cast< int >( chunkSizes.size() ), history.Capacity(), neededFrames, budget, maxArrayLayers );
	if( layers <= 0 )
		return;
	const GLuint texture = CreateChunk( layers, w, h );
	NoteAllocationResult( now, texture == 0 );
	if( texture == 0 )
	{
		allocationFailed = true;
		LogAllocationFailure( neededFrames );
		return;
	}
	const int first = history.Capacity();
	chunkTextures.push_back( texture );
	chunkSizes.push_back( layers );
	history.AddSlots( first, layers );

	char buf[ 220 ];
	std::snprintf( buf, sizeof( buf ), "SlitScan: history chunk %d added -- %d layer(s) at %dx%d, capacity %d frames (%.0f MB), %d needed",
	               static_cast< int >( chunkSizes.size() ), layers, w, h, history.Capacity(), MegaBytes( HistoryBytes() ), neededFrames );
	FFGLLog::LogToHost( buf );
}

void SlitScanPlugin::CaptureInput( const FFGLTextureStruct& input, int slot )
{
	int chunk = 0, layer = 0;
	if( !slit::LocateSlot( slot, chunkSizes, chunk, layer ) )
		return;

	OffscreenLayerTarget target( captureFbo, chunkTextures[ static_cast< size_t >( chunk ) ], layer, storageWidth, storageHeight );
	DrawPassthrough( input );
}

// The capture shader is a plain "input through MaxUV" copy, so it doubles as
// the Delay 0 / Mix 0 output pass. Its sampler uniform is set once in InitGL.
void SlitScanPlugin::DrawPassthrough( const FFGLTextureStruct& input )
{
	ScopedShaderBinding     shaderBinding( captureShader.GetGLID() );
	ScopedSamplerActivation activateSampler( 0 );
	Scoped2DTextureBinding  textureBinding( input.Handle );
	const FFGLTexCoords     maxUV = GetMaxGLTexCoords( input );
	glUniform2f( captureMaxUVLoc, maxUV.s, maxUV.t );
	quad.Draw();
}

// Uploads only what changed:
//   - the cycle table (position -> chunk, layer) when the history's
//     structure changed (a chunk added, a flush, a Quality migration) -- a
//     few times per show, not per frame; the per-frame part is one int
//     uniform, the ring head;
//   - the age table when its 1024 values differ from what the GPU holds
//     (in Frames with a full history: never; in Seconds / Beats: when the
//     capture times move, i.e. usually every frame -- 4 KB).
void SlitScanPlugin::UploadTables( const std::vector< float >& ages )
{
	ScopedSamplerActivation activate( 0 );
	if( history.Generation() != uploadedGeneration || !tablesValid )
	{
		const std::vector< int > cycle = history.CycleOrder();
		const int                count = std::min( static_cast< int >( cycle.size() ), slit::kMaxHistoryFrames );
		cycleTable.assign( static_cast< size_t >( std::max( count, 1 ) ) * 2, 0.0f );
		slotPosition.assign( static_cast< size_t >( std::max( history.Capacity(), 1 ) ), 0 );
		for( int p = 0; p < count; ++p )
		{
			const int slot  = cycle[ static_cast< size_t >( p ) ];
			int       chunk = 0, layer = 0;
			if( slit::LocateSlot( slot, chunkSizes, chunk, layer ) )
			{
				cycleTable[ static_cast< size_t >( p ) * 2 + 0 ] = static_cast< float >( chunk );
				cycleTable[ static_cast< size_t >( p ) * 2 + 1 ] = static_cast< float >( layer );
			}
			if( slot >= 0 && slot < static_cast< int >( slotPosition.size() ) )
				slotPosition[ static_cast< size_t >( slot ) ] = p;
		}
		Scoped2DTextureBinding binding( slotTableTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, std::max( count, 1 ), 1, GL_RG, GL_FLOAT, cycleTable.data() );
		uploadedGeneration = history.Generation();
		++cycleUploads;
	}
	if( !tablesValid || ages != uploadedAges )
	{
		Scoped2DTextureBinding binding( ageTableTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, slit::kAgeTableSize, 1, GL_RED, GL_FLOAT, ages.data() );
		uploadedAges = ages;
		++ageUploads;
	}
	tablesValid = true;
}

FFResult SlitScanPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "SlitScan: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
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

	// ---- Time: gap reset, frame rate, BPM ----
	const double now = NowSeconds();
	if( slit::ShouldReset( lastSeconds, now ) )
	{
		char buf[ 160 ];
		std::snprintf( buf, sizeof( buf ), "SlitScan: no frame for %.2f s -- %d stale frame(s) flushed",
		               now - lastSeconds, history.Size() );
		FFGLLog::LogToHost( buf );
		history.Clear();
		fps.Reset();
	}
	lastSeconds = now;
	fps.Tick( now );
	const float      framesPerSecond = fps.Fps();
	const float      hostBpm         = slit::SanitizeBpm( bpm );// FF_SET_BEATINFO, via CFFGLPlugin::SetBeatInfo
	const slit::Unit unit            = slit::UnitFromIndex( unitIndex );
	const int        neededFrames    = slit::FramesNeeded( delay, unit, hostBpm, framesPerSecond );

	// ---- History: size it, then record this frame ----
	UpdateStorage( now, width, height, neededFrames );
	if( history.Capacity() > 0 )
	{
		const int slot = history.Push( now );
		if( slot >= 0 )
		{
			SLITSCAN_TIME_PASS( 0 );
#ifdef SLITSCAN_PASS_TIMING
			if( !skipCapture )
#endif
				CaptureInput( input, slot );
		}
	}

	// ---- Early out: Delay 0 or Mix 0 show the input untouched ----
	// One fetch a pixel instead of the map, two table reads and two history
	// reads. The capture above still runs while storage exists, so animating
	// Delay or Mix back up continues from a current history, not a stale one.
	if( delay <= 0.0f || mix <= 0.0f )
	{
		SLITSCAN_TIME_PASS( 2 );
		DrawPassthrough( input );
	}
	else
	{
		// ---- Fraction -> age, position -> slot ----
		slit::FillAgeTable( ageTable, delay, unit, hostBpm, framesPerSecond, history, history.Capacity(), now );
		{
			SLITSCAN_TIME_PASS( 1 );
			UploadTables( ageTable );
		}
		const int frames   = std::min( history.Size(), slit::kMaxHistoryFrames );
		int       ringHead = 0;
		if( frames > 0 )
		{
			const int slot = history.AtAge( 0 ).slot;
			if( slot >= 0 && slot < static_cast< int >( slotPosition.size() ) )
				ringHead = slotPosition[ static_cast< size_t >( slot ) ];
		}

		// ---- The slit-scan pass, into whatever the host has bound ----
		SLITSCAN_TIME_PASS( 2 );
		ScopedShaderBinding shaderBinding( shader.GetGLID() );

		// Units 1..2 and every Ring unit the shader declares must hold a
		// texture each frame: the host owns the units between our calls. The
		// chunks are bound where they exist, the 1x1 dummy elsewhere; only
		// the units that held something real are cleared afterwards, so no
		// history texture stays bound outside our call.
		const int chunks = static_cast< int >( chunkTextures.size() );
		glActiveTexture( GL_TEXTURE0 + kAgeTableUnit );
		glBindTexture( GL_TEXTURE_2D, ageTableTexture );
		glActiveTexture( GL_TEXTURE0 + kSlotTableUnit );
		glBindTexture( GL_TEXTURE_2D, slotTableTexture );
		for( int c = 0; c < slit::kMaxChunks; ++c )
		{
			glActiveTexture( static_cast< GLenum >( GL_TEXTURE0 + kRingUnitBase + c ) );
			glBindTexture( GL_TEXTURE_2D_ARRAY, c < chunks ? chunkTextures[ static_cast< size_t >( c ) ] : dummyArray );
		}
		glActiveTexture( GL_TEXTURE0 );

		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );

		// Locations cached in InitGL; sampler units and AgeTableSize are
		// program state, set there once.
		glUniform2f( loc.maxUV, maxUV.s, maxUV.t );
		glUniform2f( loc.pictureSize, static_cast< float >( width ), static_cast< float >( height ) );
		glUniform1i( loc.historyFrames, frames );
		glUniform1i( loc.ringHead, ringHead );
		glUniform1i( loc.ringLength, std::max( std::min( history.Capacity(), slit::kMaxHistoryFrames ), 1 ) );
		glUniform1i( loc.mapMode, mapIndex );
		glUniform1i( loc.reverse, reverse ? 1 : 0 );
		glUniform1f( loc.curveExponent, slit::CurveExponent( curve ) );
		glUniform1i( loc.steps, RoundToInt( steps ) );
		glUniform2f( loc.center, centerX / 100.0f, centerY / 100.0f );
		glUniform1f( loc.mix, mix / 100.0f );
		quad.Draw();

		for( int c = std::min( chunks, slit::kMaxChunks ) - 1; c >= 0; --c )
		{
			glActiveTexture( static_cast< GLenum >( GL_TEXTURE0 + kRingUnitBase + c ) );
			glBindTexture( GL_TEXTURE_2D_ARRAY, 0 );
		}
		glActiveTexture( GL_TEXTURE0 + kSlotTableUnit );
		glBindTexture( GL_TEXTURE_2D, 0 );
		glActiveTexture( GL_TEXTURE0 + kAgeTableUnit );
		glBindTexture( GL_TEXTURE_2D, 0 );
		glActiveTexture( GL_TEXTURE0 );
	}

	if( !loggedFirstRender )
	{
		loggedFirstRender = true;
		char buf[ 400 ];
		std::snprintf( buf, sizeof( buf ),
		               "SlitScan: first render -- tex %ux%u (hw %ux%u) | Delay %.2f %s = %.3f s at %.0f fps / %.1f BPM, %d frame(s) needed | "
		               "map %d reverse %d curve %.2f steps %.0f center %.0f,%.0f mix %.0f | history %dx%d capacity %d (%.0f MB)",
		               input.Width, input.Height, input.HardwareWidth, input.HardwareHeight,
		               delay, slit::UnitLabel( unit ), slit::DelaySeconds( delay, unit, hostBpm, framesPerSecond ), framesPerSecond, hostBpm, neededFrames,
		               mapIndex, reverse ? 1 : 0, curve, steps, centerX, centerY, mix,
		               storageWidth, storageHeight, history.Capacity(), MegaBytes( HistoryBytes() ) );
		FFGLLog::LogToHost( buf );
	}

	return FF_SUCCESS;
}

FFResult SlitScanPlugin::DeInitGL()
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );
	FreeStorage();
	pictureWidth  = 0;
	pictureHeight = 0;
	if( ageTableTexture != 0 )
		glDeleteTextures( 1, &ageTableTexture );
	if( slotTableTexture != 0 )
		glDeleteTextures( 1, &slotTableTexture );
	if( dummyArray != 0 )
		glDeleteTextures( 1, &dummyArray );
	ageTableTexture  = 0;
	slotTableTexture = 0;
	dummyArray       = 0;
	if( captureFbo != 0 )
		glDeleteFramebuffers( 1, &captureFbo );
	if( copyReadFbo != 0 )
		glDeleteFramebuffers( 1, &copyReadFbo );
	captureFbo  = 0;
	copyReadFbo = 0;
	shader.FreeGLResources();
	captureShader.FreeGLResources();
	quad.Release();
	lastSeconds = -1.0;
	fps.Reset();
	tablesValid = false;
	return FF_SUCCESS;
}

FFResult SlitScanPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );
	// Real units in, already inside the declared range; clamped anyway because
	// MIDI/OSC and old compositions are not trusted. NaN falls to the minimum.
	if( !std::isfinite( value ) )
		value = 0.0f;
	switch( dwIndex )
	{
	case PT_DELAY:
		delay = std::min( std::max( value, kDelayMin ), kDelayMax );
		break;
	case PT_UNIT:
		unitIndex = std::min( std::max( RoundToInt( value ), 0 ), 2 );
		UpdateDelayDisplayName();
		break;
	case PT_MAP:
		mapIndex = std::min( std::max( RoundToInt( value ), 0 ), kMapCount - 1 );
		break;
	case PT_REVERSE:
		reverse = value > 0.5f;
		break;
	case PT_CURVE:
		curve = std::min( std::max( value, kCurveMin ), kCurveMax );
		break;
	case PT_STEPS:
		// Stored raw so the host's slider never snaps; rounded where consumed.
		steps = std::min( std::max( value, kStepsMin ), kStepsMax );
		break;
	case PT_CENTER_X:
		centerX = std::min( std::max( value, kCenterMin ), kCenterMax );
		break;
	case PT_CENTER_Y:
		centerY = std::min( std::max( value, kCenterMin ), kCenterMax );
		break;
	case PT_QUALITY:
		quality = std::min( std::max( value, kQualityMin ), kQualityMax );
		break;
	case PT_MIX:
		mix = std::min( std::max( value, kMixMin ), kMixMax );
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the instance before InitGL on any
		// failing setter, silently.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "SlitScan: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult SlitScanPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	std::lock_guard< std::recursive_mutex > lock( stateMutex );
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "SlitScan: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float SlitScanPlugin::GetFloatParameter( unsigned int index )
{
	// Scalars only, no lock (the root CLAUDE.md's rule for getters).
	switch( index )
	{
	case PT_DELAY:
		return delay;
	case PT_UNIT:
		return static_cast< float >( unitIndex );
	case PT_MAP:
		return static_cast< float >( mapIndex );
	case PT_REVERSE:
		return reverse ? 1.0f : 0.0f;
	case PT_CURVE:
		return curve;
	case PT_STEPS:
		return steps;
	case PT_CENTER_X:
		return centerX;
	case PT_CENTER_Y:
		return centerY;
	case PT_QUALITY:
		return quality;
	case PT_MIX:
		return mix;
	}
	return 0.0f;
}
