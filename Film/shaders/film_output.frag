// What the host sees, in this order (film order: the light scatters in the
// emulsion, then the grain is what records it):
//
//   1. Trails  -- base = max( input, max( trail - current, 0 ) ), both half-res
//                 (film_highlights.frag): an afterimage only where a
//                 highlight has left; a still picture is unchanged.
//   2. Glow    -- the summed pyramid's rgb, screened over the base. The last
//                 step of the upsample (level 0 + Spread * tent( level 1 ))
//                 is done here rather than in its own half-res pass.
//   3. Halation-- the pyramid's halation channel MINUS the sharp halation
//                 source at this pixel, so it sits around a highlight and not
//                 on it, tinted red-orange and screened over too. Screen adds
//                 most where the picture is dark, which is where real
//                 halation shows ("added under" the image).
//   4. Grain   -- zero-mean noise, strongest in the mid-tones and fading to
//                 nothing at pure black and pure white: black stays black on
//                 an LED wall instead of fizzing, and blown highlights stay
//                 clean, as on a real print.
//   5. Mix     -- with the untouched input.
//
// Textures are premultiplied. Glow and halation are light, so they also raise
// alpha where they spill past a transparent edge (a logo on transparency gets
// its glow); colour never exceeds alpha. Every stage is skipped outright at 0,
// so with all of them off the output is bit-exact the input.
uniform sampler2D InputTexture;// padded: read through MaxUV
uniform sampler2D TrailTexture;  // half resolution, float
uniform sampler2D CurrentTexture;// this frame's highlights, half resolution, float
uniform sampler2D BloomFine;     // pyramid level 0, half resolution
uniform sampler2D BloomCoarse;   // level 1 with every coarser level summed in
uniform vec2 CoarseTexel;        // 1 / level 1 size
uniform vec4 Spread;             // rgb glow, a halation (as in film_up.frag)
uniform int HasCoarse;           // 0 when the pyramid is a single level
uniform vec2 MaxUV;
uniform vec2 PictureSize;      // px
uniform int UseTrails;
uniform int UseBloom;
uniform float GlowGain;        // amount * gain * pyramid normalisation
uniform float HaloGain;        // amount * gain (applied after the subtraction)
uniform float HaloNorm;        // pyramid normalisation of the halation channel
uniform vec3 HaloTint;
uniform float Threshold;
uniform float Knee;
uniform float GrainSigma;      // std dev in mid-tones, 0 = off
uniform float GrainSize;       // px per grain cell
uniform float GrainColor;      // 0 = monochrome grain, 1 = independent per channel
uniform int GrainSeed;         // changes 24 times a second
uniform float Mix;             // 0..1

in vec2 uv;
out vec4 fragColor;

// PCG3D (Jarzynski & Olano 2020): a full-avalanche integer hash, so the grain
// shows no lattice pattern or diagonal streaks at any size.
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

// Four independent zero-mean, unit-variance values at one lattice point:
// x = the monochrome grain, yzw = per-channel grain.
vec4 Lattice( ivec2 cell )
{
	uint  seed = uint( GrainSeed );
	uvec3 a    = Pcg3d( uvec3( uvec2( cell ), seed ) );
	uvec3 b    = Pcg3d( uvec3( uvec2( cell ), seed ^ 0x9e3779b9u ) );
	// Uniform on [-1, 1] has variance 1/3; sqrt(3) makes it 1.
	vec4 u = vec4( float( b.x >> 8u ), float( a.x >> 8u ), float( a.y >> 8u ), float( a.z >> 8u ) ) / 16777215.0;
	return ( u * 2.0 - 1.0 ) * 1.7320508;
}

// Value noise over a lattice of GrainSize-pixel cells. Interpolating averages
// neighbours and lowers the variance between lattice points, so the result is
// divided by the interpolation's own standard deviation: Grain means the same
// strength at every Grain Size, only the clump size changes. At size 1 every
// pixel is exactly one lattice point (f = 0), i.e. per-pixel grain.
vec4 GrainNoise( vec2 pixel )
{
	vec2  q  = ( pixel - 0.5 ) / max( GrainSize, 1.0 );
	ivec2 i  = ivec2( floor( q ) );
	vec2  f  = q - floor( q );
	f        = f * f * ( 3.0 - 2.0 * f );
	vec4 n00 = Lattice( i );
	vec4 n10 = Lattice( i + ivec2( 1, 0 ) );
	vec4 n01 = Lattice( i + ivec2( 0, 1 ) );
	vec4 n11 = Lattice( i + ivec2( 1, 1 ) );
	vec4 n   = mix( mix( n00, n10, f.x ), mix( n01, n11, f.x ), f.y );
	vec2 w2  = ( 1.0 - f ) * ( 1.0 - f ) + f * f;// sum of squared weights per axis
	return n / sqrt( w2.x * w2.y );
}

// Grain visibility against luminance: 0 at black and white, full from about
// 0.28 to 0.72. l * (1 - l) * 5 is the parabola film-grain tools use for a
// "mid-tone" response, clipped flat so mid-greys all get the same grain.
float GrainResponse( float l )
{
	return clamp( l * ( 1.0 - l ) * 5.0, 0.0, 1.0 );
}

void main()
{
	vec4 source = texture( InputTexture, uv * MaxUV );
	vec4 base   = source;

	// 1. Trails
	if( UseTrails != 0 )
	{
		// Lighten, not add: an afterimage only shows where it is brighter than
		// what is there now, so a faded trail disappears under a brighter
		// background instead of piling on top of it.
		vec4 afterimage = max( texture( TrailTexture, uv ) - texture( CurrentTexture, uv ), 0.0 );
		base            = max( base, afterimage );
		base.a          = max( base.a, max( base.r, max( base.g, base.b ) ) );// an afterimage on transparency brings its own alpha
	}

	vec3  colour = base.rgb;
	float alpha  = base.a;

	// 2 + 3. Glow and halation, screened
	if( UseBloom != 0 )
	{
		vec4 bloom = texture( BloomFine, uv );
		if( HasCoarse != 0 )
		{
			vec2 d    = CoarseTexel;
			vec4 tent = 4.0 * texture( BloomCoarse, uv )
			          + 2.0 * ( texture( BloomCoarse, uv + vec2( d.x, 0.0 ) ) + texture( BloomCoarse, uv - vec2( d.x, 0.0 ) )
			                  + texture( BloomCoarse, uv + vec2( 0.0, d.y ) ) + texture( BloomCoarse, uv - vec2( 0.0, d.y ) ) )
			          + texture( BloomCoarse, uv + vec2( d.x, d.y ) ) + texture( BloomCoarse, uv - vec2( d.x, d.y ) )
			          + texture( BloomCoarse, uv + vec2( d.x, -d.y ) ) + texture( BloomCoarse, uv + vec2( -d.x, d.y ) );
			bloom += Spread * ( tent / 16.0 );
		}
		vec3  light = bloom.rgb * GlowGain;
		float mask  = HighlightMask( base, Threshold, Knee );
		float sharp = Luma( base.rgb ) * mask * mask;// the same signal film_highlights.frag sends down
		float halo  = max( bloom.a * HaloNorm - sharp, 0.0 );
		light += HaloTint * ( halo * HaloGain );
		light        = clamp( light, 0.0, 1.0 );
		float lightA = max( light.r, max( light.g, light.b ) );
		colour       = colour + light - colour * light;
		alpha        = alpha + lightA - alpha * lightA;
	}

	// 4. Grain, on the straight colour's luminance, added premultiplied
	if( GrainSigma > 0.0 )
	{
		vec4  n      = GrainNoise( uv * PictureSize );
		vec3  grain  = mix( vec3( n.x ), n.yzw, GrainColor ) / sqrt( ( 1.0 - GrainColor ) * ( 1.0 - GrainColor ) + GrainColor * GrainColor );
		float l      = Luma( colour / max( alpha, 1e-4 ) );
		colour       = clamp( colour + grain * ( GrainSigma * GrainResponse( l ) * alpha ), 0.0, alpha );
	}

	// 5. Mix
	fragColor = mix( source, vec4( colour, alpha ), Mix );
}
