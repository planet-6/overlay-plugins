// Pravi GlassPlugin s pravimi shaderji brez Arene in brez okna:
//   glass_tool test                       samodejni testi, izhodna koda 0 = vse v redu
//   glass_tool bench                      čas na sličico (stenska ura, bloki sličic)
//   glass_tool render W H [i=vrednost..] [file=pot]  rgba sličice s stdin na stdout (i = indeks ali ime parametra)
//   glass_tool shape pot                  naloži datoteko in izpiše šipe
#include "GlassPlugin.h"
#include "Platform.h"
#include "gl_context.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <fstream>
#ifdef _WIN32
#include <io.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

static int checks = 0, failures = 0;
#define CHECK( c, ... )                                          \
	do                                                           \
	{                                                            \
		++checks;                                                \
		if( !( c ) )                                             \
		{                                                        \
			++failures;                                          \
			std::printf( "FAIL %s:%d %s  ", __FILE__, __LINE__, #c ); \
			std::printf( __VA_ARGS__ );                          \
			std::printf( "\n" );                                 \
		}                                                        \
	} while( 0 )

using Bytes = std::vector< unsigned char >;

// Gostitelj: vhodna tekstura s praznim robom (magenta), svoj FBO, vklopljen blend
struct Host
{
	int                            w, h, hw, hh;
	GLuint                         in = 0, out = 0, fbo = 0;
	double                         now = 10.0, step = 1.0 / 60.0;
	std::unique_ptr< GlassPlugin > plugin;
	bool                           stateKept = true;

	Host( int w_, int h_, int pad ) : w( w_ ), h( h_ ), hw( w_ + pad ), hh( h_ + pad )
	{
		glGenTextures( 1, &in );
		glBindTexture( GL_TEXTURE_2D, in );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		Bytes magenta( size_t( hw ) * hh * 4, 255 );
		for( size_t i = 1; i < magenta.size(); i += 4 )
			magenta[ i ] = 0;
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, hw, hh, 0, GL_RGBA, GL_UNSIGNED_BYTE, magenta.data() );
		glGenTextures( 1, &out );
		glBindTexture( GL_TEXTURE_2D, out );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glBindTexture( GL_TEXTURE_2D, 0 );
		glGenFramebuffers( 1, &fbo );
		glBindFramebuffer( GL_FRAMEBUFFER, fbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out, 0 );
		plugin.reset( new GlassPlugin() );
		plugin->SetClockForTests( [ this ] { return now; } );
		FFGLViewportStruct vp = { 0, 0, FFUInt32( w ), FFUInt32( h ) };
		if( plugin->InitGL( &vp ) != FF_SUCCESS )
		{
			std::fprintf( stderr, "InitGL failed\n" );
			std::exit( 3 );
		}
	}
	~Host()
	{
		plugin->DeInitGL();
		glDeleteTextures( 1, &in );
		glDeleteTextures( 1, &out );
		glDeleteFramebuffers( 1, &fbo );
	}
	void Upload( const Bytes& px )
	{
		glBindTexture( GL_TEXTURE_2D, in );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
	}
	// Naloži datoteko z oblikami in počaka ozadno nit
	bool Shape( const std::string& path )
	{
		const int before = plugin->ShapePanes();
		plugin->SetTextParameter( PT_SHAPE_FILE, path.c_str() );
		for( int i = 0; i < 400; ++i )
		{
			Draw();
			if( plugin->ShapePanes() != before )
				return true;
			std::this_thread::sleep_for( std::chrono::milliseconds( 10 ) );
		}
		return false;
	}
	bool Draw()
	{
		now += step;
		glBindFramebuffer( GL_FRAMEBUFFER, fbo );
		glViewport( 0, 0, w, h );
		glEnable( GL_BLEND );
		glBlendFunc( GL_ONE, GL_ZERO );
		FFGLTextureStruct   tex  = { FFUInt32( w ), FFUInt32( h ), FFUInt32( hw ), FFUInt32( hh ), in };
		FFGLTextureStruct*  list = &tex;
		ProcessOpenGLStruct gl   = { 1, &list, fbo };
		const bool          ok   = plugin->ProcessOpenGL( &gl ) == FF_SUCCESS;
		GLint               f = 0, vp[ 4 ] = {}, unit = 0, t = 0;
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &f );
		glGetIntegerv( GL_VIEWPORT, vp );
		glGetIntegerv( GL_ACTIVE_TEXTURE, &unit );
		for( int i = 0; i < 9; ++i )
		{
			GLint bound = 0;
			glActiveTexture( GL_TEXTURE0 + i );
			glGetIntegerv( GL_TEXTURE_BINDING_2D, &bound );
			t += bound;
		}
		glActiveTexture( GL_TEXTURE0 );
		stateKept = stateKept && f == GLint( fbo ) && vp[ 2 ] == w && vp[ 3 ] == h && glIsEnabled( GL_BLEND ) && unit == GL_TEXTURE0 && t == 0;
		return ok && glGetError() == GL_NO_ERROR;
	}
	Bytes Read()
	{
		Bytes px( size_t( w ) * h * 4 );
		glPixelStorei( GL_PACK_ALIGNMENT, 1 );
		glReadPixels( 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data() );
		return px;
	}
};

static Bytes Fill( int w, int h, int r, int g, int b )
{
	Bytes px( size_t( w ) * h * 4, 255 );
	for( size_t i = 0; i < px.size(); i += 4 )
	{
		px[ i ]     = r;
		px[ i + 1 ] = g;
		px[ i + 2 ] = b;
	}
	return px;
}

static std::string WriteFile( const char* name, const std::string& text )
{
	const std::string path = std::string( TEST_OUT_DIR ) + "/" + name;
	std::ofstream( platform::NativePath( path ), std::ios::binary ).write( text.data(), static_cast< std::streamsize >( text.size() ) );
	return path;
}
// Slika BMP: bits je 1 (samo črna) ali 24, shade vrne sivino točke, y od zgoraj
static std::string Bitmap( int w, int h, int bits, const std::function< int( int, int ) >& shade )
{
	const size_t row = ( size_t( w ) * bits + 31 ) / 32 * 4, start = bits == 1 ? 62 : 54;
	std::string  bmp( start + row * h, '\0' );
	const auto   put = [ &bmp ]( size_t at, unsigned v, int bytes ) {
        for( int i = 0; i < bytes; ++i )
            bmp[ at + size_t( i ) ] = char( v >> ( 8 * i ) );
	};
	put( 0, 0x4d42, 2 ), put( 2, unsigned( bmp.size() ), 4 ), put( 10, unsigned( start ), 4 ), put( 14, 40, 4 );
	put( 18, unsigned( w ), 4 ), put( 22, unsigned( h ), 4 ), put( 26, 1, 2 ), put( 28, unsigned( bits ), 2 );
	if( bits == 1 )
		put( 58, 0xffffff, 4 );// druga barva palete
	else
		for( int y = 0; y < h; ++y )
			for( int x = 0; x < w; ++x )
				std::memset( &bmp[ start + size_t( h - 1 - y ) * row + size_t( x ) * 3 ], shade( x, y ), 3 );
	return bmp;
}

static std::string Svg( const std::string& body, const char* box = "0 0 2560 1024" )
{
	return std::string( "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"" ) + box + "\">" + body + "</svg>";
}

// Postavitev iz datoteke: razčlenjevanje, ujemanje z vgrajeno postavitvijo, napake, nalaganje v živo
static void TestShapes()
{
	const std::string five = Svg( "<rect x='160' y='112' width='160' height='800' rx='22.528'/><rect x='480' y='112' width='320' height='800' rx='22.528'/>"
	                              "<rect x='960' y='112' width='640' height='800' rx='22.528'/><rect x='1760' y='112' width='320' height='800' rx='22.528'/>"
	                              "<rect x='2240' y='112' width='160' height='800' rx='22.528'/>" );
	const std::string fivePath = WriteFile( "pet oken č.svg", five );// presledek in šumnik v poti

	auto panes = []( const char* name, const std::string& text ) { return LoadShapeFile( WriteFile( name, text ) ).panes; };
	CHECK( panes( "a.svg", Svg( "<rect width='2560' height='1024'/><circle cx='500' cy='500' r='200'/>" ) ) == 1, "background not skipped" );
	CHECK( panes( "a.svg", Svg( "<rect width='2560' height='1024'/>" ) ) == 1, "a single full shape is a pane" );
	CHECK( panes( "a.svg", Svg( "<path d='M100 100h200v200h-200zM600 100h200v200h-200z'/>" ) ) == 2, "compound path not split" );
	CHECK( panes( "a.svg", Svg( "<rect x='100' y='100' width='300' height='300'/><rect x='400' y='100' width='300' height='300'/>" ) ) == 2, "touching shapes merged" );
	CHECK( panes( "a.svg", Svg( "<g display='none'><rect x='9' y='9' width='300' height='300'/></g><circle cx='900' cy='500' r='99'/>" ) ) == 1, "hidden layer used" );
	CHECK( panes( "a.svg", Svg( "<rect x='100' y='100' width='600' height='600' fill='none' stroke='red' stroke-width='60'/>" ) ) == 1, "stroke is a frame" );
	for( const std::string& bad : { std::string(), std::string( "not svg" ), std::string( "<svg" ), Svg( "" ), Svg( "<text>A</text>" ), Svg( "<rect width='-5' height='nan'/>" ) } )
	{
		const ShapeField f = LoadShapeFile( WriteFile( "bad.svg", bad ) );
		CHECK( f.panes == 0 && !f.error.empty(), "bad file accepted: %s", bad.c_str() );
	}
	// Datoteke, ki so nekoč sesule ali za vedno zaposlile bralnik: vsaka mora biti hitro mimo
	const std::string frame = "<rect x='100' y='100' width='600' height='600' fill='none' stroke='red' ";
	for( const std::string& evil : { std::string( "<style>.a{class:a}</style><rect class='a' x='9' y='9' width='300' height='300'/>" ),
	                                 std::string( "<style>.a{class:b}.b{class:a}</style><rect class='a' x='9' y='9' width='300' height='300'/>" ),
	                                 frame + "stroke-width='1e12' stroke-linejoin='round' stroke-linecap='round'/>", frame + "stroke-width='1e30' stroke-linejoin='round'/>",
	                                 frame + "stroke-width='20' stroke-dasharray='nan 1e400' stroke-dashoffset='1e38'/>", frame + "stroke-width='20' stroke-dasharray='0.0000001'/>",
	                                 std::string( "<path d='M0 0L1e12 1e12' fill='none' stroke='red' stroke-width='9' stroke-dasharray='1'/>" ),
	                                 std::string( "<path d='M-1e30 0L1e30 5L3e38 -3e38Z'/><circle cx='5' cy='5' r='1e35'/>" ) } )
	{
		const auto t0 = std::chrono::steady_clock::now();
		LoadShapeFile( WriteFile( "evil.svg", Svg( evil ) ) );
		const double took = std::chrono::duration< double >( std::chrono::steady_clock::now() - t0 ).count();
		CHECK( took < 3.0, "%.1f s for %s", took, evil.c_str() );
	}
	// Efekt se da odstraniti sredi dolgega nalaganja
	{
		std::string many;
		for( int i = 0; i < 3000; ++i )
			many += "<rect x='" + std::to_string( i % 400 ) + "' y='3' width='2000' height='1000'/>";
		std::unique_ptr< GlassPlugin > p( new GlassPlugin() );
		p->SetTextParameter( PT_SHAPE_FILE, WriteFile( "many.svg", Svg( many ) ).c_str() );
		std::this_thread::sleep_for( std::chrono::milliseconds( 300 ) );
		const auto t0 = std::chrono::steady_clock::now();
		p.reset();
		const double took = std::chrono::duration< double >( std::chrono::steady_clock::now() - t0 ).count();
		CHECK( took < 0.5, "removing the effect waited %.1f s for the file", took );
	}
	CHECK( !LoadShapeFile( WriteFile( "bad.png", "not a picture" ) ).error.empty(), "bad png accepted" );
	{
		// Slika: belo na črnem, dve okni, levo manjše in višje. Ime s šumniki.
		const ShapeField f = LoadShapeFile( WriteFile( "slika š.bmp", Bitmap( 1280, 512, 24, []( int x, int y ) {
			return ( x >= 100 && x < 300 && y >= 50 && y < 250 ) || ( x >= 600 && x < 1200 && y >= 100 && y < 500 ) ? 255 : 0;
		} ) ) );
		CHECK( f.panes == 2, "picture: %d panes %s", f.panes, f.error.c_str() );
		if( f.panes == 2 )
		{
			const int left = f.boxes[ 8 ] < f.boxes[ 16 ] ? 1 : 2;
			CHECK( std::abs( f.boxes[ left * 8 + 2 ] - 200.0f / 1280.0f * 1.25f ) < 0.003f && std::abs( f.boxes[ left * 8 + 3 ] - 100.0f / 512.0f ) < 0.003f, "picture pane size %.4f %.4f", f.boxes[ left * 8 + 2 ], f.boxes[ left * 8 + 3 ] );
			CHECK( f.boxes[ left * 8 + 1 ] > f.boxes[ ( 3 - left ) * 8 + 1 ], "picture is upside down" );
		}
	}
	CHECK( !LoadShapeFile( "/no/such/file.svg" ).error.empty(), "missing file accepted" );

	const ShapeField f = LoadShapeFile( fivePath );
	CHECK( f.panes == 5, "five windows gave %d", f.panes );
	if( f.panes == 5 )
		CHECK( std::fabs( f.boxes[ 24 ] - 1.25f ) < 2e-4f && std::fabs( f.boxes[ 25 ] - 0.5f ) < 2e-4f && std::fabs( f.boxes[ 26 ] - 0.3125f ) < 2e-4f && std::fabs( f.boxes[ 27 ] - 0.390625f ) < 2e-4f,
		       "centre window box %.5f %.5f %.5f %.5f", f.boxes[ 24 ], f.boxes[ 25 ], f.boxes[ 26 ], f.boxes[ 27 ] );

	// Ista okna iz datoteke in vgrajena: brez loma in odsevov (naključni nagib šip je po številki)
	const int W = 1280, H = 512;
	Host      host( W, H, 40 );
	auto      set  = [ & ]( unsigned i, float v ) { host.plugin->SetFloatParameter( i, v ); };
	auto      draw = [ & ] { for( int i = 0; i < 20; ++i ) host.Draw(); return host.Read(); };
	Bytes     px( size_t( W ) * H * 4, 255 );
	for( int y = 0; y < H; ++y )
		for( int x = 0; x < W; ++x )
			for( int k = 0; k < 3; ++k )
				px[ ( size_t( y ) * W + x ) * 4 + k ] = ( unsigned char )( 60 + 130 * ( ( x / 40 + y / 40 + k ) % 2 ) );
	host.Upload( px );
	set( PT_GLASS, 0 );
	set( PT_REFRACTION, 0 );
	set( PT_REFLECTIONS, 0 );
	set( PT_LAYOUT, 0 );
	const Bytes full = draw();
	set( PT_LAYOUT, 12 );
	CHECK( draw() == full, "without a file Shape File must look like Full Wall" );
	CHECK( host.Shape( fivePath ), "file did not load" );
	const Bytes fromFile = draw();
	set( PT_LAYOUT, 1 );
	const Bytes builtIn = draw();
	double      sum = 0;
	for( size_t i = 0; i < builtIn.size(); ++i )
		sum += double( builtIn[ i ] - fromFile[ i ] ) * ( builtIn[ i ] - fromFile[ i ] );
	const double psnr = 10 * std::log10( 255.0 * 255.0 / std::max( sum / builtIn.size(), 1e-9 ) );
	CHECK( psnr > 42, "windows from the file differ from the built-in ones: %.1f dB", psnr );

	// Shranjena nova različica se naloži sama; pokvarjena ali izginula pusti staro na steni
	set( PT_LAYOUT, 12 );
	draw();
	auto waitFor = [ & ]( int count ) { for( int i = 0; i < 300 && host.plugin->ShapePanes() != count; ++i ) { host.Draw(); std::this_thread::sleep_for( std::chrono::milliseconds( 10 ) ); } return host.plugin->ShapePanes() == count; };
	WriteFile( "pet oken č.svg", Svg( "<circle cx='900' cy='500' r='300'/><circle cx='1700' cy='500' r='300'/>" ) );
	CHECK( waitFor( 2 ), "changed file not reloaded" );
	WriteFile( "pet oken č.svg", "<svg" );
	std::this_thread::sleep_for( std::chrono::milliseconds( 1300 ) );
	draw();
	CHECK( host.plugin->ShapePanes() == 2, "a broken save removed the shape" );
	std::remove( fivePath.c_str() );
	std::this_thread::sleep_for( std::chrono::milliseconds( 1300 ) );
	draw();
	CHECK( host.plugin->ShapePanes() == 2, "a missing file removed the shape" );
	const int runs = host.plugin->GeometryRuns();
	draw();
	CHECK( host.plugin->GeometryRuns() == runs, "shape recomputed without a change" );

	// Črno ostane črno in rob teksture se ne prebere, z vsemi stekli in največjim lomom
	set( PT_REFRACTION, 200 );
	set( PT_REFLECTIONS, 100 );
	for( int glass = 0; glass < 10; ++glass )
	{
		set( PT_GLASS, glass );
		host.Upload( Fill( W, H, 0, 0, 0 ) );
		host.Draw();
		const Bytes a = host.Read();
		int         top = 0;
		for( size_t i = 0; i < a.size(); i += 4 )
			top = std::max( top, int( a[ i ] ) );
		host.Upload( Fill( W, H, 0, 200, 0 ) );
		host.Draw();
		const Bytes b = host.Read();
		int         bad = 0;
		for( size_t i = 0; i < b.size(); i += 4 )
			bad += b[ i ] > b[ i + 1 ] + 6 && b[ i + 2 ] > b[ i + 1 ] + 6;
		CHECK( top == 0 && bad == 0, "glass %d with a shape file: black %d, magenta %d", glass, top, bad );
	}
	CHECK( host.stateKept, "host GL state changed" );

	// Instanca, ki izgine med nalaganjem
	for( int i = 0; i < 5; ++i )
	{
		GlassPlugin p;
		p.SetTextParameter( PT_SHAPE_FILE, ( std::string( TEST_OUT_DIR ) + "/a.svg" ).c_str() );
	}
}

// Ura: sledi fazi takta, šteje BPM, če faze ni, in nikoli ne nadomešča zamujenega
static void TestClock()
{
	const double dt = 1.0 / 60.0;
	BeatClock    c;
	double       t = 0.0;
	auto         phase = []( double beats ) { return float( beats / 4.0 - std::floor( beats / 4.0 ) ); };
	for( int i = 0; i < 600; ++i, t += dt )
		c.Advance( dt, 128.0f, 0.0f );
	CHECK( c.PhaseMoves() == 0 && std::fabs( c.Beats() - 600 * dt * 128.0 / 60.0 ) < 1e-6, "free run %.3f", c.Beats() );
	// 20 minut z neenakomernimi sličicami in rahlo napačnim BPM: brez zamika proti gostitelju
	BeatClock d;
	double    host = 0.0, last = 0.0;
	bool      forward = true;
	for( int i = 0; i < 72000; ++i )
	{
		const double step = dt * ( i % 7 == 0 ? 1.9 : 0.85 );
		host += step * 127.8 / 60.0;
		d.Advance( step, 128.0f, phase( host ) );
		if( i > 1 )
			forward = forward && d.Beats() > last;
		last = d.Beats();
	}
	const double off = d.Beats() - host;
	CHECK( d.PhaseMoves() > 0 && std::fabs( off - 4.0 * std::round( off / 4.0 ) ) < 1e-3, "drift %.4f beats", off );
	CHECK( forward, "locked clock ran backwards" );
	const double before = d.Beats();
	d.Advance( dt, 128.0f, phase( host + 1.0 ) );// resync za eno dobo
	CHECK( std::fabs( d.Beats() - before - 1.0 ) < 1e-3, "resync moved %.3f", d.Beats() - before );
	const double held = d.Beats();
	for( int i = 0; i < 300; ++i )// faza se ustavi: ritem teče naprej po BPM, luč ne obstane
		d.Advance( dt, 128.0f, phase( host + 1.0 ) );
	CHECK( std::fabs( d.Beats() - held - 300 * dt * 128.0 / 60.0 ) < 1e-3, "clock stops with the phase: %.3f", d.Beats() - held );
	// Faza pride samo desetkrat na sekundo in z drugačnim tempom od napovedanega: gladko, nikoli nazaj
	for( float bpm : { 120.0f, 160.0f } )
	{
		BeatClock e;
		double    previous = 0.0, least = 1.0, most = 0.0;
		for( int i = 0; i < 1200; ++i )
		{
			e.Advance( dt, bpm, phase( ( i / 6 ) * 6 * dt * 119.0 / 60.0 ) );
			if( i > 12 )
			{
				least = std::min( least, e.Beats() - previous );
				most  = std::max( most, e.Beats() - previous );
			}
			previous = e.Beats();
		}
		CHECK( least >= 0.0 && most < 0.05, "slow phase updates at %.0f: steps %.4f to %.4f beats", double( bpm ), least, most );
		const double wrong = e.Beats() - 1199 * dt * 119.0 / 60.0;
		CHECK( std::fabs( wrong - 4.0 * std::round( wrong / 4.0 ) ) < 0.08, "slow phase updates at %.0f drift %.3f", double( bpm ), wrong );
	}
	d.Advance( dt, std::nanf( "" ), std::nanf( "" ) );
	d.Advance( dt, 0.0f, std::nanf( "" ) );
	CHECK( std::isfinite( d.Beats() ) && d.Bpm() == 128.0, "NaN tempo" );
}

static void TestPatterns()
{
	const PaneOrder      five = BuiltInOrder( 1, 2.5f );
	ChaseSettings        s;
	std::vector< float > l;
	auto lit = [ & ]( int pattern, double step ) {
		s.pattern = pattern;
		ChaseLevels( five, s, step, l );
		std::string out;
		for( float v : l )
			out += v > 0.99f ? '1' : ( v > 0.01f ? '+' : '0' );
		return out;
	};
	s.decay = 0.0;
	auto run = [ & ]( int pattern, int n ) { std::string o; for( int k = 0; k < n; ++k ) o += lit( pattern, k + 0.3 ) + " "; return o; };
	CHECK( run( CP_RUN, 6 ) == "10000 01000 00100 00010 00001 10000 ", "run %s", run( CP_RUN, 6 ).c_str() );
	CHECK( run( CP_PINGPONG, 9 ) == "10000 01000 00100 00010 00001 00010 00100 01000 10000 ", "pingpong %s", run( CP_PINGPONG, 9 ).c_str() );
	CHECK( run( CP_RINGS, 5 ) == "00100 01010 10001 01010 00100 ", "rings %s", run( CP_RINGS, 5 ).c_str() );
	CHECK( run( CP_CENTRE_OUT, 5 ) == "00100 01010 10001 00100 01010 ", "centre out %s", run( CP_CENTRE_OUT, 5 ).c_str() );
	CHECK( run( CP_ODD_EVEN, 3 ) == "10101 01010 10101 ", "odd even %s", run( CP_ODD_EVEN, 3 ).c_str() );
	CHECK( lit( CP_STROBE, 0.7 ) == "00000" && lit( CP_IMPACT, 1.1 ) == "00000", "strobe never dark" );
	s.reverse = true;
	CHECK( run( CP_RUN, 2 ) == "00001 00010 " && run( CP_CENTRE_OUT, 1 ) == "10001 ", "reverse" );
	s.reverse = false;
	// Vzorci po korakih nimajo praznega koraka: konec se takoj nadaljuje v začetek, koliko oken že je
	for( int columns = 1; columns <= 16; ++columns )
	{
		PaneOrder row;
		row.columns = columns;
		for( int i = 0; i < columns; ++i )
			row.rank.push_back( i );
		for( int p = CP_RUN; p <= CP_RANDOM; ++p )
			for( int k = 0; k < 40; ++k )
			{
				s.pattern = p;
				ChaseLevels( row, s, k + 0.3, l );
				CHECK( columns == 1 && p == CP_ODD_EVEN ? true : *std::max_element( l.begin(), l.end() ) > 0.99f, "pattern %d with %d windows is dark at step %d", p, columns, k );
			}
	}
	int count[ 5 ] = {}, same = 0, single = 0;
	std::string prev;
	for( int k = -50; k < 950; ++k )
	{
		const std::string now = lit( CP_RANDOM, k + 0.5 );
		same += now == prev;
		single += std::count( now.begin(), now.end(), '1' ) == 1;
		for( int i = 0; i < 5; ++i )
			count[ i ] += now[ i ] == '1';
		prev = now;
	}
	CHECK( same == 0 && single == 1000 && count[ 0 ] == 200 && count[ 4 ] == 200, "random: %d repeats, %d single", same, single );
	s.decay = 3.0;
	CHECK( lit( CP_RUN, 4.05 ) == "00+++", "tail %s", lit( CP_RUN, 4.05 ).c_str() );
	s.fadeIn = 1.0;
	s.decay  = 1.0;
	// Vsi vzorci in skrajne nastavitve: vedno med 0 in 1, brez skoka navzgor, ko je Fade In dolg
	for( int layout = 0; layout < 12; ++layout )
		for( int p = 0; p < CP_COUNT; ++p )
			for( double decay : { 0.0, 1.0, 4.0 } )
			{
				s.pattern = p;
				s.decay   = decay;
				bool                 ok = true;
				std::vector< float > old;
				for( double step = -9.0; step < 20.0; step += 0.01 )
				{
					ChaseLevels( BuiltInOrder( layout, 2.5f ), s, step, l );
					for( size_t i = 0; i < l.size(); ++i )
						ok = ok && l[ i ] >= 0.0f && l[ i ] <= 1.0f && ( old.empty() || l[ i ] - old[ i ] < 0.04f );
					old = l;
				}
				CHECK( ok, "levels jump: layout %d pattern %d decay %.0f", layout, p, decay );
			}
	const PaneOrder grid = ShapeOrder( { 0, 0, 0, 0, 0, 0, 0, 0, 1.0f, .2f, .1f, .1f, 0, 0, 0, 0, .5f, .5f, .1f, .1f, 0, 0, 0, 0, 1.01f, .8f, .1f, .1f, 0, 0, 0, 0 }, 3 );
	CHECK( grid.columns == 2 && grid.rank[ 1 ] == 1 && grid.rank[ 2 ] == 0 && grid.rank[ 3 ] == 1 && grid.rank[ 0 ] == -1, "columns of a shape file" );
}

// Skozi pravi plugin: luč zadene prava okna, steklo se ne računa znova, črna ostane črna
static void TestChase()
{
	const int W = 1280, H = 512;
	Host      host( W, H, 40 );
	auto      set = [ & ]( unsigned i, float v ) { host.plugin->SetFloatParameter( i, v ); };
	host.step     = 0.0;// takt poganja samo faza, čas za gumb premikamo ročno
	auto      at = [ & ]( double b ) { host.plugin->SetBeatInfo( 120.0f, float( b / 4.0 - std::floor( b / 4.0 ) ) ); host.Draw(); return host.Read(); };
	auto      worst = []( const Bytes& a, const Bytes& b ) { int m = 0; for( size_t i = 0; i < a.size(); ++i ) m = std::max( m, std::abs( a[ i ] - b[ i ] ) ); return m; };
	host.Upload( Fill( W, H, 150, 120, 90 ) );
	set( PT_DRIFT, 0 );// luč v sobi miruje
	set( PT_DECAY, 0 );
	set( PT_FLASH, 0 );
	at( 0.1 );
	at( 0.2 );

	// Vse prižgano = enako kot izklopljeno. Ujame vsako šipo, ki je tabela na CPU ne pozna.
	WriteFile( "chase.svg", Svg( "<circle cx='400' cy='300' r='200'/><rect x='800' y='100' width='300' height='300'/><rect x='800' y='600' width='300' height='300'/><circle cx='1900' cy='500' r='300'/>" ) );
	CHECK( host.Shape( std::string( TEST_OUT_DIR ) + "/chase.svg" ), "chase.svg not loaded" );
	for( int layout = 0; layout <= 12; ++layout )
	{
		set( PT_LAYOUT, layout );
		set( PT_CHASE, CP_OFF );
		for( int i = 0; i < 18; ++i )
			at( 4.05 );
		const Bytes off = at( 4.05 );
		set( PT_CHASE, CP_STROBE );
		const int runs = host.plugin->GeometryRuns();
		const Bytes on = at( 4.05 );
		CHECK( worst( off, on ) == 0, "layout %d: a pane is missing from the chase table (%d)", layout, worst( off, on ) );
		const Bytes dark = at( 4.8 );
		long        lit  = 0;
		for( size_t i = 0; i < dark.size(); i += 4 )
			lit += dark[ i ] > 3;
		CHECK( layout == 10 ? lit > 0 : lit == 0, "layout %d: %ld pixels stay lit when all windows are off", layout, lit );
		CHECK( host.plugin->GeometryRuns() == runs, "chase recomputes the glass (layout %d)", layout );
	}

	// Vzorec, izbran sredi takta, začne pri prvem oknu; na koraku k po tem sveti natanko okno k
	set( PT_LAYOUT, 1 );
	set( PT_CHASE, CP_OFF );
	at( 41.9 );
	set( PT_CHASE, CP_RUN );
	const int centre[ 5 ] = { 120, 320, 640, 960, 1160 };
	for( int k = 0; k < 12; ++k )
	{
		const Bytes a = at( 42.0 + k + 0.1 );
		at( 42.0 + k + 0.6 );
		std::string lit;
		for( int c : centre )
			lit += a[ ( H / 2 * W + c ) * 4 ] > 60 ? '1' : '0';
		CHECK( lit == std::string( "00000" ).replace( k % 5, 1, "1" ), "beat %d lights %s", k, lit.c_str() );
	}
	// Številke šip v shaderju in tabela na CPU: težišče svetlobe gre pri vsaki postavitvi od leve proti
	// desni, pri Portalu (obroči) pa se osvetljena površina manjša
	double from = 56.0;
	for( int layout = 1; layout < 12; ++layout )
	{
		const int            n = BuiltInOrder( layout, float( W ) / H ).columns;
		std::vector< Bytes > frame;
		set( PT_LAYOUT, layout );
		set( PT_CHASE, CP_OFF );
		for( int i = 0; i < 18; ++i )
			at( from );
		set( PT_CHASE, CP_RUN );
		for( int k = 0; k < n; ++k )
		{
			frame.push_back( at( from + k + 0.1 ) );
			at( from + k + 0.6 );
		}
		double last  = -1.0;
		bool   order = true;
		for( int k = 0; k < n; ++k )
		{
			double x = 0.0, count = 0.0;
			for( size_t i = 0; i < frame[ 0 ].size(); i += 4 )
			{
				int least = 255;// kar sveti ves čas (odprtina pri Open Centre), ne šteje
				for( const Bytes& f : frame )
					least = std::min( least, int( f[ i ] ) );
				if( frame[ k ][ i ] > least + 30 )
				{
					x += double( i / 4 % W );
					++count;
				}
			}
			const double now = layout == 7 ? 1e9 - count : x / std::max( count, 1.0 );
			order            = order && count > 100 && now > last;
			last             = now;
		}
		CHECK( order, "layout %d: panes light up in the wrong order", layout );
		from += 4.0 * std::ceil( n / 4.0 );
	}

	// Strobe utripa natanko tako hitro, kot piše na plošči, pri 60 in 75 sličicah na sekundo in vsakem
	// Decay do 100; med bliski stena potemni
	set( PT_LAYOUT, 0 );
	set( PT_CHASE, CP_STROBE );
	const double lengths[] = { 4.0, 2.0, 1.0, 0.5, 0.25, 0.125 };
	for( double fps : { 60.0, 75.0 } )
		for( int decay : { 0, 50, 100 } )
			for( int step = 0; step < 6; ++step )
			{
				set( PT_STEP, step );
				set( PT_DECAY, decay );
				at( from );
				int  flashes = 0;
				bool up = false;
				for( int i = 0; i < int( fps * 4.0 ); ++i )// 4 sekunde = 8 dob
				{
					const int now = at( from + 0.0001 + i * 2.0 / fps )[ ( H / 2 * W + 640 ) * 4 ];
					if( !up && now > 100 )
					{
						up = true;
						++flashes;
					}
					if( up && now < 45 )
						up = false;
				}
				CHECK( flashes == int( 8.0 / lengths[ step ] ), "strobe %.3f beat, decay %d, %.0f fps: %d flashes in 8 beats", lengths[ step ], decay, fps, flashes );
			}
	set( PT_STEP, 2 );
	set( PT_DECAY, 0 );

	// Pri 25 in 30 sličicah na sekundo noben blisk ne pade med dve sličici
	for( double fps : { 25.0, 30.0 } )
		for( int step : { 2, 3, 4 } )
		{
			set( PT_STEP, step );
			set( PT_DECAY, 0 );
			host.step = 1.0 / fps;
			for( int i = 0; i < 90; ++i )
				at( from + i * 2.0 / fps );
			int  flashes = 0;
			bool up      = true;
			at( from + 0.99 );
			for( int i = 0; i < int( fps * 4.0 ); ++i )
			{
				const int now = at( from + 0.0137 + i * 2.0 / fps )[ ( H / 2 * W + 640 ) * 4 ];
				flashes += !up && now > 100;
				up = now > 100;
			}
			host.step = 0.0;
			CHECK( std::abs( flashes - int( 8.0 / lengths[ step ] ) ) <= 1, "strobe %.3f beat at %.0f fps: %d flashes in 8 beats", lengths[ step ], fps, flashes );
		}
	// 1/8 dobe pri 30 sličicah: na korak prideta slabi dve, vsak blisk mora vseeno priti na eno od njiju
	{
		set( PT_STEP, 5 );
		host.step = 1.0 / 30.0;
		for( int i = 0; i < 90; ++i )
			at( from + i / 15.0 );
		std::vector< bool > seen( 64, false );
		for( int i = 0; i < 119; ++i )
		{
			const double b = 0.0137 + i / 15.0;
			if( at( from + b )[ ( H / 2 * W + 640 ) * 4 ] > 100 )
				seen[ static_cast< size_t >( b * 8.0 ) ] = true;
		}
		host.step        = 0.0;
		const long shown = std::count( seen.begin(), seen.end(), true );
		CHECK( shown >= 63, "1/8 beat at 30 fps shows %ld of 64 flashes", shown );
	}
	set( PT_STEP, 2 );
	host.now += 1.0;
	at( from + 0.5 );

	// Sweep: pas nikoli ne zapusti stene
	set( PT_LAYOUT, 0 );
	set( PT_CHASE, CP_SWEEP );
	int weakest = 255;
	for( int i = 0; i < 40; ++i )
	{
		const Bytes a   = at( from + i * 0.1 );
		int         top = 0;
		for( size_t x = 0; x < size_t( W ); ++x )
			top = std::max( top, int( a[ ( H / 2 * W + x ) * 4 ] ) );
		weakest = std::min( weakest, top );
	}
	CHECK( weakest > 100, "sweep leaves the wall: %d", weakest );

	set( PT_LAYOUT, 1 );
	set( PT_CHASE, CP_OFF );
	set( PT_FLASH, 100 );
	for( int i = 0; i < 18; ++i )// da se steklo do konca izostri
		at( 60.0 );
	const Bytes calm = at( 60.0 );

	// Off Level: 100 = ugasnjeno okno je črno, 0 = video ostane in se vidi samo Flash Light, vmes delno
	{
		set( PT_CHASE, CP_RUN );// na dobi 60 začne pri prvem oknu, sredinsko (640) je ugasnjeno
		auto middle = [ & ]( const Bytes& a ) { return int( a[ ( H / 2 * W + 640 ) * 4 ] ); };
		auto first  = [ & ]( const Bytes& a ) { return int( a[ ( H / 2 * W + 120 ) * 4 ] ); };
		at( 60.0 );
		CHECK( middle( at( 60.05 ) ) < 4, "off level 100 is not dark: %d", middle( at( 60.05 ) ) );
		set( PT_OFF_LEVEL, 50 );
		const int half = middle( at( 60.05 ) );
		CHECK( half > 20 && half < middle( calm ) - 20, "off level 50 gives %d of %d", half, middle( calm ) );
		set( PT_OFF_LEVEL, 0 );
		const Bytes a = at( 60.05 );
		CHECK( std::abs( middle( a ) - middle( calm ) ) <= 1 && first( a ) > first( calm ) + 20, "off level 0: unlit %d of %d, lit %d of %d", middle( a ), middle( calm ), first( a ), first( calm ) );
		set( PT_FLASH, 0 );
		CHECK( worst( calm, at( 60.05 ) ) <= 1, "off level 0 without flash light changes the picture" );
		set( PT_FLASH, 100 );
		set( PT_OFF_LEVEL, 100 );
	}

	// Chase Amount 0 = brez učinka; črn video ostane črn pri vseh vzorcih
	set( PT_WAVE_SIZE, 30 );
	for( int p = 1; p < CP_COUNT; ++p )
	{
		set( PT_CHASE, p );
		set( PT_AMOUNT, 0 );
		CHECK( worst( calm, at( 70.0 + p * 0.37 ) ) <= 1, "amount 0 changes the picture (pattern %d)", p );
		set( PT_AMOUNT, 100 );
		host.Upload( Fill( W, H, 0, 0, 0 ) );
		const Bytes a = at( 70.1 + p * 0.37 );
		int         top = 0;
		for( size_t i = 0; i < a.size(); i += 4 )
			top = std::max( top, int( a[ i ] ) );
		CHECK( top == 0, "black lights up (pattern %d): %d", p, top );
		host.Upload( Fill( W, H, 150, 120, 90 ) );
	}
	CHECK( host.stateKept, "host GL state changed" );

	// Širina in višina: Five Windows pri 120 / 128 ima enake razmike in okna čez celo višino
	set( PT_CHASE, CP_OFF );
	set( PT_GLASS, 0 );
	set( PT_EDGES, 0 );
	set( PT_REFLECTIONS, 0 );
	set( PT_WIDTH, 120 );
	set( PT_HEIGHT, 128 );
	for( int i = 0; i < 18; ++i )
		at( 90.0 );
	const Bytes        w = at( 90.0 );
	std::vector< int > edges;
	for( int x = 1; x < W; ++x )
		if( ( w[ ( H / 2 * W + x ) * 4 ] > 50 ) != ( w[ ( H / 2 * W + x - 1 ) * 4 ] > 50 ) )
			edges.push_back( x );
	CHECK( edges.size() == 10, "%zu window edges", edges.size() );
	if( edges.size() == 10 )
	{
		int lo = edges[ 0 ], hi = edges[ 0 ];
		for( int i = 1; i < 9; i += 2 )
		{
			lo = std::min( lo, edges[ i + 1 ] - edges[ i ] );
			hi = std::max( hi, edges[ i + 1 ] - edges[ i ] );
		}
		CHECK( hi - lo <= 1 && std::abs( lo - 53 ) <= 1 && std::abs( edges[ 5 ] - edges[ 4 ] - 384 ) <= 1, "gaps %d to %d px, centre window %d px", lo, hi, edges[ 5 ] - edges[ 4 ] );
	}
	CHECK( w[ ( 2 * W + 640 ) * 4 ] > 50 && w[ ( ( H - 3 ) * W + 640 ) * 4 ] > 50, "windows do not reach the full height" );
	// Skrajne velikosti: nobena postavitev ne sme pustiti prazne slike ali brati roba teksture
	for( int layout = 0; layout < 12; ++layout )
		for( float size : { 40.0f, 160.0f } )
		{
			set( PT_LAYOUT, layout );
			set( PT_WIDTH, size );
			set( PT_HEIGHT, size );
			const Bytes a   = at( 91.0 );
			long        lit = 0;
			for( size_t i = 0; i < a.size(); i += 4 )
				lit += a[ i ] > 50;
			CHECK( lit > long( W ) * H / 16, "layout %d size %.0f: %ld lit", layout, size, lit );
		}
	// Kjer velikost oken nič ne naredi, drsnik tudi ničesar ne računa
	for( int layout : { 0, 7, 8, 12 } )
	{
		set( PT_LAYOUT, layout );
		for( int i = 0; i < 18; ++i )
			at( 91.0 );
		const int runs = host.plugin->GeometryRuns();
		set( PT_WIDTH, 77 );
		set( PT_HEIGHT, 88 );
		at( 91.0 );
		CHECK( host.plugin->GeometryRuns() == runs, "layout %d redrawn by a slider without effect", layout );
		set( PT_WIDTH, 100 );
	}

	// Drsnika sta vidna natanko tam, kjer spremenita sliko. Lom premaknemo, da se oblika res izriše znova.
	set( PT_REFRACTION, 0 );
	for( int layout = 0; layout <= 12; ++layout )
		for( unsigned slider : { PT_WIDTH, PT_HEIGHT } )
		{
			set( PT_LAYOUT, layout );
			set( PT_WIDTH, 100 );
			set( PT_HEIGHT, 100 );
			set( PT_REFRACTION, 1 );
			at( 92.0 );
			set( PT_REFRACTION, 0 );
			const Bytes a = at( 92.0 );
			set( slider, 80 );
			set( PT_REFRACTION, 1 );
			at( 92.0 );
			set( PT_REFRACTION, 0 );
			CHECK( ( worst( a, at( 92.0 ) ) > 20 ) == bool( host.plugin->GetParamVisibility( slider ) ), "layout %d: slider %u shown and picture do not agree", layout, slider );
		}
	set( PT_REFRACTION, 100 );
	set( PT_WIDTH, 100 );
	set( PT_HEIGHT, 100 );

	// Zelo široke stene: vsaka šipa je v tabeli, tudi zadnja rezina ob robu
	for( int w : { 1536, 2048, 4096 } )
	{
		Host wide( w, 256, 0 );
		wide.step = 0.0;
		wide.Upload( Fill( w, 256, 150, 120, 90 ) );
		wide.plugin->SetFloatParameter( PT_DECAY, 0 );
		wide.plugin->SetFloatParameter( PT_FLASH, 0 );
		for( int layout : { 8, 9 } )
		{
			wide.plugin->SetFloatParameter( PT_LAYOUT, layout );
			wide.plugin->SetFloatParameter( PT_CHASE, CP_OFF );
			for( int i = 0; i < 18; ++i )
				wide.Draw();
			const Bytes off = wide.Read();
			wide.plugin->SetFloatParameter( PT_CHASE, CP_STROBE );
			wide.Draw();
			CHECK( worst( off, wide.Read() ) == 0, "%d px wide, layout %d: a pane stays dark", w, layout );
		}
	}
}

// Plošča kaže samo, kar pri trenutni izbiri kaj naredi
static void TestPanel()
{
	GlassPlugin p;
	auto        shown = [ & ] { std::string s; for( unsigned i = 0; i < PT_COUNT; ++i ) s += p.GetParamVisibility( i ) ? '1' : '0'; return s; };
	CHECK( p.GetNumParams() == PT_COUNT, "parameter count" );
	CHECK( shown() == "11011111101111" "100000000", "default panel %s", shown().c_str() );
	p.SetFloatParameter( PT_CHASE, CP_RUN );
	CHECK( shown() == "11011111101111" "111101111", "run %s", shown().c_str() );
	p.SetFloatParameter( PT_CHASE, CP_STROBE );
	CHECK( shown() == "11011111101111" "111100111", "strobe %s", shown().c_str() );
	p.SetFloatParameter( PT_CHASE, CP_RIPPLE );
	p.SetFloatParameter( PT_LAYOUT, 12 );
	CHECK( shown() == "11100111101111" "111111111", "shape file and ripple %s", shown().c_str() );
	p.SetFloatParameter( PT_CHASE, CP_OFF );
	p.SetFloatParameter( PT_LAYOUT, 7 );
	CHECK( shown() == "11000111101111" "100000000", "portal %s", shown().c_str() );
	p.SetFloatParameter( PT_GLASS, 1 );
	CHECK( shown() == "11000111111111" "100000000", "prism %s", shown().c_str() );
	p.SetFloatParameter( PT_GLASS, 2 );
	for( unsigned i = 0; i < PT_COUNT; ++i )
		CHECK( p.GetParamGroup( i ) == ( i >= PT_CHASE ? "Chase / Strobe" : "" ), "group of %u", i );
	// Imena so v shranjenih kompozicijah: ne spreminjaj jih
	const char* const names[ PT_COUNT ] = { "Glass", "Layout", "Shape File", "Window Width", "Window Height", "Between Panes", "Refraction", "Pattern Size", "Frost", "Rainbow",
	                                        "Edges", "Reflections", "Light Drift", "Darken", "Chase", "Chase Step", "Chase Fade In", "Chase Decay", "Wave Size", "Chase Reverse",
	                                        "Chase Amount", "Off Level", "Flash Light" };
	const float       defaults[ PT_COUNT ] = { 2, 1, 0, 100, 100, 0, 100, 100, 0, 100, 100, 100, 25, 0, 0, 2, 0, 100, 100, 0, 100, 100, 30 };
	const float       lows[ PT_COUNT ] = { 0, 0, 0, 40, 40, 0, 0, 50, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 25, 0, 0, 0, 0 };
	const float       highs[ PT_COUNT ] = { 0, 0, 0, 160, 160, 0, 200, 200, 100, 200, 200, 200, 100, 100, 0, 0, 100, 400, 300, 0, 100, 100, 200 };
	auto              choices = [ & ]( unsigned i ) { std::string all; for( unsigned k = 0; k < p.GetNumParamElements( i ); ++k ) all += std::string( p.GetParamElementName( i, k ) ) + "|"; return all; };
	CHECK( choices( PT_GLASS ) == "Clear|Prism|Wide Ribs|Fine Ribs|Cross Ribs|Water|Glass Block|Soft Frost|Heavy Frost|Smoked|", "glass choices" );
	CHECK( choices( PT_LAYOUT ) == "Full Wall|Five Windows|Eight Slabs|Overlap|Lamellas|Slanted|Lens|Portal|Shards|Long Strips|Open Centre|Five Arches|Shape File|", "layout choices" );
	CHECK( choices( PT_BETWEEN ) == "Black|Dim Video|Video|Transparent|", "between choices" );
	CHECK( choices( PT_CHASE ) == "Off|Run|Ping-Pong|Rings|Centre Out|Odd / Even|Random|Strobe|Impact|Wave|Wave Out|Twinkle|Breathe|Sweep|Flow|Ripple|", "chase choices" );
	CHECK( choices( PT_STEP ) == "4 Beats|2 Beats|1 Beat|1/2 Beat|1/4 Beat|1/8 Beat|", "step choices" );
	for( unsigned i = 0; i < PT_COUNT; ++i )
	{
		if( highs[ i ] > 0.0f )
			CHECK( p.GetParamRange( i ).min == lows[ i ] && p.GetParamRange( i ).max == highs[ i ], "range of %s", names[ i ] );
		CHECK( !std::strcmp( p.GetParamName( i ), names[ i ] ), "parameter %u is %s", i, p.GetParamName( i ) );
		if( i != PT_SHAPE_FILE )
		{
			const FFMixed declared = p.GetParamDefault( i );
			float         number   = 0.0f;
			std::memcpy( &number, &declared.UIntValue, sizeof( number ) );
			CHECK( p.GetFloatParameter( i ) == ( i == PT_LAYOUT ? 7.0f : defaults[ i ] ) && number == defaults[ i ], "default of %s: %.1f", names[ i ], double( number ) );
		}
	}
}

// Kar lahko gostitelj pusti za sabo, ne sme ne pokvariti slike ne sesuti nalaganja oblike
static void TestHost()
{
	const int   W = 640, H = 256;
	const Bytes video = Fill( W, H, 150, 120, 90 );
	WriteFile( "host.svg", Svg( "<circle cx='900' cy='500' r='300'/><rect x='1500' y='200' width='600' height='600'/>" ) );
	auto picture = [ & ]( int dirty ) {
		Host host( W, H, 0 );
		host.Upload( video );
		GLuint buffer = 0, sampler = 0;
		glGenBuffers( 1, &buffer );
		glBindBuffer( GL_PIXEL_UNPACK_BUFFER, buffer );
		glBufferData( GL_PIXEL_UNPACK_BUFFER, 64, nullptr, GL_STREAM_DRAW );
		glBindBuffer( GL_PIXEL_UNPACK_BUFFER, 0 );
		glGenSamplers( 1, &sampler );
		glSamplerParameteri( sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
		switch( dirty )
		{
		case 1: glColorMask( GL_FALSE, GL_TRUE, GL_FALSE, GL_FALSE ); break;
		case 2: glEnable( GL_CULL_FACE ); break;
		case 3: glPolygonMode( GL_FRONT_AND_BACK, GL_LINE ); break;
		case 4: glPixelStorei( GL_UNPACK_ROW_LENGTH, 7680 ); break;
		case 5: glPixelStorei( GL_UNPACK_SKIP_PIXELS, 4000 ); break;
		case 6: glBindBuffer( GL_PIXEL_UNPACK_BUFFER, buffer ); break;
		case 7:
			for( int i = 0; i < 7; ++i )
				glBindSampler( i, sampler );
			break;
		}
		host.plugin->SetFloatParameter( PT_LAYOUT, 12 );
		host.plugin->SetFloatParameter( PT_FROST, 40 );
		host.plugin->SetFloatParameter( PT_DRIFT, 0 );
		host.plugin->SetFloatParameter( PT_CHASE, CP_ODD_EVEN );
		host.step = 0.0;
		CHECK( host.Shape( std::string( TEST_OUT_DIR ) + "/host.svg" ), "shape not loaded with dirty state %d", dirty );
		for( int i = 0; i < 20; ++i )
			CHECK( host.Draw(), "draw with dirty state %d", dirty );
		CHECK( host.stateKept, "state after drawing with dirty state %d", dirty );
		GLint kept[ 7 ] = {}, mode[ 2 ] = {};
		GLboolean mask[ 4 ];
		glGetBooleanv( GL_COLOR_WRITEMASK, mask );
		glGetIntegerv( GL_POLYGON_MODE, mode );
		glGetIntegerv( GL_UNPACK_ROW_LENGTH, &kept[ 0 ] );
		glGetIntegerv( GL_UNPACK_SKIP_PIXELS, &kept[ 1 ] );
		glGetIntegerv( GL_PIXEL_UNPACK_BUFFER_BINDING, &kept[ 2 ] );
		glGetIntegerv( GL_SAMPLER_BINDING, &kept[ 3 ] );
		CHECK( ( mask[ 0 ] == GL_FALSE ) == ( dirty == 1 ) && bool( glIsEnabled( GL_CULL_FACE ) ) == ( dirty == 2 ) && ( mode[ 0 ] == GL_LINE ) == ( dirty == 3 ) &&
		           ( kept[ 0 ] != 0 ) == ( dirty == 4 ) && ( kept[ 1 ] != 0 ) == ( dirty == 5 ) && ( kept[ 2 ] != 0 ) == ( dirty == 6 ) && ( kept[ 3 ] != 0 ) == ( dirty == 7 ),
		       "dirty state %d not given back", dirty );
		glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
		glDisable( GL_CULL_FACE );
		glPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
		glPixelStorei( GL_UNPACK_ROW_LENGTH, 0 );
		glPixelStorei( GL_UNPACK_SKIP_PIXELS, 0 );
		glBindBuffer( GL_PIXEL_UNPACK_BUFFER, 0 );
		for( int i = 0; i < 7; ++i )
			glBindSampler( i, 0 );
		glDeleteBuffers( 1, &buffer );
		glDeleteSamplers( 1, &sampler );
		return host.Read();
	};
	const Bytes clean = picture( 0 );
	for( int dirty = 1; dirty <= 7; ++dirty )
		CHECK( picture( dirty ) == clean, "host state %d changes the picture", dirty );

	// Ponoven InitGL: ista oblika že v prvi sličici, nič celozaslonskega vmes
	{
		Host host( W, H, 0 );
		host.Upload( video );
		host.step = 0.0;
		host.plugin->SetFloatParameter( PT_DRIFT, 0 );
		host.plugin->SetFloatParameter( PT_LAYOUT, 12 );
		host.Shape( std::string( TEST_OUT_DIR ) + "/host.svg" );
		for( int i = 0; i < 20; ++i )
			host.Draw();
		const Bytes        before = host.Read();
		FFGLViewportStruct vp     = { 0, 0, FFUInt32( W ), FFUInt32( H ) };
		host.plugin->DeInitGL();
		CHECK( host.plugin->InitGL( &vp ) == FF_SUCCESS, "second InitGL" );
		host.Draw();
		const Bytes first = host.Read();
		long        lit = 0, was = 0;
		for( size_t i = 0; i < first.size(); i += 4 )
		{
			lit += first[ i ] > 20;
			was += before[ i ] > 20;
		}
		CHECK( std::labs( lit - was ) < 600, "first frame after a new InitGL: %ld lit pixels, before %ld", lit, was );
		for( int i = 0; i < 20; ++i )
			host.Draw();
		CHECK( host.Read() == before, "picture differs after a new InitGL" );

		// Ni pomnilnika (tu: slika, večja od dovoljene): video teče naprej brez stekla, potem se steklo vrne
		glBindFramebuffer( GL_FRAMEBUFFER, host.fbo );
		glClearColor( 0, 0, 0, 0 );
		glClear( GL_COLOR_BUFFER_BIT );
		FFGLTextureStruct   huge = { 40000, FFUInt32( H ), 40000, FFUInt32( H ), host.in };
		FFGLTextureStruct*  list = &huge;
		ProcessOpenGLStruct gl   = { 1, &list, host.fbo };
		CHECK( host.plugin->ProcessOpenGL( &gl ) == FF_SUCCESS && glGetError() == GL_NO_ERROR, "a size without memory must not fail" );
		CHECK( host.Read()[ ( H / 2 * W ) * 4 ] > 100, "no video without glass" );
		for( int i = 0; i < 20; ++i )
			host.Draw();
		CHECK( host.Read() == before, "glass does not come back" );
	}

	// Majhne datoteke, ki bi porabile gigabajte ali ure: krivulje, slogi krat razredi, ogromna slika
	{
		const auto many = []( const char* part, int count ) {
			std::string all;
			for( int i = 0; i < count; ++i )
				all += part;
			return all;
		};
		std::string styles = "<style>";
		for( int i = 0; i < 60000; ++i )
			styles += ".a" + std::to_string( i ) + "{fill:#fff}";
		WriteFile( "bomb_curves.svg", Svg( "<path d='M0 0" + many( "C99999 99999 -99999 99999 9 1C99999 99999 -99999 99999 1 9", 5000 ) + "Z'/>" ) );
		WriteFile( "bomb_points.svg", Svg( "<path d='M0 0h" + many( "1 ", 9000000 ) + "'/>" ) );
		WriteFile( "bomb_styles.svg", Svg( styles + "</style><path class='" + many( "z ", 2000000 ) + "' d='M0 0h9v9z'/>" ) );
		WriteFile( "bomb_stops.svg", Svg( "<linearGradient id='g'>" + many( "<stop offset='1'/>", 10000 ) + "</linearGradient>" + many( "<path fill='url(#g)' d='M0 0h9v9z'/>", 5000 ) ) );
		WriteFile( "bomb_rules.svg", Svg( "<style>" + many( ".a{}", 6000000 ) + "</style><path d='M0 0h9v9z'/>" ) );
		for( const char* name : { "bomb_curves.svg", "bomb_points.svg", "bomb_stops.svg", "bomb_rules.svg" } )
			CHECK( LoadShapeFile( std::string( TEST_OUT_DIR ) + "/" + name ).error == "the SVG is too complex", "%s was not refused", name );

		// Branje te datoteke traja minute: odstranitev efekta ga mora ustaviti
		std::atomic< bool > stop( false );
		std::thread         other( [ &stop ] {
            std::this_thread::sleep_for( std::chrono::milliseconds( 300 ) );
            stop = true;
        } );
		const auto   t0    = std::chrono::steady_clock::now();
		const auto   field = LoadShapeFile( std::string( TEST_OUT_DIR ) + "/bomb_styles.svg", &stop );
		const double took  = std::chrono::duration< double >( std::chrono::steady_clock::now() - t0 ).count();
		other.join();
		CHECK( !field.error.empty() && took < 3.0, "parsing did not stop: %.1f s", took );

		// Črna slika z 10100 x 10000 točkami, en bit na točko: zavrnjena že po velikosti
		WriteFile( "bomb.bmp", Bitmap( 10100, 10000, 1, []( int, int ) { return 0; } ) );
		CHECK( LoadShapeFile( std::string( TEST_OUT_DIR ) + "/bomb.bmp" ).error.find( "megapixels" ) != std::string::npos, "a huge picture was not refused" );
		for( const char* name : { "bomb_curves.svg", "bomb_points.svg", "bomb_stops.svg", "bomb_rules.svg", "bomb_styles.svg", "bomb.bmp" } )
			std::remove( ( std::string( TEST_OUT_DIR ) + "/" + name ).c_str() );
	}

#ifndef _WIN32
	// Datoteka na disku, ki ne odgovarja (cev brez pisca): odstranitev efekta ne sme čakati nanjo
	{
		const std::string pipe = std::string( TEST_OUT_DIR ) + "/pipe.svg";
		std::remove( pipe.c_str() );
		mkfifo( pipe.c_str(), 0600 );
		std::unique_ptr< GlassPlugin > p( new GlassPlugin() );
		p->SetTextParameter( PT_SHAPE_FILE, pipe.c_str() );
		std::this_thread::sleep_for( std::chrono::milliseconds( 200 ) );
		const auto t0 = std::chrono::steady_clock::now();
		p.reset();
		const double took = std::chrono::duration< double >( std::chrono::steady_clock::now() - t0 ).count();
		CHECK( took < 0.2, "removing the effect waited %.2f s for a dead disk", took );
		const int end = open( pipe.c_str(), O_WRONLY | O_NONBLOCK );// spusti nit
		if( end >= 0 )
			close( end );
		std::this_thread::sleep_for( std::chrono::milliseconds( 100 ) );
		std::remove( pipe.c_str() );
	}
#endif
}

static int Test()
{
	TestPanel();
	TestClock();
	TestPatterns();
	TestChase();
	TestShapes();
	TestHost();
	const int W = 640, H = 256;
	Host      host( W, H, 40 );
	auto      set = [ & ]( unsigned i, float v ) { host.plugin->SetFloatParameter( i, v ); };

	// Parametri: privzeto, meje, NaN
	CHECK( host.plugin->GetFloatParameter( PT_REFRACTION ) == 100.0f, "refraction default" );
	set( PT_REFRACTION, NAN );
	CHECK( host.plugin->GetFloatParameter( PT_REFRACTION ) == 100.0f, "NaN keeps old" );
	set( PT_REFRACTION, 900 );
	CHECK( host.plugin->GetFloatParameter( PT_REFRACTION ) == 200.0f, "clamped" );
	CHECK( host.plugin->SetFloatParameter( 99, 1 ) == FF_SUCCESS, "unknown index" );

	// Vsaka kombinacija stekla in postavitve, pri največjem lomu:
	//   črn video ostane črn; zelen video ne dobi magente s praznega roba teksture; nekaj se vidi
	const Bytes black = Fill( W, H, 0, 0, 0 ), green = Fill( W, H, 0, 200, 0 );
	for( int glass = 0; glass < 10; ++glass )
		for( int layout = 0; layout < 12; ++layout )
		{
			set( PT_GLASS, glass );
			set( PT_LAYOUT, layout );
			host.Upload( black );
			CHECK( host.Draw(), "draw %d %d", glass, layout );
			const Bytes a = host.Read();
			int         top = 0;
			for( size_t i = 0; i < a.size(); i += 4 )
				top = std::max( top, int( std::max( a[ i ], std::max( a[ i + 1 ], a[ i + 2 ] ) ) ) );
			CHECK( top == 0, "black in, %d out (glass %d layout %d)", top, glass, layout );
			host.Upload( green );
			host.Draw();
			const Bytes b   = host.Read();
			long        lit = 0;
			int         bad = 0;
			for( size_t i = 0; i < b.size(); i += 4 )
			{
				lit += b[ i + 1 ] > 40;
				bad += b[ i ] > b[ i + 1 ] + 6 && b[ i + 2 ] > b[ i + 1 ] + 6;
				if( b[ i + 3 ] != 255 )
					++bad;
			}
			CHECK( bad == 0, "%d magenta or transparent pixels (glass %d layout %d)", bad, glass, layout );
			CHECK( lit > long( W ) * H / 4, "only %ld lit (glass %d layout %d)", lit, glass, layout );
		}

	// Brez loma, odseva in robov je odprtina (Open Centre) natanko vhodna slika
	Bytes ramp( size_t( W ) * H * 4, 255 );
	for( int y = 0; y < H; ++y )
		for( int x = 0; x < W; ++x )
		{
			ramp[ ( y * W + x ) * 4 ]     = ( unsigned char )( x * 255 / W );
			ramp[ ( y * W + x ) * 4 + 1 ] = ( unsigned char )( y );
			ramp[ ( y * W + x ) * 4 + 2 ] = 90;
		}
	host.Upload( ramp );
	set( PT_LAYOUT, 10 );
	host.Draw();
	Bytes c     = host.Read();
	int   worst = 0;
	for( int y = 20; y < H - 20; ++y )
		for( int x = W / 2 - 60; x < W / 2 + 60; ++x )
			for( int k = 0; k < 3; ++k )
				worst = std::max( worst, std::abs( c[ ( y * W + x ) * 4 + k ] - ramp[ ( y * W + x ) * 4 + k ] ) );
	CHECK( worst <= 2, "open centre differs by %d", worst );

	// Transparent: med okni alfa 0, v oknu 255, barva nikoli večja od alfe
	set( PT_GLASS, 0 );
	set( PT_LAYOUT, 1 );
	set( PT_BETWEEN, 3 );
	host.Draw();
	c        = host.Read();
	int over = 0;
	for( size_t i = 0; i < c.size(); i += 4 )
		over += std::max( c[ i ], std::max( c[ i + 1 ], c[ i + 2 ] ) ) > c[ i + 3 ] + 1;
	CHECK( over == 0, "%d pixels not premultiplied", over );
	CHECK( c[ ( H / 2 * W + 100 ) * 4 + 3 ] == 0, "gap alpha" );
	CHECK( c[ ( H / 2 * W + W / 2 ) * 4 + 3 ] == 255, "pane alpha" );

	// Enakomerna siva ostane siva pri vsakem steklu brez zatemnitve, odsevov in robov: ujame
	// pokvarjeno piramido, uteži mavrice ali mešanje na stikih ploskev
	set( PT_BETWEEN, 0 );
	set( PT_EDGES, 0 );
	set( PT_REFLECTIONS, 0 );
	host.Upload( Fill( W, H, 128, 128, 128 ) );
	for( int glass : { 0, 1, 2, 5, 7, 8 } )
		for( int frost : { 0, 50, 100 } )
		{
			set( PT_GLASS, glass );
			set( PT_LAYOUT, 0 );
			set( PT_FROST, frost );
			host.Draw();
			c = host.Read();
			std::vector< int > level;
			for( size_t i = 0; i < c.size(); i += 4 )
				level.push_back( c[ i + 1 ] );
			std::nth_element( level.begin(), level.begin() + level.size() / 2, level.end() );
			const int median = level[ level.size() / 2 ];
			CHECK( std::abs( median - 128 ) <= 2, "grey 128 became %d (glass %d frost %d)", median, glass, frost );
		}
	set( PT_FROST, 0 );
	set( PT_EDGES, 100 );

	// Slanted: rebra sledijo nagibu. Vrstica zgoraj mora biti vrstica spodaj, premaknjena za nagib.
	{
		set( PT_GLASS, 2 );
		set( PT_LAYOUT, 5 );
		host.Draw();
		c = host.Read();
		const int y0 = H / 2 - 40, y1 = H / 2 + 40, dx = int( std::lround( 80 * 0.34 ) );
		long      straight = 0, slanted = 0;
		for( int x = 120; x < W - 120; ++x )
		{
			slanted += std::abs( c[ ( y0 * W + x ) * 4 ] - c[ ( y1 * W + x + dx ) * 4 ] );
			straight += std::abs( c[ ( y0 * W + x ) * 4 ] - c[ ( y1 * W + x ) * 4 ] );
		}
		CHECK( slanted * 4 < straight, "ribs do not follow the slant (%ld vs %ld)", slanted, straight );
	}

	// Transparent: rob šipe je premultipliciran, ne svetlejši od notranjosti krat alfa
	{
		set( PT_GLASS, 0 );
		set( PT_LAYOUT, 11 );
		set( PT_BETWEEN, 3 );
		set( PT_EDGES, 0 );
		host.Draw();
		c         = host.Read();
		int  halo = 0, partial = 0;
		for( size_t i = 0; i < c.size(); i += 4 )
			if( c[ i + 3 ] > 20 && c[ i + 3 ] < 235 )
			{
				++partial;
				halo += c[ i + 1 ] > 128 * c[ i + 3 ] / 255 + 5;
			}
		CHECK( partial > 50 && halo == 0, "%d of %d edge pixels too bright", halo, partial );
		set( PT_BETWEEN, 0 );
		set( PT_EDGES, 100 );
	}

	// Oblika stekla se ne računa, dokler se nič ne spremeni; po premiku drsnika hitro + 16 pasov
	{
		for( int i = 0; i < 20; ++i )// da se izostri do konca
			host.Draw();
		const int runs = host.plugin->GeometryRuns();
		for( int i = 0; i < 20; ++i )
			host.Draw();
		set( PT_DARKEN, 30 );// Darken ne vpliva na obliko
		host.Draw();
		CHECK( host.plugin->GeometryRuns() == runs, "geometry redrawn without a change" );
		set( PT_REFRACTION, 150 );
		glScissor( 3, 4, 5, 6 );
		for( int i = 0; i < 30; ++i )
			host.Draw();
		CHECK( host.plugin->GeometryRuns() == runs + 17, "expected one fast redraw and 16 strips, got %d", host.plugin->GeometryRuns() - runs );
		GLint box[ 4 ];
		glGetIntegerv( GL_SCISSOR_BOX, box );
		CHECK( box[ 0 ] == 3 && box[ 3 ] == 6 && !glIsEnabled( GL_SCISSOR_TEST ), "scissor not restored" );
	}

	// Majhne slike (sličice, nadomestne teksture) ne smejo pasti
	for( int size : { 1, 2, 3, 9 } )
	{
		Host tiny( size, size, 0 );
		tiny.Upload( Fill( size, size, 90, 90, 90 ) );
		tiny.plugin->SetFloatParameter( PT_FROST, 100 );
		CHECK( tiny.Draw(), "tiny %d", size );
	}

	CHECK( host.stateKept, "host GL state changed" );
	std::printf( "%d checks, %d failures\n", checks, failures );
	return failures ? 1 : 0;
}

static void Bench()
{
	const int sizes[][ 2 ] = { { 1280, 512 }, { 1920, 1080 }, { 3240, 1080 }, { 3840, 2160 } };
	const int cases[][ 3 ] = { { 2, 1, 0 }, { 0, 3, 0 }, { 8, 8, 0 }, { 6, 0, 0 }, { 2, 0, 60 } };
	for( auto& s : sizes )
	{
		Host  host( s[ 0 ], s[ 1 ], 0 );
		Bytes px( size_t( s[ 0 ] ) * s[ 1 ] * 4 );
		for( size_t i = 0; i < px.size(); ++i )
			px[ i ] = ( unsigned char )( ( i * 2654435761u ) >> 24 );
		host.Upload( px );
		for( auto& c : cases )
		{
			host.plugin->SetFloatParameter( PT_GLASS, c[ 0 ] );
			host.plugin->SetFloatParameter( PT_LAYOUT, c[ 1 ] );
			host.plugin->SetFloatParameter( PT_FROST, c[ 2 ] );
			std::vector< double > ms;
			for( int b = 0; b < 14; ++b )
			{
				const auto t0 = std::chrono::steady_clock::now();
				for( int i = 0; i < 12; ++i )
					host.Draw();
				glFinish();
				if( b >= 2 )
					ms.push_back( std::chrono::duration< double, std::milli >( std::chrono::steady_clock::now() - t0 ).count() / 12 );
			}
			std::sort( ms.begin(), ms.end() );
			std::printf( "%dx%d glass %d layout %d frost %d: %.2f ms\n", s[ 0 ], s[ 1 ], c[ 0 ], c[ 1 ], c[ 2 ], ms[ ms.size() / 2 ] );
		}
	}
}

int main( int argc, char** argv )
{
	if( !MakeGLContext() )
	{
		std::fprintf( stderr, "no OpenGL 4.1 core context\n" );
		return 2;
	}
#ifdef _WIN32
	_setmode( _fileno( stdin ), _O_BINARY );
	_setmode( _fileno( stdout ), _O_BINARY );
#endif
	if( argc > 1 && !std::strcmp( argv[ 1 ], "test" ) )
		return Test();
	if( argc > 1 && !std::strcmp( argv[ 1 ], "bench" ) )
	{
		Bench();
		return 0;
	}
	if( argc > 2 && !std::strcmp( argv[ 1 ], "shape" ) )
	{
		const auto       t0 = std::chrono::steady_clock::now();
		const ShapeField f  = LoadShapeFile( argv[ 2 ] );
		std::printf( "%s: %d panes, %.1fx%.1f, %.0f ms %s\n", argv[ 2 ], f.panes, f.artWidth, f.artHeight,
		             std::chrono::duration< double, std::milli >( std::chrono::steady_clock::now() - t0 ).count(), f.error.c_str() );
		for( int i = 1; i <= std::min( f.panes, 12 ); ++i )
			std::printf( "  %d centre %.4f %.4f half %.4f %.4f inner %.4f\n", i, f.boxes[ i * 8 ], f.boxes[ i * 8 + 1 ], f.boxes[ i * 8 + 2 ], f.boxes[ i * 8 + 3 ], f.boxes[ i * 8 + 4 ] );
		return f.panes > 0 ? 0 : 1;
	}
	if( argc < 4 )
		return 64;
	const int w = std::atoi( argv[ 2 ] ), h = std::atoi( argv[ 3 ] );
	Host      host( w, h, 0 );
	for( int i = 4; i < argc; ++i )
	{
		unsigned index = 0;
		float    value = 0;
		if( std::sscanf( argv[ i ], "%u=%f", &index, &value ) == 2 )
			host.plugin->SetFloatParameter( index, value );
		else if( const char* sign = std::strchr( argv[ i ], '=' ); sign != nullptr && std::strncmp( argv[ i ], "file=", 5 ) )
		{
			for( index = 0; index < PT_COUNT; ++index )
				if( std::string( argv[ i ], size_t( sign - argv[ i ] ) ) == host.plugin->GetParamName( index ) )
					break;
			if( index == PT_COUNT )
				std::fprintf( stderr, "no such parameter: %s\n", argv[ i ] );
			else
				host.plugin->SetFloatParameter( index, float( std::atof( sign + 1 ) ) );
		}
		else if( !std::strncmp( argv[ i ], "file=", 5 ) && !host.Shape( argv[ i ] + 5 ) )
			std::fprintf( stderr, "shape file not loaded: %s\n", argv[ i ] + 5 );
	}
	// ffmpeg pošilja vrstice od zgoraj navzdol, GL jih ima od spodaj navzgor
	Bytes in( size_t( w ) * h * 4 ), flip( in.size() );
	auto  turn = [ & ]( const Bytes& a, Bytes& b ) { for( int y = 0; y < h; ++y ) std::memcpy( &b[ size_t( y ) * w * 4 ], &a[ size_t( h - 1 - y ) * w * 4 ], size_t( w ) * 4 ); };
	bool  first = true;
	while( std::fread( in.data(), 1, in.size(), stdin ) == in.size() )
	{
		turn( in, flip );
		host.Upload( flip );
		if( first )// oblika naj bo izostrena že v prvi sličici
			for( int i = 0; i < 20; ++i )
				host.Draw();
		first = false;
		host.Draw();
		turn( host.Read(), in );
		std::fwrite( in.data(), 1, in.size(), stdout );
	}
	return 0;
}
