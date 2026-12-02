// The wall bitmask: one bit per work pixel, 32 pixels (8 packed key texels)
// per output texel. Bit set = the pixel is a wall (key < 0). Lets the init
// pass and Feather find a span's ends in a word or two instead of a walk.
uniform sampler2D KeyTexture;

out uint wallBits;

void main()
{
	ivec2 w    = ivec2( gl_FragCoord.xy );
	uint  bits = 0u;
	for( int i = 0; i < 8; ++i )
	{
		int  g = w.x * 8 + i;
		vec4 k = 4 * g < WorkWidth ? texelFetch( KeyTexture, ivec2( g, w.y ), 0 ) : vec4( -1.0 );
		uvec4 wall = uvec4( lessThan( k, vec4( 0.0 ) ) );
		bits |= ( wall.x | ( wall.y << 1u ) | ( wall.z << 2u ) | ( wall.w << 3u ) ) << uint( 4 * i );
	}
	wallBits = bits;
}
