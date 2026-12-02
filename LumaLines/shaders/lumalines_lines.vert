// The raster, with no vertex data at all: every vertex is derived from
// gl_VertexID, so changing Lines is a uniform, never a buffer rebuild on the
// host's parameter thread.
//
// Layout: one long GL_TRIANGLE_STRIP. Each row is a block of 2 * Samples + 2
// vertices: the row's first vertex repeated, two vertices per sample (below
// and above the line), the row's last vertex repeated. The repeats make the
// joins between rows zero-area triangles, so the whole raster is one draw.
// A strip shades every vertex once; the earlier GL_TRIANGLES layout (6 per
// segment, no index buffer, so no vertex reuse) ran this shader three times
// as often for the same picture.
//
// Pass 1 draws each line widened in screen space to Thickness px (macOS core
// profile has no glLineWidth > 1, so a line IS a strip of triangles). Pass 0
// draws, for hidden-line removal, each row's "skirt": the area from the
// lifted line straight down to where the line would lie flat. Skirts go into
// the depth buffer only; a line then fails the depth test wherever a NEARER
// row's skirt covers it -- exactly the part of a far line that a near ridge
// hides.
uniform sampler2D LumaMap;// Samples x Rows, average premultiplied colour
uniform int Samples;
uniform int Rows;
uniform int Pass;          // 0 = skirts (depth only), 1 = lines
uniform int NearFirst;     // row order: 1 = nearest first (skirts), 0 = farthest first (lines)
uniform float Lift;        // Height / 100: fraction of frame height a white pixel lifts
uniform vec2 TiltCS;       // cos, sin of Tilt
uniform vec2 YawCS;        // cos, sin of Rotate
uniform float Aspect;      // viewport width / height
uniform float Focal;       // 1 / tan( fov / 2 )
uniform float Pivot;       // tilt axis, plane units (-1 bottom .. 1 top)
uniform float Zoom;
uniform vec2 ViewportPx;
uniform float HalfWidth;   // max( Thickness, 1 ) / 2, px
uniform int Invert;
uniform int ColorMode;     // 0 White, 1 Source, 2 Luma, 3 Tint
uniform vec4 Tint;         // premultiplied

noperspective out float vEdge;// px from the line's centre, across it
out vec4 vColor;

const vec3 kLuma = vec3( 0.2126, 0.7152, 0.0722 );// Rec. 709

vec4 Texel( int j, int r )
{
	return texelFetch( LumaMap, ivec2( clamp( j, 0, Samples - 1 ), r ), 0 );
}

float LiftOf( vec4 m )
{
	float l = dot( m.rgb, kLuma );
	// Inverted against the alpha, not against 1: a transparent part of the
	// clip has neither luma nor darkness and stays flat either way.
	return Invert == 1 ? max( m.a - l, 0.0 ) : l;
}

// CPU twin: linemath::Project() in src/LineMath.cpp.
vec4 Project( int j, int r, float lift )
{
	float u = float( j ) / float( Samples - 1 );
	float v = ( float( r ) + 0.5 ) / float( Rows );
	float x = ( u - 0.5 ) * 2.0 * Aspect;
	float y = ( v - 0.5 ) * 2.0 - Pivot;

	float y1 = y * TiltCS.x + Pivot;
	float z1 = -y * TiltCS.y;
	float x2 = x * YawCS.x + z1 * YawCS.y;
	float z2 = -x * YawCS.y + z1 * YawCS.x;

	// Straight up the view, after placement: same depth, so the lifted point
	// sits exactly above its base on screen and shrinks with distance.
	y1 += lift * Lift * 2.0;

	float w = max( Focal - z2, 0.05 * Focal );
	// Depth is the ROW, not the true z: bottom row nearest. For any Tilt > 0
	// and |Rotate| < 90 the rows are in that depth order anyway, and a row
	// depth keeps a line from being cut by its own skirt or its own lift.
	float depth = -0.95 + 1.9 * ( float( r ) + 0.5 ) / float( Rows );
	return vec4( x2 * Focal / Aspect * Zoom, y1 * Focal * Zoom, depth * w, w );
}

vec2 ToPx( vec4 clip )
{
	return clip.xy / clip.w * 0.5 * ViewportPx;
}

void main()
{
	int rowVerts = 2 * Samples + 2;
	int block    = gl_VertexID / rowVerts;
	int k        = gl_VertexID - block * rowVerts;
	// Skirts nearest first: each one lands mostly behind the depth already
	// written by the rows in front of it, so most of its area is rejected
	// before it costs anything. Lines farthest first, so "over" blending
	// stacks them back to front when Hidden Lines = Show.
	int r = NearFirst == 1 ? block : Rows - 1 - block;

	int   j;
	float side;
	if( k == 0 )
	{
		j    = 0;
		side = -1.0;
	}
	else if( k == rowVerts - 1 )
	{
		j    = Samples - 1;
		side = 1.0;
	}
	else
	{
		j    = ( k - 1 ) / 2;
		side = ( ( k - 1 ) & 1 ) == 0 ? -1.0 : 1.0;
	}

	vec4 m      = Texel( j, r );
	vec4 lifted = Project( j, r, LiftOf( m ) );

	if( Pass == 0 )
	{
		// Skirt: lifted line on top, flat line at the bottom, same x on screen.
		gl_Position = side > 0.0 ? lifted : Project( j, r, 0.0 );
		vEdge       = 0.0;
		vColor      = vec4( 0.0 );
		return;
	}

	vec2 p1 = ToPx( lifted );
	vec2 p0 = j > 0 ? ToPx( Project( j - 1, r, LiftOf( Texel( j - 1, r ) ) ) ) : p1;
	vec2 p2 = j < Samples - 1 ? ToPx( Project( j + 1, r, LiftOf( Texel( j + 1, r ) ) ) ) : p1;
	if( j == 0 )
		p0 = 2.0 * p1 - p2;
	if( j == Samples - 1 )
		p2 = 2.0 * p1 - p0;

	// Miter join: offset along the bisector of the two segment normals,
	// lengthened so the line keeps its width through a bend; capped at 2.5x
	// so a near-vertical spike does not shoot a sliver across the frame.
	vec2 d1 = p1 - p0;
	vec2 d2 = p2 - p1;
	d1      = length( d1 ) > 1e-4 ? normalize( d1 ) : vec2( 1.0, 0.0 );
	d2      = length( d2 ) > 1e-4 ? normalize( d2 ) : d1;
	vec2 n1 = vec2( -d1.y, d1.x );
	vec2 n2 = vec2( -d2.y, d2.x );
	vec2 mv = n1 + n2;
	mv      = length( mv ) > 1e-3 ? normalize( mv ) : n1;
	float ml = 1.0 / max( dot( mv, n1 ), 0.4 );

	// One extra pixel each side for the anti-aliased edge.
	float reach = HalfWidth + 1.0;
	vec2  p     = p1 + mv * ml * side * reach;
	// Half a row nearer than its own skirt. At exactly the skirt's depth the
	// interpolated z of the two primitives differs in the last bit, and the
	// line's lower half (which lies over its own skirt) dropped out as dark
	// speckles. Half a row still loses to the next nearer row's skirt, a whole
	// row nearer, which is the only occlusion wanted.
	float bias  = 0.95 / float( Rows ) * lifted.w;
	gl_Position = vec4( p / ( 0.5 * ViewportPx ) * lifted.w, lifted.z - bias, lifted.w );
	vEdge       = side * reach;

	if( ColorMode == 1 )
		vColor = m;// the clip's own (premultiplied) colour
	else if( ColorMode == 2 )
	{
		float l = dot( m.rgb, kLuma );
		vColor  = vec4( vec3( l ), l );// a beam as bright as the picture: dark parts fade out
	}
	else if( ColorMode == 3 )
		vColor = Tint;
	else
		vColor = vec4( 1.0 );
}
