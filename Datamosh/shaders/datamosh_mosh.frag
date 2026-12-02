// One decoded P-frame with no I-frame to anchor it -- the datamosh itself.
//
// A decoder rebuilds each block as "the last decoded picture, moved by the
// block's vector, plus the residual the encoder computed against the REAL
// last frame":
//
//   mosh( p ) = history( p - push )
//             + Bleed * ( this( p ) - last( p - estimate ) )
//
// While history is the real last frame the residual corrects it exactly and
// nothing is visible. Once history is anything else (an old picture kept
// through a cut, vectors exaggerated by Amount, held by Bloom, or Bleed below
// 100 %) the picture is dragged by motion that does not belong to it and the
// new clip's changes smear across it as colour -- the datamosh look.
//
// Exceptions, in order:
//   IFrame     -> the clean clip (a keyframe: manual, the Refresh interval, a
//                 reset after a gap or resize)
//   a cut      -> the history unchanged (the deleted I-frame; see datamosh_cut.frag)
//   intra      -> the clean clip for this block: its best match was worse
//                 than Threshold (an encoder's intra macroblock -- new content
//                 motion cannot explain), or it healed at random (Heal)
//
// Blocks mode uses one whole-pixel vector per block: block edges tear apart
// like a real macroblock decode. Smooth interpolates the block vectors and
// moves by fractions of a pixel: a liquid melt instead of a blocky one.
//
// Writes two targets: the new history (RGBA16F) and this frame's clean input,
// kept as next frame's "last" for the residual (RGBA8).
//
// The history is stored as the DIFFERENCE between the output and that frame's
// clean input (0 after an I-frame), not as the output itself. Half floats
// step by 1/2048 near 0.5: adding Bleed x a 1/255 noise residual to a stored
// 0.5 every frame rounded a little the same way each time, and a still noisy
// clip drifted visibly within a second. Near 0, where a clean or lightly
// moshed picture's difference lives, half floats are exact to far below 8 bits.
//
// "Clean input" everywhere here means the input as the RGBA8 clip buffer can
// hold it (Clip8). With a 16-bit or float input the difference used to be taken
// from the full-precision input but added back to the 8-bit copy, so a still
// clip gained the rounding error again on EVERY frame (8 % in two seconds).
uniform sampler2D InputTexture;   // this frame, padded: read through MaxUV
uniform sampler2D PrevClipTexture;// last frame's clean input, our own buffer
uniform sampler2D HistoryTexture; // last mosh output MINUS last clean input, RGBA16F
uniform sampler2D PushTexture;    // per block: px to push this frame (Bloom and Amount included)
uniform sampler2D InfoTexture;    // per block: raw vector px/frame, match error
uniform sampler2D CutTexture;     // 1 x 1: share of blocks that failed to match
uniform vec2 MaxUV;
uniform vec2 PictureSize;   // px
uniform float BlockSize;    // px
uniform vec2 BlockGridSize; // BlockSize * blocks, px: block centres -> texel centres
uniform float Bleed;        // residual weight, 0..1
uniform float Threshold;    // intra above this mean luma error (huge = never)
uniform float HealProbability;
uniform int FrameSeed;
uniform int IFrame;
uniform int Smooth;

layout( location = 0 ) out vec4 historyOut;
layout( location = 1 ) out vec4 clipOut;

const float kCutShare = 0.5;

vec2 OnPicture( vec2 p )
{
	return clamp( p, vec2( 0.5 ), PictureSize - vec2( 0.5 ) );
}
vec4 Input( vec2 p )
{
	return texture( InputTexture, OnPicture( p ) / PictureSize * MaxUV );
}
vec4 Own( sampler2D t, vec2 p )
{
	return texture( t, OnPicture( p ) / PictureSize );
}

// PCG-style integer hash: a fresh, uncorrelated draw per block per frame.
float Random( ivec2 block, int seed )
{
	uint h = uint( block.x ) * 1973u + uint( block.y ) * 9277u + uint( seed ) * 26699u;
	h      = h * 747796405u + 2891336453u;
	h      = ( ( h >> ( ( h >> 28u ) + 4u ) ) ^ h ) * 277803737u;
	h      = ( h >> 22u ) ^ h;
	return float( h & 0x00ffffffu ) / 16777216.0;
}

// The input as the clip buffer stores it; datamosh_output.frag has the same line.
vec4 Clip8( vec4 c )
{
	return floor( clamp( c, 0.0, 1.0 ) * 255.0 + 0.5 ) / 255.0;
}

// The last OUTPUT at p: the history holds it as a difference from that
// frame's clean input (see the header).
vec4 LastOutput( vec2 p )
{
	return Own( PrevClipTexture, p ) + Own( HistoryTexture, p );
}

// The new output as a difference from this frame's clean input, kept a valid
// premultiplied colour (0..1, no channel brighter than its alpha).
vec4 Store( vec4 picture, vec4 clean )
{
	picture     = clamp( picture, 0.0, 1.0 );
	picture.rgb = min( picture.rgb, vec3( picture.a ) );
	return picture - clean;
}

void main()
{
	vec2 p   = gl_FragCoord.xy;// pixel centre, px
	vec4 now   = Input( p );
	vec4 clean = Clip8( now );
	clipOut    = clean;

	if( IFrame == 1 )
	{
		historyOut = Store( now, clean );
		return;
	}
	if( texelFetch( CutTexture, ivec2( 0 ), 0 ).r > kCutShare )
	{
		historyOut = Store( LastOutput( p ), clean );
		return;
	}

	ivec2 block = ivec2( floor( p / BlockSize ) );
	vec4  info  = texelFetch( InfoTexture, block, 0 );
	bool  intra = info.z > Threshold || Random( block, FrameSeed ) < HealProbability;
	if( intra )
	{
		historyOut = Store( now, clean );
		return;
	}

	vec2 push, estimate;
	if( Smooth == 1 )
	{
		vec2 at  = p / BlockGridSize;
		push     = texture( PushTexture, at ).xy;
		estimate = texture( InfoTexture, at ).xy;
	}
	else
	{
		// Whole pixels: a texel-exact copy, as a full-pel decoder does. The
		// moved blocks stay sharp instead of blurring a little more on every
		// frame of bilinear resampling.
		push     = floor( texelFetch( PushTexture, block, 0 ).xy + 0.5 );
		estimate = floor( info.xy + 0.5 );
	}

	vec4 residual = clean - Own( PrevClipTexture, p - estimate );
	historyOut    = Store( LastOutput( p - push ) + Bleed * residual, clean );
}
