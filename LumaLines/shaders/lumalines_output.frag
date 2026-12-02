// What the host sees: the lines over the chosen background, plus Glow as
// added light, then Mix against the untouched input.
//
//   Background 0 Black       -- opaque black, the classic CRT
//              1 Clip        -- the clip at Clip Level behind the lines
//              2 Transparent -- only the lines, for layering over lower layers
//
// Everything is premultiplied; the lines texture is already premultiplied
// coverage, so "over" is lines + background * ( 1 - lines.a ).
uniform sampler2D InputTexture;// padded: read through MaxUV
uniform sampler2D LinesTexture;
uniform sampler2D GlowTexture;
uniform vec2 MaxUV;
uniform int Background;
uniform float ClipLevel;// 0..1
uniform float Glow;     // 0..~1.5
uniform float Mix;      // 0..1

in vec2 uv;
out vec4 fragColor;

void main()
{
	vec4 source = texture( InputTexture, uv * MaxUV );
	vec4 lines  = texture( LinesTexture, uv );

	vec4 back = vec4( 0.0, 0.0, 0.0, 1.0 );
	if( Background == 1 )
		back = vec4( source.rgb * ClipLevel, 1.0 );
	else if( Background == 2 )
		back = vec4( 0.0 );

	vec4 colour = lines + back * ( 1.0 - lines.a );
	if( Glow > 0.0 )
	{
		vec4 g     = texture( GlowTexture, uv ) * Glow;
		colour.rgb = colour.rgb + g.rgb;
		// Glow is light: over a transparent background it must bring its own
		// alpha, or premultiplied rgb > a would blow out downstream.
		colour.a   = max( colour.a, max( colour.r, max( colour.g, colour.b ) ) );
		colour     = min( colour, vec4( 1.0 ) );
	}

	fragColor = mix( source, colour, Mix );
}
