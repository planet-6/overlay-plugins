// P6 Overlay Glass, prehod za vsako sličico: karkoli je pod plastjo, se vidi skozi steklo.
//
// Obliko stekla je že zapisal glass_geometry.frag. Tu za vsak piksel samo: preberemo video na
// zapisanem mestu, dodamo razpršeno svetlobo, svetel rob in odseve, ki počasi potujejo.
// Računamo v približno linearni svetlobi (kvadrat), na koncu sqrt.

uniform sampler2D InputTexture;  // slika iz Arene
uniform sampler2D BlurTexture;   // piramida zameglitve (linearna), stopnja 0 = pol slike
uniform sampler2D ShiftTexture;  // trije zapisi oblike, glej glass_geometry.frag
uniform sampler2D MirrorTexture;
uniform sampler2D MiscTexture;
uniform vec2  MaxUV;
uniform vec2  PictureSize;       // px
uniform float BlurLevels;        // število stopenj piramide
uniform int   Between;           // med šipami: 0 črno, 1 zatemnjen video, 2 video, 3 prosojno
uniform float Rainbow;           // 1.0 = privzeto
uniform float Reflections;
uniform float Darken;            // 0 do 1
// Luč po oknih (Chase). Vrednosti 0 do 1 so za prikaz, ne linearne.
uniform sampler2D PaneTexture;   // številka šipe na piksel
uniform sampler2D LevelTexture;  // svetlost vsake šipe, vsako sličico iz Chase.cpp
uniform int   ChaseMode;         // 0 izklopljeno, 1 po oknih, 2 pas, 3 val, 4 krogi
uniform vec3  ChaseWave;         // faza, število valov (z obratno smerjo negativno), delež naraščanja
uniform vec2  ChaseBand;         // širina pasu spredaj in zadaj
uniform vec3  ChaseMix;          // moč učinka, video v ugasnjenem oknu, dodatna svetloba
uniform vec2  LightPos;          // kje sta svetlobna trakova v sobi

in vec2 uv;
flat in vec3 roomColour;
out vec4 fragColor;

float A, Px;

vec2 Mirror( vec2 q ) { return 1.0 - abs( 1.0 - mod( q, 2.0 ) ); }

vec3 Sharp( vec2 t )
{
	vec2 h = 0.5 / PictureSize;
	vec3 c = textureLod( InputTexture, clamp( t, h, 1.0 - h ) * MaxUV, 0.0 ).rgb;
	return c * c;
}

// Kubični B-zlepek čez eno stopnjo piramide: brez kvadratkov, ki jih pusti bilinearno branje
vec3 BlurCubic( vec2 t, float level )
{
	vec2 sz = vec2( textureSize( BlurTexture, int( level ) ) );
	vec2 x = t * sz - 0.5, f = fract( x );
	x -= f;
	vec2 f2 = f * f, f3 = f2 * f, o = 1.0 - f;
	vec2 w0 = o * o * o / 6.0, w1 = ( 4.0 - 6.0 * f2 + 3.0 * f3 ) / 6.0;
	vec2 w3 = f3 / 6.0, w2 = 1.0 - w0 - w1 - w3;
	vec2 g0 = w0 + w1, g1 = w2 + w3;
	vec2 p0 = ( x - 0.5 + w1 / g0 ) / sz, p1 = ( x + 1.5 + w3 / g1 ) / sz;
	return g0.y * ( g0.x * textureLod( BlurTexture, p0, level ).rgb + g1.x * textureLod( BlurTexture, vec2( p1.x, p0.y ), level ).rgb ) +
	       g1.y * ( g0.x * textureLod( BlurTexture, vec2( p0.x, p1.y ), level ).rgb + g1.x * textureLod( BlurTexture, p1, level ).rgb );
}

// lod 0 = ostra slika, 1 = pol slike, 2 = četrtina ... Strojno filtriranje; kjer je vzorcev več,
// se prekrivajo in kvadratkov ni videti.
vec3 Video( vec2 q, float lod )
{
	vec2 t = Mirror( q / vec2( A, 1.0 ) );
	if( lod <= 0.02 )
		return Sharp( t );
	vec3 soft = textureLod( BlurTexture, t, max( lod - 1.0, 0.0 ) ).rgb;
	return lod < 1.0 ? mix( Sharp( t ), soft, lod ) : soft;
}

// Motno steklo: en sam vzorec, zato kubični zlepek čez dve stopnji
vec3 Frosted( vec2 q, float lod )
{
	vec2  t = Mirror( q / vec2( A, 1.0 ) );
	float l = clamp( lod - 1.0, 0.0, BlurLevels - 1.0 ), b = floor( l );
	vec3  c = BlurCubic( t, b );
	return l - b < 0.01 ? c : mix( c, BlurCubic( t, min( b + 1.0, BlurLevels - 1.0 ) ), l - b );
}

// Stopnja piramide za zameglitev s polmerom sigma (v enotah višine). Povprečja 2x2 in kubični
// zlepek dajo na stopnji L zameglitev okoli 0.65 * 2^L pikslov; 0.53 je usklajeno na videz.
float LodFor( float sigma ) { return max( log2( max( sigma / Px, 1e-4 ) / 0.53 ), 0.0 ); }

// Svetlobni trak. Na ravni plošči ima ploskev kot prava svetilka, na ukrivljeni bi njegovi robovi
// risali obrobe, zato je tam gladek. spread = koliko traku pade v en piksel: širši in šibkejši,
// da drobna rebra ne migotajo.
float Band( float x, float w, float soft, float spread )
{
	float ww = sqrt( w * w + 0.3 * spread * spread );
	return w / ww * mix( 1.0 - smoothstep( ww * 0.35, ww, abs( x ) ), exp( -2.2 * x * x / ( ww * ww ) ), soft );
}

float Lights( float a, float rough, float soft, float spread )
{
	float w = 0.085 + 0.55 * rough;
	float s = 1.5 * Band( a - LightPos.x, w, soft, spread );
	if( soft < 1.0 )
		s += 0.8 * ( 1.0 - soft ) * Band( a + LightPos.y, w * 0.4, soft, spread );
	return s / ( 1.0 + 5.0 * rough );
}

// Koliko sveti šipa v tej točki. Vzorce na piksel izračunamo tu, da svetloba teče tudi znotraj okna.
float ChaseLevel( vec2 p, int pane )
{
	float e = 0.0;
	if( ChaseMode == 1 )
		e = texelFetch( LevelTexture, ivec2( pane, 0 ), 0 ).r;
	else if( ChaseMode == 2 )
	{
		// Pas kroži: kar gre ven na koncu, sproti pride noter na začetku, brez temnega premora
		float x = ChaseWave.y < 0.0 ? A - p.x : p.x;
		float behind = mod( ChaseWave.x * A - x, A ), ahead = A - behind;
		vec2  g = vec2( ahead, behind ) / ChaseBand;
		e = max( exp( -g.x * g.x ), exp( -g.y * g.y ) );
	}
	else if( ChaseMode >= 3 )
	{
		float at = ChaseMode == 3 ? p.x / A : length( p - vec2( A * 0.5, 0.5 ) ) / ( A * 0.5 );
		float f = fract( ChaseWave.x - at * ChaseWave.y ), rise = ChaseWave.z;
		e = f < 1.0 - rise ? 0.5 + 0.5 * cos( 3.14159265 * f / ( 1.0 - rise ) ) : 0.5 - 0.5 * cos( 3.14159265 * ( f - 1.0 + rise ) / rise );
	}
	return e;
}

// Barva enega zapisa oblike. rgb linearno, a = pokritost (pomembna le pri Between = Transparent)
vec4 Shade( vec2 p, vec4 shift, vec4 mirror, vec2 misc, int kind, vec2 foot, vec2 spread, int pane, GlassType g )
{
	if( kind == 0 )
	{
		if( Between == 0 || Between == 3 )
			return vec4( 0.0, 0.0, 0.0, Between == 0 ? 1.0 : 0.0 );
		return vec4( Video( p, 0.0 ) * shift.z * ( Between == 1 ? 0.06 : 1.0 ), 1.0 );
	}
	if( kind == 1 )
		return vec4( Video( p, 0.0 ) * shift.z, 1.0 );

	vec2  move = shift.xy * 2.0 - 1.0, q = p + move;
	float sigma = g.sigma * ( kind == 3 ? 1.414 : 1.0 );

	// Vzorci videa: vzdolž smeri, v kateri je slika stisnjena, in hkrati čez mavrico. Kjer ni
	// ne stiskanja ne mavrice, je dovolj en sam.
	float major = max( foot.x, foot.y ), minor = min( foot.x, foot.y );
	vec2  along = ( foot.x >= foot.y ? vec2( major, 0.0 ) : vec2( 0.0, major ) ) * Px;
	vec2  fan = move * 0.16 * g.rainbow * Rainbow;
	float frost = LodFor( sigma ), fine = exp2( frost );
	float want = max( major / max( minor, fine ), length( fan ) * 1.7 / ( Px * fine ) );
	int   n = int( clamp( ceil( want - 0.2 ), 1.0, g.rainbow > 1.0 ? 8.0 : 4.0 ) );
	n += n > 1 ? n % 2 : 0;
	float lod = max( frost, log2( max( minor, max( major, length( fan ) * 1.7 / Px ) / float( n ) ) ) - 0.25 );
	vec3  c = vec3( 0 );
	if( n == 1 )
		c = lod < 2.0 ? Video( q, lod ) : Frosted( q, lod );
	else
	{
		vec3 weight = vec3( 0 );
		for( int i = 0; i < n; ++i )
		{
			// wave: -1 (rdeča) do 1 (modra), vsak vzorec nosi svoj del spektra
			float wave = ( float( i ) + 0.5 ) / float( n ) * 2.0 - 1.0;
			vec3  spectrum = Rainbow > 0.0 ? max( vec3( 0.12 ), 1.0 - abs( wave - vec3( -0.66, 0.0, 0.66 ) ) * 1.15 ) : vec3( 1 );
			// Vrstni red čez stisnjeni del je premešan, sicer bi glajenje samo risalo barvne robove
			float slot = ( float( ( i + 1 ) * 2 % ( n + 1 ) ) - 0.5 ) / float( n ) - 0.5;
			c += Video( q + along * slot + fan * wave, lod ) * spectrum;
			weight += spectrum;
		}
		c /= weight;
	}

	// Razpršena svetloba: steklo ujame malo sija okolice slike, zato črnina v njem ni mrtva
	vec3  wide = BlurCubic( Mirror( q / vec2( A, 1.0 ) ), clamp( round( LodFor( max( 0.09, sigma * 2.2 ) ) - 1.0 ), 0.0, BlurLevels - 1.0 ) );
	c = mix( c, wide, g.scatter ) * g.tint * mix( vec3( 1 ), vec3( 0.80, 0.90, 0.87 ), min( shift.w * 2.0, 1.0 ) );
	c *= shift.z * ( 1.0 - Darken );

	c += ( wide * 1.1 + roomColour * 0.22 ) * misc.x * 4.0;
	if( Reflections > 0.0 )
	{
		float rough = clamp( g.gloss + g.sigma * 9.0, 0.0, 0.45 ), soft = min( g.gloss / 0.07, 1.0 );
		float m = misc.y * 4.0 + mirror.y * Lights( mirror.x, rough, soft, spread.x );
		if( kind == 3 )
			m += mirror.w * Lights( mirror.z, rough, soft, spread.y );
		c += roomColour * m * Reflections;
	}
	if( ChaseMode > 0 )
	{
		// Ugasne vse skupaj z odsevi, da je okno pri 0 res črno. Svetloba dobi barvo iz videa.
		float e = ChaseLevel( p, pane );
		float dim = mix( 1.0, mix( ChaseMix.y, 1.0, e ), ChaseMix.x ), flash = e * ChaseMix.x;
		c = c * dim * dim + ( c + wide + roomColour * 0.35 ) * ChaseMix.z * flash * flash;
	}
	return vec4( c, 1.0 );
}

void main()
{
	A = PictureSize.x / PictureSize.y;
	Px = 1.0 / PictureSize.y;
	ivec2 size = ivec2( PictureSize ), at = clamp( ivec2( uv * PictureSize ), ivec2( 0 ), size - 1 );
	vec2  p = uv * vec2( A, 1.0 );
	GlassType g = CurrentGlass();

	// Večina pikslov ima en zapis. Piksel na stiku dveh ploskev drugo stran prebere iz sosedovega.
	const ivec2 kDir[ 9 ] = ivec2[ 9 ]( ivec2( 0 ), ivec2( 1, 0 ), ivec2( 1, 1 ), ivec2( 0, 1 ), ivec2( -1, 1 ), ivec2( -1, 0 ), ivec2( -1, -1 ), ivec2( 0, -1 ), ivec2( 1, -1 ) );
	vec4  misc = texelFetch( MiscTexture, at, 0 ), mirror = texelFetch( MirrorTexture, at, 0 );
	vec2  spread = min( fwidth( mirror.xz ), vec2( 0.3 ) );
	int   code = int( misc.w * 65535.0 + 0.5 ), dir = code / 1764 % 9;
	float share = misc.z;
	vec4  c = vec4( 0 );
	for( int i = 0; i < 2; ++i )
	{
		vec2 foot = exp2( vec2( code / 42 % 42, code % 42 ) / 6.0 );
		c += Shade( p, texelFetch( ShiftTexture, at, 0 ), mirror, misc.xy, code / 1764 / 9, foot, spread, ChaseMode == 1 ? int( texelFetch( PaneTexture, at, 0 ).r * 65535.0 + 0.5 ) : 0, g ) * ( i == 0 ? share : 1.0 - share );
		if( dir == 0 )
			break;
		at = clamp( at + kDir[ dir ], ivec2( 0 ), size - 1 );
		p += 0.5 * vec2( kDir[ dir ] ) * Px;
		misc = texelFetch( MiscTexture, at, 0 );
		mirror = texelFetch( MirrorTexture, at, 0 );
		code = int( misc.w * 65535.0 + 0.5 );
	}

	// Prosojno: barva samo iz pokritega dela, nato premultiplicirana (sicer rob šipe zasije)
	vec3 rgb = c.a > 0.0 ? sqrt( clamp( c.rgb / c.a, 0.0, 1.0 ) ) : vec3( 0 );
	// Statičen dither pod polovico stopnje 8 bitov: brez pasov v motnem steklu, črna ostane 0
	uvec2 h = uvec2( gl_FragCoord.xy );
	uint  v = ( h.x * 1973u + h.y * 9277u ) * 26699u;
	v = ( v ^ ( v >> 15u ) ) * 2246822519u;
	rgb = max( rgb + ( float( v >> 8u ) / 16777216.0 - 0.5 ) * ( 0.98 / 255.0 ), 0.0 );
	fragColor = vec4( min( rgb, vec3( 1.0 ) ) * c.a, c.a );
}
