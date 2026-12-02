// Pass 2: the structure tensor, per work pixel (Kyprianidis, Kang & Doellner
// 2009, section 3).
//
//   E = sum_rgb gx^2,  G = sum_rgb gy^2,  F = sum_rgb gx * gy
//
// with gx, gy a Sobel derivative of each colour channel. Summing over the
// three channels (not over luma) keeps an edge between two colours of equal
// brightness -- red against green -- which a luma gradient cannot see.
//
// Written as (E, G, F, 0) into RGBA16F. The tensor is a square of a gradient,
// so it can be blurred (next two passes) without opposite gradients on either
// side of a thin line cancelling, which blurring the gradient itself would.
//
// This pass renders at the FLOW resolution, half the work resolution
// (PaintMath::FlowDivisor), and reads the work picture with linear filtering:
// a flow texel's centre and its +-1 neighbours land on work-texel corners, so
// each tap is a 2x2 average -- the derivative of a box-downsampled picture,
// which is what a tensor about to be blurred by several pixels wants anyway.
//
// The source is our own work texture, sized exactly to the picture, so
// CLAMP_TO_EDGE is the right edge rule here and no coordinate clamp is needed.
uniform sampler2D SourceTexture;
uniform vec2 TexelSize;// 1 / FLOW size: the Sobel steps one flow texel

in vec2 uv;
out vec4 fragColor;

vec3 At( float dx, float dy )
{
	return texture( SourceTexture, uv + vec2( dx, dy ) * TexelSize ).rgb;
}

void main()
{
	vec3 tl = At( -1.0, 1.0 ), t = At( 0.0, 1.0 ), tr = At( 1.0, 1.0 );
	vec3 l  = At( -1.0, 0.0 ), r = At( 1.0, 0.0 );
	vec3 bl = At( -1.0, -1.0 ), b = At( 0.0, -1.0 ), br = At( 1.0, -1.0 );

	// Sobel, normalised to "change per pixel" (the 1-2-1 kernel sums to 4 and
	// spans two pixels).
	vec3 gx = ( ( tr + 2.0 * r + br ) - ( tl + 2.0 * l + bl ) ) / 8.0;
	vec3 gy = ( ( tl + 2.0 * t + tr ) - ( bl + 2.0 * b + br ) ) / 8.0;

	fragColor = vec4( dot( gx, gx ), dot( gy, gy ), dot( gx, gy ), 0.0 );
}
