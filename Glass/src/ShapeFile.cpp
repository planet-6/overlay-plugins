#include "ShapeFile.h"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <sys/stat.h>

#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvg.h"
#include "nanosvgrast.h"

namespace
{
constexpr int   kLongSide     = 2048;// tekslov po daljši stranici: 1,6 na piksel pri 1280 px steni
constexpr int   kMinPaneArea  = 24;  // manjši kosi so umazanija (ostanki poti, šum v PNG)
constexpr float kBackground   = 0.985f;
constexpr int   kMargin       = ShapeField::kMargin;
// Pokvarjena ali zlonamerna datoteka ne sme zadržati Arene ali porabiti pomnilnika
constexpr std::streamoff kMaxBytes   = 32 << 20;
constexpr std::streamoff kMaxPicture = 256 << 20;
constexpr double         kMaxPixels  = 100e6;// majhna datoteka PNG lahko skriva ogromno sliko
constexpr int            kMaxSeconds = 30;// na zasedenem računalniku traja dlje, zato z rezervo

// Pokritost teksla z dvema najmočnejšima elementoma. Dva zadoščata za čisto mejo med dotikajočima
// se oblikama; element 0 = nič.
struct Cover
{
	int   a = 0, b = 0;
	float va = 0.0f, vb = 0.0f;
	float Of( int shape ) const { return shape == a ? va : ( shape == b ? vb : 0.0f ); }
};

struct Canvas
{
	int                  w = 0, h = 0, artW = 0, artH = 0;// w, h z robom
	double               exactW = 0, exactH = 0;
	std::vector< Cover > cover;// vrstica 0 zgoraj
	int                  shapes = 0;

	void Init( double width, double height )
	{
		const double scale = kLongSide / std::max( width, height );
		exactW = std::max( 8.0, width * scale );
		exactH = std::max( 8.0, height * scale );
		artW   = static_cast< int >( std::ceil( exactW - 1e-3 ) );
		artH   = static_cast< int >( std::ceil( exactH - 1e-3 ) );
		w    = artW + 2 * kMargin;
		h    = artH + 2 * kMargin;
		cover.assign( static_cast< size_t >( w ) * h, Cover() );
	}
	// Element je nad vsemi prejšnjimi: kar je pod njim, zakrije
	void Put( int x, int y, int shape, float v )
	{
		if( v <= 0.0f )
			return;
		Cover& c = cover[ static_cast< size_t >( y + kMargin ) * w + x + kMargin ];
		c.va *= 1.0f - v;
		c.vb *= 1.0f - v;
		if( v >= c.va )
		{
			c.b  = c.a;
			c.vb = c.va;
			c.a  = shape;
			c.va = v;
		}
		else if( v > c.vb )
		{
			c.b  = shape;
			c.vb = v;
		}
	}
};

bool ReadSvg( const std::string& path, Canvas& canvas, std::string& error, const std::atomic< bool >* stop )
{
	std::ifstream file( path, std::ios::binary | std::ios::ate );
	if( file.tellg() > kMaxBytes )
	{
		error = "the SVG is larger than 32 MB";
		return false;
	}
	file.seekg( 0 );
	std::ostringstream text;
	text << file.rdbuf();
	std::string source = text.str();
	const bool  hasText = source.find( "<text" ) != std::string::npos, hasUse = source.find( "<use" ) != std::string::npos;

	// Vprašajo ga branje datoteke, zanka spodaj in rasterizator sredi oblike: ena sama ima lahko milijone robov
	struct Limit
	{
		const std::atomic< bool >*            stop;
		std::chrono::steady_clock::time_point end;
		bool Reached() const { return ( stop != nullptr && *stop ) || std::chrono::steady_clock::now() > end; }
	} limit{ stop, std::chrono::steady_clock::now() + std::chrono::seconds( kMaxSeconds ) };
	const auto asked  = []( void* arg ) -> int { return static_cast< Limit* >( arg )->Reached(); };
	int        gaveUp = 0;

	std::unique_ptr< NSVGimage, void ( * )( NSVGimage* ) >           image( nsvgParseLimited( &source[ 0 ], "px", 96.0f, asked, &limit, &gaveUp ), nsvgDelete );
	std::unique_ptr< NSVGrasterizer, void ( * )( NSVGrasterizer* ) > raster( nsvgCreateRasterizer(), nsvgDeleteRasterizer );
	if( gaveUp )
	{
		error = "the SVG is too complex";
		return false;
	}
	if( !image || !raster || !( image->width > 0.0f ) || !( image->height > 0.0f ) )
	{
		error = "not a readable SVG (no size or viewBox)";
		return false;
	}
	canvas.Init( image->width, image->height );
	const float scale = static_cast< float >( std::max( canvas.exactW, canvas.exactH ) ) / std::max( image->width, image->height );

	std::vector< NSVGshape* > shapes;
	for( NSVGshape* s = image->shapes; s != nullptr; s = s->next )
		if( ( s->flags & NSVG_FLAGS_VISIBLE ) && s->opacity > 0.0f && ( s->fill.type > NSVG_PAINT_NONE || s->stroke.type > NSVG_PAINT_NONE ) )
			shapes.push_back( s );

	raster->stop    = asked;
	raster->stopArg = &limit;

	std::vector< unsigned char > px;
	for( NSVGshape* s : shapes )
	{
		// Samo izrez okoli elementa, da je tudi datoteka s sto oblikami hitro naložena
		// Črta, debelejša od slike, in neskončne vrednosti bi rasterizator zaposlile za vedno
		const float width = std::isfinite( s->strokeWidth ) ? std::min( s->strokeWidth, 4.0f * kLongSide / scale ) : 0.0f;
		const float grow  = s->stroke.type > NSVG_PAINT_NONE ? width * std::max( 1.0f, s->miterLimit ) : 0.0f;
		const auto  clip  = []( float v, int hi ) { return v > 0.0f ? static_cast< int >( std::min( v, static_cast< float >( hi ) ) ) : 0; };// NaN da 0
		const int   x0 = clip( std::floor( ( s->bounds[ 0 ] - grow ) * scale ) - 1, canvas.artW ), x1 = clip( std::ceil( ( s->bounds[ 2 ] + grow ) * scale ) + 1, canvas.artW );
		const int   y0 = clip( std::floor( ( s->bounds[ 1 ] - grow ) * scale ) - 1, canvas.artH ), y1 = clip( std::ceil( ( s->bounds[ 3 ] + grow ) * scale ) + 1, canvas.artH );
		const int   w = x1 - x0, h = y1 - y0;
		if( w <= 0 || h <= 0 )
			continue;

		// En element, polno bel: barva, preliv in prosojnost ne vplivajo na obliko šipe
		NSVGshape one = *s;
		one.next      = nullptr;
		one.opacity   = 1.0f;
		one.strokeWidth = width;
		for( NSVGpaint* p : { &one.fill, &one.stroke } )
			if( p->type > NSVG_PAINT_NONE )
			{
				p->type  = NSVG_PAINT_COLOR;
				p->color = 0xffffffffu;
			}
		NSVGimage single = *image;
		single.shapes    = &one;
		px.assign( static_cast< size_t >( w ) * h * 4, 0 );
		nsvgRasterize( raster.get(), &single, static_cast< float >( -x0 ), static_cast< float >( -y0 ), scale, px.data(), w, h, w * 4 );
		if( raster->full || limit.Reached() )
		{
			error = "the SVG is too complex";
			return false;
		}

		if( shapes.size() > 1 )
		{
			double sum = 0.0;
			for( size_t i = 3; i < px.size(); i += 4 )
				sum += px[ i ];
			if( sum / 255.0 > kBackground * canvas.artW * canvas.artH )
				continue;// ozadje
		}
		const int id = ++canvas.shapes;
		for( int y = 0; y < h; ++y )
			for( int x = 0; x < w; ++x )
				canvas.Put( x0 + x, y0 + y, id, px[ ( static_cast< size_t >( y ) * w + x ) * 4 + 3 ] / 255.0f );
	}
	if( canvas.shapes == 0 )
	{
		error = hasText ? "no shapes: convert text to outlines" : ( hasUse ? "no shapes: expand symbols (<use>)" : "no shapes in the SVG" );
		return false;
	}
	return true;
}

bool ReadPicture( const std::string& path, Canvas& canvas, std::string& error )
{
	if( std::ifstream( path, std::ios::binary | std::ios::ate ).tellg() > kMaxPicture )
	{
		error = "the picture is larger than 256 MB";
		return false;
	}
	struct Release
	{
		void operator()( const void* p ) const { if( p ) CFRelease( p ); }
	};
	std::unique_ptr< const void, Release > url( CFURLCreateFromFileSystemRepresentation( nullptr, reinterpret_cast< const UInt8* >( path.data() ), static_cast< CFIndex >( path.size() ), false ) );
	std::unique_ptr< const void, Release > source( url ? CGImageSourceCreateWithURL( static_cast< CFURLRef >( url.get() ), nullptr ) : nullptr );
	CGImageRef                             image = source ? CGImageSourceCreateImageAtIndex( static_cast< CGImageSourceRef >( const_cast< void* >( source.get() ) ), 0, nullptr ) : nullptr;
	if( image == nullptr )
	{
		error = "not a readable picture";
		return false;
	}
	// Do tu je prebrana samo glava, točke se razširijo šele ob risanju
	if( static_cast< double >( CGImageGetWidth( image ) ) * static_cast< double >( CGImageGetHeight( image ) ) > kMaxPixels )
	{
		CGImageRelease( image );
		error = "the picture has more than 100 megapixels";
		return false;
	}
	canvas.Init( static_cast< double >( CGImageGetWidth( image ) ), static_cast< double >( CGImageGetHeight( image ) ) );
	// Sivo platno na črni podlagi: prosojno je črno
	std::vector< unsigned char > grey( static_cast< size_t >( canvas.artW ) * canvas.artH, 0 );
	CGColorSpaceRef              space   = CGColorSpaceCreateDeviceGray();
	CGContextRef                 context = CGBitmapContextCreate( grey.data(), canvas.artW, canvas.artH, 8, canvas.artW, space, kCGImageAlphaNone );
	CGColorSpaceRelease( space );
	if( context != nullptr )
	{
		CGContextSetInterpolationQuality( context, kCGInterpolationHigh );
		CGContextDrawImage( context, CGRectMake( 0, canvas.artH - canvas.exactH, canvas.exactW, canvas.exactH ), image );
		CGContextRelease( context );
	}
	CGImageRelease( image );
	canvas.shapes = 1;
	for( int y = 0; y < canvas.artH; ++y )
		for( int x = 0; x < canvas.artW; ++x )
			canvas.Put( x, y, 1, grey[ static_cast< size_t >( y ) * canvas.artW + x ] / 255.0f );
	return true;
}

struct Segment
{
	float ax, ay, bx, by;
	int   pane;
};

float DistanceSquared( const Segment& s, float x, float y )
{
	const float dx = s.bx - s.ax, dy = s.by - s.ay, px = x - s.ax, py = y - s.ay;
	const float len = dx * dx + dy * dy;
	const float t   = len > 0.0f ? std::min( std::max( ( px * dx + py * dy ) / len, 0.0f ), 1.0f ) : 0.0f;
	const float ex = px - t * dx, ey = py - t * dy;
	return ex * ex + ey * ey;
}

// Kje med tekslom at (v obliki) in naslednjim v smeri step (zunaj) je rob, 0 do 1. Če pokritost v
// štirih tekslih pade od 1 do 0, je njihova vsota natančna lega roba; navadna interpolacija bi na
// skoraj vodoravnih robovih valovila do 0,08 teksla, kar bi se v odsevu videlo kot nazobčana črta.
float Crossing( const Canvas& canvas, size_t at, long step, int shape )
{
	const auto  v = [ & ]( long k ) { return canvas.cover[ static_cast< size_t >( static_cast< long >( at ) + k * step ) ].Of( shape ); };
	const float in = v( 0 ), out = v( 1 );
	const long  size = static_cast< long >( canvas.cover.size() ), before = static_cast< long >( at ) - step, after = static_cast< long >( at ) + 2 * step;
	if( before >= 0 && before < size && after >= 0 && after < size && v( -1 ) > 0.98f && v( 2 ) < 0.02f )
		return v( -1 ) + in + out + v( 2 ) - 1.5f;
	return std::fabs( in - out ) > 1e-4f ? ( in - 0.5f ) / ( in - out ) : 0.5f;
}

// Iz pokritosti v polje razdalj
void Build( const Canvas& canvas, ShapeField& out )
{
	const int    w = canvas.w, h = canvas.h;
	const size_t count = static_cast< size_t >( w ) * h;

	// 1. Kateremu elementu pripada teksel, nato povezani kosi istega elementa = šipe
	std::vector< int > owner( count, 0 ), pane( count, 0 );
	for( size_t i = 0; i < count; ++i )
	{
		const Cover& c = canvas.cover[ i ];
		if( c.va + c.vb >= 0.5f )
			owner[ i ] = c.va >= c.vb ? c.a : c.b;
	}
	std::vector< size_t > stack, members;
	int                   panes = 0;
	for( size_t start = 0; start < count; ++start )
	{
		if( owner[ start ] == 0 || pane[ start ] != 0 )
			continue;
		const int id = panes < ShapeField::kMaxPanes ? panes + 1 : -1;
		out.limited  = out.limited || id < 0;
		members.clear();
		stack.assign( 1, start );
		pane[ start ] = id;
		while( !stack.empty() )
		{
			const size_t i = stack.back();
			stack.pop_back();
			members.push_back( i );
			// Rob platna je vedno prazen (kMargin), zato sosedje vedno obstajajo
			for( const size_t j : { i - 1, i + 1, i - w, i + w } )
				if( pane[ j ] == 0 && owner[ j ] == owner[ start ] )
				{
					pane[ j ] = id;
					stack.push_back( j );
				}
		}
		if( id < 0 || static_cast< int >( members.size() ) < kMinPaneArea )
			for( const size_t i : members )
				pane[ i ] = -1;// umazanija: obravnavamo kot prazno
		else
			++panes;
	}
	for( size_t i = 0; i < count; ++i )
		if( pane[ i ] < 0 )
			pane[ i ] = owner[ i ] = 0;

	// 2. Obris vsake šipe (marching squares na pokritosti 0.5, natančnost pod tekslom)
	std::vector< Segment > segments;
	std::vector< int >     nearest( count, -1 );
	std::vector< float >   best( count, 1e12f );
	auto                   offer = [ & ]( size_t i, int segment ) {
		const Segment& s = segments[ static_cast< size_t >( segment ) ];
		if( pane[ i ] != 0 && pane[ i ] != s.pane )
			return;// znotraj šipe šteje samo njen lastni rob
		const float d = DistanceSquared( s, static_cast< float >( i % w ), static_cast< float >( i / w ) );
		if( d < best[ i ] )
		{
			best[ i ]    = d;
			nearest[ i ] = segment;
		}
	};
	for( int y = 0; y + 1 < h; ++y )
		for( int x = 0; x + 1 < w; ++x )
		{
			const size_t at          = static_cast< size_t >( y ) * w + x;
			const size_t corner[ 4 ] = { at, at + 1, at + w + 1, at + w };
			if( pane[ corner[ 0 ] ] == pane[ corner[ 1 ] ] && pane[ corner[ 0 ] ] == pane[ corner[ 2 ] ] && pane[ corner[ 0 ] ] == pane[ corner[ 3 ] ] )
				continue;
			static const float cx[ 4 ] = { 0, 1, 1, 0 }, cy[ 4 ] = { 0, 0, 1, 1 };
			for( int k = 0; k < 4; ++k )
			{
				const int id = pane[ corner[ k ] ];
				bool      seen = id == 0;
				for( int j = 0; j < k; ++j )
					seen = seen || pane[ corner[ j ] ] == id;
				if( seen )
					continue;
				const int shape = owner[ corner[ k ] ];
				float     px[ 4 ], py[ 4 ];
				int       n = 0;
				bool      first = false;
				for( int e = 0; e < 4; ++e )
				{
					const int  f  = ( e + 1 ) % 4;
					const bool in = pane[ corner[ e ] ] == id, inNext = pane[ corner[ f ] ] == id;
					if( e == 0 )
						first = in;
					if( in == inNext )
						continue;
					// Kje med teksloma pokritost te oblike pade na pol
					const long step = static_cast< long >( corner[ f ] ) - static_cast< long >( corner[ e ] );
					float      t    = in ? Crossing( canvas, corner[ e ], step, shape ) : 1.0f - Crossing( canvas, corner[ f ], -step, shape );
					t               = std::min( std::max( t, 0.0f ), 1.0f );
					px[ n ]        = x + cx[ e ] + t * ( cx[ f ] - cx[ e ] );
					py[ n ]        = y + cy[ e ] + t * ( cy[ f ] - cy[ e ] );
					++n;
				}
				// Štirje prehodi: šipa ima dva nasprotna vogala; vsakega odreže svoja daljica
				const int pairs[ 2 ][ 2 ] = { { n == 4 && first ? 3 : 0, n == 4 && first ? 0 : 1 }, { n == 4 && first ? 1 : 2, n == 4 && first ? 2 : 3 } };
				for( int p = 0; p < n / 2; ++p )
				{
					const int a = pairs[ p ][ 0 ], b = pairs[ p ][ 1 ];
					segments.push_back( { px[ a ], py[ a ], px[ b ], py[ b ], id } );
					for( const size_t i : corner )
						offer( i, static_cast< int >( segments.size() ) - 1 );
				}
			}
		}

	// 3. Najbližja daljica se širi od soseda do soseda, dvakrat v obe smeri; razdalja je vedno
	// izračunana do daljice same, zato se napaka ne nabira. Najkrajša pot do lastnega roba ne
	// zapusti šipe, zato je širjenje samo znotraj nje dovolj.
	for( int pass = 0; pass < 4; ++pass )
	{
		const bool down = pass % 2 == 0;
		for( int r = 1; r < h - 1; ++r )
			for( int dir = 0; dir < 2; ++dir )
				for( int c = 1; c < w - 1; ++c )
				{
					const int    y = down ? r : h - 1 - r, x = dir == 0 ? c : w - 1 - c;
					const size_t i  = static_cast< size_t >( y ) * w + x;
					const size_t up = down ? i - w : i + w;
					for( const size_t j : { up - 1, up, up + 1, dir == 0 ? i - 1 : i + 1 } )
						if( nearest[ j ] >= 0 && nearest[ j ] != nearest[ i ] )
							offer( i, nearest[ j ] );
				}
	}

	// 4. Zapis: enota je višina risalne površine, y navzgor
	const float unit = static_cast< float >( 1.0 / canvas.exactH );
	out.width        = w;
	out.height       = h;
	out.artWidth     = static_cast< float >( canvas.exactW );
	out.artHeight    = static_cast< float >( canvas.exactH );
	out.bottom       = static_cast< float >( kMargin + canvas.artH - canvas.exactH );
	out.panes        = panes;
	out.field.resize( count * 2 );
	struct Extent
	{
		float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, inner = 0.0f;
	};
	std::vector< Extent > extent( static_cast< size_t >( panes ) + 1 );
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
		{
			const size_t i  = static_cast< size_t >( y ) * w + x, o = ( static_cast< size_t >( h - 1 - y ) * w + x ) * 2;
			const int    id = pane[ i ];
			const float  d  = std::min( std::sqrt( best[ i ] ), 4.0f * w ) * unit;
			out.field[ o ]     = id != 0 ? -d : d;
			out.field[ o + 1 ] = static_cast< float >( id );
			if( id != 0 )
			{
				Extent& e = extent[ static_cast< size_t >( id ) ];
				e.inner   = std::max( e.inner, d );
			}
		}
	// Mere šipe iz obrisa, ne iz tekslov: po njih se poravnajo rebra in steklaki
	for( const Segment& g : segments )
	{
		Extent& e = extent[ static_cast< size_t >( g.pane ) ];
		e.x0      = std::min( { e.x0, g.ax, g.bx } );
		e.x1      = std::max( { e.x1, g.ax, g.bx } );
		e.y0      = std::min( { e.y0, g.ay, g.by } );
		e.y1      = std::max( { e.y1, g.ay, g.by } );
	}
	out.boxes.assign( ( static_cast< size_t >( panes ) + 1 ) * 8, 0.0f );
	for( int id = 1; id <= panes; ++id )
	{
		const Extent& e = extent[ static_cast< size_t >( id ) ];
		float*        b = &out.boxes[ static_cast< size_t >( id ) * 8 ];
		// Obris šteje od središča teksla (+0.5), vrstice od zgoraj navzdol
		b[ 0 ]          = ( ( e.x0 + e.x1 ) * 0.5f + 0.5f - kMargin ) * unit;
		b[ 1 ]          = ( h - ( e.y0 + e.y1 ) * 0.5f - 0.5f - out.bottom ) * unit;
		b[ 2 ]          = ( e.x1 - e.x0 ) * 0.5f * unit;
		b[ 3 ]          = ( e.y1 - e.y0 ) * 0.5f * unit;
		b[ 4 ]          = e.inner;
	}
}

bool EndsWith( const std::string& path, const char* extension )
{
	const size_t n = std::strlen( extension );
	return path.size() >= n && std::equal( path.end() - static_cast< long >( n ), path.end(), extension, []( char a, char b ) { return std::tolower( static_cast< unsigned char >( a ) ) == b; } );
}
}// namespace

std::uint64_t ShapeFileSignature( const std::string& path )
{
	struct stat s;
	if( path.empty() || stat( path.c_str(), &s ) != 0 )
		return 0;
	return static_cast< std::uint64_t >( s.st_mtimespec.tv_sec ) * 1000003u + static_cast< std::uint64_t >( s.st_mtimespec.tv_nsec ) + static_cast< std::uint64_t >( s.st_size ) * 31u + 1u;
}

ShapeField LoadShapeFile( const std::string& path, const std::atomic< bool >* stop )
{
	ShapeField out;
	Canvas     canvas;
	if( ShapeFileSignature( path ) == 0 )
		out.error = "file not found";
	else if( EndsWith( path, ".svg" ) ? ReadSvg( path, canvas, out.error, stop ) : ReadPicture( path, canvas, out.error ) )
	{
		Build( canvas, out );
		if( out.panes == 0 )
			out.error = "no shapes found (a picture needs white shapes on black)";
	}
	return out;
}
