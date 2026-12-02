// Luma source, step 1: the input's brightness into our own R16F buffer, whose
// mip chain the field pass then reads at the level that matches Scale. The
// mips are the blur: a gradient of the raw picture is all edges and noise,
// and an image pushed by that only jitters.
//
// The buffer is HALF the picture's size: each texel's centre falls on the
// corner of a 2x2 block of picture pixels, so one bilinear tap is their box
// average -- the full-resolution level was never sampled (Scale >= 16 means
// level >= 1), so it is not rendered.
//
// The input is premultiplied, so a transparent part reads as dark -- it does
// not push, which is what a cut-out shape should do.
uniform sampler2D InputTexture;// padded: read through MaxUV
uniform vec2 MaxUV;
uniform vec2 TexelSize;// 1 / picture size

in vec2 uv;
out vec4 fragColor;

void main()
{
	// Clamped half a picture texel inside, so an odd-sized picture's last
	// block cannot reach into the padding (a no-op for even sizes).
	vec2 q    = clamp( uv, 0.5 * TexelSize, vec2( 1.0 ) - 0.5 * TexelSize );
	vec3 c    = texture( InputTexture, q * MaxUV ).rgb;
	fragColor = vec4( dot( c, vec3( 0.2126, 0.7152, 0.0722 ) ), 0.0, 0.0, 1.0 );
}
