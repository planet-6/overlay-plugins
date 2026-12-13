// What the host sees: the blurred luminance through Low / High / Gamma, plus
// motion heat and sensor grain, looked up in the palette texture.
//
//   t    = clamp( ( luma - Low ) / ( High - Low ), 0, 1 ) ^ ( 1 / Gamma )
//          (the same formula as HeatMath::HeatFromLuma; the test compares them)
//   t   += MotionAmount * heat + grain
//   out  = palette( t ), premultiplied by the input's alpha, alpha kept
//
// Mix blends with the untouched input; Mix 0 returns it bit for bit.
uniform sampler2D InputTexture;  // padded, premultiplied: read through MaxUV
uniform sampler2D LumaTexture;   // ( blurred luma * a, blurred a )
uniform sampler2D TrailTexture;  // motion heat, R16F
uniform sampler2D PaletteTexture;// PaletteWidth x palettes, one row each
uniform vec2 MaxUV;
uniform vec2 PictureSize;        // px
uniform float PaletteRow;        // ( index + 0.5 ) / count: the centre of our row
uniform float PaletteWidth;
uniform float Low;
uniform float High;
uniform float Gamma;
uniform float MinLevelSpan;
uniform float MotionAmount;      // 0..1
uniform float NoiseAmount;       // +- this much of the palette at most
uniform float NoiseCell;         // px per grain
uniform int Seed;                // frame counter
uniform float Mix;               // 0..1
uniform int LumaFromInput;       // 1: Blur 0 and Motion 0 -- no luma buffer, read the input itself

in vec2 uv;
out vec4 fragColor;

// pcg3d (Jarzynski & Olano 2020): a good integer hash, no sin() banding.
uvec3 Pcg3d( uvec3 v )
{
	v = v * 1664525u + 1013904223u;
	v.x += v.y * v.z;
	v.y += v.z * v.x;
	v.z += v.x * v.y;
	v ^= v >> 16u;
	v.x += v.y * v.z;
	v.y += v.z * v.x;
	v.z += v.x * v.y;
	return v;
}

float Hash( ivec2 cell, int seed )
{
	return float( Pcg3d( uvec3( ivec3( cell, seed ) ) ).x ) * ( 1.0 / 4294967295.0 );
}

// Value noise on NoiseCell-sized cells, smoothly interpolated: the grain of a
// low-resolution sensor scaled up, not crisp video noise.
float ValueNoise( vec2 p, int seed )
{
	vec2  i = floor( p );
	vec2  f = p - i;
	vec2  s = f * f * ( 3.0 - 2.0 * f );
	ivec2 c = ivec2( i );
	float a = Hash( c, seed ), b = Hash( c + ivec2( 1, 0 ), seed );
	float d = Hash( c + ivec2( 0, 1 ), seed ), e = Hash( c + ivec2( 1, 1 ), seed );
	return mix( mix( a, b, s.x ), mix( d, e, s.x ), s.y );
}

void main()
{
	vec4 source = texture( InputTexture, uv * MaxUV );
	if( Mix <= 0.0 )
	{
		// Mix 0: mix( source, ..., 0 ) je source, zato ostalega (svetlost,
		// paleta, šum) sploh ne računamo. Enotna veja: isti bajti, manj dela.
		fragColor = source;
		return;
	}

	// The same ( luma * a, a ) the luma pass would have stored, taken from the
	// input sample this pass reads anyway when there is nothing to blur.
	vec2  la   = LumaFromInput == 1 ? vec2( dot( source.rgb, vec3( 0.2126, 0.7152, 0.0722 ) ), source.a )
	                                : texture( LumaTexture, uv ).rg;
	float luma = la.y > 1e-4 ? la.x / la.y : 0.0;

	float span = High - Low;
	if( abs( span ) < MinLevelSpan )
		span = span < 0.0 ? -MinLevelSpan : MinLevelSpan;
	float t = pow( clamp( ( luma - Low ) / span, 0.0, 1.0 ), 1.0 / max( Gamma, 0.01 ) );

	if( MotionAmount > 0.0 )// uniform branch: no trail fetch while Motion is 0
		t += MotionAmount * texture( TrailTexture, uv ).r;

	if( NoiseAmount > 0.0 )
	{
		vec2 p = uv * PictureSize / NoiseCell;
		// Frame-to-frame grain, plus a fixed column pattern: uncooled
		// microbolometers read out by column, and their faint vertical
		// streaks are a large part of why a picture reads as "thermal".
		float grain  = ValueNoise( p, Seed ) - 0.5;
		float column = Hash( ivec2( int( floor( p.x ) ), 0 ), 7919 ) - 0.5;
		t += ( grain * 0.8 + column * 0.35 ) * 2.0 * NoiseAmount;
	}
	t = clamp( t, 0.0, 1.0 );

	// Texel centres: t = 0 hits texel 0 and t = 1 texel 255 exactly, so the
	// palette's own end colours come out, not a blend toward the clamp edge.
	vec3 heat = texture( PaletteTexture, vec2( ( 0.5 + t * ( PaletteWidth - 1.0 ) ) / PaletteWidth, PaletteRow ) ).rgb;

	fragColor = mix( source, vec4( heat * source.a, source.a ), Mix );
}
