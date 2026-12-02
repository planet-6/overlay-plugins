// Mix 0: the input, untouched -- texelFetch at the pixel's own integer
// coordinate, so the output is bit-exact.
uniform sampler2D InputTexture;

in vec2 uv;
out vec4 fragColor;

void main()
{
	ivec2 size = ivec2( PictureSize );
	fragColor  = texelFetch( InputTexture, clamp( ivec2( floor( uv * PictureSize ) ), ivec2( 0 ), size - 1 ), 0 );
}
