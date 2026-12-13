#include "PaintingPlugin.h"
#include "PaintMath.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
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
constexpr unsigned int PT_RADIUS     = 0;
constexpr unsigned int PT_STRETCH    = 1;
constexpr unsigned int PT_SHARPNESS  = 2;
constexpr unsigned int PT_HARDNESS   = 3;
constexpr unsigned int PT_BRUSH      = 4;
constexpr unsigned int PT_CANVAS     = 5;
constexpr unsigned int PT_EDGES      = 6;
constexpr unsigned int PT_SATURATION = 7;
constexpr unsigned int PT_QUALITY    = 8;
constexpr unsigned int PT_MIX        = 9;

// Ranges are what a show actually uses, because a Resolume slider is dragged,
// not typed: a wider range only buys a coarser mouse.
constexpr float kRadiusMin     = 2.0f; // output px; below ~2 it is a denoiser, not paint
constexpr float kRadiusMax     = 32.0f;// a stroke ~6 % of a 1080p frame wide: already abstract
constexpr float kStretchMin    = 0.0f; // 0 = round brush everywhere (generalised Kuwahara)
constexpr float kStretchMax    = 3.0f; // the shader caps the elongation at 3 (a/b = 9) anyway
constexpr float kSharpnessMin  = 1.0f; // q: 1 = sectors blend softly (blurry)
constexpr float kSharpnessMax  = 16.0f;// 16 = winner takes all (hard, blocky)
constexpr float kHardnessMin   = 1.0f;
constexpr float kHardnessMax   = 32.0f;
constexpr float kPercentMin    = 0.0f;
constexpr float kPercentMax    = 100.0f;
constexpr float kSaturationMin = 0.0f;
constexpr float kSaturationMax = 200.0f;
// Privzeta Quality (Quarter), enaka zacetni vrednosti `quality` v PaintingPlugin.h.
constexpr int kDefaultQuality = static_cast< int >( paintmath::Quality::Quarter );

// Mapa s shaderji. Razvojna gradnja bere izvorno mapo (PAINTING_SHADER_DIR),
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
	return PAINTING_SHADER_DIR;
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

// The brush's noise: 256 x 256, REPEAT so it tiles over any picture size,
// LINEAR so one fetch is a value-noise sample. R is white noise per texel (the
// bristles); G is the same kind of noise, pre-smoothed over 4-texel cells
// (one stroke's worth of brightness variation), so the brush pass gets both
// scales from ONE fetch per tap. Made from a fixed integer hash: every
// instance and every run paints the same bristles.
std::uint8_t HashByte( std::uint32_t i )
{
	std::uint32_t h = i * 2654435761u + 0x9e3779b9u;
	h               = ( h ^ ( h >> 15 ) ) * 2246822519u;
	h               = ( h ^ ( h >> 13 ) ) * 3266489917u;
	return static_cast< std::uint8_t >( ( h ^ ( h >> 16 ) ) & 0xffu );
}

GLuint MakeNoiseTexture()
{
	constexpr int kSize  = 256;
	constexpr int kCell  = 4;
	constexpr int kCells = kSize / kCell;// 64, so the smooth channel tiles too
	auto lattice = []( int x, int y ) {
		return HashByte( static_cast< std::uint32_t >( ( ( y + kCells ) % kCells ) * kCells + ( x + kCells ) % kCells ) + 0x51ed27u ) / 255.0f;
	};
	std::vector< std::uint8_t > texels( kSize * kSize * 2 );
	for( int y = 0; y < kSize; ++y )
		for( int x = 0; x < kSize; ++x )
		{
			const int i       = y * kSize + x;
			texels[ i * 2 ]   = HashByte( static_cast< std::uint32_t >( i ) );
			const int   cx    = x / kCell, cy = y / kCell;
			float       fx    = static_cast< float >( x % kCell ) / kCell;
			float       fy    = static_cast< float >( y % kCell ) / kCell;
			fx                = fx * fx * ( 3.0f - 2.0f * fx );
			fy                = fy * fy * ( 3.0f - 2.0f * fy );
			const float top   = lattice( cx, cy ) + ( lattice( cx + 1, cy ) - lattice( cx, cy ) ) * fx;
			const float bot   = lattice( cx, cy + 1 ) + ( lattice( cx + 1, cy + 1 ) - lattice( cx, cy + 1 ) ) * fx;
			texels[ i * 2 + 1 ] = static_cast< std::uint8_t >( std::lround( ( top + ( bot - top ) * fy ) * 255.0f ) );
		}
	GLuint texture = 0;
	glGenTextures( 1, &texture );
	glBindTexture( GL_TEXTURE_2D, texture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT );
	glPixelStorei( GL_UNPACK_ALIGNMENT, 1 );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RG8, kSize, kSize, 0, GL_RG, GL_UNSIGNED_BYTE, texels.data() );
	glPixelStorei( GL_UNPACK_ALIGNMENT, 4 );
	glBindTexture( GL_TEXTURE_2D, 0 );
	return texture;
}

// The host's framebuffer, viewport and blend state, read ONCE per frame and
// put back before the output pass (and on any early return). The first
// version saved and restored them around every one of its five offscreen
// passes, through ffglex's ScopedFBOBinding.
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

// Leaves texture units 0..4 empty and unit 0 active, as the SDK's scoped
// bindings would have.
void UnbindTextures()
{
	for( int unit = 4; unit >= 0; --unit )
		BindTexture( unit, 0 );
}

}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< PaintingPlugin >,
	"P6PT",                                           // Plugin unique ID (max 4 chars) -- never change it
	"P6 Overlay Paint",                                    // Plugin name (max 16 chars)
	2,                                                // API major version
	1,                                                // API minor version
	1,                                                // Plugin major version
	0,                                                // Plugin minor version
	FF_EFFECT,                                        // Plugin type
	"Live oil painting: brush strokes along the edges",// Description
	"Planet 6 -- github.com/planet-6"                 // About
);

// A ranged parameter speaks REAL units in both directions (root CLAUDE.md of
// the Advanced Output plugins: "SetParamRange means the parameter speaks REAL
// units"). SetParamInfo clamps a FF_TYPE_STANDARD default into 0..1, so a
// default outside that window is written back afterwards -- the SDK's own
// workaround for its own clamp.
void PaintingPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

PaintingPlugin::PaintingPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	AddRangedParam( PT_RADIUS, "Radius", radius, kRadiusMin, kRadiusMax );
	AddRangedParam( PT_STRETCH, "Stretch", stretch, kStretchMin, kStretchMax );
	AddRangedParam( PT_SHARPNESS, "Sharpness", sharpness, kSharpnessMin, kSharpnessMax );
	AddRangedParam( PT_HARDNESS, "Hardness", hardness, kHardnessMin, kHardnessMax );
	AddRangedParam( PT_BRUSH, "Brush", brush, kPercentMin, kPercentMax );
	AddRangedParam( PT_CANVAS, "Canvas", canvas, kPercentMin, kPercentMax );
	AddRangedParam( PT_EDGES, "Edges", edges, kPercentMin, kPercentMax );
	AddRangedParam( PT_SATURATION, "Saturation", saturation, kSaturationMin, kSaturationMax );

	SetParamInfo( PT_QUALITY, "Quality", FF_TYPE_OPTION, static_cast< float >( quality ) );
	SetParamElements( PT_QUALITY, { "Full", "Half", "Quarter" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_MIX, "Mix", mix, kPercentMin, kPercentMax );

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Painting: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

PaintingPlugin::~PaintingPlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Painting: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}


// ---- Program: FFGLShader with cached uniform locations ----

bool PaintingPlugin::Program::Compile( const std::string& vert, const std::string& frag )
{
	cache.clear();
	return shader.Compile( vert.c_str(), frag.c_str() );
}

void PaintingPlugin::Program::Free()
{
	cache.clear();
	shader.FreeGLResources();
}

GLint PaintingPlugin::Program::Location( const char* name )
{
	for( const auto& entry : cache )
		if( entry.first == name )
			return entry.second;
	const GLint location = glGetUniformLocation( shader.GetGLID(), name );
	cache.emplace_back( name, location );
	return location;
}

void PaintingPlugin::Program::Set( const char* name, int value )
{
	glUniform1i( Location( name ), value );
}

void PaintingPlugin::Program::Set( const char* name, float value )
{
	glUniform1f( Location( name ), value );
}

void PaintingPlugin::Program::Set( const char* name, float v1, float v2 )
{
	glUniform2f( Location( name ), v1, v2 );
}

std::vector< PaintingPlugin::UniformForTests > PaintingPlugin::UniformLocationsForTests() const
{
	const std::pair< const char*, const Program* > programs[] = { { "prep", &prepProgram }, { "down", &downProgram },
		                                                          { "tensor", &tensorProgram }, { "blur", &blurProgram },
		                                                          { "kuwahara", &kuwaharaProgram }, { "output", &outputProgram } };
	std::vector< UniformForTests > all;
	for( const auto& program : programs )
		for( const auto& entry : program.second->CacheForTests() )
			all.push_back( { program.first, entry.first, entry.second } );
	return all;
}

// ---- GL lifetime ----

FFResult PaintingPlugin::InitGL( const FFGLViewportStruct* vp )
{
	const std::string vert         = kGLSLVersion + LoadShaderFile( "painting.vert" );
	const std::string prepFrag     = kGLSLVersion + LoadShaderFile( "painting_prep.frag" );
	const std::string downFrag     = kGLSLVersion + LoadShaderFile( "painting_down.frag" );
	const std::string tensorFrag   = kGLSLVersion + LoadShaderFile( "painting_tensor.frag" );
	const std::string blurFrag     = kGLSLVersion + LoadShaderFile( "painting_blur.frag" );
	const std::string kuwaharaFrag = kGLSLVersion + LoadShaderFile( "painting_kuwahara.frag" );
	const std::string outputFrag   = kGLSLVersion + LoadShaderFile( "painting_output.frag" );

	{
		char buf[ 320 ];
		std::snprintf( buf, sizeof( buf ), "Painting: InitGL -- vert %zu, prep %zu, down %zu, tensor %zu, blur %zu, kuwahara %zu, output %zu bytes, viewport %ux%u",
		               vert.size(), prepFrag.size(), downFrag.size(), tensorFrag.size(), blurFrag.size(), kuwaharaFrag.size(), outputFrag.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !prepProgram.Compile( vert, prepFrag ) ||
	    !downProgram.Compile( vert, downFrag ) ||
	    !tensorProgram.Compile( vert, tensorFrag ) ||
	    !blurProgram.Compile( vert, blurFrag ) ||
	    !kuwaharaProgram.Compile( vert, kuwaharaFrag ) ||
	    !outputProgram.Compile( vert, outputFrag ) )
	{
		FFGLLog::LogToHost( "Painting: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "Painting: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}

	// Sampler units never change: set once here, not every frame.
	GLint previousProgram = 0;
	glGetIntegerv( GL_CURRENT_PROGRAM, &previousProgram );
	glUseProgram( prepProgram.Id() );
	prepProgram.Set( "InputTexture", 0 );
	glUseProgram( downProgram.Id() );
	downProgram.Set( "SourceTexture", 0 );
	glUseProgram( tensorProgram.Id() );
	tensorProgram.Set( "SourceTexture", 0 );
	glUseProgram( blurProgram.Id() );
	blurProgram.Set( "SourceTexture", 0 );
	glUseProgram( kuwaharaProgram.Id() );
	kuwaharaProgram.Set( "SourceTexture", 0 );
	kuwaharaProgram.Set( "FlowTexture", 1 );
	glUseProgram( outputProgram.Id() );
	outputProgram.Set( "InputTexture", 0 );
	outputProgram.Set( "PaintTexture", 1 );
	outputProgram.Set( "FlowTexture", 2 );
	outputProgram.Set( "NoiseTexture", 3 );
	glUseProgram( static_cast< GLuint >( previousProgram ) );

	noiseTexture = MakeNoiseTexture();

	FFGLLog::LogToHost( "Painting: InitGL OK" );
	return CFFGLPlugin::InitGL( vp );
}

FFResult PaintingPlugin::DeInitGL()
{
	ReleaseBuffers();
	if( noiseTexture != 0 )
		glDeleteTextures( 1, &noiseTexture );
	noiseTexture = 0;
#ifdef PAINTING_PROFILE
	if( passQueries[ 0 ] != 0 )
		glDeleteQueries( kPasses, passQueries );
	passQueries[ 0 ] = 0;
#endif
	prepProgram.Free();
	downProgram.Free();
	tensorProgram.Free();
	blurProgram.Free();
	kuwaharaProgram.Free();
	outputProgram.Free();
	quad.Release();
	return FF_SUCCESS;
}

PaintingPlugin::Target PaintingPlugin::MakeTarget( int width, int height )
{
	Target target;
	target.width  = std::max( width, 1 );
	target.height = std::max( height, 1 );
	glGenTextures( 1, &target.texture );
	glBindTexture( GL_TEXTURE_2D, target.texture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA16F, target.width, target.height, 0, GL_RGBA, GL_HALF_FLOAT, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );

	glGenFramebuffers( 1, &target.fbo );
	glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0 );
	return target;
}

void PaintingPlugin::ReleaseTarget( Target& target )
{
	if( target.fbo != 0 )
		glDeleteFramebuffers( 1, &target.fbo );
	if( target.texture != 0 )
		glDeleteTextures( 1, &target.texture );
	target = Target();
}

// Sized on the render thread only, and only when the picture size or the
// Quality really changed (AllocationsForTests counts it). The Quality setter
// runs on the host's input thread and just stores an int; the change of
// buffer size it implies happens here, at the top of the next frame, so no GL
// object is ever touched from two threads.
bool PaintingPlugin::EnsureBuffers( int width, int height, int divisor )
{
	if( width == pictureWidth && height == pictureHeight && divisor == bufferDivisor && paint.texture != 0 )
		return true;

	ReleaseBuffers();
	if( width <= 0 || height <= 0 )
		return false;

	// Our FBO bindings below must not leak into the host's frame.
	GLint drawFbo = 0, readFbo = 0;
	glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo );
	glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &readFbo );

	const int workWidth  = paintmath::WorkSize( width, divisor );
	const int workHeight = paintmath::WorkSize( height, divisor );
	const int flowDiv    = paintmath::FlowDivisor( divisor );
	prep  = MakeTarget( workWidth, workHeight );
	paint = MakeTarget( workWidth, workHeight );
	for( int i = 0; i < kMaxCoarse; ++i )
		coarse[ i ] = MakeTarget( paintmath::WorkSize( workWidth, 2 << i ), paintmath::WorkSize( workHeight, 2 << i ) );
	tensor = MakeTarget( paintmath::WorkSize( width, flowDiv ), paintmath::WorkSize( height, flowDiv ) );
	blur   = MakeTarget( tensor.width, tensor.height );
	flow   = MakeTarget( tensor.width, tensor.height );

	glBindFramebuffer( GL_DRAW_FRAMEBUFFER, static_cast< GLuint >( drawFbo ) );
	glBindFramebuffer( GL_READ_FRAMEBUFFER, static_cast< GLuint >( readFbo ) );

	pictureWidth  = width;
	pictureHeight = height;
	bufferDivisor = divisor;
	++allocations;

	char buf[ 160 ];
	std::snprintf( buf, sizeof( buf ), "Painting: buffers work %dx%d, flow %dx%d (picture %dx%d / %d, allocation #%d)",
	               workWidth, workHeight, flow.width, flow.height, width, height, divisor, allocations );
	FFGLLog::LogToHost( buf );
	return true;
}

void PaintingPlugin::ReleaseBuffers()
{
	ReleaseTarget( prep );
	ReleaseTarget( paint );
	for( Target& level : coarse )
		ReleaseTarget( level );
	ReleaseTarget( tensor );
	ReleaseTarget( blur );
	ReleaseTarget( flow );
	pictureWidth = pictureHeight = 0;
	bufferDivisor = 0;
}

void PaintingPlugin::Draw( const Target& target )
{
	glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
	glViewport( 0, 0, target.width, target.height );
	quad.Draw();
}

// Pass boundary `index` (0 = before the first pass, kPasses = after the last).
void PaintingPlugin::Stamp( int index )
{
#ifdef PAINTING_PROFILE
	if( !profilePasses )
		return;
	if( passQueries[ 0 ] == 0 )
		glGenQueries( kPasses, passQueries );
	if( index > 0 )
		glEndQuery( GL_TIME_ELAPSED );
	if( index < kPasses )
		glBeginQuery( GL_TIME_ELAPSED, passQueries[ index ] );
	else
	{
		for( int i = 0; i < kPasses; ++i )
		{
			GLuint64 ns = 0;
			glGetQueryObjectui64v( passQueries[ i ], GL_QUERY_RESULT, &ns );
			passMs[ i ] = static_cast< double >( ns ) / 1e6;
		}
	}
#else
	( void )index;
#endif
}

// ---- The frame ----

FFResult PaintingPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Painting: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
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
	const float              mixNow = mix;// one read: the setter runs on another thread

	// ---- Mix 0: the input, untouched, for the price of one copy ----
	// (the prep shader at divisor 1 is an exact, picture-clamped copy)
	if( mixNow <= 0.0f )
	{
		glUseProgram( prepProgram.Id() );
		BindTexture( 0, input.Handle );
		prepProgram.Set( "MaxUV", maxUV.s, maxUV.t );
		prepProgram.Set( "InputTexel", 1.0f / static_cast< float >( width ), 1.0f / static_cast< float >( height ) );
		prepProgram.Set( "Divisor", 1 );
		quad.Draw();
		UnbindTextures();
		glUseProgram( 0 );
		return FF_SUCCESS;
	}

	const int divisor = paintmath::QualityDivisor( paintmath::QualityFromIndex( quality ) );
	if( !EnsureBuffers( width, height, divisor ) )
		return FF_FAIL;

	// Every length the user sets is in output px; the work passes want work px.
	const float radiusWork = radius / static_cast< float >( divisor );
	const float tapStep    = paintmath::TapStep( radiusWork );
	const int   level      = paintmath::SourceLevel( tapStep );
	const int   flowDiv    = paintmath::FlowDivisor( divisor );
	const float sigma      = paintmath::FlowSigma( radius, flowDiv );
	const int   blurTaps   = paintmath::BlurTaps( sigma );

	HostState host;// saved once; restored before the output pass

	// ---- 1. Input -> work resolution ----
	Stamp( 0 );
	glUseProgram( prepProgram.Id() );
	BindTexture( 0, input.Handle );
	prepProgram.Set( "MaxUV", maxUV.s, maxUV.t );
	prepProgram.Set( "InputTexel", 1.0f / static_cast< float >( width ), 1.0f / static_cast< float >( height ) );
	prepProgram.Set( "Divisor", divisor );
	Draw( prep );

	// ---- 2. Box-downsampled copies, only as many as the tap step needs ----
	// A large Radius spaces the Kuwahara taps several work px apart; each tap
	// then reads the copy whose texel is about one step wide, so it averages
	// the cell it stands for instead of aliasing. Replaces glGenerateMipmap,
	// which rebuilt a whole RGBA16F chain every frame (0.3-0.8 ms at 1080p).
	Stamp( 1 );
	glUseProgram( downProgram.Id() );
	for( int i = 0; i < level; ++i )
	{
		const Target& source = i == 0 ? prep : coarse[ i - 1 ];
		BindTexture( 0, source.texture );
		Draw( coarse[ i ] );
	}

	// ---- 3. Structure tensor, at flow resolution ----
	Stamp( 2 );
	glUseProgram( tensorProgram.Id() );
	BindTexture( 0, prep.texture );
	tensorProgram.Set( "TexelSize", 1.0f / static_cast< float >( tensor.width ), 1.0f / static_cast< float >( tensor.height ) );
	Draw( tensor );

	// ---- 4. + 5. Gaussian H, then V with the eigen-analysis -> flow ----
	glUseProgram( blurProgram.Id() );
	blurProgram.Set( "Sigma", sigma );
	blurProgram.Set( "Taps", blurTaps );
	blurProgram.Set( "WorkSize", static_cast< float >( flow.width ), static_cast< float >( flow.height ) );
	for( int pass = 0; pass < 2; ++pass )
	{
		Stamp( 3 + pass );
		BindTexture( 0, pass == 0 ? tensor.texture : blur.texture );
		blurProgram.Set( "Direction", pass == 0 ? 1.0f / static_cast< float >( flow.width ) : 0.0f,
		                 pass == 0 ? 0.0f : 1.0f / static_cast< float >( flow.height ) );
		blurProgram.Set( "Finish", pass );
		Draw( pass == 0 ? blur : flow );
	}

	// ---- 6. Anisotropic Kuwahara ----
	Stamp( 5 );
	glUseProgram( kuwaharaProgram.Id() );
	BindTexture( 0, level == 0 ? prep.texture : coarse[ level - 1 ].texture );
	BindTexture( 1, flow.texture );
	kuwaharaProgram.Set( "TexelSize", 1.0f / static_cast< float >( prep.width ), 1.0f / static_cast< float >( prep.height ) );
	kuwaharaProgram.Set( "Radius", radiusWork );
	kuwaharaProgram.Set( "Step", tapStep );
	kuwaharaProgram.Set( "Stretch", stretch );
	kuwaharaProgram.Set( "Sharpness", sharpness );
	kuwaharaProgram.Set( "Hardness", hardness );
	Draw( paint );

	// ---- 7. Output, into whatever the host has bound ----
	Stamp( 6 );
	host.Restore();
	glUseProgram( outputProgram.Id() );
	BindTexture( 0, input.Handle );
	BindTexture( 1, paint.texture );
	BindTexture( 2, flow.texture );
	BindTexture( 3, noiseTexture );
	outputProgram.Set( "MaxUV", maxUV.s, maxUV.t );
	outputProgram.Set( "PictureSize", static_cast< float >( width ), static_cast< float >( height ) );
	outputProgram.Set( "WorkSize", static_cast< float >( paint.width ), static_cast< float >( paint.height ) );
	outputProgram.Set( "Divisor", divisor );
	outputProgram.Set( "Radius", radius );
	outputProgram.Set( "Brush", brush / 100.0f );
	outputProgram.Set( "Canvas", canvas / 100.0f );
	outputProgram.Set( "Edges", edges / 100.0f );
	outputProgram.Set( "Saturation", saturation / 100.0f );
	outputProgram.Set( "Mix", mixNow / 100.0f );
	quad.Draw();
	Stamp( 7 );

	UnbindTextures();
	glUseProgram( 0 );

	if( !loggedFirstRender )
	{
		loggedFirstRender = true;
		char buf[ 400 ];
		std::snprintf( buf, sizeof( buf ),
		               "Painting: first render -- tex %ux%u (hw %ux%u), work %dx%d, flow %dx%d | radius %.1f (work %.2f, step %.2f, level %d) stretch %.2f sharpness %.1f hardness %.1f sigma %.2f/%d taps | brush %.0f canvas %.0f edges %.0f saturation %.0f quality %d mix %.0f",
		               input.Width, input.Height, input.HardwareWidth, input.HardwareHeight, prep.width, prep.height, flow.width, flow.height,
		               radius, radiusWork, tapStep, level, stretch, sharpness, hardness, sigma, blurTaps,
		               brush, canvas, edges, saturation, quality, mixNow );
		FFGLLog::LogToHost( buf );
	}

	return FF_SUCCESS;
}

FFResult PaintingPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	// Real units in, already inside the declared range; clamped anyway because
	// MIDI/OSC and old compositions are not trusted. Every case only stores a
	// scalar: this runs on the host's input thread, and anything GL (the
	// Quality buffer resize) is left for the render thread to notice.
	switch( dwIndex )
	{
	case PT_RADIUS:
		radius = Clamp( value, kRadiusMin, kRadiusMax );
		break;
	case PT_STRETCH:
		stretch = Clamp( value, kStretchMin, kStretchMax );
		break;
	case PT_SHARPNESS:
		sharpness = Clamp( value, kSharpnessMin, kSharpnessMax );
		break;
	case PT_HARDNESS:
		hardness = Clamp( value, kHardnessMin, kHardnessMax );
		break;
	case PT_BRUSH:
		brush = Clamp( value, kPercentMin, kPercentMax );
		break;
	case PT_CANVAS:
		canvas = Clamp( value, kPercentMin, kPercentMax );
		break;
	case PT_EDGES:
		edges = Clamp( value, kPercentMin, kPercentMax );
		break;
	case PT_SATURATION:
		saturation = Clamp( value, kSaturationMin, kSaturationMax );
		break;
	case PT_QUALITY:
		// NaN dobi privzeto vrednost (Quarter), kot jo ima novo dodan efekt.
		quality = std::isfinite( value ) ? std::min( std::max( RoundToInt( value ), 0 ), 2 ) : kDefaultQuality;
		break;
	case PT_MIX:
		mix = Clamp( value, kPercentMin, kPercentMax );
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the instance before InitGL on any
		// failing setter, silently.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "Painting: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult PaintingPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Painting: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float PaintingPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_RADIUS:
		return radius;
	case PT_STRETCH:
		return stretch;
	case PT_SHARPNESS:
		return sharpness;
	case PT_HARDNESS:
		return hardness;
	case PT_BRUSH:
		return brush;
	case PT_CANVAS:
		return canvas;
	case PT_EDGES:
		return edges;
	case PT_SATURATION:
		return saturation;
	case PT_QUALITY:
		return static_cast< float >( quality );
	case PT_MIX:
		return mix;
	}
	return 0.0f;
}
