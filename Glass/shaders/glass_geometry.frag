// Oblika stekla: za vsak piksel zapiše, kam gleda in kako svetlobo spremeni. Izračuna se SAMO, ko se
// spremeni nastavitev ali velikost slike. Vsako sličico potem glass.frag le še prebere video na
// zapisanem mestu, zato je oblika lahko poljubno zapletena in gladka brez cene v predstavi.
//
// Za vsak piksel sledimo žarkom skozi šipe (spredaj nazaj):
//   1. LAYOUT  pove, v kateri šipi smo, kako daleč je rob in kam kaže (razdalja in normala)
//   2. GLASS   pove nagib površine v tej točki (posnet rob, rebra, valovi, steklaki ...)
//   3. nagib premakne mesto, kjer beremo video (lom), in hkrati določi odsev okolice
// Lom in odsev prideta iz ISTE površine, zato ju oko prebere kot steklo in ne kot efekt.
//
// Robovi: podvzorce piksla razdelimo po ploskvi, na kateri ležijo (gKey). Zapišemo povprečje
// NAJVEČJE skupine, njen delež in smer do soseda, ki ima zapisano drugo ploskev. glass.frag tak piksel
// zmeša iz dveh zapisov. Povprečje premikov čez prelom bi bralo video na napačnem mestu.
//
// Enote: višina slike = 1, izhodišče spodaj levo, y navzgor: mere so enake pri 1280x512 in 4K.

uniform vec2  PictureSize;       // px
uniform int   Layout;
uniform int   Between;           // med šipami: 0 črno, 1 zatemnjen video, 2 video, 3 prosojno
uniform float Refraction;        // 1.0 = privzeto
uniform float PatternSize;
uniform float Edges;
uniform vec2  WindowSize;        // širina in višina šip, 1 = kot je narisano
uniform int   Samples;           // podvzorcev na piksel, največ 16

// Postavitev iz datoteke (Layout 12), glej ShapeFile.h
uniform sampler2D ShapeTexture;  // na teksel razdalja do roba in številka šipe (0 = med šipami)
uniform sampler2D ShapeBoxes;    // na šipo središče in polovična velikost, polmer včrtanega kroga
uniform vec4  ShapeSize;         // velikost teksture, velikost risalne površine (teksli); 0 = ni naložena
uniform vec2  ShapeOrigin;       // kje v teksturi je spodnji levi vogal risalne površine

in vec2 uv;
layout( location = 0 ) out vec4 outShift;   // xy premik (0.5 = 0), z prepustnost, w debelina ob robu
layout( location = 1 ) out vec4 outMirror;  // odsev sprednje in zadnje šipe: kot, moč, kot, moč
layout( location = 3 ) out float outPane;   // številka sprednje šipe / 65535, za luč po oknih
layout( location = 2 ) out vec4 outMisc;    // x svetel rob, y stalni odsev, z delež ploskve, w koda

const float PI = 3.14159265;
const int kMaxSamples = 16;

float A;        // razmerje stranic
float Px;       // velikost piksla v naših enotah
bool  gOpen;    // odprtina: čist video brez stekla (Open Centre)
float gInner;   // polmer največjega kroga v šipi, 0 = polovica krajše stranice
ivec2 gCell;    // celica razbitega stekla
int   gKey;     // oznaka ploskve: šipa, rebro, steklak, stranica posnetega roba

// ---- Šum ----
uint  Pcg( uint v ) { uint s = v * 747796405u + 2891336453u; uint w = ( ( s >> ( ( s >> 28u ) + 4u ) ) ^ s ) * 277803737u; return ( w >> 22u ) ^ w; }
float H1( ivec3 p ) { return float( Pcg( uint( p.x ) + Pcg( uint( p.y ) + Pcg( uint( p.z ) ) ) ) ) * ( 1.0 / 4294967295.0 ); }
vec2  H2( ivec2 p, int s ) { return vec2( H1( ivec3( p, s ) ), H1( ivec3( p, s + 71 ) ) ); }

// Gradient gladkega šuma (samo odvod, vrednosti ne rabimo): nagib valovite površine
vec2 NoiseSlope( vec2 x, int seed )
{
	ivec2 i = ivec2( floor( x ) );
	vec2  f = fract( x );
	vec2  u = f * f * f * ( f * ( f * 6.0 - 15.0 ) + 10.0 );
	vec2  du = 30.0 * f * f * ( f * ( f - 2.0 ) + 1.0 );
	vec2  ga = H2( i, seed ) * 2.0 - 1.0, gb = H2( i + ivec2( 1, 0 ), seed ) * 2.0 - 1.0;
	vec2  gc = H2( i + ivec2( 0, 1 ), seed ) * 2.0 - 1.0, gd = H2( i + ivec2( 1, 1 ), seed ) * 2.0 - 1.0;
	float va = dot( ga, f ), vb = dot( gb, f - vec2( 1, 0 ) ), vc = dot( gc, f - vec2( 0, 1 ) ), vd = dot( gd, f - vec2( 1, 1 ) );
	return ga + u.x * ( gb - ga ) + u.y * ( gc - ga ) + u.x * u.y * ( ga - gb - gc + gd ) +
	       du * ( u.yx * ( va - vb - vc + vd ) + vec2( vb, vc ) - va );
}

// ---- Postavitve šip ----
const float kSlant = 0.34;
struct Pane
{
	float d;   // razdalja do roba, znotraj negativna
	vec2  n;   // smer proti najbližjemu robu (navzven)
	vec2  c;   // središče in polovična velikost, po njiju se poravnajo rebra in steklaki
	vec2  h;
	int   id;
};

Pane Box( vec2 p, vec2 c, vec2 h, float r, int id )
{
	vec2  l = p - c, s = vec2( l.x < 0.0 ? -1.0 : 1.0, l.y < 0.0 ? -1.0 : 1.0 );
	vec2  w = abs( l ) - ( h - r ), q = max( w, 0.0 );
	float g = max( w.x, w.y ), len = length( q );
	vec2  n = g > 0.0 ? q / max( len, 1e-6 ) : ( w.x > w.y ? vec2( 1, 0 ) : vec2( 0, 1 ) );
	return Pane( ( g > 0.0 ? len : g ) - r, s * n, c, h, id );
}

Pane Arch( vec2 p, float cx, float y0, float hw, float height, int id )
{
	vec2  c = vec2( cx, y0 + height * 0.5 ), h = vec2( hw, height * 0.5 );
	float yc = y0 + height - hw;
	if( p.y > yc )
	{
		vec2 l = p - vec2( cx, yc );
		return Pane( length( l ) - hw, normalize( l + 1e-6 ), c, h, id );
	}
	float side = abs( p.x - cx ) - hw, bottom = y0 - p.y;
	return side > bottom ? Pane( side, vec2( p.x < cx ? -1.0 : 1.0, 0.0 ), c, h, id ) : Pane( bottom, vec2( 0, -1 ), c, h, id );
}

Pane Nearer( Pane a, Pane b ) { return a.d < b.d ? a : b; }

// Širše šipe: vse za enak odstotek, vsi razmiki (tudi ob straneh) pa se zmanjšajo za isti faktor,
// zato enaki razmiki ostanejo enaki. fill in space sta skupna širina šip in razmikov.
// Vrne ( faktor širine, faktor razmikov ).
vec2 Widen( float fill, float space )
{
	float f = min( WindowSize.x * fill, fill + space * 0.88 );
	return vec2( f / fill, ( fill + space - f ) / space );
}
float Tall( float halfHeight ) { return min( halfHeight * WindowSize.y, 0.5 ); }

// Vrsta n enakih šip čez širino [x0, x1]
Pane Row( vec2 p, float x0, float x1, int n, float gap, float cy, float hh, float r, int idBase )
{
	float pitch = ( x1 - x0 + gap ) / float( n );
	int   i = clamp( int( floor( ( p.x - x0 + gap * 0.5 ) / pitch ) ), 0, n - 1 );
	return Box( p, vec2( x0 + ( float( i ) + 0.5 ) * pitch - gap * 0.5, cy ), vec2( ( pitch - gap ) * 0.5, hh ), r, idBase + i );
}

// Enaka vrsta z upoštevano širino in višino oken; fixedEdge = del stranskega roba, ki se ne krči
Pane RowFit( vec2 p, float x0, float x1, int n, float gap, float hh, float r, int idBase, float fixedEdge )
{
	float edge = x0 - fixedEdge, space = 2.0 * edge + float( n - 1 ) * gap;
	float k = Widen( x1 - x0 - float( n - 1 ) * gap, space ).y;
	float m = fixedEdge + edge * k;
	return Row( p, m, A - m, n, gap * k, 0.5, Tall( hh ), r, idBase );
}

// Kosi razbitega stekla: Voronoi z razdaljo do meje (I. Quilez)
Pane ShardsAt( vec2 p )
{
	const float S = 0.52;
	vec2  x = p / S + vec2( 3.7, 1.3 ), f = fract( x ), mr = vec2( 0 ), n = vec2( 0, 1 );
	ivec2 b = ivec2( floor( x ) ), mg = ivec2( 0 );
	float md = 8.0;
	for( int j = -1; j <= 1; ++j )
		for( int i = -1; i <= 1; ++i )
		{
			ivec2 g = ivec2( i, j );
			vec2  r = vec2( g ) + 0.08 + 0.84 * H2( b + g, 5 ) - f;
			float dd = dot( r, r );
			if( dd < md ) { md = dd; mr = r; mg = g; }
		}
	md = 8.0;
	for( int j = -2; j <= 2; ++j )
		for( int i = -2; i <= 2; ++i )
		{
			ivec2 g = mg + ivec2( i, j );
			vec2  r = vec2( g ) + 0.08 + 0.84 * H2( b + g, 5 ) - f, e = r - mr;
			if( dot( e, e ) < 1e-5 )
				continue;
			e = normalize( e );
			float dd = dot( 0.5 * ( mr + r ), e );
			if( dd < md ) { md = dd; n = e; }
		}
	ivec2 cell = b + mg;
	gCell = cell;
	return Pane( 0.011 - md * S, n, vec2( A * 0.5, 0.5 ), vec2( A * 0.5, 0.5 ), cell.x * 13 + cell.y * 57 + 400 );
}

// Iskanje celic je najdražji del. Dokler drsnik potuje, ga naredimo enkrat na piksel in podvzorcem
// razdaljo le premaknemo; končna oblika ga ima za vsak podvzorec, da so gladki tudi vogali.
bool gHaveShard = false;
Pane gShard;
vec2 gCentre;
Pane Shards( vec2 p )
{
	if( Samples >= kMaxSamples )
		return ShardsAt( p );
	if( !gHaveShard )
		gShard = ShardsAt( gCentre );
	gHaveShard = true;
	Pane k = gShard;
	k.d += dot( k.n, p - gCentre );
	return k;
}

// Lamele: ozke ob straneh, široke proti sredini (deleži širine, vsota 1)
const float kLamella[ 15 ] = float[ 15 ]( 0.03129, 0.04062, 0.05292, 0.06604, 0.07824, 0.08809, 0.09446, 0.09667, 0.09446, 0.08809, 0.07824, 0.06604, 0.05292, 0.04062, 0.03129 );

// ---- Šipe iz datoteke ----
// Razdalja do roba šipe own (bilinearno). Notranjost druge šipe šteje kot zunanjost, zato je rob
// pravi tudi tam, kjer se dve obliki dotikata.
float ShapeDistance( vec2 t, int own )
{
	ivec2 hi = ivec2( ShapeSize.xy ) - 1;
	vec2  f = fract( t );
	ivec2 i = ivec2( floor( t ) );
	float d[ 4 ];
	for( int k = 0; k < 4; ++k )
	{
		vec2 v = texelFetch( ShapeTexture, clamp( i + ivec2( k % 2, k / 2 ), ivec2( 0 ), hi ), 0 ).rg;
		int  id = int( v.y + 0.5 );
		d[ k ] = own == 0 || id == own || id == 0 ? v.x : -v.x;
	}
	return mix( mix( d[ 0 ], d[ 1 ], f.x ), mix( d[ 2 ], d[ 3 ], f.x ), f.y );
}

Pane ShapePane( vec2 p )
{
	// Risalna površina se cela prilega steni, brez raztegovanja, na sredini
	float aspect = ShapeSize.z / ShapeSize.w, scale = min( 1.0, A / aspect );
	vec2  origin = 0.5 * vec2( A - aspect * scale, 1.0 - scale );
	vec2  t = ( p - origin ) / scale * ShapeSize.w + ShapeOrigin - 0.5;
	ivec2 hi = ivec2( ShapeSize.xy ) - 1, i = ivec2( floor( t ) );

	// Kateri šipi pripada točka: najprej najbližji teksel, na stiku pa tista, v kateri res leži
	int   own = 0;
	float d = 1.0;
	int   candidate[ 5 ];
	candidate[ 0 ] = int( texelFetch( ShapeTexture, clamp( ivec2( floor( t + 0.5 ) ), ivec2( 0 ), hi ), 0 ).g + 0.5 );
	for( int k = 0; k < 4; ++k )
		candidate[ k + 1 ] = int( texelFetch( ShapeTexture, clamp( i + ivec2( k % 2, k / 2 ), ivec2( 0 ), hi ), 0 ).g + 0.5 );
	for( int k = 0; k < 5 && own == 0; ++k )
		if( candidate[ k ] != 0 )
		{
			d = ShapeDistance( t, candidate[ k ] );
			if( d <= 0.0 )
				own = candidate[ k ];
		}
	if( own == 0 )
	{
		vec2 outside = max( max( -t, t - vec2( hi ) ), 0.0 ) / ShapeSize.w;
		return Pane( max( ShapeDistance( t, 0 ) + length( outside ), 1e-5 ) * scale, vec2( 0, 1 ), vec2( A * 0.5, 0.5 ), vec2( 0.5 ), 0 );
	}
	const float e = 1.5;
	vec2 n = vec2( ShapeDistance( t + vec2( e, 0 ), own ) - ShapeDistance( t - vec2( e, 0 ), own ),
	               ShapeDistance( t + vec2( 0, e ), own ) - ShapeDistance( t - vec2( 0, e ), own ) );
	vec4 box = texelFetch( ShapeBoxes, ivec2( 0, own ), 0 );
	gInner = texelFetch( ShapeBoxes, ivec2( 1, own ), 0 ).x * scale;
	return Pane( d * scale, n / max( length( n ), 1e-9 ), origin + box.xy * scale, box.zw * scale, 500 + own );
}

int LayerCount() { return Layout == 3 || Layout == 6 ? 2 : 1; }

Pane PaneAt( int layer, vec2 p )
{
	gOpen = false;
	gInner = 0.0;
	float cx = A * 0.5;
	if( Layout == 1 )
	{
		// Pet oken 1 : 2 : 4 : 2 : 1, enako kot obstoječi trigger klipi za en zaslon (5x2 m)
		float u = A / 16.0;
		vec2  k = Widen( 10.0 * u, 6.0 * u );
		float ws[ 5 ] = float[ 5 ]( 1.0, 2.0, 4.0, 2.0, 1.0 ), gap = u * k.y, x = gap;
		for( int i = 0; i < 5; ++i )
		{
			float w = ws[ i ] * u * k.x;
			if( p.x < x + w + gap * 0.5 || i == 4 )
				return Box( p, vec2( x + w * 0.5, 0.5 ), vec2( w * 0.5, Tall( 0.390625 ) ), 0.022, i );
			x += w + gap;
		}
	}
	if( Layout == 2 )
		return RowFit( p, 0.05, A - 0.05, 8, 0.045, 0.44, 0.014, 10, 0.0 );
	if( Layout == 3 )
	{
		// Prekrite plošče: spredaj tri visoke, zadaj štiri nižje
		if( layer == 0 )
			return RowFit( p, A * 0.165, A * 0.835, 3, A * 0.085, 0.455, 0.018, 20, 0.0 );
		return RowFit( p, A * 0.03, A * 0.97, 4, A * 0.045, 0.36, 0.018, 30, 0.0 );
	}
	if( Layout == 4 )
	{
		vec2  k = Widen( A - 0.08 - 14.0 * 0.016, 0.08 + 14.0 * 0.016 );
		float gap = 0.016 * k.y, x = 0.04 * k.y, span = ( A - 0.08 - 14.0 * 0.016 ) * k.x;
		for( int i = 0; i < 15; ++i )
		{
			float w = kLamella[ i ] * span;
			if( p.x < x + w + gap * 0.5 || i == 14 )
				return Box( p, vec2( x + w * 0.5, 0.5 ), vec2( w * 0.5, Tall( 0.455 ) ), 0.006, 40 + i );
			x += w + gap;
		}
	}
	if( Layout == 5 )
	{
		// Poševne plošče: vrsta v nagnjenih koordinatah
		const float k = kSlant;
		vec2  q = vec2( p.x - ( p.y - 0.5 ) * k, p.y );
		Pane  a = RowFit( q, 0.22, A - 0.22, 6, 0.05, 0.44, 0.0, 60, 0.17 );// nagib rabi rob
		float inv = 1.0 / sqrt( 1.0 + k * k );
		if( abs( a.n.x ) > 0.5 ) { a.d *= inv; a.n = a.n.x * vec2( 1.0, -k ) * inv; }
		// Središče premaknemo z nagibom, da rebra in steklaki sledijo poševni plošči
		a.c.x += ( p.y - 0.5 ) * k;
		return a;
	}
	if( Layout == 6 )
	{
		// Velika leča pred vrsto plošč
		if( layer == 0 )
		{
			vec2 l = p - vec2( cx, 0.5 );
			return Pane( length( l ) - 0.45, normalize( l + 1e-6 ), vec2( cx, 0.5 ), vec2( 0.45 ), 77 );
		}
		return RowFit( p, 0.05, A - 0.05, 7, 0.04, 0.4, 0.014, 80, 0.0 );
	}
	if( Layout == 7 )
	{
		// Portal: loki eden v drugem, stojijo na spodnjem robu
		const float step_ = 0.165, gap = 0.028;
		Pane  o = Box( p, vec2( cx, -0.3 ), vec2( A * 0.47, 1.25 ), 0.8, 0 );
		float in_ = -o.d;
		int   i = clamp( int( floor( in_ / step_ ) ), 0, 5 );
		float lo = float( i ) * step_, hi = i == 5 ? 1e3 : lo + step_ - gap;
		float a = lo - in_, b = in_ - hi;
		return a > b ? Pane( a, o.n, vec2( cx, 0.5 ), vec2( cx, 0.5 ), 90 + i ) : Pane( b, -o.n, vec2( cx, 0.5 ), vec2( cx, 0.5 ), 90 + i );
	}
	if( Layout == 8 )
		return Shards( p );
	if( Layout == 9 )
	{
		// Dolgi vodoravni pasovi z zamikom, kot velika opeka
		const float gap = 0.03;
		float rowH = ( 1.0 - 2.0 * 0.05 + gap ) / 4.0;
		int   r = clamp( int( floor( ( p.y - 0.05 + gap * 0.5 ) / rowH ) ), 0, 3 );
		float w = A * 0.46, sh = float[ 4 ]( 0.12, 0.40, 0.22, 0.03 )[ r ] * A;
		float pitch = w + gap;
		int   i = int( floor( ( p.x + sh ) / pitch ) );
		float x0 = float( i ) * pitch - sh;
		return Box( p, vec2( x0 + pitch * 0.5, 0.05 + ( float( r ) + 0.5 ) * rowH - gap * 0.5 ), min( vec2( w, rowH - gap ) * 0.5 * WindowSize, vec2( pitch, rowH ) * 0.5 - 0.002 ), 0.016, 120 + r * 8 + i );
	}
	if( Layout == 10 )
	{
		// Steklo ob straneh, na sredini čist video za besedilo ali govorca
		float in_ = min( 0.05 + ( A * 0.27 - 0.05 ) * WindowSize.x, cx - 0.1 );// širša okna ožijo odprtino
		gOpen = abs( p.x - cx ) < cx - in_ - 0.04;
		return p.x < cx ? Row( p, 0.05, in_, 3, 0.035, 0.5, Tall( 0.44 ), 0.014, 160 ) : Row( p, A - in_, A - 0.05, 3, 0.035, 0.5, Tall( 0.44 ), 0.014, 170 );
	}
	if( Layout == 11 )
	{
		vec2  k = Widen( A - 0.45, 0.45 );// 0.085 ob straneh, 0.07 med loki
		float w = ( A - 0.45 ) / 5.0 * k.x, gap = 0.07 * k.y, m = 0.085 * k.y;
		int   i = clamp( int( floor( ( p.x - m + gap * 0.5 ) / ( w + gap ) ) ), 0, 4 );
		float height = max( 2.0 * Tall( 0.45 ), min( w * 0.5, 0.9 ) );
		return Arch( p, m + ( float( i ) + 0.5 ) * ( w + gap ) - gap * 0.5, 0.5 - height * 0.5, w * 0.5, height, 180 + i );
	}
	if( Layout == 12 && ShapeSize.x > 0.0 )
		return ShapePane( p );
	// Full Wall: ena plošča čez cel zaslon (tudi Shape File, dokler ni naložena nobena datoteka)
	return Box( p, vec2( cx, 0.5 ), vec2( cx, 0.5 ), 0.0, 0 );
}

// Številka šipe za luč po oknih, enaka kot v Chase.cpp (BuiltInOrder, ShapeOrder)
int PaneIndex( int layer, int id )
{
	if( Layout == 1 ) return id;
	if( Layout == 2 ) return id - 10;
	if( Layout == 3 ) return layer == 0 ? id - 20 : id - 30 + 3;
	if( Layout == 4 ) return id - 40;
	if( Layout == 5 ) return id - 60;
	if( Layout == 6 ) return layer == 0 ? 7 : id - 80;
	if( Layout == 7 ) return id - 90;
	if( Layout == 8 ) return clamp( gCell.x, 0, 63 ) * 8 + clamp( gCell.y, 0, 7 );
	if( Layout == 9 ) return id - 120 - max( ( id - 120 ) % 8 - 2, 0 );// rezina četrtega pasu na zelo široki steni gre s tretjim
	if( Layout == 10 ) return id < 170 ? id - 160 : id - 170 + 3;
	if( Layout == 11 ) return id - 180;
	if( Layout == 12 && ShapeSize.x > 0.0 ) return id - 500;
	return 0;
}

// ---- Površina stekla ----
struct Surface
{
	vec2  tilt;     // nagib površine (xy normale), za odsev
	vec2  shift;    // premik branja videa
	float body;     // senca v utorih, fuge
};

// Rebro kot valjasta leča. x: -1 do 1 čez rebro
void Rib( inout Surface s, vec2 axis, float x, float r, float depth, float seed )
{
	float k = depth * ( 1.0 + 0.16 * ( seed - 0.5 ) ) * Refraction;
	s.tilt += axis * x * 0.62;
	s.shift -= axis * ( x + 0.25 * x * x * x ) * k;
	s.body *= mix( 0.5, 1.0, 1.0 - smoothstep( 0.74, 1.0, abs( x ) ) );
}

// Rebra se poravnajo na šipo (celo število reber) in niso ožja od 6 pikslov
void Ribs( inout Surface s, vec2 l, Pane k, int ax, float width, float depth )
{
	float span = 2.0 * k.h[ ax ], cnt = max( min( floor( span / ( width * PatternSize ) + 0.5 ), floor( span / ( 6.0 * Px ) ) ), 1.0 );
	float u = ( l[ ax ] / span + 0.5 ) * cnt;
	float i = clamp( floor( u ), 0.0, cnt - 1.0 );
	gKey = gKey * 131 + int( i ) + 1;
	vec2 axis = ax == 1 ? vec2( 0, 1 ) : ( Layout == 5 ? normalize( vec2( 1.0, -kSlant ) ) : vec2( 1, 0 ) );
	Rib( s, axis, clamp( ( u - i ) * 2.0 - 1.0, -1.0, 1.0 ), span / cnt * 0.5, depth * sqrt( PatternSize ), H1( ivec3( int( i ), k.id, 3 + ax ) ) );
}

Surface SurfaceAt( vec2 p, Pane k, GlassType g )
{
	Surface s = Surface( vec2( 0 ), vec2( 0 ), 1.0 );
	vec2  l = p - k.c;
	float inside = -k.d, bevel = g.bevel, depth = g.depth;

	// Vsaka šipa je vgrajena malenkost drugače: slika se med šipami rahlo zamakne, odsev prelomi
	vec2 rnd = H2( ivec2( k.id, 9 ), 21 ) - 0.5;
	s.tilt += rnd * vec2( 0.085, 0.05 );
	s.shift -= rnd * vec2( 0.022, 0.012 ) * Refraction;

	bool facet = false;
	if( Glass == 1 ) // Prism: ravno brušene ploskve z mavrico na lomih
	{
		facet = true;
		float cell = 0.17 * PatternSize, span = 2.0 * k.h.x, cnt = max( floor( span / cell + 0.5 ), 1.0 );
		float u = fract( ( l.x / span + 0.5 ) * cnt ) * 2.0 - 1.0, side = u < 0.0 ? -1.0 : 1.0;
		gKey = gKey * 131 + int( floor( ( l.x / span + 0.5 ) * cnt ) ) * 2 + ( u < 0.0 ? 1 : 2 );
		s.tilt.x += side * 0.2;
		s.shift.x -= side * 0.05 * Refraction;
		s.body *= 1.0 - 0.35 * ( 1.0 - smoothstep( 0.0, 0.08, 1.0 - abs( u ) ) );
	}
	else if( Glass == 2 ) // Wide Ribs
		Ribs( s, l, k, 0, 0.078, 0.095 );
	else if( Glass == 3 ) // Fine Ribs
	{
		Ribs( s, l, k, 0, 0.026, 0.052 );
	}
	else if( Glass == 4 ) // Cross Ribs
	{
		Ribs( s, l, k, 0, 0.05, 0.05 );
		Ribs( s, l, k, 1, 0.05, 0.05 );
	}
	else if( Glass == 5 ) // Water: valovito steklo, kot da po šipi polzi voda
	{
		vec2 q = p / PatternSize * vec2( 1.0, 0.62 );
		vec2 v = NoiseSlope( q * 7.5, 31 ) * vec2( 1.0, 0.62 ) + 0.5 * NoiseSlope( q * 17.0 + 4.0, 32 ) * vec2( 1.0, 0.62 );
		s.tilt += v * 0.42;
		s.shift -= v * 0.046 * Refraction;
	}
	else if( Glass == 6 ) // Glass Block: steklaki s fugami
	{
		vec2 cnt = max( floor( 2.0 * k.h / ( 0.2 * PatternSize ) + 0.5 ), 1.0 ), cell = 2.0 * k.h / cnt;
		vec2 u = ( l / ( 2.0 * k.h ) + 0.5 ) * cnt, i = clamp( floor( u ), vec2( 0 ), cnt - 1.0 );
		vec2 c = ( u - i - 0.5 ) * cell;
		gKey = gKey * 131 + int( i.x ) * 37 + int( i.y ) + 1;
		Pane b = Box( c, vec2( 0 ), cell * 0.5 - 0.0065, 0.028 * min( PatternSize, 1.0 ), 0 );
		vec2 jr = H2( ivec2( i ), k.id + 60 ) - 0.5;
		float t = clamp( -b.d / 0.042, 0.0, 1.0 ), m = ( 1.0 - t ) * ( 1.0 - t );
		vec2 w = NoiseSlope( c * 16.0 + jr * 40.0, 61 );
		s.tilt += b.n * m * 0.85 + c * 1.1 + jr * 0.1 + w * 0.05;
		s.shift -= ( b.n * m * 0.075 + c * 0.22 + jr * 0.022 + w * 0.005 ) * Refraction;
		s.body *= ( 1.0 - smoothstep( -Px, Px * 0.5, b.d ) ) * ( 1.0 - 0.4 * exp( b.d / 0.008 ) );
	}
	// Clear, Soft Frost, Heavy Frost in Smoked so ravne plošče: razlika je samo v glass_types.glsl

	// Posnet rob: površina se proti robu zvije navzven, zato tam vidimo stisnjeno notranjost šipe
	bevel *= mix( 0.6, 1.0, clamp( Edges, 0.0, 1.0 ) );
	bevel = min( bevel, 0.42 * ( gInner > 0.0 ? gInner : min( k.h.x, k.h.y ) ) );
	float t = clamp( inside / bevel, 0.0, 1.0 );
	if( t < 1.0 )// stik dveh posnetih robov (vogal) je prelom slike
		gKey = gKey * 131 + int( round( k.n.x * 8.0 ) ) * 17 + int( round( k.n.y * 8.0 ) ) + 200 + ( facet ? 1000 : 0 );
	float m = facet ? ( t < 1.0 ? 0.62 : 0.0 ) : ( 1.0 - t ) * ( 1.0 - t );
	float e = min( Edges, 1.0 );
	s.tilt = mix( s.tilt, k.n * 0.95, m * e );
	s.shift -= k.n * m * depth * e * Refraction;
	// Velika leča v postavitvi Lens poveča sliko
	if( Layout == 6 && k.id == 77 )
	{
		s.shift -= l * 0.42 * Refraction;
		s.tilt += l * 0.55;
	}
	return s;
}

struct Record
{
	vec4 shift;    // xy premik, z prepustnost, w debelina
	vec4 mirror;
	vec2 misc;     // svetel rob, stalni odsev
	vec2 q;        // kje v videu beremo
	int  kind;     // 0 med šipami, 1 odprtina, 2 ena šipa, 3 dve šipi
	int  key;
	int  pane;     // sprednja šipa
};

Record Trace( vec2 p, GlassType g )
{
	Record o = Record( vec4( 0, 0, 1, 0 ), vec4( 0 ), vec2( 0 ), p, 0, 0, 0 );
	float shadow = 1.0;
	int   layers = LayerCount(), hits = 0;
	bool  open = false;
	float tint = dot( g.tint, vec3( 0.333 ) );
	gKey = 1;

	for( int i = 0; i < layers; ++i )
	{
		Pane k = PaneAt( i, o.q );
		open = open || gOpen;
		if( k.d > 0.0 )
		{
			// Sprednja šipa meče mehko senco na tisto za njo
			if( i < layers - 1 || Between == 1 || Between == 2 || gOpen )
				shadow *= 1.0 - 0.5 * exp( -k.d / 0.016 ) * min( Edges, 1.0 );
			gKey = gKey * 131;
			continue;
		}
		++hits;
		if( hits == 1 )
			o.pane = PaneIndex( i, k.id );
		gKey = gKey * 131 + k.id + 7;
		Surface s = SurfaceAt( o.q, k, g );
		float inside = -k.d, through = o.shift.z * shadow * ( hits == 2 ? tint : 1.0 );

		// Odsev: ista normala kot pri lomu, Fresnel naredi robove svetlejše od sredine
		vec3  view = normalize( vec3( ( p - vec2( A * 0.5, 0.45 ) ) * 0.34, -1.0 ) );
		vec3  n = normalize( vec3( s.tilt, 1.0 ) );
		float fres = 0.04 + 0.96 * pow( 1.0 - clamp( dot( -view, n ), 0.0, 1.0 ), 5.0 );
		vec3  r = reflect( view, n );
		float strength = through * fres * g.mirror * s.body;
		vec2  band = vec2( r.x + 0.32 * r.y, strength );
		if( hits == 1 ) o.mirror.xy = band; else o.mirror.zw = band;
		o.misc.y += strength * ( 0.42 * smoothstep( 0.05, 1.0, r.y ) + 0.16 * smoothstep( 0.1, 1.0, -r.y ) );

		// Rob: tanka svetla črta (močnejša na strani luči), za njo temna črta debeline stekla
		float line = max( 0.0024, 1.3 * Px );
		float facing = 0.3 + 0.7 * max( dot( k.n, vec2( -0.5, 0.866 ) ), 0.0 );
		o.misc.x += through * exp( -inside * inside / ( line * line ) ) * facing * Edges;
		float away = ( inside - 2.6 * line ) / ( 2.0 * line );// kvadrat z množenjem: pow z negativno osnovo ni določen
		float dark = 0.55 * exp( -away * away ) * min( Edges, 1.5 );
		o.shift.z *= s.body * ( 1.0 - min( dark, 0.85 ) );
		// Debelina: ob robu gre svetloba skozi več stekla
		o.shift.w += exp( -inside / 0.03 ) * 0.7 * min( Edges, 1.0 );
		o.q += s.shift;
	}
	o.kind = hits > 0 ? 1 + hits : ( open ? 1 : 0 );
	o.shift.xy = o.q - p;
	// Barvo ene šipe obračuna glass.frag, tu dodamo samo zatemnitev druge
	o.shift.z *= shadow * ( hits == 2 ? tint : 1.0 );
	o.key = gKey * 4 + o.kind;
	return o;
}

void main()
{
	A = PictureSize.x / PictureSize.y;
	Px = 1.0 / PictureSize.y;
	GlassType g = CurrentGlass();
	vec2 centre = uv * vec2( A, 1.0 );
	gCentre = centre;

	Record rec[ kMaxSamples ];
	vec2   jit[ kMaxSamples ];
	int    n = clamp( Samples, 1, kMaxSamples );
	for( int i = 0; i < n; ++i )
	{
		// Podvzorci po zaporedju R2: enakomerno po pikslu
		jit[ i ] = fract( vec2( 0.7548777, 0.5698403 ) * ( float( i ) + 0.5 ) ) - 0.5;
		rec[ i ] = Trace( centre + jit[ i ] * Px, g );
	}
	int best = 0, bestCount = 0;
	for( int i = 0; i < n; ++i )
	{
		int c = 0;
		for( int j = 0; j < n; ++j )
			c += rec[ j ].key == rec[ i ].key ? 1 : 0;
		if( c > bestCount ) { bestCount = c; best = i; }
	}
	vec4 shift = vec4( 0 ), mirror = vec4( 0 );
	vec2 misc = vec2( 0 ), away = vec2( 0 ), lo = vec2( 1e9 ), hi = vec2( -1e9 );
	for( int i = 0; i < n; ++i )
	{
		if( rec[ i ].key == rec[ best ].key )
		{
			shift += rec[ i ].shift;
			mirror += rec[ i ].mirror;
			misc += rec[ i ].misc;
			lo = min( lo, rec[ i ].q );
			hi = max( hi, rec[ i ].q );
		}
		else
			away += jit[ i ];
	}
	float inv = 1.0 / float( bestCount );
	shift *= inv;
	mirror *= inv;
	misc *= inv;

	// Smer do soseda z drugo ploskvijo: 1 do 8, 0 = piksel je v celoti na eni
	int dir = 0;
	if( bestCount < n )
		dir = 1 + ( int( round( atan( away.y, away.x ) / ( PI * 0.25 ) ) ) + 8 ) % 8;
	// Koliko pikslov videa pokrije ta piksel po x in y (stiskanje slike v rebrih in robovih)
	vec2 foot = bestCount > 2 ? max( ( hi - lo ) / Px * sqrt( float( n ) / float( bestCount ) ), 1.0 ) : vec2( 1.0 );
	ivec2 f = clamp( ivec2( log2( foot ) * 6.0 + 0.5 ), 0, 41 );
	int code = ( ( rec[ best ].kind * 9 + dir ) * 42 + f.x ) * 42 + f.y;

	outShift = vec4( shift.xy * 0.5 + 0.5, shift.z, shift.w * 0.5 );
	outPane = float( rec[ best ].pane ) / 65535.0;
	outMirror = mirror;
	outMisc = vec4( misc * 0.25, float( bestCount ) / float( n ), float( code ) / 65535.0 );
}
