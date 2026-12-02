// What the host sees: the points over the chosen background, plus Glow as
// added light, then Mix against the untouched input.
//
//   Background 0 Black       -- opaque black, the classic point-cloud void
//              1 Clip        -- the clip at Clip Level behind the points
//              2 Transparent -- only the points, for layering over lower layers
//
// Everything is premultiplied; the points texture is already premultiplied
// coverage, so "over" is points + background * ( 1 - points.a ).
uniform sampler2D InputTexture;// padded: read through MaxUV
uniform sampler2D PointsTexture;
uniform sampler2D GlowTexture;
uniform vec2 MaxUV;
uniform int Background;
uniform float ClipLevel;// 0..1
uniform float Glow;     // 0..~2
uniform float Mix;      // 0..1

in vec2 uv;
out vec4 fragColor;

void main()
{
	vec4 source = texture( InputTexture, uv * MaxUV );
	// Mix 0 is the input bit for bit: no arithmetic on it at all.
	if( Mix <= 0.0 )
	{
		fragColor = source;
		return;
	}
	vec4 points = min( texture( PointsTexture, uv ), vec4( 1.0 ) );

	vec4 back = vec4( 0.0, 0.0, 0.0, 1.0 );
	if( Background == 1 )
		back = vec4( source.rgb * ClipLevel, 1.0 );
	else if( Background == 2 )
		back = vec4( 0.0 );

	vec4 colour = points + back * ( 1.0 - points.a );
	if( Glow > 0.0 )
	{
		vec4 g     = texture( GlowTexture, uv ) * Glow;
		colour.rgb = colour.rgb + g.rgb;
		// Glow is light: over a transparent background it must bring its own
		// alpha, or premultiplied rgb > a would blow out downstream.
		colour.a = max( colour.a, max( colour.r, max( colour.g, colour.b ) ) );
	}
	// Additive points can sum past 1; premultiplied rgb must never exceed a.
	colour     = min( colour, vec4( 1.0 ) );
	colour.rgb = min( colour.rgb, vec3( colour.a ) );

	fragColor = mix( source, colour, Mix );
}
