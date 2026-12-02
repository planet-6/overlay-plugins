// What the host sees: the background, the box fills, the dark halo round the
// labels, then the lines and labels in the one colour, then Mix against the
// untouched input.
//
//   Background 0 Clip, 1 Dimmed (the clip at Dim), 2 Black, 3 Transparent
//   Fill       0 None, 1 Tint (the colour at 25 % inside each box),
//              2 Invert (the clip inverted inside each box)
//
// Everything is premultiplied: Color arrives premultiplied, inverting is
// alpha - rgb, and the lines are laid "over" with their own alpha, so on a
// Transparent background they reach the host as the only opaque thing.
uniform sampler2D InputTexture;
uniform sampler2D OverlayTexture;// R = lines/labels coverage, G = fill, B = label halo
uniform vec2 MaxUV;
uniform int Background;
uniform int FillMode;
uniform vec4 Color;               // premultiplied
uniform float Dim;
uniform float Mix;                // 0..1
uniform int HasOverlay;

in vec2 uv;
out vec4 fragColor;

void main()
{
	vec4 source = texture( InputTexture, uv * MaxUV );

	vec4 base;
	if( Background == 1 )
		base = vec4( source.rgb * Dim, source.a );
	else if( Background == 2 )
		base = vec4( 0.0, 0.0, 0.0, 1.0 );
	else if( Background == 3 )
		base = vec4( 0.0 );
	else
		base = source;

	vec3 overlay = HasOverlay == 1 ? texture( OverlayTexture, uv ).rgb : vec3( 0.0 );

	if( FillMode == 1 )
		base = base * ( 1.0 - 0.25 * overlay.g * Color.a ) + Color * 0.25 * overlay.g;
	else if( FillMode == 2 )
		base = mix( base, vec4( source.a - source.rgb, source.a ), overlay.g );

	// The label halo: black laid over at 80 %, so text stays readable over a
	// bright blob (and over Transparent it carries its own alpha).
	base        = base * ( 1.0 - 0.8 * overlay.b ) + vec4( 0.0, 0.0, 0.0, 0.8 * overlay.b );
	vec4 marked = base * ( 1.0 - overlay.r * Color.a ) + Color * overlay.r;
	fragColor   = mix( source, marked, Mix );
}
