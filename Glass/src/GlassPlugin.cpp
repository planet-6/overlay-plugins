#include "GlassPlugin.h"

#include "Platform.h"
#ifdef P6_SHADERS_EMBEDDED
#include "ShaderData.h"
#endif

#include <ffglex/FFGLScopedFBOBinding.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <new>
#include <sstream>
#include <string>
#include <vector>

using namespace ffglex;

namespace
{
struct Range
{
	float def, lo, hi;
};
// V istem vrstnem redu kot GlassParam. Privzeto: široka rebra v petih oknih, črno med njimi.
const Range kRanges[] = {
	{ 2, 0, 9 }, { 1, 0, 12 }, { 0, 0, 0 }, { 100, 40, 160 }, { 100, 40, 160 }, { 0, 0, 3 },
	{ 100, 0, 200 }, { 100, 50, 200 }, { 0, 0, 100 }, { 100, 0, 200 },
	{ 100, 0, 200 }, { 100, 0, 200 }, { 25, 0, 100 }, { 0, 0, 100 },
	{ 0, 0, CP_COUNT - 1 }, { 2, 0, 5 }, { 0, 0, 100 }, { 100, 0, 400 }, { 100, 25, 300 }, { 0, 0, 1 },
	{ 100, 0, 100 }, { 100, 0, 100 }, { 30, 0, 200 }
};
static_assert( sizeof( kRanges ) / sizeof( kRanges[ 0 ] ) == PT_COUNT, "parameter count" );
// Izbire parametra Chase Step v dobah
const double kStepBeats[] = { 4.0, 2.0, 1.0, 0.5, 0.25, 0.125 };

// Postavitve, na katere Window Width / Height vplivata (brez Full Wall, Portal, Shards, Shape File)
bool HasWindowSize( int layout ) { return layout != 0 && layout != 7 && layout != 8 && layout != 12; }

const char kGLSLVersion[] = "#version 410 core\n";

#ifdef P6_SHADERS_EMBEDDED
// Na Windowsu so shaderji v .dll (windows.cmake), da je plugin ena sama datoteka
std::string LoadShaderFile( const char* filename )
{
	for( const EmbeddedShader& shader : kEmbeddedShaders )
		if( std::string( shader.name ) == filename )
			return std::string( reinterpret_cast< const char* >( shader.data ), shader.size );
	FFGLLog::LogToHost( ( std::string( "Glass: shader missing: " ) + filename ).c_str() );
	return std::string();
}
#else
// Razvojna gradnja bere shaderje iz izvorne mape, izdajna iz bundla (kot v Displace).
std::string ShaderDir()
{
#ifdef P6_SHADERS_IN_BUNDLE
	const std::string binary   = platform::ModulePath();
	const std::size_t macos    = binary.rfind( '/' );
	const std::size_t contents = ( macos == std::string::npos || macos == 0 ) ? std::string::npos : binary.rfind( '/', macos - 1 );
	if( contents == std::string::npos )
		return std::string();
	return binary.substr( 0, contents ) + "/Resources/shaders";
#else
	return GLASS_SHADER_DIR;
#endif
}

std::string LoadShaderFile( const char* filename )
{
	const std::string  path = ShaderDir() + "/" + filename;
	std::ifstream      file( path );
	std::ostringstream contents;
	contents << file.rdbuf();
	if( contents.str().empty() )
		FFGLLog::LogToHost( ( "Glass: shader file NOT readable: " + path ).c_str() );
	return contents.str();
}
#endif

// Med našim izrisom velja privzeto stanje OpenGL, na koncu pa spet gostiteljevo. Brez tega bi se
// tuj ostanek (maska barv, izločanje ploskev, sampler) zapekel v shranjeno obliko stekla, ostanek
// nastavitev za prenos slik pa bi bral mimo našega pomnilnika.
class HostState
{
public:
	static constexpr int kUnits = 7;
	HostState()
	{
		glGetIntegerv( GL_ACTIVE_TEXTURE, &activeTexture );
		glGetBooleanv( GL_COLOR_WRITEMASK, colorMask );
		glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
		for( int i = 0; i < kCaps; ++i )
		{
			caps[ i ] = glIsEnabled( kCapNames[ i ] );
			glDisable( kCapNames[ i ] );
		}
		glGetIntegerv( GL_POLYGON_MODE, polygonMode );
		glPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
		for( int i = 0; i < kUnits; ++i )
		{
			glActiveTexture( GL_TEXTURE0 + i );
			glGetIntegerv( GL_SAMPLER_BINDING, &samplers[ i ] );
			if( samplers[ i ] != 0 )
				glBindSampler( i, 0 );
		}
		glActiveTexture( GL_TEXTURE0 );
		glGetIntegerv( GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer );
		glBindBuffer( GL_PIXEL_UNPACK_BUFFER, 0 );
		for( int i = 0; i < kStores; ++i )
		{
			glGetIntegerv( kStoreNames[ i ], &stores[ i ] );
			glPixelStorei( kStoreNames[ i ], kStoreNames[ i ] == GL_UNPACK_ALIGNMENT ? 4 : 0 );
		}
	}
	~HostState()
	{
		// FFGL zahteva prazne teksturne enote. Scoped2DTextureBinding iz SDK jih več hkrati ne izprazni,
		// ker se aktivna enota vrne na 0, preden odveže teksturo.
		for( int i = kUnits - 1; i >= 0; --i )
		{
			glActiveTexture( GL_TEXTURE0 + i );
			glBindTexture( GL_TEXTURE_2D, 0 );
			if( samplers[ i ] != 0 )
				glBindSampler( i, samplers[ i ] );
		}
		glActiveTexture( static_cast< GLenum >( activeTexture ) );
		for( int i = 0; i < kStores; ++i )
			glPixelStorei( kStoreNames[ i ], stores[ i ] );
		glBindBuffer( GL_PIXEL_UNPACK_BUFFER, static_cast< GLuint >( unpackBuffer ) );
		glPolygonMode( GL_FRONT_AND_BACK, polygonMode[ 0 ] );
		for( int i = 0; i < kCaps; ++i )
			if( caps[ i ] )
				glEnable( kCapNames[ i ] );
		glColorMask( colorMask[ 0 ], colorMask[ 1 ], colorMask[ 2 ], colorMask[ 3 ] );
	}

private:
	static constexpr int    kCaps = 3, kStores = 5;
	static constexpr GLenum kCapNames[ kCaps ]     = { GL_CULL_FACE, GL_DEPTH_TEST, GL_STENCIL_TEST };
	static constexpr GLenum kStoreNames[ kStores ] = { GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS, GL_UNPACK_SWAP_BYTES };
	GLboolean               colorMask[ 4 ]    = {};
	GLboolean               caps[ kCaps ]     = {};
	GLint                   polygonMode[ 2 ]  = { GL_FILL, GL_FILL };
	GLint                   samplers[ kUnits ] = {};
	GLint                   stores[ kStores ] = {};
	GLint                   unpackBuffer      = 0, activeTexture = GL_TEXTURE0;
};
constexpr GLenum HostState::kCapNames[];
constexpr GLenum HostState::kStoreNames[];

// Riše v eno stopnjo naše piramide in gostitelju vrne FBO, viewport in blend.
class OffscreenPass
{
public:
	explicit OffscreenPass( GLuint fbo ) : fboScope( fbo, ScopedFBOBinding::RB_REVERT )
	{
		glGetIntegerv( GL_VIEWPORT, savedViewport );
		blendWasOn   = glIsEnabled( GL_BLEND );
		scissorWasOn = glIsEnabled( GL_SCISSOR_TEST );
		glDisable( GL_BLEND );
		glDisable( GL_SCISSOR_TEST );
	}
	~OffscreenPass()
	{
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0 );
		fboScope.EndScope();
		glViewport( savedViewport[ 0 ], savedViewport[ 1 ], savedViewport[ 2 ], savedViewport[ 3 ] );
		if( blendWasOn )
			glEnable( GL_BLEND );
		if( scissorWasOn )
			glEnable( GL_SCISSOR_TEST );
	}

private:
	ScopedFBOBinding fboScope;
	GLint            savedViewport[ 4 ] = {};
	GLboolean        blendWasOn         = GL_FALSE;
	GLboolean        scissorWasOn       = GL_FALSE;
};

enum { UD_SOURCE = 0, UD_MAXUV, UD_TEXEL, UD_COUNT };
const char* const kDownNames[ UD_COUNT ] = { "Source", "MaxUV", "SrcTexel" };

enum { UM_SIZE = 0, UM_GLASS, UM_LAYOUT, UM_BETWEEN, UM_REFRACTION, UM_PATTERN, UM_EDGES, UM_SAMPLES,
	   UM_SHAPE, UM_BOXES, UM_SHAPE_SIZE, UM_SHAPE_ORIGIN, UM_WINDOW, UM_COUNT };
const char* const kGeometryNames[ UM_COUNT ] = { "PictureSize", "Glass", "Layout", "Between", "Refraction", "PatternSize", "Edges", "Samples",
	                                             "ShapeTexture", "ShapeBoxes", "ShapeSize", "ShapeOrigin", "WindowSize" };

enum { UG_INPUT = 0, UG_BLUR, UG_SHIFT, UG_MIRROR, UG_MISC, UG_MAXUV, UG_SIZE, UG_LEVELS, UG_GLASS, UG_BETWEEN, UG_FROST,
	   UG_RAINBOW, UG_REFLECTIONS, UG_DARKEN, UG_LIGHT,
	   UG_PANE, UG_LEVEL_TABLE, UG_CHASE, UG_WAVE, UG_BAND, UG_MIX, UG_COUNT };
const char* const kGlassNames[ UG_COUNT ] = { "InputTexture", "BlurTexture", "ShiftTexture", "MirrorTexture", "MiscTexture", "MaxUV",
	                                          "PictureSize", "BlurLevels", "Glass", "Between", "Frost", "Rainbow", "Reflections", "Darken", "LightPos",
	                                          "PaneTexture", "LevelTexture", "ChaseMode", "ChaseWave", "ChaseBand", "ChaseMix" };

// Podvzorcev na piksel za obliko stekla: hitra različica takoj ob spremembi, nato končna po
// vodoravnih pasovih, en pas na sličico. Tako niti sprožen klip niti ustavljen drsnik ne zatakne slike.
constexpr int kFinalSamples  = 16;
constexpr int kMovingSamples = 4;
constexpr int kStrips        = 16;

template< int N >
void LookUp( const FFGLShader& shader, const char* const ( &names )[ N ], GLint ( &out )[ N ] )
{
	for( int i = 0; i < N; ++i )
		out[ i ] = glGetUniformLocation( shader.GetGLID(), names[ i ] );
}
}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< GlassPlugin >,
	"P6GL",             // Stalni ID, nikoli ga ne spreminjaj: shranjene kompozicije kažejo nanj
	"P6 Overlay Glass", // 16 znakov, največ kar FFGL dovoli
	2, 1, 1, 0,
	FF_EFFECT,
	"Everything below plays behind real-looking glass: drop it into an empty clip slot on top",
	"Planet 6 -- github.com/planet-6" );

void GlassPlugin::AddPercent( unsigned int index, const char* name, float hi )
{
	SetParamInfo( index, name, FF_TYPE_STANDARD, kRanges[ index ].def );
	// SDK privzeto vrednost odreže na 0..1, zato jo vpišemo še enkrat
	if( ParamInfo* info = FindParamInfo( index ) )
		info->defaultFloatVal = kRanges[ index ].def;
	SetParamRange( index, kRanges[ index ].lo, hi );
}

GlassPlugin::GlassPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );
	for( unsigned int i = 0; i < PT_COUNT; ++i )
		values[ i ] = kRanges[ i ].def;

	auto options = [ this ]( unsigned int index, const char* name, const std::vector< std::string >& labels ) {
		std::vector< float > numbers;
		for( size_t i = 0; i < labels.size(); ++i )
			numbers.push_back( static_cast< float >( i ) );
		SetParamInfo( index, name, FF_TYPE_OPTION, kRanges[ index ].def );
		SetParamElements( index, labels, numbers, false );
	};
	options( PT_GLASS, "Glass", { "Clear", "Prism", "Wide Ribs", "Fine Ribs", "Cross Ribs", "Water", "Glass Block", "Soft Frost", "Heavy Frost", "Smoked" } );
	options( PT_LAYOUT, "Layout", { "Full Wall", "Five Windows", "Eight Slabs", "Overlap", "Lamellas", "Slanted", "Lens", "Portal", "Shards", "Long Strips", "Open Centre", "Five Arches", "Shape File" } );
	SetFileParamInfo( PT_SHAPE_FILE, "Shape File", { "svg", "png" }, "" );
	AddPercent( PT_WIDTH, "Window Width", 160 );
	AddPercent( PT_HEIGHT, "Window Height", 160 );
	options( PT_BETWEEN, "Between Panes", { "Black", "Dim Video", "Video", "Transparent" } );
	AddPercent( PT_REFRACTION, "Refraction", 200 );
	AddPercent( PT_SIZE, "Pattern Size", 200 );
	AddPercent( PT_FROST, "Frost", 100 );
	AddPercent( PT_RAINBOW, "Rainbow", 200 );
	AddPercent( PT_EDGES, "Edges", 200 );
	AddPercent( PT_REFLECTIONS, "Reflections", 200 );
	AddPercent( PT_DRIFT, "Light Drift", 100 );
	AddPercent( PT_DARKEN, "Darken", 100 );

	options( PT_CHASE, "Chase", { "Off", "Run", "Ping-Pong", "Rings", "Centre Out", "Odd / Even", "Random", "Strobe", "Impact", "Wave", "Wave Out", "Twinkle", "Breathe", "Sweep", "Flow", "Ripple" } );
	options( PT_STEP, "Chase Step", { "4 Beats", "2 Beats", "1 Beat", "1/2 Beat", "1/4 Beat", "1/8 Beat" } );
	AddPercent( PT_FADE_IN, "Chase Fade In", 100 );
	AddPercent( PT_DECAY, "Chase Decay", 400 );
	AddPercent( PT_WAVE_SIZE, "Wave Size", 300 );
	SetParamInfof( PT_REVERSE, "Chase Reverse", FF_TYPE_BOOLEAN );
	AddPercent( PT_AMOUNT, "Chase Amount", 100 );
	AddPercent( PT_OFF_LEVEL, "Off Level", 100 );
	AddPercent( PT_FLASH, "Flash Light", 200 );
	// Edina skupina na plošči: Arena jo pokaže zaprto, klik na naslov jo odpre
	for( unsigned int i = PT_CHASE; i <= PT_FLASH; ++i )
		SetParamGroup( i, "Chase / Strobe" );
	UpdateVisibility( false );
}

// Plošča pokaže samo, kar pri trenutni izbiri kaj naredi. Skrit parameter obdrži vrednost in še
// vedno posluša MIDI. Samo zastavica za gostitelja, zato je klic varen iz njegove niti.
void GlassPlugin::UpdateVisibility( bool raiseEvent )
{
	const int  layout = static_cast< int >( values[ PT_LAYOUT ] ), pattern = static_cast< int >( values[ PT_CHASE ] );
	const bool waves  = pattern == CP_WAVE || pattern == CP_WAVE_OUT || ChasePerPixel( pattern );
	SetParamVisibility( PT_SHAPE_FILE, layout == 12, raiseEvent );
	// Barvni razklon se vidi samo pri prizmi, drugje spremeni le nekaj pikslov na robovih
	SetParamVisibility( PT_RAINBOW, values[ PT_GLASS ] == 1.0f, raiseEvent );
	SetParamVisibility( PT_WIDTH, HasWindowSize( layout ), raiseEvent );
	SetParamVisibility( PT_HEIGHT, HasWindowSize( layout ), raiseEvent );
	for( unsigned int i : { PT_STEP, PT_FADE_IN, PT_DECAY, PT_AMOUNT, PT_OFF_LEVEL, PT_FLASH } )
		SetParamVisibility( i, pattern != CP_OFF, raiseEvent );
	SetParamVisibility( PT_WAVE_SIZE, waves, raiseEvent );
	SetParamVisibility( PT_REVERSE, waves || ( pattern >= CP_RUN && pattern <= CP_ODD_EVEN ), raiseEvent );
}

GlassPlugin::~GlassPlugin()
{
	if( !shapeThread.joinable() )
		return;
	loader->quit = true;
	std::unique_lock< std::mutex > lock( loader->mutex );
	loader->wake.notify_all();
	// Nit, ki čaka na disk brez odgovora, ne sme zadržati Arene: konča sama, stanje ima svoje. Čakanje je
	// kratko, ker se pri brisanju cele plasti sešteje.
	const bool finished = loader->wake.wait_for( lock, std::chrono::milliseconds( 50 ), [ this ] { return loader->finished; } );
	lock.unlock();
	if( finished )
		shapeThread.join();
	else
	{
		// Koda niti mora ostati naložena, tudi če bi Arena plugin medtem odstranila
		platform::KeepCodeLoaded();
		shapeThread.detach();
	}
}

void GlassPlugin::ShapeWorker( std::shared_ptr< ShapeLoader > shared )
{
	ShapeLoader&                   s      = *shared;
	std::uint64_t                  loaded = 0;
	std::unique_lock< std::mutex > lock( s.mutex );
	while( !s.quit )
	{
		s.wake.wait_for( lock, std::chrono::seconds( 1 ), [ &s ] { return s.quit || s.requested; } );
		if( s.quit )
			break;
		const bool        requested = s.requested;
		const std::string path      = s.path;
		s.requested                 = false;
		lock.unlock();

		std::unique_ptr< ShapeField > field;
		std::uint64_t                 signature = 0;
		bool                          noMemory  = false;
		// Izjema iz niti bi končala celo Areno
		try
		{
			signature = ShapeFileSignature( path );
			if( path.empty() )
			{
				if( requested )
					field.reset( new ShapeField() );
			}
			// Izginula datoteka (izklopljen disk, shranjevanje) ne pobriše oblike, ki je že na steni
			else if( requested || ( signature != 0 && signature != loaded ) )
				field.reset( new ShapeField( LoadShapeFile( path, &s.quit ) ) );
		}
		catch( ... )
		{
			noMemory = true;
			field.reset( new( std::nothrow ) ShapeField() );
			if( field != nullptr )
				field->error = "no memory";// kratko, da se niz ne razširi
		}

		lock.lock();
		if( noMemory && s.retries < 5 )
		{
			// Prehodna težava: čez nekaj sekund znova, datoteka se zato ne rabi spremeniti
			++s.retries;
			s.wake.wait_for( lock, std::chrono::seconds( 3 * s.retries ), [ &s ] { return s.quit || s.requested; } );
			s.requested = true;
		}
		else if( !noMemory )
			s.retries = 0;
		if( field != nullptr )
		{
			loaded = signature;
			if( path == s.path )
				s.ready = std::move( field );
		}
	}
	s.finished = true;
	s.wake.notify_all();
}

// Prevzame obliko, ki jo je pripravila ozadna nit. Nikoli ne čaka.
void GlassPlugin::TakeShape()
{
	std::unique_ptr< ShapeField > field;
	std::string                   path;
	{
		std::unique_lock< std::mutex > lock( loader->mutex, std::try_to_lock );
		if( !lock.owns_lock() || loader->ready == nullptr )
			return;
		field = std::move( loader->ready );
		path  = loader->path;
	}
	if( !field->error.empty() )
	{
		// Prejšnja oblika ostane; razlog je v dnevniku, na plošči pa opozorilo ob imenu
		FFGLLog::LogToHost( ( "Glass: shape file NOT loaded: " + field->error + " -- " + path ).c_str() );
		SetParamDisplayName( PT_SHAPE_FILE, "Shape File (error)", true );
		return;
	}
	++shapeSerial;
	shapePanes = field->panes;
	shapeOrder = ShapeOrder( field->boxes, field->panes );
	if( shapePanes == 0 )
	{
		std::fill( shapeSize, shapeSize + 4, 0.0f );
		shapeShown.reset();
		SetParamDisplayName( PT_SHAPE_FILE, "Shape File", true );
		return;
	}
	if( shapeTexture == 0 )
	{
		glGenTextures( 1, &shapeTexture );
		glGenTextures( 1, &shapeBoxes );
	}
	auto upload = []( GLuint texture, GLint format, int width, int height, GLenum layout, const float* data ) {
		Scoped2DTextureBinding bound( texture );
		glTexImage2D( GL_TEXTURE_2D, 0, format, width, height, 0, layout, GL_FLOAT, data );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0 );
	};
	upload( shapeTexture, GL_RG16F, field->width, field->height, GL_RG, field->field.data() );
	upload( shapeBoxes, GL_RGBA32F, 2, field->panes + 1, GL_RGBA, field->boxes.data() );
	shapeSize[ 0 ] = static_cast< float >( field->width );
	shapeSize[ 1 ] = static_cast< float >( field->height );
	shapeSize[ 2 ] = field->artWidth;
	shapeSize[ 3 ] = field->artHeight;
	shapeBottom    = field->bottom;

	char buf[ 64 ];
	std::snprintf( buf, sizeof( buf ), field->limited ? "Shape File (max %d)" : "Shape File (%d)", shapePanes );
	SetParamDisplayName( PT_SHAPE_FILE, buf, true );
	FFGLLog::LogToHost( ( "Glass: shape file loaded, panes: " + std::to_string( shapePanes ) + ( field->limited ? " (the file has more, the rest is left out)" : "" ) + " -- " + path ).c_str() );
	shapeShown = std::move( field );
}

double GlassPlugin::NowSeconds() const
{
	if( testClock )
		return testClock();
	return std::chrono::duration< double >( std::chrono::steady_clock::now().time_since_epoch() ).count();
}

FFResult GlassPlugin::InitGL( const FFGLViewportStruct* vp )
{
	if( fbo != 0 )
		DeInitGL();// ponoven klic brez DeInitGL ne sme pustiti starih objektov
	const std::string types    = LoadShaderFile( "glass_types.glsl" );
	const std::string vert     = kGLSLVersion + LoadShaderFile( "glass.vert" );
	const std::string mainVert = kGLSLVersion + LoadShaderFile( "glass_main.vert" );
	const std::string down     = kGLSLVersion + LoadShaderFile( "glass_down.frag" );
	const std::string geo      = kGLSLVersion + types + LoadShaderFile( "glass_geometry.frag" );
	const std::string glass    = kGLSLVersion + types + LoadShaderFile( "glass.frag" );
	if( !downShader.Compile( vert.c_str(), down.c_str() ) || !geometryShader.Compile( vert.c_str(), geo.c_str() ) ||
	    !glassShader.Compile( mainVert.c_str(), glass.c_str() ) || !quad.Initialise() )
	{
		FFGLLog::LogToHost( "Glass: InitGL FAILED -- shader compile/link or screen quad" );
		DeInitGL();
		return FF_FAIL;
	}
	LookUp( downShader, kDownNames, downUniforms );
	LookUp( geometryShader, kGeometryNames, geometryUniforms );
	LookUp( glassShader, kGlassNames, glassUniforms );
	glGenFramebuffers( 1, &fbo );
	glGenFramebuffers( 1, &geometryFbo );
	{
		glGenTextures( 1, &levelTexture );
		Scoped2DTextureBinding bound( levelTexture );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_R32F, kChaseTableSize, 1, 0, GL_RED, GL_FLOAT, nullptr );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0 );
		uploadedLevels.clear();
	}
	WarmUp();
	FFGLLog::LogToHost( "Glass: InitGL OK" );
	return CFFGLPlugin::InitGL( vp );
}

// macOS shaderje zares prevede šele ob prvem izrisu, kar ustavi sliko za 0,3 do 0,5 s. Zato vse tri
// prehode enkrat izrišemo že tu, v majhno sliko, za obe obliki tarče, ki pri gostitelju prideta v poštev.
void GlassPlugin::WarmUp()
{
	const HostState hostState;
	GLint           draw = 0, read = 0, viewport[ 4 ];
	glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &draw );
	glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &read );
	glGetIntegerv( GL_VIEWPORT, viewport );
	const GLboolean blendWasOn = glIsEnabled( GL_BLEND );
	constexpr int   kSize      = 32;
	GLuint        textures[ 2 ] = {}, target = 0;
	glGenTextures( 2, textures );
	glGenFramebuffers( 1, &target );
	for( GLenum format : { GL_RGBA8, GL_RGBA16F } )
	{
		for( GLuint texture : textures )
		{
			glBindTexture( GL_TEXTURE_2D, texture );
			glTexImage2D( GL_TEXTURE_2D, 0, format, kSize, kSize, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		}
		glBindTexture( GL_TEXTURE_2D, 0 );
		glBindFramebuffer( GL_FRAMEBUFFER, target );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[ 1 ], 0 );
		glViewport( 0, 0, kSize, kSize );
		FFGLTextureStruct   input = { kSize, kSize, kSize, kSize, textures[ 0 ] };
		FFGLTextureStruct*  list  = &input;
		ProcessOpenGLStruct gl    = { 1, &list, target };
		loggedFirstRender         = true;
		// Mešanje je del prevedenega shaderja, zato z njim in brez njega
		for( bool blend : { false, true } )
		{
			blend ? glEnable( GL_BLEND ) : glDisable( GL_BLEND );
			ProcessOpenGL( &gl );
		}
	}
	blendWasOn ? glEnable( GL_BLEND ) : glDisable( GL_BLEND );
	glFinish();
	glBindFramebuffer( GL_DRAW_FRAMEBUFFER, static_cast< GLuint >( draw ) );
	glBindFramebuffer( GL_READ_FRAMEBUFFER, static_cast< GLuint >( read ) );
	glViewport( viewport[ 0 ], viewport[ 1 ], viewport[ 2 ], viewport[ 3 ] );
	glDeleteFramebuffers( 1, &target );
	glDeleteTextures( 2, textures );
	// Kot da se ni nič zgodilo
	ReleaseBuffers();
	loggedFirstRender = false;
	lastSeconds       = -1.0;
	lightPhase        = 0.0;
	geometryRuns      = 0;
	clock             = BeatClock();
	frameSeconds      = 1.0 / 60.0;
	chaseFrames       = phaseMoves = 0;
	chaseSeconds      = loggedBeats = 0.0;
	loggedClock       = false;
	orderLayout       = -1;
	lastLength        = 0.0;
}

bool GlassPlugin::EnsureBuffers( int width, int height )
{
	if( width == bufferWidth && height == bufferHeight && blurTexture != 0 )
		return true;
	// Neuspeh poskusimo znova čez 1, 2, 4 in potem vsakih 8 sekund, ne vsako sličico
	if( width == failedWidth && height == failedHeight && lastSeconds - failedAt < failedWait )
		return false;
	ReleaseBuffers();
	for( int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i )
		;// napake gostitelja niso naše
	if( Allocate( width, height ) )
	{
		failedWidth = failedHeight = 0;
		return true;
	}
	while( glGetError() == GL_OUT_OF_MEMORY )
		;
	const bool again = width == failedWidth && height == failedHeight;
	failedWait       = again ? std::min( failedWait * 2.0, 8.0 ) : 1.0;
	if( !again )
		FFGLLog::LogToHost( ( "Glass: GPU buffers NOT created (no memory, or too large) for " + std::to_string( width ) + "x" + std::to_string( height ) + ", showing the video without glass" ).c_str() );
	ReleaseBuffers();
	failedWidth  = width;
	failedHeight = height;
	failedAt     = lastSeconds;
	return false;
}

// Brez stekla, a s sliko: črna stena bi bila na šovu hujša
void GlassPlugin::PassThrough( const FFGLTextureStruct& input )
{
	GLint read = 0, viewport[ 4 ];
	glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &read );
	glGetIntegerv( GL_VIEWPORT, viewport );
	glBindFramebuffer( GL_READ_FRAMEBUFFER, fbo );
	glFramebufferTexture2D( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, input.Handle, 0 );
	if( glCheckFramebufferStatus( GL_READ_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE )
		glBlitFramebuffer( 0, 0, static_cast< GLint >( input.Width ), static_cast< GLint >( input.Height ), viewport[ 0 ], viewport[ 1 ], viewport[ 0 ] + viewport[ 2 ],
		                   viewport[ 1 ] + viewport[ 3 ], GL_COLOR_BUFFER_BIT, GL_LINEAR );
	glFramebufferTexture2D( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0 );
	glBindFramebuffer( GL_READ_FRAMEBUFFER, static_cast< GLuint >( read ) );
	glGetError();// neuspel prenos ne sme pustiti napake gostitelju
}

bool GlassPlugin::Allocate( int width, int height )
{
	GLint largest = 0;
	glGetIntegerv( GL_MAX_TEXTURE_SIZE, &largest );
	if( width > largest || height > largest )
		return false;

	const int w = std::max( 1, width / 2 ), h = std::max( 1, height / 2 );
	// Zadnja stopnja ima krajšo stranico vsaj 4 px: širše zameglitve nobeno steklo ne rabi, vsaka
	// stopnja manj pa je en prehod manj na sličico. Majhna slika ima eno samo stopnjo.
	blurLevels = 1;
	for( int side = std::min( w, h ); side >= 8; side /= 2 )
		++blurLevels;

	glGenTextures( 1, &blurTexture );
	Scoped2DTextureBinding binding( blurTexture );
	for( int i = 0; i < blurLevels; ++i )
		glTexImage2D( GL_TEXTURE_2D, i, GL_RGBA16F, std::max( 1, w >> i ), std::max( 1, h >> i ), 0, GL_RGBA, GL_HALF_FLOAT, nullptr );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, blurLevels - 1 );

	glGenTextures( kGeometryTextures, geometry );
	for( int i = 0; i < kGeometryTextures; ++i )
	{
		Scoped2DTextureBinding bound( geometry[ i ] );
		// Odsev ima vedno štiri kanale, čeprav jih rabita le Overlap in Lens: menjava formata bi ob prvi
		// izbiri teh dveh postavitev ustavila sliko za 0,2 s (macOS prevaja shader na novo)
		glTexImage2D( GL_TEXTURE_2D, 0, i == 3 ? GL_R16 : ( i == 1 ? GL_RGBA16F : GL_RGBA16 ), width, height, 0, i == 3 ? GL_RED : GL_RGBA, GL_FLOAT, nullptr );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0 );
	}
	if( glGetError() != GL_NO_ERROR )
		return false;
	bool complete = false;
	{
		OffscreenPass pass( geometryFbo );
		GLenum        targets[ kGeometryTextures ];
		for( int i = 0; i < kGeometryTextures; ++i )
		{
			targets[ i ] = GL_COLOR_ATTACHMENT0 + i;
			glFramebufferTexture2D( GL_FRAMEBUFFER, targets[ i ], GL_TEXTURE_2D, geometry[ i ], 0 );
		}
		glDrawBuffers( kGeometryTextures, targets );
		complete = glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE;
		for( int i = 1; i < kGeometryTextures; ++i )
			glFramebufferTexture2D( GL_FRAMEBUFFER, targets[ i ], GL_TEXTURE_2D, 0, 0 );
	}
	geometryValid = false;
	bufferWidth   = width;
	bufferHeight  = height;
	return complete;
}

// Izriše obliko stekla, če se je od zadnjič kaj spremenilo: takoj celo z malo podvzorci, potem po
// pasovih v končni kakovosti. Ko je izostrena (kStrips sličic po zadnji spremembi), ne stane nič.
void GlassPlugin::UpdateGeometry( const float* v )
{
	// Širina in višina štejeta samo tam, kjer kaj naredita: drsnik v prazno ne riše oblike znova
	const bool  sized                = HasWindowSize( static_cast< int >( v[ PT_LAYOUT ] ) );
	const float key[ kGeometryKeys ] = { v[ PT_GLASS ], v[ PT_LAYOUT ], v[ PT_BETWEEN ], v[ PT_REFRACTION ], v[ PT_SIZE ], v[ PT_EDGES ],
		                                     v[ PT_LAYOUT ] == 12.0f ? static_cast< float >( shapeSerial ) : 0.0f,
		                                     sized ? v[ PT_WIDTH ] : 0.0f, sized ? v[ PT_HEIGHT ] : 0.0f };
	const bool  changed              = !geometryValid || !std::equal( key, key + kGeometryKeys, geometryKey );
	if( !changed && nextStrip >= kStrips )
		return;
	std::copy( key, key + kGeometryKeys, geometryKey );
	geometryValid = true;
	++geometryRuns;

	OffscreenPass pass( geometryFbo );
	GLenum        targets[ kGeometryTextures ];
	for( int i = 0; i < kGeometryTextures; ++i )
	{
		targets[ i ] = GL_COLOR_ATTACHMENT0 + i;
		glFramebufferTexture2D( GL_FRAMEBUFFER, targets[ i ], GL_TEXTURE_2D, geometry[ i ], 0 );
	}
	glDrawBuffers( kGeometryTextures, targets );
	glViewport( 0, 0, bufferWidth, bufferHeight );
	ScopedShaderBinding shaderBinding( geometryShader.GetGLID() );
	glUniform2f( geometryUniforms[ UM_SIZE ], static_cast< float >( bufferWidth ), static_cast< float >( bufferHeight ) );
	glUniform1i( geometryUniforms[ UM_GLASS ], static_cast< int >( v[ PT_GLASS ] ) );
	glUniform1i( geometryUniforms[ UM_LAYOUT ], static_cast< int >( v[ PT_LAYOUT ] ) );
	glUniform1i( geometryUniforms[ UM_BETWEEN ], static_cast< int >( v[ PT_BETWEEN ] ) );
	glUniform2f( geometryUniforms[ UM_WINDOW ], v[ PT_WIDTH ] / 100.0f, v[ PT_HEIGHT ] / 100.0f );
	glUniform1f( geometryUniforms[ UM_REFRACTION ], v[ PT_REFRACTION ] / 100.0f );
	glUniform1f( geometryUniforms[ UM_PATTERN ], v[ PT_SIZE ] / 100.0f );
	glUniform1f( geometryUniforms[ UM_EDGES ], v[ PT_EDGES ] / 100.0f );
	const bool              shaped = shapeTexture != 0 && shapeSize[ 0 ] > 0.0f;
	ScopedSamplerActivation activate0( 0 );
	// Tudi neuporabljen sampler dobi pravo teksturo (sicer Applov GL preklopi na počasno pot)
	Scoped2DTextureBinding  bind0( shaped ? shapeTexture : blurTexture );
	ScopedSamplerActivation activate1( 1 );
	Scoped2DTextureBinding  bind1( shaped ? shapeBoxes : blurTexture );
	glUniform1i( geometryUniforms[ UM_SHAPE ], 0 );
	glUniform1i( geometryUniforms[ UM_BOXES ], 1 );
	glUniform4fv( geometryUniforms[ UM_SHAPE_SIZE ], 1, shapeSize );
	glUniform2f( geometryUniforms[ UM_SHAPE_ORIGIN ], static_cast< float >( ShapeField::kMargin ), shapeBottom );
	glUniform1i( geometryUniforms[ UM_SAMPLES ], changed ? kMovingSamples : kFinalSamples );
	if( changed )
	{
		nextStrip = 0;
		quad.Draw();
	}
	else
	{
		GLint box[ 4 ];
		glGetIntegerv( GL_SCISSOR_BOX, box );
		const int y0 = bufferHeight * nextStrip / kStrips, y1 = bufferHeight * ( nextStrip + 1 ) / kStrips;
		glScissor( 0, y0, bufferWidth, y1 - y0 );
		glEnable( GL_SCISSOR_TEST );
		quad.Draw();
		glDisable( GL_SCISSOR_TEST );// prejšnje stanje vrne OffscreenPass
		glScissor( box[ 0 ], box[ 1 ], box[ 2 ], box[ 3 ] );
		++nextStrip;
	}
	// Prvega odpne OffscreenPass
	for( int i = 1; i < kGeometryTextures; ++i )
		glFramebufferTexture2D( GL_FRAMEBUFFER, targets[ i ], GL_TEXTURE_2D, 0, 0 );
}

// Luč po oknih za to sličico. Vse je funkcija položaja v dobah: izpuščena sličica ne zamakne ritma.
GlassPlugin::ChaseFrame GlassPlugin::UpdateChase( const float* v, double seconds )
{
	ChaseFrame   out;
	const int    moves   = clock.PhaseMoves();
	const double beats   = clock.Advance( seconds, bpm, barPhase );
	const int    pattern = static_cast< int >( v[ PT_CHASE ] ), layout = static_cast< int >( v[ PT_LAYOUT ] );
	const float  aspect  = static_cast< float >( bufferWidth ) / static_cast< float >( bufferHeight );

	const bool shaped = layout == 12 && shapeSize[ 0 ] > 0.0f;
	if( layout != orderLayout || aspect != orderAspect || ( layout == 12 && shapeSerial != orderSerial ) )
	{
		order       = shaped ? shapeOrder : BuiltInOrder( layout == 12 ? 0 : layout, aspect );
		orderLayout = layout;
		orderAspect = aspect;
		orderSerial = shapeSerial;
	}

	ChaseSettings s;
	s.pattern            = pattern;
	const double length  = kStepBeats[ static_cast< int >( v[ PT_STEP ] ) ];
	s.fadeIn             = v[ PT_FADE_IN ] / 100.0;
	s.decay              = v[ PT_DECAY ] / 100.0;
	s.waves              = 100.0 / v[ PT_WAVE_SIZE ];
	s.reverse            = v[ PT_REVERSE ] > 0.5f;
	if( seconds > 0.002 && seconds < 0.1 )// izmerjen čas sličice: pri 25 ali 30 sličicah mora blisk trajati dlje
		frameSeconds += ( seconds - frameSeconds ) * 0.1;
	s.frame              = frameSeconds * clock.Bpm() / 60.0 / length;

	// Ko izbereš vzorec ali dolžino koraka, začne pri prvem oknu, na najbližjem koraku v taktu.
	// Vzorci po štirih korakih (valovi, Strobe, Impact) ostanejo poravnani s taktom.
	if( pattern != lastPattern || length != lastLength )
	{
		originBeats = pattern >= CP_RUN && pattern <= CP_ODD_EVEN ? std::floor( beats / length + 0.5 ) * length : 0.0;
		lastPattern = pattern;
		lastLength  = length;
	}
	if( pattern == CP_OFF )
		return out;

	const double step = ( beats - originBeats ) / length;
	if( ChasePerPixel( pattern ) )
	{
		out.mode             = 2 + pattern - CP_SWEEP;
		const double quarter = step / 4.0;
		out.phase            = static_cast< float >( quarter - std::floor( quarter ) );
		out.waves            = static_cast< float >( s.reverse ? -s.waves : s.waves );
		out.rise             = static_cast< float >( WaveRise( s ) );
		// Pas: Fade In mehča sprednji, Decay zadnji rob
		const double band = 0.08 * aspect * v[ PT_WAVE_SIZE ] / 100.0;
		out.front         = static_cast< float >( band * ( 0.5 + s.fadeIn ) );
		out.back          = static_cast< float >( band * ( 0.5 + 0.8 * s.decay ) );
	}
	else
	{
		out.mode = 1;
		ChaseLevels( order, s, step, levels );
		levels.resize( std::min< size_t >( levels.size(), kChaseTableSize ) );
		if( levels != uploadedLevels )
		{
			Scoped2DTextureBinding bound( levelTexture );
			glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, static_cast< GLsizei >( levels.size() ), 1, GL_RED, GL_FLOAT, levels.data() );
			uploadedLevels = levels;
		}
	}

	// Enkrat v dnevnik, od kod ritem: edini dokaz, kaj Arena v resnici pošilja
	if( !loggedClock )
	{
		if( chaseFrames++ == 0 )
			loggedBeats = beats;
		else
		{
			chaseSeconds += seconds;
			phaseMoves += clock.PhaseMoves() - moves;
		}
		if( chaseSeconds > 3.0 )
		{
			loggedClock = true;
			char buf[ 240 ];
			if( beatInfoSeen )
				std::snprintf( buf, sizeof( buf ), "Glass: chase clock: host sends bpm %.2f, bar phase moved on %d of %d frames (now %.3f), %s; %.2f beats in %.2f s",
				               static_cast< double >( bpm ), phaseMoves, chaseFrames - 1, static_cast< double >( barPhase ),
				               phaseMoves > 0 ? "locked to it" : "counting BPM", beats - loggedBeats, chaseSeconds );
			else
				std::snprintf( buf, sizeof( buf ), "Glass: chase clock: host sends NO beat info, counting %.0f BPM", clock.Bpm() );
			FFGLLog::LogToHost( buf );
		}
	}
	return out;
}

void GlassPlugin::ReleaseBuffers()
{
	if( blurTexture != 0 )
		glDeleteTextures( 1, &blurTexture );
	blurTexture = 0;
	if( geometry[ 0 ] != 0 )
		glDeleteTextures( kGeometryTextures, geometry );
	std::fill( geometry, geometry + kGeometryTextures, 0u );
	geometryValid = false;
	bufferWidth = bufferHeight = blurLevels = 0;
}

FFResult GlassPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	if( pGL == nullptr || pGL->numInputTextures < 1 || pGL->inputTextures == nullptr || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	// Drsnike piše druga nit gostitelja: vsako vrednost preberemo enkrat na sličico
	float v[ PT_COUNT ];
	std::copy( values, values + PT_COUNT, v );

	const FFGLTextureStruct& input = *pGL->inputTextures[ 0 ];
	const FFGLTexCoords      maxUV = GetMaxGLTexCoords( input );
	const int                width = static_cast< int >( input.Width ), height = static_cast< int >( input.Height );
	if( width <= 0 || height <= 0 )
		return FF_FAIL;
	const HostState hostState;

	// Odsevi potujejo počasi in brez skoka, ko premakneš drsnik. Ovoj pri 10 pi: v shaderju
	// nastopata le faza in 0,6 faze, obe imata tam celo število obratov.
	const double now = NowSeconds();
	const double passed = lastSeconds < 0.0 ? 0.0 : std::max( now - lastSeconds, 0.0 );
	const double dt  = std::min( passed, 0.1 );
	lastSeconds      = now;
	if( !EnsureBuffers( width, height ) )
	{
		PassThrough( input );
		return FF_SUCCESS;
	}
	lightPhase       = std::fmod( lightPhase + dt * v[ PT_DRIFT ] / 100.0, 10.0 * 3.14159265358979323846 );

	// ---- 1. Oblika stekla, le ob spremembi ----
	TakeShape();
	UpdateGeometry( v );
	const ChaseFrame chase = UpdateChase( v, passed );

	// ---- 2. Piramida zameglitve: en prehod za pol manjšo sliko, ostalo strojno ----
	{
		{
			OffscreenPass pass( fbo );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, blurTexture, 0 );
			glViewport( 0, 0, std::max( 1, width / 2 ), std::max( 1, height / 2 ) );
			ScopedShaderBinding     shaderBinding( downShader.GetGLID() );
			ScopedSamplerActivation activate( 0 );
			Scoped2DTextureBinding  source( input.Handle );
			glUniform1i( downUniforms[ UD_SOURCE ], 0 );
			glUniform2f( downUniforms[ UD_MAXUV ], maxUV.s, maxUV.t );
			glUniform2f( downUniforms[ UD_TEXEL ], 1.0f / width, 1.0f / height );
			quad.Draw();
		}
		Scoped2DTextureBinding whole( blurTexture );
		glGenerateMipmap( GL_TEXTURE_2D );
	}

	// ---- 3. Izris, v tarčo gostitelja ----
	{
		ScopedShaderBinding     shaderBinding( glassShader.GetGLID() );
		ScopedSamplerActivation activate0( 0 );
		Scoped2DTextureBinding  bind0( input.Handle );
		ScopedSamplerActivation activate1( 1 );
		Scoped2DTextureBinding  bind1( blurTexture );
		ScopedSamplerActivation activate2( 2 );
		Scoped2DTextureBinding  bind2( geometry[ 0 ] );
		ScopedSamplerActivation activate3( 3 );
		Scoped2DTextureBinding  bind3( geometry[ 1 ] );
		ScopedSamplerActivation activate4( 4 );
		Scoped2DTextureBinding  bind4( geometry[ 2 ] );
		ScopedSamplerActivation activate5( 5 );
		Scoped2DTextureBinding  bind5( geometry[ 3 ] );
		ScopedSamplerActivation activate6( 6 );
		Scoped2DTextureBinding  bind6( levelTexture );
		for( int i = 0; i < 5; ++i )
			glUniform1i( glassUniforms[ UG_INPUT + i ], i );
		glUniform1i( glassUniforms[ UG_PANE ], 5 );
		glUniform1i( glassUniforms[ UG_LEVEL_TABLE ], 6 );
		glUniform1i( glassUniforms[ UG_CHASE ], chase.mode );
		glUniform3f( glassUniforms[ UG_WAVE ], chase.phase, chase.waves, chase.rise );
		glUniform2f( glassUniforms[ UG_BAND ], chase.front, chase.back );
		// Off Level pove, koliko okno ugasne; shader hoče, koliko videa ostane
		glUniform3f( glassUniforms[ UG_MIX ], v[ PT_AMOUNT ] / 100.0f, 1.0f - v[ PT_OFF_LEVEL ] / 100.0f, v[ PT_FLASH ] / 100.0f );
		glUniform2f( glassUniforms[ UG_MAXUV ], maxUV.s, maxUV.t );
		glUniform2f( glassUniforms[ UG_SIZE ], static_cast< float >( width ), static_cast< float >( height ) );
		glUniform1f( glassUniforms[ UG_LEVELS ], static_cast< float >( blurLevels ) );
		glUniform1i( glassUniforms[ UG_GLASS ], static_cast< int >( v[ PT_GLASS ] ) );
		glUniform1i( glassUniforms[ UG_BETWEEN ], static_cast< int >( v[ PT_BETWEEN ] ) );
		glUniform1f( glassUniforms[ UG_FROST ], v[ PT_FROST ] / 100.0f );
		glUniform1f( glassUniforms[ UG_RAINBOW ], v[ PT_RAINBOW ] / 100.0f );
		glUniform1f( glassUniforms[ UG_REFLECTIONS ], v[ PT_REFLECTIONS ] / 100.0f );
		glUniform1f( glassUniforms[ UG_DARKEN ], v[ PT_DARKEN ] / 100.0f );
		glUniform2f( glassUniforms[ UG_LIGHT ], static_cast< float >( 0.20 + 0.22 * std::sin( lightPhase ) ),
		             static_cast< float >( 0.33 - 0.16 * std::sin( lightPhase * 0.6 + 1.0 ) ) );
		quad.Draw();
	}

	if( !loggedFirstRender )
	{
		loggedFirstRender = true;
		GLint target = 0, format = 0;
		glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &target );
		if( target != 0 )
		{
			glGetFramebufferAttachmentParameteriv( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &format );
			GLint kind = 0;
			glGetFramebufferAttachmentParameteriv( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &kind );
			if( kind == GL_TEXTURE && format != 0 )
			{
				glBindTexture( GL_TEXTURE_2D, static_cast< GLuint >( format ) );
				glGetTexLevelParameteriv( GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format );
				glBindTexture( GL_TEXTURE_2D, 0 );
			}
		}
		char buf[ 300 ];
		std::snprintf( buf, sizeof( buf ), "Glass: first render -- tex %ux%u (hw %ux%u), viewport %ux%u, glass %.0f layout %.0f, %d blur levels, target format 0x%x, blend %s",
		               input.Width, input.Height, input.HardwareWidth, input.HardwareHeight, currentViewport.width, currentViewport.height,
		               v[ PT_GLASS ], v[ PT_LAYOUT ], blurLevels, format, glIsEnabled( GL_BLEND ) ? "on" : "off" );
		FFGLLog::LogToHost( buf );
	}
	return FF_SUCCESS;
}

FFResult GlassPlugin::DeInitGL()
{
	ReleaseBuffers();
	if( shapeTexture != 0 )
	{
		glDeleteTextures( 1, &shapeTexture );
		glDeleteTextures( 1, &shapeBoxes );
		shapeTexture = shapeBoxes = 0;
		std::fill( shapeSize, shapeSize + 4, 0.0f );
		// Ob ponovnem InitGL je ista oblika takoj spet na voljo, brez branja z diska
		std::lock_guard< std::mutex > lock( loader->mutex );
		if( loader->ready == nullptr )
			loader->ready = std::move( shapeShown );
	}
	if( levelTexture != 0 )
		glDeleteTextures( 1, &levelTexture );
	levelTexture = 0;
	if( fbo != 0 )
		glDeleteFramebuffers( 1, &fbo );
	fbo = 0;
	if( geometryFbo != 0 )
		glDeleteFramebuffers( 1, &geometryFbo );
	geometryFbo = 0;
	geometryShader.FreeGLResources();
	downShader.FreeGLResources();
	glassShader.FreeGLResources();
	quad.Release();
	lastSeconds = -1.0;
	return FF_SUCCESS;
}

FFResult GlassPlugin::SetFloatParameter( unsigned int index, float value )
{
	// NaN iz MIDI / OSC pusti staro vrednost
	if( index < PT_COUNT && index != PT_SHAPE_FILE && std::isfinite( value ) )
	{
		value = std::min( std::max( value, kRanges[ index ].lo ), kRanges[ index ].hi );
		const bool option = index == PT_GLASS || index == PT_LAYOUT || index == PT_BETWEEN || index == PT_CHASE || index == PT_STEP;
		values[ index ]   = option ? std::round( value ) : value;
		if( index == PT_GLASS || index == PT_LAYOUT || index == PT_CHASE )
			UpdateVisibility( true );
	}
	return FF_SUCCESS;
}

void GlassPlugin::SetBeatInfo( float newBpm, float newBarPhase )
{
	beatInfoSeen = true;
	CFFGLPlugin::SetBeatInfo( newBpm, newBarPhase );
}

FFResult GlassPlugin::SetTextParameter( unsigned int index, const char* value )
{
	if( index != PT_SHAPE_FILE )
		return FF_SUCCESS;
	std::lock_guard< std::mutex > lock( loader->mutex );
	const std::string path = value != nullptr ? value : "";
	if( path == loader->path )
		return FF_SUCCESS;// Arena isto pot pošlje večkrat; spremembo datoteke opazi ozadna nit
	loader->path      = path;
	loader->requested = true;
	try
	{
		if( !shapeThread.joinable() )
			shapeThread = std::thread( &GlassPlugin::ShapeWorker, loader );
	}
	catch( ... )
	{
		loader->path.clear();// da ista pot pri naslednjem klicu poskusi znova
		FFGLLog::LogToHost( "Glass: shape file NOT loaded: no thread" );
	}
	loader->wake.notify_all();
	return FF_SUCCESS;
}

char* GlassPlugin::GetTextParameter( unsigned int index )
{
	static thread_local std::string out;
	std::lock_guard< std::mutex >   lock( loader->mutex );
	out = index == PT_SHAPE_FILE ? loader->path : std::string();
	return &out[ 0 ];
}

float GlassPlugin::GetFloatParameter( unsigned int index )
{
	return index < PT_COUNT ? values[ index ] : 0.0f;
}
