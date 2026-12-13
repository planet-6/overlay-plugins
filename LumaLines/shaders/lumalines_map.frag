// The luma map: one texel per vertex of the raster, Samples wide and Rows
// high, holding the average premultiplied colour of the picture under that
// vertex. Everything the line pass needs is then one texelFetch per vertex
// instead of dozens of input taps repeated for every vertex and its two
// neighbours.
//
// Each texel averages a box: across, the gap to the next vertex plus Smoothing
// px either side (smoothing the luma ALONG the line, the classic control that
// turns a jagged edge into a ramp); up, the whole band between this line and
// the next, so a picture finer than the line spacing is averaged rather than
// aliased -- a thin bright stripe between two lines still lifts both a little
// instead of flickering in and out as it moves.
uniform sampler2D InputTexture;// padded hardware texture: read through MaxUV
uniform vec2 MaxUV;
uniform vec2 TexelSize;        // 1 / input picture size
uniform int Samples;
uniform int Rows;
uniform float SpanU;           // half the box across, in u
uniform float SpanV;           // half the box up, in v
uniform int TapsU;             // 2..9: one tap per ~2 input px of the box (linear
uniform int TapsV;             // 2..5   filtering averages the pixel pair between)
uniform int GeneralLoop;       // samo testi: 1 = vedno splosna zanka (primerjava poti)

out vec4 fragColor;

// Clamped to the picture: past it lies the padding of the hardware texture
// (Difference's edge bug), not more picture. `precise` na polozajih in vsoti
// prepove prevajalniku drugacno zdruzevanje mnozenj in sestevanj, zato dasta
// splosna zanka in razvite zanke spodaj isti rezultat po specifikaciji GLSL,
// ne le po danasnjem prevajalniku.
#define TAP_POSITION( a, b )                                                                         \
	precise float du = ( float( a ) / float( TapsU - 1 ) * 2.0 - 1.0 ) * SpanU;                      \
	precise float dv = ( ( float( b ) + 0.5 ) / float( TapsV ) * 2.0 - 1.0 ) * SpanV;                \
	precise vec2  p  = clamp( vec2( u + du, v + dv ), TexelSize * 0.5, vec2( 1.0 ) - TexelSize * 0.5 );

// Splosna zanka: en odtipek za drugim.
#define SUM_GENERAL()                                                                                \
	for( int a = 0; a < TapsU; ++a )                                                                 \
		for( int b = 0; b < TapsV; ++b )                                                             \
		{                                                                                            \
			TAP_POSITION( a, b )                                                                     \
			sum += texture( InputTexture, p * MaxUV );                                               \
		}

// Razvita zanka za TapsV = N: odtipki stolpca se najprej preberejo v polje
// (stalna meja, zato gredo vsi hkrati na pot), nato sestejejo v istem vrstnem
// redu kot v splosni zanki. Pri 4K prehod tako ne caka na vsako branje.
#define SUM_COLUMNS( N )                                                                             \
	for( int a = 0; a < TapsU; ++a )                                                                 \
	{                                                                                                \
		vec4 t[ N ];                                                                                 \
		for( int b = 0; b < N; ++b )                                                                 \
		{                                                                                            \
			TAP_POSITION( a, b )                                                                     \
			t[ b ] = texture( InputTexture, p * MaxUV );                                             \
		}                                                                                            \
		for( int b = 0; b < N; ++b )                                                                 \
			sum += t[ b ];                                                                           \
	}

void main()
{
	int j = int( gl_FragCoord.x );
	int r = int( gl_FragCoord.y );
	// Vertices run edge to edge (u = 0 and u = 1 both drawn); rows sit at
	// band centres. Must match Project() in lumalines_lines.vert.
	float u = float( j ) / float( Samples - 1 );
	float v = ( float( r ) + 0.5 ) / float( Rows );

	// CPU vedno poslje TapsV 2..5; test TestMapTapPaths primerja vsako
	// razvito pot s splosno zanko (GeneralLoop = 1), bit za bitom.
	precise vec4 sum = vec4( 0.0 );
	if( GeneralLoop != 0 )
		SUM_GENERAL()
	else if( TapsV == 5 )
		SUM_COLUMNS( 5 )
	else if( TapsV == 4 )
		SUM_COLUMNS( 4 )
	else if( TapsV == 3 )
		SUM_COLUMNS( 3 )
	else if( TapsV == 2 )
		SUM_COLUMNS( 2 )
	else
		SUM_GENERAL()
	fragColor = sum / float( TapsU * TapsV );
}
