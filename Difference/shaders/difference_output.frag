// What the host sees. The trail is per channel; its strongest channel is the
// "how much moved here" mask, so a red-only change still counts as movement.
// Za Clip in Mask plugin hrani le ta najmočnejši kanal (R16F, bran kot
// r, r, r), zato isti max( r, g, b ) spodaj da isto masko.
//
//   0 Clip       -- the clip itself, only where it moved; black elsewhere
//   1 Difference -- the coloured difference trail (the classic frame-diff look)
//   2 Mask       -- white where it moved, for keying or as a Mask Blend source
//
// Textures are premultiplied, so every mode scales colour by the input's
// alpha and keeps that alpha: a still part becomes opaque black, not a hole.
// Mix blends with the untouched input.
uniform sampler2D InputTexture;
uniform sampler2D TrailTexture;
uniform vec2 MaxUV;
uniform int OutputMode;
uniform float Mix;// 0..1

in vec2 uv;
out vec4 fragColor;

void main()
{
	vec4 source = texture( InputTexture, uv * MaxUV );
	vec3 trail  = clamp( texture( TrailTexture, uv ).rgb, 0.0, 1.0 );
	float mask  = max( trail.r, max( trail.g, trail.b ) );

	vec3 colour;
	if( OutputMode == 1 )
		colour = trail * source.a;
	else if( OutputMode == 2 )
		colour = vec3( mask ) * source.a;
	else
		colour = source.rgb * mask;

	fragColor = mix( source, vec4( colour, source.a ), Mix );
}
