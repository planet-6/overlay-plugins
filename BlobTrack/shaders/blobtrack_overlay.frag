// Coverage of one overlay mark, written into a coverage buffer with GL_MAX
// blending: R = lines and text, G = box fill, B = the dark halo round text. MAX, not "over": where
// two segments of a box meet, or a connection crosses a box, the coverage is
// the larger one instead of the sum, so joints and crossings do not light up
// brighter than the lines (which "over" does whenever a line is faded or
// semi-transparent). The colour is applied once, in the output pass.
uniform sampler2D FontAtlas;// R8, blobfont::BuildAtlas, read with texelFetch

in vec2 vPos;
flat in vec4 vA;
flat in vec4 vB;
out vec4 fragColor;

const int kCellW = 6;

float Font( int code, int col, int row )
{
	if( col < 0 || col > 4 || row < 0 || row > 6 )
		return 0.0;
	return texelFetch( FontAtlas, ivec2( code * kCellW + col, row ), 0 ).r;
}

float LineCoverage( float d )
{
	// A one-pixel ramp at each edge. Below 1 px the line stays one pixel wide
	// and gets fainter instead (LumaLines' rule): a sub-pixel ramp shimmers.
	float halfWidth = max( vB.x, 0.5 );
	float thin      = min( vB.x * 2.0, 1.0 );
	return clamp( halfWidth + 0.5 - d, 0.0, 1.0 ) * thin;
}

void main()
{
	int   kind     = int( vB.z + 0.5 );
	float strength = vB.y;

	if( kind == 0 )
	{
		vec2  pa = vPos - vA.xy;
		vec2  ba = vA.zw - vA.xy;
		float h  = clamp( dot( pa, ba ) / max( dot( ba, ba ), 1e-6 ), 0.0, 1.0 );
		fragColor = vec4( LineCoverage( length( pa - ba * h ) ) * strength, 0.0, 0.0, 0.0 );
	}
	else if( kind == 1 )
		fragColor = vec4( LineCoverage( abs( length( vPos - vA.xy ) - vA.z ) ) * strength, 0.0, 0.0, 0.0 );
	else if( kind == 2 )
	{
		// Whole font pixels, no filtering: a pixel font is meant to look like
		// one. The rect has a one-font-pixel margin; an unlit font pixel next
		// to a lit one is the halo (B), which the output pass darkens.
		float scale = max( ( vA.z - vA.x ) / 7.0, 1.0 );
		int   col   = int( floor( ( vPos.x - vA.x ) / scale ) ) - 1;
		int   row   = int( floor( ( vA.w - vPos.y ) / scale ) ) - 1;
		int   code  = int( vB.w + 0.5 );
		float lit   = Font( code, col, row );
		float halo  = 0.0;
		for( int dy = -1; dy <= 1; ++dy )
			for( int dx = -1; dx <= 1; ++dx )
				halo = max( halo, Font( code, col + dx, row + dy ) );
		fragColor = vec4( lit * strength, 0.0, ( 1.0 - lit ) * halo * strength, 0.0 );
	}
	else
		fragColor = vec4( 0.0, strength, 0.0, 0.0 );
}
