// P6 Overlay Slit: every pixel shows the clip from a different moment.
//
// Per pixel: the delay MAP gives a fraction 0..1 (0 = live, 1 = the full
// Delay); Reverse / Curve / Steps reshape it; the age table (filled on the CPU
// once a frame, SlitMath FillAgeTable) turns it into a fractional age in
// frames; the slot table says where each whole age lives in the history
// (indexed by cycle position, RingHead - age, so it only changes when the
// history's structure does -- SlitMath History::CycleOrder); the
// two neighbouring frames are cross-faded by the fractional part. That
// cross-fade is what keeps a slit-scan from breaking into one hard band per
// captured frame.
//
// Age 0 is the LIVE input at full resolution, not the history's copy of it
// (Delayer's rule): the live end of the map stays sharp at any Quality.
uniform sampler2D InputTexture;// this frame, padded: read through MaxUV
uniform vec2 MaxUV;
uniform vec2 PictureSize;      // px

uniform sampler2D AgeTable;    // AgeTableSize x 1, R32F: fraction -> age
uniform int AgeTableSize;
uniform sampler2D SlotTable;   // RingLength x 1, RG32F: cycle position -> (chunk, layer)
uniform int HistoryFrames;     // frames held, age 0 included
uniform int RingHead;          // cycle position of the newest frame (age 0)
uniform int RingLength;        // history capacity: the cycle wraps here

uniform int MapMode;           // 0 Rows, 1 Columns, 2 Radius, 3 Angle, 4 Luma
uniform int Reverse;
uniform float CurveExponent;   // 4^-Curve, from the CPU
uniform int Steps;             // < 2 = smooth
uniform vec2 Center;           // 0..1, y from the TOP like the composition
uniform float Mix;             // 0..1

// The history: up to 10 GL_TEXTURE_2D_ARRAY chunks (SlitMath kMaxChunks),
// each on its own texture unit. Separate samplers and a constant-index
// branch, never a sampler array indexed per pixel: GLSL 4.10 only allows
// dynamically uniform indices into sampler arrays, and on a slit-scan
// neighbouring rows routinely live in different chunks.
uniform sampler2DArray Ring0;
uniform sampler2DArray Ring1;
uniform sampler2DArray Ring2;
uniform sampler2DArray Ring3;
uniform sampler2DArray Ring4;
uniform sampler2DArray Ring5;
uniform sampler2DArray Ring6;
uniform sampler2DArray Ring7;
uniform sampler2DArray Ring8;
uniform sampler2DArray Ring9;

in vec2 uv;
out vec4 fragColor;

const float kTwoPi = 6.28318530718;

// textureLod, not texture: this runs in non-uniform control flow, where
// implicit derivatives are undefined. The history has no mipmaps, so level 0
// is exactly what texture() would read.
vec4 SampleHistory( int chunk, float layer, vec2 p )
{
	vec3 c = vec3( p, layer );
	if( chunk == 0 ) return textureLod( Ring0, c, 0.0 );
	if( chunk == 1 ) return textureLod( Ring1, c, 0.0 );
	if( chunk == 2 ) return textureLod( Ring2, c, 0.0 );
	if( chunk == 3 ) return textureLod( Ring3, c, 0.0 );
	if( chunk == 4 ) return textureLod( Ring4, c, 0.0 );
	if( chunk == 5 ) return textureLod( Ring5, c, 0.0 );
	if( chunk == 6 ) return textureLod( Ring6, c, 0.0 );
	if( chunk == 7 ) return textureLod( Ring7, c, 0.0 );
	if( chunk == 8 ) return textureLod( Ring8, c, 0.0 );
	return textureLod( Ring9, c, 0.0 );
}

// haveLive: zivi vhod je ze prebran (glej main). Sicer se prebere le tu, za
// piksle starosti 0; textureLod, ker je to neenoten tok (vhod nima mipmap,
// zato je raven 0 natanko to, kar bi prebral texture()).
vec4 FrameAtAge( int age, vec4 live, bool haveLive, vec2 p )
{
	if( age <= 0 || HistoryFrames <= 1 )
		return haveLive ? live : textureLod( InputTexture, p * MaxUV, 0.0 );
	int pos = RingHead - min( age, HistoryFrames - 1 );
	if( pos < 0 )
		pos += RingLength;
	vec2 s = texelFetch( SlotTable, ivec2( pos, 0 ), 0 ).xy;
	return SampleHistory( int( s.x + 0.5 ), s.y, p );
}

// Same formulas as slit::RawFraction (SlitMath.cpp); the tests hold the two
// against each other through the real plugin.
float MapFraction( vec2 p, vec4 live )
{
	// Pixel coordinates with y from the TOP: the composition's convention,
	// so "Rows" starts at the top of the picture and Center Y 0 is the top.
	vec2 px = vec2( p.x, 1.0 - p.y ) * PictureSize;// pixel centres: i + 0.5
	if( MapMode == 0 )
		return PictureSize.y > 1.0 ? clamp( ( px.y - 0.5 ) / ( PictureSize.y - 1.0 ), 0.0, 1.0 ) : 0.0;
	if( MapMode == 1 )
		return PictureSize.x > 1.0 ? clamp( ( px.x - 0.5 ) / ( PictureSize.x - 1.0 ), 0.0, 1.0 ) : 0.0;
	if( MapMode == 4 )
		return clamp( dot( live.rgb, vec3( 0.2126, 0.7152, 0.0722 ) ), 0.0, 1.0 );

	vec2 o = clamp( Center, 0.0, 1.0 ) * PictureSize;
	vec2 d = px - o;
	if( MapMode == 2 )
	{
		// Pixels, not uv, so a circle stays a circle on a wide picture;
		// normalised by the farthest corner so the picture spans 0..1
		// wherever the centre is.
		vec2  far   = max( o, PictureSize - o );
		float reach = length( far );
		return reach > 0.0 ? clamp( length( d ) / reach, 0.0, 1.0 ) : 0.0;
	}
	// Angle: 0 straight up, growing clockwise on screen.
	float a = atan( d.x, -d.y );
	if( a < 0.0 )
		a += kTwoPi;
	return clamp( a / kTwoPi, 0.0, 1.0 );
}

void main()
{
	// Clamp to the picture before reading the padded input: a sample past its
	// edge would read the padding (Difference's trap).
	vec2 halfTexel = 0.5 / PictureSize;
	vec2 p         = clamp( uv, halfTexel, vec2( 1.0 ) - halfTexel );
	// Zivi vhod je potreben za Luma, za Mix pod 100 % in brez zgodovine; sicer
	// le v pikslih starosti 0 (FrameAtAge). Pri Mix 100 je mix( live, c, 1.0 )
	// natanko c, zato ga ne beremo vnaprej: pri 4K 33 MB manj branja na sliko.
	bool haveLive  = MapMode == 4 || Mix < 1.0 || HistoryFrames <= 1;
	vec4 live      = haveLive ? textureLod( InputTexture, p * MaxUV, 0.0 ) : vec4( 0.0 );

	// ---- The map, reshaped (slit::ShapeFraction) ----
	float f = MapFraction( p, live );
	if( Reverse != 0 )
		f = 1.0 - f;
	f = pow( max( f, 0.0 ), CurveExponent );
	if( Steps >= 2 )
		f = min( floor( f * float( Steps ) ), float( Steps - 1 ) ) / float( Steps - 1 );

	// ---- Fraction -> fractional age, linear between table samples ----
	// texelFetch and our own mix rather than a linear-filtered float texture:
	// exact, and no reliance on 32-bit float filtering.
	float x  = f * float( AgeTableSize - 1 );
	int   i0 = int( floor( x ) );
	int   i1 = min( i0 + 1, AgeTableSize - 1 );
	float a0 = texelFetch( AgeTable, ivec2( i0, 0 ), 0 ).r;
	float a1 = texelFetch( AgeTable, ivec2( i1, 0 ), 0 ).r;
	float age = mix( a0, a1, x - float( i0 ) );

	// ---- Cross-fade the two neighbouring frames ----
	int   whole = int( floor( age ) );
	float t     = age - float( whole );
	vec4  c     = FrameAtAge( whole, live, haveLive, p );
	if( t > 1.0 / 512.0 )
		c = mix( c, FrameAtAge( whole + 1, live, haveLive, p ), t );

	// Textures are premultiplied, and so is every frame in the history: a
	// straight mix of premultiplied colours is the correct blend.
	fragColor = haveLive ? mix( live, c, Mix ) : c;
}
