#include "BlobTrackPlugin.h"
#include "BlobFont.h"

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
// don't insert"). This list, and every option list, is append-only from its
// first release.
constexpr unsigned int PT_SOURCE     = 0;
constexpr unsigned int PT_THRESHOLD  = 1;
constexpr unsigned int PT_SOFTNESS   = 2;
constexpr unsigned int PT_KEY_HUE    = 3;
constexpr unsigned int PT_ADAPT      = 4;
constexpr unsigned int PT_MIN_SIZE   = 5;
constexpr unsigned int PT_MAX_SIZE   = 6;
constexpr unsigned int PT_MAX_BLOBS  = 7;
constexpr unsigned int PT_MAX_MOVE   = 8;
constexpr unsigned int PT_SMOOTHING  = 9;
constexpr unsigned int PT_LINGER     = 10;
constexpr unsigned int PT_UNIT       = 11;
constexpr unsigned int PT_STYLE      = 12;
constexpr unsigned int PT_FILL       = 13;
constexpr unsigned int PT_LINES      = 14;
constexpr unsigned int PT_LABELS     = 15;
constexpr unsigned int PT_COLOR_HUE  = 16;// Hue/Saturation/Brightness/Alpha, four consecutive:
constexpr unsigned int PT_COLOR_SAT  = 17;// the only combination Resolume draws as one
constexpr unsigned int PT_COLOR_BRI  = 18;// colour swatch (Outliner's ColorParam.h)
constexpr unsigned int PT_COLOR_ALPHA = 19;
constexpr unsigned int PT_LINE_WIDTH = 20;
constexpr unsigned int PT_FONT_SIZE  = 21;
constexpr unsigned int PT_BACKGROUND = 22;
constexpr unsigned int PT_MIX        = 23;

// Ranges are what a show actually uses, because a Resolume slider is dragged,
// not typed: a wider range only buys a coarser mouse.
constexpr float kThresholdMin = 0.0f, kThresholdMax = 1.0f;
constexpr float kSoftnessMin  = 0.0f, kSoftnessMax  = 4.0f;  // mask cells (12 px at 1080p)
constexpr float kKeyHueMin    = 0.0f, kKeyHueMax    = 360.0f;// degrees
constexpr float kAdaptMin     = 0.0f, kAdaptMax     = 8.0f;  // 0 = plain frame difference
constexpr float kMinSizeMin   = 0.0f, kMinSizeMax   = 20.0f; // % of frame height
constexpr float kMaxSizeMin   = 5.0f, kMaxSizeMax   = 100.0f;
constexpr float kMaxBlobsMin  = 1.0f, kMaxBlobsMax  = 64.0f;
constexpr float kMaxMoveMin   = 1.0f, kMaxMoveMax   = 50.0f; // % of frame height
constexpr float kSmoothingMin = 0.0f, kSmoothingMax = 2.0f;  // time units
constexpr float kLingerMin    = 0.0f, kLingerMax    = 4.0f;  // time units
constexpr float kLineWidthMin = 0.5f, kLineWidthMax = 8.0f;  // px
constexpr float kFontSizeMin  = 1.0f, kFontSizeMax  = 6.0f;  // font pixel size in px
constexpr float kMixMin       = 0.0f, kMixMax       = 100.0f;

// The mask is 160 cells across whatever the input's size: blob tracking needs
// shape, not detail (the TouchDesigner advice is to shrink hard), and 14 400
// cells label in well under a tenth of a millisecond.
constexpr int kMaskColumns = 160;
// Background = Dimmed shows the clip at this brightness behind the marks.
constexpr float kDim = 0.3f;
// Every instance is 32 bytes; 16 k covers 64 blobs with All lines (2 016
// segments), Crosshair and three-line labels with room to spare.
constexpr size_t kMaxInstances = 16384;
// Števci readbacka se preverijo enkrat na tako dolgo okno (sekunde): dovolj,
// da se tiha degradacija vidi, nič na sličico.
constexpr double kStatsLogSeconds = 10.0;
// Not-ready in discarded (prehiteni) sta normalno stanje "GPU eno sličico
// zadaj"; težava sta šele, ko je katerega v oknu več kot 1/kLateShareDivisor
// izdanih (10 %) in več kot kRingSize (okno z zelo malo izdanimi, npr. skoraj
// ves čas Mix 0, ne sproži vrstice zaradi enega samega). Zavrženi ob resetu
// (resetDiscards) in not-ready v prvih kRingSize sličicah po resetu
// (notReadyAfterReset) sploh ne štejejo: Mix, ki utripa med 0 in več, jih da
// po enega ali dva na utrip.
constexpr int kLateShareDivisor = 10;
// Najmanjši razmik med zaporednimi vrsticami "periodic" (sekunde): vsaka
// izpisana vrstica premakne na naslednjega, mir tako dolg kot trenutni razmik
// vrne na prvega.
constexpr double kStatsReportGaps[] = { 10.0, 60.0, 600.0 };
constexpr int    kStatsReportGapCount = static_cast< int >( sizeof( kStatsReportGaps ) / sizeof( kStatsReportGaps[ 0 ] ) );
// Toliko sličic z Unit = Beats brez SetBeatInfo, preden enkrat zapišemo, da
// teče na privzetih 120 BPM (kdaj Arena pošlje beat info, še ni izmerjeno).
constexpr int kBpmMissingFrames = 120;

// Mapa s shaderji. Razvojna gradnja bere izvorno mapo (BLOBTRACK_SHADER_DIR),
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
	return BLOBTRACK_SHADER_DIR;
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

// Enkraten pregled vezanega FBO po (re)alokaciji, nikoli na sličico: nepopoln
// FBO bi sicer tiho risal nikamor.
void LogIfIncomplete( const char* what )
{
	const GLenum status = glCheckFramebufferStatus( GL_FRAMEBUFFER );
	if( status == GL_FRAMEBUFFER_COMPLETE )
		return;
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "BlobTrack: WARNING %s FBO incomplete (status 0x%04x)", what, static_cast< unsigned >( status ) );
	FFGLLog::LogToHost( buf );
}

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

int ClampOption( float value, int count )
{
	return std::min( std::max( RoundToInt( Clamp( value, 0.0f, static_cast< float >( count - 1 ) ) ), 0 ), count - 1 );
}

void HsbToRgb( float h, float s, float v, float& r, float& g, float& b )
{
	h        = h - std::floor( h );
	float hh = h * 6.0f;
	int   i  = static_cast< int >( hh ) % 6;
	float f  = hh - std::floor( hh );
	float p = v * ( 1.0f - s ), q = v * ( 1.0f - s * f ), t = v * ( 1.0f - s * ( 1.0f - f ) );
	switch( i )
	{
	case 0: r = v, g = t, b = p; break;
	case 1: r = q, g = v, b = p; break;
	case 2: r = p, g = v, b = t; break;
	case 3: r = p, g = q, b = v; break;
	case 4: r = t, g = p, b = v; break;
	default: r = v, g = p, b = q; break;
	}
}

GLuint MakeTexture( int width, int height, GLint internalFormat, GLenum format, GLenum type, GLint filter, const void* data = nullptr )
{
	GLuint texture = 0;
	glGenTextures( 1, &texture );
	glBindTexture( GL_TEXTURE_2D, texture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, internalFormat, width, height, 0, format, type, data );
	return texture;
}

// Uniform indices; the name tables must list them in the same order.
enum
{
	UV_INPUT = 0,
	UV_BACKGROUND,
	UV_MAX_UV,
	UV_INPUT_TEXEL,
	UV_CELL_UV,
	UV_TAPS,
	UV_SOURCE,
	UV_KEY_HUE,
	UV_KEEP
};
const char* const kValueNames[] = { "InputTexture", "BackgroundTexture", "MaxUV", "InputTexel", "CellUV", "Taps", "Source", "KeyHue", "Keep" };

enum
{
	UM_VALUE = 0,
	UM_VALUE_TEXEL,
	UM_SOFTNESS,
	UM_THRESHOLD
};
const char* const kMaskNames[] = { "ValueTexture", "ValueTexel", "Softness", "Threshold" };

enum
{
	UL_FONT = 0,
	UL_VIEWPORT_PX
};
const char* const kOverlayNames[] = { "FontAtlas", "ViewportPx" };

enum
{
	UO_INPUT = 0,
	UO_OVERLAY,
	UO_MAX_UV,
	UO_BACKGROUND,
	UO_FILL,
	UO_COLOR,
	UO_DIM,
	UO_MIX,
	UO_HAS_OVERLAY,
	UO_OVERLAY_BOX,
	UO_OVERLAY_SIZE
};
const char* const kOutputNames[] = { "InputTexture", "OverlayTexture", "MaxUV", "Background", "FillMode", "Color", "Dim", "Mix", "HasOverlay", "OverlayBox", "OverlaySize" };

template< int N >
void LoadLocations( GLint ( &loc )[ N ], const ffglex::FFGLShader& shader, const char* const ( &names )[ N ] )
{
	for( int i = 0; i < N; ++i )
		loc[ i ] = glGetUniformLocation( shader.GetGLID(), names[ i ] );
}

// Everything this effect touches that the ffglex scoped helpers do not put
// back as they found it (they reset to 0, FFGL's default, not necessarily
// the host's). Saved once at the top of ProcessOpenGL, restored on every way
// out. LumaLines' guard plus the pixel-pack buffer, pack alignment and array
// buffer the readback and the instance upload use.
class GLStateGuard
{
public:
	GLStateGuard()
	{
		glGetIntegerv( GL_CURRENT_PROGRAM, &program );
		glGetIntegerv( GL_VERTEX_ARRAY_BINDING, &vao );
		glGetIntegerv( GL_ARRAY_BUFFER_BINDING, &arrayBuffer );
		glGetIntegerv( GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer );
		glGetIntegerv( GL_PACK_ALIGNMENT, &packAlignment );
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
		glGetIntegerv( GL_SCISSOR_BOX, scissorBox );
		glGetBooleanv( GL_COLOR_WRITEMASK, colorMask );
		glGetIntegerv( GL_BLEND_SRC_RGB, &blendSrcRgb );
		glGetIntegerv( GL_BLEND_DST_RGB, &blendDstRgb );
		glGetIntegerv( GL_BLEND_SRC_ALPHA, &blendSrcAlpha );
		glGetIntegerv( GL_BLEND_DST_ALPHA, &blendDstAlpha );
		glGetIntegerv( GL_BLEND_EQUATION_RGB, &blendEqRgb );
		glGetIntegerv( GL_BLEND_EQUATION_ALPHA, &blendEqAlpha );
		glGetFloatv( GL_COLOR_CLEAR_VALUE, clearColor );

		// A host that culls, scissors, depth-tests or masks colour would cut our passes.
		glDisable( GL_CULL_FACE );
		glDisable( GL_SCISSOR_TEST );
		glDisable( GL_DEPTH_TEST );
		glDisable( GL_BLEND );
		glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	}
	~GLStateGuard()
	{
		glUseProgram( static_cast< GLuint >( program ) );
		glBindVertexArray( static_cast< GLuint >( vao ) );
		glBindBuffer( GL_ARRAY_BUFFER, static_cast< GLuint >( arrayBuffer ) );
		glBindBuffer( GL_PIXEL_PACK_BUFFER, static_cast< GLuint >( packBuffer ) );
		glPixelStorei( GL_PACK_ALIGNMENT, packAlignment );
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
		glScissor( scissorBox[ 0 ], scissorBox[ 1 ], scissorBox[ 2 ], scissorBox[ 3 ] );
		glColorMask( colorMask[ 0 ], colorMask[ 1 ], colorMask[ 2 ], colorMask[ 3 ] );
		glBlendFuncSeparate( static_cast< GLenum >( blendSrcRgb ), static_cast< GLenum >( blendDstRgb ),
		                     static_cast< GLenum >( blendSrcAlpha ), static_cast< GLenum >( blendDstAlpha ) );
		glBlendEquationSeparate( static_cast< GLenum >( blendEqRgb ), static_cast< GLenum >( blendEqAlpha ) );
		glClearColor( clearColor[ 0 ], clearColor[ 1 ], clearColor[ 2 ], clearColor[ 3 ] );
	}

private:
	static void Toggle( GLenum cap, GLboolean on )
	{
		if( on )
			glEnable( cap );
		else
			glDisable( cap );
	}

	static constexpr int kUnits = 2;// every unit we bind anything to
	GLint     program = 0, vao = 0, arrayBuffer = 0, packBuffer = 0, packAlignment = 4, activeTexture = GL_TEXTURE0;
	GLint     textures[ kUnits ] = { 0, 0 };
	GLint     drawFbo = 0, readFbo = 0;
	GLint     viewport[ 4 ] = { 0, 0, 0, 0 };
	GLint     scissorBox[ 4 ] = { 0, 0, 0, 0 };
	GLboolean depthTest = GL_FALSE, blend = GL_FALSE, cullFace = GL_FALSE, scissor = GL_FALSE;
	GLboolean colorMask[ 4 ] = { GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE };
	GLint     blendSrcRgb = GL_ONE, blendDstRgb = GL_ZERO, blendSrcAlpha = GL_ONE, blendDstAlpha = GL_ZERO;
	GLint     blendEqRgb = GL_FUNC_ADD, blendEqAlpha = GL_FUNC_ADD;
	GLfloat   clearColor[ 4 ] = { 0, 0, 0, 0 };
};

void Bind( int unit, GLuint texture )
{
	glActiveTexture( GL_TEXTURE0 + unit );
	glBindTexture( GL_TEXTURE_2D, texture );
}

}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< BlobTrackPlugin >,
	"P6BT",                                          // Plugin unique ID (max 4 chars) -- never change it
	"P6 Overlay Blobs",                                // Plugin name (max 16 chars)
	2,                                               // API major version
	1,                                               // API minor version
	1,                                               // Plugin major version
	0,                                               // Plugin minor version
	FF_EFFECT,                                       // Plugin type
	"Blob tracking overlay: boxes, lines and labels follow the bright or moving parts",// Description
	"Planet 6 -- github.com/planet-6"                // About
);

// A ranged parameter speaks REAL units in both directions (root CLAUDE.md of
// the Advanced Output plugins: "SetParamRange means the parameter speaks REAL
// units"). SetParamInfo clamps a FF_TYPE_STANDARD default into 0..1, so a
// default outside that window is written back afterwards -- the SDK's own
// workaround for its own clamp.
void BlobTrackPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

BlobTrackPlugin::BlobTrackPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	SetParamInfo( PT_SOURCE, "Source", FF_TYPE_OPTION, static_cast< float >( source ) );
	SetParamElements( PT_SOURCE, { "Brightness", "Motion", "Color", "Darkness" }, { 0.0f, 1.0f, 2.0f, 3.0f }, false );
	AddRangedParam( PT_THRESHOLD, "Threshold", threshold, kThresholdMin, kThresholdMax );
	AddRangedParam( PT_SOFTNESS, "Softness", softness, kSoftnessMin, kSoftnessMax );
	AddRangedParam( PT_KEY_HUE, "Key Hue", keyHue, kKeyHueMin, kKeyHueMax );
	AddRangedParam( PT_ADAPT, "Adapt", adapt, kAdaptMin, kAdaptMax );
	AddRangedParam( PT_MIN_SIZE, "Min Size", minSize, kMinSizeMin, kMinSizeMax );
	AddRangedParam( PT_MAX_SIZE, "Max Size", maxSize, kMaxSizeMin, kMaxSizeMax );
	// A count, but a slider: FF_TYPE_INTEGER is a -/+ stepper in Arena.
	AddRangedParam( PT_MAX_BLOBS, "Max Blobs", maxBlobs, kMaxBlobsMin, kMaxBlobsMax );
	AddRangedParam( PT_MAX_MOVE, "Max Move", maxMove, kMaxMoveMin, kMaxMoveMax );
	AddRangedParam( PT_SMOOTHING, "Smoothing", smoothing, kSmoothingMin, kSmoothingMax );
	AddRangedParam( PT_LINGER, "Linger", linger, kLingerMin, kLingerMax );

	SetParamInfo( PT_UNIT, "Unit", FF_TYPE_OPTION, static_cast< float >( unitIndex ) );
	SetParamElements( PT_UNIT, { "Frames", "Seconds", "Beats" }, { 0.0f, 1.0f, 2.0f }, false );

	SetParamInfo( PT_STYLE, "Style", FF_TYPE_OPTION, static_cast< float >( style ) );
	SetParamElements( PT_STYLE, { "Box", "Corners", "Circle", "Crosshair" }, { 0.0f, 1.0f, 2.0f, 3.0f }, false );
	SetParamInfo( PT_FILL, "Fill", FF_TYPE_OPTION, static_cast< float >( fillMode ) );
	SetParamElements( PT_FILL, { "None", "Tint", "Invert" }, { 0.0f, 1.0f, 2.0f }, false );
	SetParamInfo( PT_LINES, "Lines", FF_TYPE_OPTION, static_cast< float >( linesMode ) );
	SetParamElements( PT_LINES, { "None", "Nearest", "All", "Chain" }, { 0.0f, 1.0f, 2.0f, 3.0f }, false );
	SetParamInfo( PT_LABELS, "Labels", FF_TYPE_OPTION, static_cast< float >( labelsMode ) );
	SetParamElements( PT_LABELS, { "None", "ID", "Coordinates", "Size", "All" }, { 0.0f, 1.0f, 2.0f, 3.0f, 4.0f }, false );

	SetParamInfo( PT_COLOR_HUE, "Color Hue", FF_TYPE_HUE, colorH );
	SetParamInfo( PT_COLOR_SAT, "Color Saturation", FF_TYPE_SATURATION, colorS );
	SetParamInfo( PT_COLOR_BRI, "Color Brightness", FF_TYPE_BRIGHTNESS, colorB );
	SetParamInfo( PT_COLOR_ALPHA, "Color Alpha", FF_TYPE_ALPHA, colorA );

	AddRangedParam( PT_LINE_WIDTH, "Line Width", lineWidth, kLineWidthMin, kLineWidthMax );
	AddRangedParam( PT_FONT_SIZE, "Font Size", fontSize, kFontSizeMin, kFontSizeMax );

	SetParamInfo( PT_BACKGROUND, "Background", FF_TYPE_OPTION, static_cast< float >( backgroundMode ) );
	SetParamElements( PT_BACKGROUND, { "Clip", "Dimmed", "Black", "Transparent" }, { 0.0f, 1.0f, 2.0f, 3.0f }, false );

	AddRangedParam( PT_MIX, "Mix", mix, kMixMin, kMixMax );

	UpdateTimeDisplayNames();
	UpdateSourceVisibility( false );

	instances.reserve( kMaxInstances );

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "BlobTrack: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

BlobTrackPlugin::~BlobTrackPlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "BlobTrack: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

void BlobTrackPlugin::SetBeatInfo( float newBpm, float newBarPhase )
{
	CFFGLPlugin::SetBeatInfo( newBpm, newBarPhase );
	beatInfoSeen.store( true, std::memory_order_release );
}

// BPM brez SetBeatInfo je tiho SDK-jevih 120. Enkrat zapiše prvo vrednost od
// gostitelja (in kaj iz nje naredi SanitizeBpm), in enkrat, če je Unit = Beats
// po kBpmMissingFrames sličicah še vedno brez nje. Na sličico le par primerjav.
void BlobTrackPlugin::LogBpmOnce( bool beatsInUse )
{
	if( loggedBpmArrived )
		return;
	char buf[ 192 ];
	if( beatInfoSeen.load( std::memory_order_acquire ) )
	{
		loggedBpmArrived = true;
		std::snprintf( buf, sizeof( buf ), "BlobTrack: bpm %.2f from the host (used as %.1f)",
		               static_cast< double >( bpm ), static_cast< double >( blobmath::SanitizeBpm( bpm ) ) );
		FFGLLog::LogToHost( buf );
		return;
	}
	if( beatsInUse && !loggedBpmMissing && ++beatsFramesWithoutBpm >= kBpmMissingFrames )
	{
		loggedBpmMissing = true;
		std::snprintf( buf, sizeof( buf ), "BlobTrack: WARNING Unit is Beats but the host has sent no BPM after %d frames -- using the %.0f BPM fallback",
		               kBpmMissingFrames, static_cast< double >( blobmath::SanitizeBpm( bpm ) ) );
		FFGLLog::LogToHost( buf );
	}
}

void BlobTrackPlugin::LogReadbackStats( const char* when )
{
	char buf[ 320 ];
	std::snprintf( buf, sizeof( buf ),
	               "BlobTrack: readback (%s) -- issued %d consumed %d not-ready %d skipped %d discarded %d reset-discards %d not-ready-after-reset %d "
	               "map-failures %d fence-failures %d, last latency %d frame(s)",
	               when, stats.issued, stats.consumed, stats.notReady, stats.skipped, stats.discarded, stats.resetDiscards, stats.notReadyAfterReset,
	               stats.mapFailures, stats.fenceFailures, stats.lastLatency );
	FFGLLog::LogToHost( buf );
}

// Enkrat na okno kStatsLogSeconds (klicano iz ProcessOpenGL, ne na sličico):
// primerja števce s tistimi ob začetku okna. Prava napaka je vsaka sprememba
// skipped / map / fence failures; zaostajanje GPU šteje le, če not-ready ali
// discarded (prehiteni, brez zavrženih ob resetu) preseže ~10 % izdanih v
// oknu (posamezna zamuda ne). Ponovljene vrstice se redčijo po
// kStatsReportGaps.
void BlobTrackPlugin::CheckReadbackStats( double now )
{
	const ReadbackStats& before    = statsWindowStart;
	const int            issued    = stats.issued - before.issued;
	const int            notReady  = stats.notReady - before.notReady;
	const int            discarded = stats.discarded - before.discarded;
	const bool           failed    = stats.skipped != before.skipped || stats.mapFailures != before.mapFailures ||
	                                 stats.fenceFailures != before.fenceFailures;
	const bool           late      = std::max( notReady, discarded ) > std::max( issued / kLateShareDivisor, kRingSize );
	const bool           problem   = failed || late;
	statsLoggedSeconds             = now;
	statsWindowStart               = stats;
	if( problem )
		statsProblemSeconds = now;

	const double gap = kStatsReportGaps[ statsBackoff ];
	if( !loggedStatsHealth )
	{
		// Zdravstvena vrstica pride vedno; če že kaže težavo, šteje kot prva
		// prijava, da naslednja čaka na daljši razmik.
		loggedStatsHealth = true;
		LogReadbackStats( "health" );
		if( problem )
		{
			statsReportedSeconds = now;
			statsBackoff         = std::min( statsBackoff + 1, kStatsReportGapCount - 1 );
		}
	}
	else if( problem )
	{
		if( now - statsReportedSeconds >= gap )
		{
			statsReportedSeconds = now;
			statsBackoff         = std::min( statsBackoff + 1, kStatsReportGapCount - 1 );
			LogReadbackStats( "periodic" );
		}
	}
	else if( now - statsProblemSeconds >= gap )
		statsBackoff = 0;// toliko časa mirno, kot je bil razmik: spet od začetka
}

// Nova instanca GL (DeInitGL, potem InitGL) spet začne z zdravstveno vrstico
// in novim oknom (statsWindowStart nastavi prva sličica, ker je
// statsLoggedSeconds < 0). Števci sami ostanejo (vrstica DeInitGL kaže skupne).
void BlobTrackPlugin::ResetStatsLog()
{
	statsLoggedSeconds   = -1.0;
	statsReportedSeconds = -1.0e9;
	statsProblemSeconds  = -1.0e9;
	statsBackoff         = 0;
	loggedStatsHealth    = false;
}

void BlobTrackPlugin::SetClockForTests( std::function< double() > clock )
{
	testClock = std::move( clock );
}

double BlobTrackPlugin::NowSeconds() const
{
	if( testClock )
		return testClock();
	static const auto origin = std::chrono::steady_clock::now();
	return std::chrono::duration< double >( std::chrono::steady_clock::now() - origin ).count();
}

// The labels say what the numbers mean, like Delayer's "Delay (beats)".
// SetParamDisplayName only flags a pending host event, so it is safe from a
// setter on the host's input thread.
void BlobTrackPlugin::UpdateTimeDisplayNames()
{
	const std::string unit = blobmath::UnitLabel( blobmath::UnitFromIndex( unitIndex ) );
	SetParamDisplayName( PT_ADAPT, "Adapt (" + unit + ")", true );
	SetParamDisplayName( PT_SMOOTHING, "Smoothing (" + unit + ")", true );
	SetParamDisplayName( PT_LINGER, "Linger (" + unit + ")", true );
}

// Key Hue only means something for Color, Adapt only for Motion; hidden
// otherwise so the panel shows what the current Source listens to. Like
// SetParamDisplayName this only flags a host event: safe from a setter.
void BlobTrackPlugin::UpdateSourceVisibility( bool raiseEvent )
{
	SetParamVisibility( PT_KEY_HUE, source == 2, raiseEvent );
	SetParamVisibility( PT_ADAPT, source == 1, raiseEvent );
}

FFResult BlobTrackPlugin::InitGL( const FFGLViewportStruct* vp )
{
	const std::string quadVert    = kGLSLVersion + LoadShaderFile( "blobtrack_quad.vert" );
	const std::string valueFrag   = kGLSLVersion + LoadShaderFile( "blobtrack_value.frag" );
	const std::string maskFrag    = kGLSLVersion + LoadShaderFile( "blobtrack_mask.frag" );
	const std::string overlayVert = kGLSLVersion + LoadShaderFile( "blobtrack_overlay.vert" );
	const std::string overlayFrag = kGLSLVersion + LoadShaderFile( "blobtrack_overlay.frag" );
	const std::string outputFrag  = kGLSLVersion + LoadShaderFile( "blobtrack_output.frag" );

	{
		char buf[ 320 ];
		std::snprintf( buf, sizeof( buf ), "BlobTrack: InitGL -- quad %zu, value %zu, mask %zu, overlay %zu+%zu, output %zu bytes, viewport %ux%u",
		               quadVert.size(), valueFrag.size(), maskFrag.size(), overlayVert.size(), overlayFrag.size(), outputFrag.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !valueShader.Compile( quadVert.c_str(), valueFrag.c_str() ) ||
	    !maskShader.Compile( quadVert.c_str(), maskFrag.c_str() ) ||
	    !overlayShader.Compile( overlayVert.c_str(), overlayFrag.c_str() ) ||
	    !outputShader.Compile( quadVert.c_str(), outputFrag.c_str() ) )
	{
		FFGLLog::LogToHost( "BlobTrack: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "BlobTrack: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}
	LoadLocations( valueLoc, valueShader, kValueNames );
	LoadLocations( maskLoc, maskShader, kMaskNames );
	LoadLocations( overlayLoc, overlayShader, kOverlayNames );
	LoadLocations( outputLoc, outputShader, kOutputNames );

	// Sampler units never change: set once, in the program object.
	{
		ScopedShaderBinding bind( valueShader.GetGLID() );
		glUniform1i( valueLoc[ UV_INPUT ], 0 );
		glUniform1i( valueLoc[ UV_BACKGROUND ], 1 );
	}
	{
		ScopedShaderBinding bind( maskShader.GetGLID() );
		glUniform1i( maskLoc[ UM_VALUE ], 0 );
	}
	{
		ScopedShaderBinding bind( overlayShader.GetGLID() );
		glUniform1i( overlayLoc[ UL_FONT ], 0 );
	}
	{
		ScopedShaderBinding bind( outputShader.GetGLID() );
		glUniform1i( outputLoc[ UO_INPUT ], 0 );
		glUniform1i( outputLoc[ UO_OVERLAY ], 1 );
		glUniform1f( outputLoc[ UO_DIM ], kDim );
	}

	GLint savedTexture = 0, savedVao = 0, savedArray = 0, savedPack = 0, savedUnpackAlign = 4;
	glGetIntegerv( GL_TEXTURE_BINDING_2D, &savedTexture );
	glGetIntegerv( GL_VERTEX_ARRAY_BINDING, &savedVao );
	glGetIntegerv( GL_ARRAY_BUFFER_BINDING, &savedArray );
	glGetIntegerv( GL_PIXEL_PACK_BUFFER_BINDING, &savedPack );
	glGetIntegerv( GL_UNPACK_ALIGNMENT, &savedUnpackAlign );

	// The font, once: 768 x 8 bytes.
	{
		std::vector< std::uint8_t > atlas;
		blobfont::BuildAtlas( atlas );
		glPixelStorei( GL_UNPACK_ALIGNMENT, 1 );
		fontTex = MakeTexture( blobfont::kAtlasW, blobfont::kAtlasH, GL_R8, GL_RED, GL_UNSIGNED_BYTE, GL_NEAREST, atlas.data() );
		glPixelStorei( GL_UNPACK_ALIGNMENT, savedUnpackAlign );
	}

	// The instance stream: two vec4 per instance, divisor 1, set up once.
	glGenVertexArrays( 1, &overlayVao );
	glGenBuffers( 1, &overlayVbo );
	glBindVertexArray( overlayVao );
	glBindBuffer( GL_ARRAY_BUFFER, overlayVbo );
	glBufferData( GL_ARRAY_BUFFER, static_cast< GLsizeiptr >( kMaxInstances * sizeof( blobmath::Instance ) ), nullptr, GL_STREAM_DRAW );
	glEnableVertexAttribArray( 0 );
	glVertexAttribPointer( 0, 4, GL_FLOAT, GL_FALSE, sizeof( blobmath::Instance ), reinterpret_cast< const void* >( 0 ) );
	glVertexAttribDivisor( 0, 1 );
	glEnableVertexAttribArray( 1 );
	glVertexAttribPointer( 1, 4, GL_FLOAT, GL_FALSE, sizeof( blobmath::Instance ), reinterpret_cast< const void* >( 4 * sizeof( float ) ) );
	glVertexAttribDivisor( 1, 1 );

	for( Slot& slot : ring )
		glGenBuffers( 1, &slot.pbo );
	glGenFramebuffers( 2, valueFbo );
	glGenFramebuffers( 1, &maskFbo );
	glGenFramebuffers( 1, &overlayFbo );

	glBindVertexArray( static_cast< GLuint >( savedVao ) );
	glBindBuffer( GL_ARRAY_BUFFER, static_cast< GLuint >( savedArray ) );
	glBindBuffer( GL_PIXEL_PACK_BUFFER, static_cast< GLuint >( savedPack ) );
	glBindTexture( GL_TEXTURE_2D, static_cast< GLuint >( savedTexture ) );

	FFGLLog::LogToHost( "BlobTrack: InitGL OK" );
	return CFFGLPlugin::InitGL( vp );
}

// Render thread only, like everything that owns GL objects or tracker state.
bool BlobTrackPlugin::EnsureBuffers( int maskW, int maskH, int outW, int outH, bool halo )
{
	if( maskW <= 0 || maskH <= 0 || outW <= 0 || outH <= 0 )
		return false;

	if( maskW != maskWidth || maskH != maskHeight || maskTex == 0 )
	{
		DiscardReadbacks();
		if( valueTex != 0 )
			glDeleteTextures( 1, &valueTex );
		glDeleteTextures( 2, background );
		if( maskTex != 0 )
			glDeleteTextures( 1, &maskTex );

		// Value grid and background in half floats: the motion background
		// creeps by a fraction of a percent per frame at long Adapt, which
		// 8 bits would round to nothing.
		valueTex        = MakeTexture( 2 * maskW, 2 * maskH, GL_R16F, GL_RED, GL_HALF_FLOAT, GL_LINEAR );
		background[ 0 ] = MakeTexture( 2 * maskW, 2 * maskH, GL_R16F, GL_RED, GL_HALF_FLOAT, GL_NEAREST );
		background[ 1 ] = MakeTexture( 2 * maskW, 2 * maskH, GL_R16F, GL_RED, GL_HALF_FLOAT, GL_NEAREST );
		maskTex         = MakeTexture( maskW, maskH, GL_R8, GL_RED, GL_UNSIGNED_BYTE, GL_NEAREST );

		const GLenum both[ 2 ] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
		for( int i = 0; i < 2; ++i )
		{
			ScopedFBOBinding bind( valueFbo[ i ], ScopedFBOBinding::RB_REVERT );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, valueTex, 0 );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, background[ i ], 0 );
			glDrawBuffers( 2, both );// per-FBO state: set once, touches nothing of the host's
			LogIfIncomplete( "value" );
		}
		{
			ScopedFBOBinding bind( maskFbo, ScopedFBOBinding::RB_REVERT );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, maskTex, 0 );
			glReadBuffer( GL_COLOR_ATTACHMENT0 );// also per-FBO
			LogIfIncomplete( "mask" );
		}
		for( Slot& slot : ring )
		{
			glBindBuffer( GL_PIXEL_PACK_BUFFER, slot.pbo );
			glBufferData( GL_PIXEL_PACK_BUFFER, maskW * maskH, nullptr, GL_STREAM_READ );
		}
		glBindBuffer( GL_PIXEL_PACK_BUFFER, 0 );

		maskWidth       = maskW;
		maskHeight      = maskH;
		resetBackground = true;
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "BlobTrack: mask %dx%d (value grid %dx%d)", maskW, maskH, 2 * maskW, 2 * maskH );
		FFGLLog::LogToHost( buf );
	}

	// Brez napisov ni nobenega znaka (kind 2), ki edini piše modri kanal
	// (obrobo napisov): ta je tedaj povsod točno 0, in RG8 (ki ga bere kot 0)
	// da iste bajte s pol manj pomnilnika in prometa. Ob vklopu ali izklopu
	// napisov se pokrivni buffer naredi znova v pravem formatu.
	if( outW != outWidth || outH != outHeight || overlayTex == 0 || halo != overlayHalo )
	{
		if( overlayTex != 0 )
			glDeleteTextures( 1, &overlayTex );
		overlayTex  = halo ? MakeTexture( outW, outH, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, GL_NEAREST )
		                   : MakeTexture( outW, outH, GL_RG8, GL_RG, GL_UNSIGNED_BYTE, GL_NEAREST );
		overlayHalo = halo;
		{
			ScopedFBOBinding bind( overlayFbo, ScopedFBOBinding::RB_REVERT );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, overlayTex, 0 );
			LogIfIncomplete( "overlay" );
		}
		outWidth  = outW;
		outHeight = outH;
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "BlobTrack: overlay %dx%d %s", outW, outH, halo ? "RGBA8" : "RG8" );
		FFGLLog::LogToHost( buf );
	}
	return true;
}

void BlobTrackPlugin::ReleaseBuffers()
{
	DiscardReadbacks();
	if( valueTex != 0 )
		glDeleteTextures( 1, &valueTex );
	glDeleteTextures( 2, background );
	if( maskTex != 0 )
		glDeleteTextures( 1, &maskTex );
	if( overlayTex != 0 )
		glDeleteTextures( 1, &overlayTex );
	valueTex = maskTex = overlayTex = 0;
	background[ 0 ] = background[ 1 ] = 0;
	maskWidth = maskHeight = outWidth = outHeight = 0;
}

void BlobTrackPlugin::DiscardReadbacks()
{
	resetFrame = frameCounter;// obroč se od tu polni na novo (glej ConsumeReadbacks)
	for( Slot& slot : ring )
	{
		if( slot.fence != nullptr )
			glDeleteSync( slot.fence );
		if( slot.pending )
			++stats.resetDiscards;// reset, ne zaostajanje: ne šteje v CheckReadbackStats
		slot.fence   = nullptr;
		slot.pending = false;
	}
}

// Takes the newest readback whose fence has ALREADY signalled -- polled with a
// zero timeout, so this never waits for the GPU -- maps it, and feeds it to the
// labeller and tracker. Older pending ones are superseded and dropped. With
// none ready, this frame keeps the previous result (the boxes still glide and
// age every frame in Tracker::Advance).
void BlobTrackPlugin::ConsumeReadbacks()
{
	// Pending slots, newest first (three at most: an insertion sort).
	int order[ kRingSize ];
	int count = 0;
	for( int i = 0; i < kRingSize; ++i )
	{
		if( !ring[ i ].pending || ring[ i ].fence == nullptr )
			continue;
		int k = count++;
		while( k > 0 && ring[ order[ k - 1 ] ].frame < ring[ i ].frame )
		{
			order[ k ] = order[ k - 1 ];
			--k;
		}
		order[ k ] = i;
	}

	int newest = -1;
	for( int k = 0; k < count && newest < 0; ++k )
	{
		// Timeout 0: a status query, never a wait. The flush bit (first poll
		// only) makes sure the fence can signal at all on a context nobody
		// else flushes; a flush does not wait for the GPU either.
		const GLenum status = glClientWaitSync( ring[ order[ k ] ].fence, k == 0 ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, 0 );
		if( status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED )
			newest = order[ k ];
	}
	if( newest < 0 )
	{
		// Nič še ni gotovo: ta sličica obdrži prejšnji rezultat. Šteto, da se
		// vidi, če GPU stalno zaostaja. V prvih kRingSize sličicah po resetu
		// je to normalno (GPU, ki je stalno 2 sličici zadaj, ima takrat šele en
		// čakajoči readback, ki še ni gotov), zato posebej in ne kot zaostajanje.
		if( count > 0 )
		{
			if( frameCounter - resetFrame <= static_cast< std::uint64_t >( kRingSize ) )
				++stats.notReadyAfterReset;
			else
				++stats.notReady;
		}
		return;
	}

	// Everything older than the one taken is stale now.
	for( int i = 0; i < kRingSize; ++i )
		if( i != newest && ring[ i ].pending && ring[ i ].frame < ring[ newest ].frame )
		{
			glDeleteSync( ring[ i ].fence );
			ring[ i ].fence   = nullptr;
			ring[ i ].pending = false;
			++stats.discarded;
		}

	Slot& slot = ring[ newest ];
	glDeleteSync( slot.fence );
	slot.fence   = nullptr;
	slot.pending = false;

	glBindBuffer( GL_PIXEL_PACK_BUFFER, slot.pbo );
	const void* data = glMapBufferRange( GL_PIXEL_PACK_BUFFER, 0, maskWidth * maskHeight, GL_MAP_READ_BIT );
	if( data != nullptr )
	{
		const float aspect = inputAspect;
		labeler.Label( static_cast< const std::uint8_t* >( data ), maskWidth, maskHeight, blobmath::kOnLevel, blobs );
		glUnmapBuffer( GL_PIXEL_PACK_BUFFER );
		blobmath::FilterBlobs( blobs, minSize, maxSize, RoundToInt( maxBlobs ), aspect );
		tracker.Update( blobs, maxMove / 100.0f, aspect );
		++stats.consumed;
		stats.lastLatency = static_cast< int >( frameCounter - slot.frame );
	}
	else
	{
		// Rezultat je izgubljen: šteto in prvič takoj zapisano (ne na sličico).
		if( ++stats.mapFailures == 1 )
			FFGLLog::LogToHost( "BlobTrack: WARNING glMapBufferRange failed on a readback -- result dropped (counted as map-failures)" );
	}
	glBindBuffer( GL_PIXEL_PACK_BUFFER, 0 );
}

// Starts this frame's readback into a free ring slot: glReadPixels from OUR
// mask FBO into a pixel-pack buffer returns at once (the copy happens on the
// GPU, in order), and a fence marks when it is done. With every slot still in
// flight -- a GPU running three frames behind -- this frame is simply not read.
void BlobTrackPlugin::IssueReadback()
{
	int freeSlot = -1;
	for( int i = 0; i < kRingSize; ++i )
		if( !ring[ i ].pending )
		{
			freeSlot = i;
			break;
		}
	if( freeSlot < 0 )
	{
		++stats.skipped;
		return;
	}
	Slot& slot = ring[ freeSlot ];
	glBindFramebuffer( GL_READ_FRAMEBUFFER, maskFbo );
	glBindBuffer( GL_PIXEL_PACK_BUFFER, slot.pbo );
	glPixelStorei( GL_PACK_ALIGNMENT, 1 );// rows of 160 bytes are aligned anyway; an odd aspect may not be
	glReadPixels( 0, 0, maskWidth, maskHeight, GL_RED, GL_UNSIGNED_BYTE, nullptr );
	slot.fence   = glFenceSync( GL_SYNC_GPU_COMMANDS_COMPLETE, 0 );
	slot.pending = slot.fence != nullptr;
	slot.frame   = frameCounter;
	glBindBuffer( GL_PIXEL_PACK_BUFFER, 0 );
	// Brez ograje readbacka nikoli ne bi pobrali: ni "issued", ampak napaka.
	if( slot.fence == nullptr )
	{
		if( ++stats.fenceFailures == 1 )
			FFGLLog::LogToHost( "BlobTrack: WARNING glFenceSync returned null -- readback not issued (counted as fence-failures)" );
		return;
	}
	++stats.issued;
}

FFResult BlobTrackPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "BlobTrack: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
		               pGL ? static_cast< int >( pGL->numInputTextures ) : -1,
		               currentViewport.width, currentViewport.height );
		FFGLLog::LogToHost( buf );
	}

	if( pGL == nullptr || pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	GLStateGuard guard;
	++frameCounter;

	const FFGLTextureStruct& input = *pGL->inputTextures[ 0 ];
	const FFGLTexCoords      maxUV = GetMaxGLTexCoords( input );
	const int                inW   = static_cast< int >( std::max( 1u, input.Width ) );
	const int                inH   = static_cast< int >( std::max( 1u, input.Height ) );
	inputAspect                    = static_cast< float >( inW ) / static_cast< float >( inH );

	// The marks are drawn at the host's own output size: Line Width and
	// Font Size are in those pixels.
	GLint hostViewport[ 4 ] = { 0, 0, 0, 0 };
	glGetIntegerv( GL_VIEWPORT, hostViewport );
	const int outW = hostViewport[ 2 ] > 0 ? hostViewport[ 2 ] : inW;
	const int outH = hostViewport[ 3 ] > 0 ? hostViewport[ 3 ] : inH;

	// 160 cells across, as many rows as keep them square.
	const int maskW = kMaskColumns;
	const int maskH = std::min( std::max( RoundToInt( static_cast< float >( kMaskColumns ) * static_cast< float >( inH ) / static_cast< float >( inW ) ), 8 ), 2 * kMaskColumns );
	// Labels enkrat na sličico: isti podatek odloči format pokrivnega bufferja
	// in kaj zgradi BuildOverlay.
	const int labelsNow = labelsMode;
	if( !EnsureBuffers( maskW, maskH, outW, outH, labelsNow != blobmath::kLabelsNone ) )
		return FF_FAIL;

	// ---- Time ----
	const double         now          = NowSeconds();
	const bool           gap          = blobmath::ShouldReset( lastSeconds, now );
	const double         frameSeconds = blobmath::ClampFrameSeconds( lastSeconds, now );
	lastSeconds                       = now;
	const blobmath::Unit unit         = blobmath::UnitFromIndex( unitIndex );
	const double         elapsed      = blobmath::ElapsedUnits( unit, frameSeconds, bpm );
	LogBpmOnce( unit == blobmath::Unit::Beats );

	// Števci readbacka: na sličico le dve primerjavi; enkrat na okno
	// ~kStatsLogSeconds jih CheckReadbackStats oceni (zdravstvena vrstica,
	// potem le težave, redčene). Ura nazaj (le v testih) začne novo okno.
	if( statsLoggedSeconds < 0.0 || now < statsLoggedSeconds )
	{
		statsLoggedSeconds   = now;
		statsWindowStart     = stats;
		statsReportedSeconds = std::min( statsReportedSeconds, now );
		statsProblemSeconds  = std::min( statsProblemSeconds, now );
	}
	else if( now - statsLoggedSeconds >= kStatsLogSeconds )
		CheckReadbackStats( now );

	// ---- Mix 0: the output is the input, so do none of the work ----
	// The tracker is marked stale, so when Mix comes back up the boxes start
	// clean instead of gliding in from wherever they were.
	const bool bypass = mix <= 0.0f;
	if( gap || bypass )
		needReset = true;

	if( !bypass )
	{
		if( needReset )
		{
			needReset = false;
			tracker.Reset();
			DiscardReadbacks();
			resetBackground = true;
		}

		// ---- 1. CPU: the newest finished readback -> blobs -> tracks ----
		ConsumeReadbacks();
		tracker.Advance( elapsed, smoothing, linger, inputAspect );

		// ---- 2. GPU: value grid (and motion background), then the mask ----
		const int next = 1 - currentBackground;
		{
			ScopedFBOBinding fboScope( valueFbo[ next ], ScopedFBOBinding::RB_REVERT );
			glViewport( 0, 0, 2 * maskWidth, 2 * maskHeight );
			ScopedShaderBinding shaderBinding( valueShader.GetGLID() );
			Bind( 1, background[ currentBackground ] );
			Bind( 0, input.Handle );

			const float subW = static_cast< float >( inW ) / static_cast< float >( 2 * maskWidth );
			const float subH = static_cast< float >( inH ) / static_cast< float >( 2 * maskHeight );
			// One tap per ~2 px each way (linear filtering averages the pair
			// between): 4 x 4 at 1080p's 6 px sub-cells, never more than 4.
			const int taps = std::min( std::max( static_cast< int >( std::ceil( std::max( subW, subH ) * 0.5f ) ), 1 ), 4 );
			const double keep = resetBackground ? -1.0 : blobmath::KeepFactor( elapsed, adapt );
			glUniform2f( valueLoc[ UV_MAX_UV ], maxUV.s, maxUV.t );
			glUniform2f( valueLoc[ UV_INPUT_TEXEL ], 1.0f / static_cast< float >( inW ), 1.0f / static_cast< float >( inH ) );
			glUniform2f( valueLoc[ UV_CELL_UV ], 1.0f / static_cast< float >( 2 * maskWidth ), 1.0f / static_cast< float >( 2 * maskHeight ) );
			glUniform1i( valueLoc[ UV_TAPS ], taps );
			glUniform1i( valueLoc[ UV_SOURCE ], source );
			glUniform1f( valueLoc[ UV_KEY_HUE ], keyHue / 360.0f );
			glUniform1f( valueLoc[ UV_KEEP ], static_cast< float >( keep ) );
			quad.Draw();
			currentBackground = next;
			resetBackground   = false;
		}
		{
			ScopedFBOBinding fboScope( maskFbo, ScopedFBOBinding::RB_REVERT );
			glViewport( 0, 0, maskWidth, maskHeight );
			ScopedShaderBinding shaderBinding( maskShader.GetGLID() );
			Bind( 0, valueTex );
			glUniform2f( maskLoc[ UM_VALUE_TEXEL ], 1.0f / static_cast< float >( 2 * maskWidth ), 1.0f / static_cast< float >( 2 * maskHeight ) );
			glUniform1f( maskLoc[ UM_SOFTNESS ], softness * 2.0f );// cells -> value texels
			glUniform1f( maskLoc[ UM_THRESHOLD ], threshold );
			quad.Draw();
		}

		// ---- 3. Start this frame's readback; it is used next frame or the one after ----
		IssueReadback();
	}

	// ---- 4. The marks, as instances, into the coverage buffer ----
	bool hasOverlay = false;
	if( !bypass )
	{
		blobmath::OverlayParams params;
		params.style     = style;
		params.fill      = fillMode;
		params.lines     = linesMode;
		params.labels    = labelsNow;
		params.lineWidth = lineWidth;
		params.fontScale = std::max( RoundToInt( fontSize ), 1 );
		params.width     = static_cast< float >( outW );
		params.height    = static_cast< float >( outH );
		params.linger    = linger;
		blobmath::BuildOverlay( tracker.Tracks(), params, instances, kMaxInstances );

		if( !instances.empty() )
		{
			hasOverlay = true;
			// Pravokotnik, ki zajame vse oznake (BlobMath::OverlayBounds). Zunaj
			// njega bi bil buffer povsod 0; izhodni prehod ga tam ne bere
			// (OverlayBox), zato ga tudi brisati ni treba (škarje).
			blobmath::OverlayBounds( instances, outW, outH, overlayBox );
			ScopedFBOBinding fboScope( overlayFbo, ScopedFBOBinding::RB_REVERT );
			glViewport( 0, 0, outW, outH );
			glEnable( GL_SCISSOR_TEST );
			glScissor( overlayBox[ 0 ], overlayBox[ 1 ], overlayBox[ 2 ] - overlayBox[ 0 ], overlayBox[ 3 ] - overlayBox[ 1 ] );
			glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
			glClear( GL_COLOR_BUFFER_BIT );

			glBindBuffer( GL_ARRAY_BUFFER, overlayVbo );
			// Orphan + fill in one call: the driver hands out fresh storage if
			// last frame's draw still reads the old one, instead of waiting.
			glBufferData( GL_ARRAY_BUFFER, static_cast< GLsizeiptr >( instances.size() * sizeof( blobmath::Instance ) ), instances.data(), GL_STREAM_DRAW );

			ScopedShaderBinding shaderBinding( overlayShader.GetGLID() );
			Bind( 0, fontTex );
			glUniform2f( overlayLoc[ UL_VIEWPORT_PX ], static_cast< float >( outW ), static_cast< float >( outH ) );
			glEnable( GL_BLEND );
			glBlendEquation( GL_MAX );
			glBlendFunc( GL_ONE, GL_ONE );
			glBindVertexArray( overlayVao );
			glDrawArraysInstanced( GL_TRIANGLE_STRIP, 0, 4, static_cast< GLsizei >( instances.size() ) );
			glBindVertexArray( 0 );
			glDisable( GL_BLEND );
			glBlendEquation( GL_FUNC_ADD );
			glDisable( GL_SCISSOR_TEST );
		}
	}

	// ---- 5. Output, into whatever the host has bound ----
	{
		glViewport( hostViewport[ 0 ], hostViewport[ 1 ], hostViewport[ 2 ], hostViewport[ 3 ] );
		glDisable( GL_BLEND );// replace: Transparent must reach the host as transparent
		ScopedShaderBinding shaderBinding( outputShader.GetGLID() );
		// Both samplers always get a real texture: Apple's GL takes a slower
		// path for a sampler left on texture 0, even one the shader skips.
		Bind( 1, overlayTex );
		Bind( 0, input.Handle );

		float r = 1.0f, g = 1.0f, b = 1.0f;
		HsbToRgb( colorH, colorS, colorB, r, g, b );
		const float a = Clamp( colorA, 0.0f, 1.0f );
		glUniform2f( outputLoc[ UO_MAX_UV ], maxUV.s, maxUV.t );
		glUniform1i( outputLoc[ UO_BACKGROUND ], bypass ? 0 : backgroundMode );
		glUniform1i( outputLoc[ UO_FILL ], hasOverlay ? fillMode : 0 );
		glUniform4f( outputLoc[ UO_COLOR ], r * a, g * a, b * a, a );
		glUniform1f( outputLoc[ UO_MIX ], mix / 100.0f );
		glUniform1i( outputLoc[ UO_HAS_OVERLAY ], hasOverlay ? 1 : 0 );
		glUniform4f( outputLoc[ UO_OVERLAY_BOX ], static_cast< float >( overlayBox[ 0 ] ), static_cast< float >( overlayBox[ 1 ] ),
		             static_cast< float >( overlayBox[ 2 ] ), static_cast< float >( overlayBox[ 3 ] ) );
		glUniform2f( outputLoc[ UO_OVERLAY_SIZE ], static_cast< float >( outW ), static_cast< float >( outH ) );
		quad.Draw();
	}

	if( !loggedFirstRender )
	{
		loggedFirstRender = true;
		char buf[ 384 ];
		std::snprintf( buf, sizeof( buf ),
		               "BlobTrack: first render -- tex %ux%u (hw %ux%u) out %dx%d mask %dx%d | source %d threshold %.2f softness %.1f size %.1f-%.1f max %d move %.0f smoothing %.2f linger %.2f %s (bpm %.1f) style %d fill %d lines %d labels %d bg %d mix %.0f",
		               input.Width, input.Height, input.HardwareWidth, input.HardwareHeight, outW, outH, maskWidth, maskHeight,
		               source, threshold, softness, minSize, maxSize, RoundToInt( maxBlobs ), maxMove, smoothing, linger,
		               blobmath::UnitLabel( unit ), blobmath::SanitizeBpm( bpm ), style, fillMode, linesMode, labelsMode, backgroundMode, mix );
		FFGLLog::LogToHost( buf );
	}
	return FF_SUCCESS;
}

FFResult BlobTrackPlugin::DeInitGL()
{
	ReleaseBuffers();
	if( stats.issued > 0 || stats.skipped > 0 || stats.fenceFailures > 0 )
		LogReadbackStats( "DeInitGL" );
	ResetStatsLog();
	for( Slot& slot : ring )
	{
		if( slot.pbo != 0 )
			glDeleteBuffers( 1, &slot.pbo );
		slot.pbo = 0;
	}
	glDeleteFramebuffers( 2, valueFbo );
	glDeleteFramebuffers( 1, &maskFbo );
	glDeleteFramebuffers( 1, &overlayFbo );
	valueFbo[ 0 ] = valueFbo[ 1 ] = maskFbo = overlayFbo = 0;
	if( fontTex != 0 )
		glDeleteTextures( 1, &fontTex );
	fontTex = 0;
	if( overlayVbo != 0 )
		glDeleteBuffers( 1, &overlayVbo );
	if( overlayVao != 0 )
		glDeleteVertexArrays( 1, &overlayVao );
	overlayVbo = overlayVao = 0;
	valueShader.FreeGLResources();
	maskShader.FreeGLResources();
	overlayShader.FreeGLResources();
	outputShader.FreeGLResources();
	quad.Release();
	tracker.Reset();
	needReset   = true;
	lastSeconds = -1.0;
	return FF_SUCCESS;
}

FFResult BlobTrackPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	// Real units in, already inside the declared range; clamped anyway because
	// MIDI/OSC and old compositions are not trusted. Every setter only stores a
	// scalar: this runs on the host's input thread, and the blob list, tracker
	// and GL objects belong to the render thread.
	switch( dwIndex )
	{
	case PT_SOURCE:
		source = ClampOption( value, 4 );
		UpdateSourceVisibility( true );
		break;
	case PT_THRESHOLD:
		threshold = Clamp( value, kThresholdMin, kThresholdMax );
		break;
	case PT_SOFTNESS:
		softness = Clamp( value, kSoftnessMin, kSoftnessMax );
		break;
	case PT_KEY_HUE:
		keyHue = Clamp( value, kKeyHueMin, kKeyHueMax );
		break;
	case PT_ADAPT:
		adapt = Clamp( value, kAdaptMin, kAdaptMax );
		break;
	case PT_MIN_SIZE:
		minSize = Clamp( value, kMinSizeMin, kMinSizeMax );
		break;
	case PT_MAX_SIZE:
		maxSize = Clamp( value, kMaxSizeMin, kMaxSizeMax );
		break;
	case PT_MAX_BLOBS:
		maxBlobs = Clamp( value, kMaxBlobsMin, kMaxBlobsMax );
		break;
	case PT_MAX_MOVE:
		maxMove = Clamp( value, kMaxMoveMin, kMaxMoveMax );
		break;
	case PT_SMOOTHING:
		smoothing = Clamp( value, kSmoothingMin, kSmoothingMax );
		break;
	case PT_LINGER:
		linger = Clamp( value, kLingerMin, kLingerMax );
		break;
	case PT_UNIT:
		unitIndex = ClampOption( value, 3 );
		UpdateTimeDisplayNames();
		break;
	case PT_STYLE:
		style = ClampOption( value, blobmath::kStyleCount );
		break;
	case PT_FILL:
		fillMode = ClampOption( value, blobmath::kFillCount );
		break;
	case PT_LINES:
		linesMode = ClampOption( value, blobmath::kLinesCount );
		break;
	case PT_LABELS:
		labelsMode = ClampOption( value, blobmath::kLabelsCount );
		break;
	case PT_COLOR_HUE:
		colorH = Clamp( value, 0.0f, 1.0f );
		break;
	case PT_COLOR_SAT:
		colorS = Clamp( value, 0.0f, 1.0f );
		break;
	case PT_COLOR_BRI:
		colorB = Clamp( value, 0.0f, 1.0f );
		break;
	case PT_COLOR_ALPHA:
		colorA = Clamp( value, 0.0f, 1.0f );
		break;
	case PT_LINE_WIDTH:
		lineWidth = Clamp( value, kLineWidthMin, kLineWidthMax );
		break;
	case PT_FONT_SIZE:
		fontSize = Clamp( value, kFontSizeMin, kFontSizeMax );
		break;
	case PT_BACKGROUND:
		backgroundMode = ClampOption( value, 4 );
		break;
	case PT_MIX:
		mix = Clamp( value, kMixMin, kMixMax );
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the instance before InitGL on any
		// failing setter, silently.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "BlobTrack: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult BlobTrackPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "BlobTrack: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float BlobTrackPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_SOURCE: return static_cast< float >( source );
	case PT_THRESHOLD: return threshold;
	case PT_SOFTNESS: return softness;
	case PT_KEY_HUE: return keyHue;
	case PT_ADAPT: return adapt;
	case PT_MIN_SIZE: return minSize;
	case PT_MAX_SIZE: return maxSize;
	case PT_MAX_BLOBS: return maxBlobs;
	case PT_MAX_MOVE: return maxMove;
	case PT_SMOOTHING: return smoothing;
	case PT_LINGER: return linger;
	case PT_UNIT: return static_cast< float >( unitIndex );
	case PT_STYLE: return static_cast< float >( style );
	case PT_FILL: return static_cast< float >( fillMode );
	case PT_LINES: return static_cast< float >( linesMode );
	case PT_LABELS: return static_cast< float >( labelsMode );
	case PT_COLOR_HUE: return colorH;
	case PT_COLOR_SAT: return colorS;
	case PT_COLOR_BRI: return colorB;
	case PT_COLOR_ALPHA: return colorA;
	case PT_LINE_WIDTH: return lineWidth;
	case PT_FONT_SIZE: return fontSize;
	case PT_BACKGROUND: return static_cast< float >( backgroundMode );
	case PT_MIX: return mix;
	}
	return 0.0f;
}
