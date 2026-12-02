// Analysis, step 2: the coverage mask the CPU reads back (160 x 90 for a 16:9
// picture, one byte per cell). Each cell is four sub-cells of the value grid;
// each sub-cell is blurred by Softness, then thresholded with a narrow soft
// step, and the cell stores the fraction above the threshold.
//
// Blur before the threshold (the "blur, threshold, blur" advice of the
// TouchDesigner blob tutorials): single specks fall under it and a ragged
// shape becomes one blob instead of a dozen. Coverage rather than 0/1 lets the
// CPU place a box edge inside a cell, which is what keeps a 12 px cell from
// making every box jump in 12 px steps.
uniform sampler2D ValueTexture;// linear filtered, our own buffer: no padding
uniform vec2 ValueTexel;       // 1 / value grid size
uniform float Softness;        // blur radius, value-grid texels
uniform float Threshold;

in vec2 uv;
out vec4 fragColor;

float Value( vec2 p )
{
	return texture( ValueTexture, p ).r;
}

float Soft( vec2 p )
{
	if( Softness < 0.01 )
		return Value( p );
	// 9 taps: centre, 4 at the radius, 4 diagonals at 0.7 of it (Difference's kernel).
	vec2 r = ValueTexel * Softness;
	vec2 q = r * 0.7071;
	return Value( p ) * 0.2
	     + ( Value( p + vec2( r.x, 0.0 ) ) + Value( p - vec2( r.x, 0.0 ) )
	       + Value( p + vec2( 0.0, r.y ) ) + Value( p - vec2( 0.0, r.y ) ) ) * 0.1
	     + ( Value( p + q ) + Value( p - q ) + Value( p + vec2( q.x, -q.y ) ) + Value( p + vec2( -q.x, q.y ) ) ) * 0.1;
}

float Above( vec2 p )
{
	return smoothstep( Threshold - 0.02, Threshold + 0.02, Soft( p ) );
}

void main()
{
	vec2  h        = ValueTexel * 0.5;// sub-cell centres sit half a value texel from the cell centre
	float coverage = ( Above( uv + vec2( -h.x, -h.y ) ) + Above( uv + vec2( h.x, -h.y ) )
	                 + Above( uv + vec2( -h.x, h.y ) ) + Above( uv + vec2( h.x, h.y ) ) ) * 0.25;
	fragColor = vec4( coverage, 0.0, 0.0, 1.0 );
}
