// Pass 2 (only for a large Radius): a 2x box downsample of the work picture,
// repeated once per level the Kuwahara tap step needs.
//
// One linear tap at the centre of a destination texel lands on the corner
// between four source texels and averages exactly those 2x2. The source is
// our own texture, sized to the picture, so CLAMP_TO_EDGE is the right edge
// rule and nothing from outside the picture can come in.
uniform sampler2D SourceTexture;

in vec2 uv;
out vec4 fragColor;

void main()
{
	fragColor = texture( SourceTexture, uv );
}
