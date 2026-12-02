// Block motion estimation: one fragment per macroblock, the way an encoder
// builds a P-frame. For each block it finds the offset v that best explains
// this frame from the last one,
//
//   this( p ) ~ last( p - v )     (sum of absolute luma differences, SAD)
//
// on a three-level luma pyramid, coarse to fine:
//   1. 1/16 resolution: exhaustive +-2 texels (+-32 px) over a 5 x 5 texel
//      window (80 px) around the block centre -- wide enough that a smooth
//      area still has something to lock on to;
//   2. 1/8: +-2 texels around twice that, over a 4 x 4 window;
//   3. 1/4: +-1 texel around twice that, over the block (4 x 4 samples);
//   4. sub-texel: half- then quarter-texel steps on the bilinearly
//      interpolated last frame -- 1 px at full resolution.
// ~1500 texel fetches per block, instead of the ~25 000 a full-resolution
// +-40 px search would need.
//
// Two shortcuts that were tried and measured worse, so nobody tries them again:
//   - Jumping from 1/16 straight to a whole-texel search at 1/4: a true offset
//     half way between two 1/4 texels (22 px = 5.5) matched every whole-texel
//     candidate so badly that a spurious one won, on half the blocks of the
//     test picture. Each level only refines by +-1..2 of its own texels now.
//   - A line / parabola fit through the whole-texel costs for the sub-texel
//     part: off by up to 2 px on textured blocks (SAD is not symmetric
//     around its minimum). The half / quarter steps are actually measured.
//
// The zero vector is preferred unless something is clearly better (an
// encoder's "skip" block): on a still clip sensor noise and compression
// shimmer would otherwise produce small random vectors, and a datamosh
// carries the picture by every one of them -- a still clip would crawl.
//
// A vector is RELIABLE when its error is well under the block's own contrast:
// unrelated content (a cut, new content, motion past the search range)
// matches about as badly as the block varies; real motion matches far better.
// An absolute error limit cannot tell a cut between two low-contrast scenes
// from motion in a high-contrast one.
//
// Output 0, the motion memory: xy the remembered motion in px per SECOND (so it
// moves the same distance per second at any frame rate), z the seconds since
// this block last changed, w the px already pushed since then. Output 1, this
// frame's raw estimate: vector in px per frame, the best match's mean error
// (the intra decision), and the block's contrast. Output 2, the px the mosh
// pass pushes the block by this frame, and z the clip's frame time here.
//
// z and w are there for clips slower than the host. A 30 fps clip in a 60 fps
// composition shows every frame twice: its vector belongs to TWO host frames,
// and on the repeat Bloom keeps pushing. Divided by one host frame the memory
// ran 2x too fast (4x at 15 fps). So the speed is vector / time since the last
// change, and what Bloom pushed on the repeats is taken off the next vector.
// 24 and 25 fps clips alternate 2 and 3 host frames, and a memory that keeps
// the stronger speed would keep the shorter one's: the longest recent interval
// is used (kIntervalDecay; 25 fps needs its 3 to outlast two 2s).
uniform sampler2D QCur; // luma, 1/4 resolution, this frame
uniform sampler2D QPrev;// ... last frame (bilinear filtering on)
uniform sampler2D ECur; // luma, 1/8 resolution
uniform sampler2D EPrev;
uniform sampler2D SCur; // luma, 1/16 resolution
uniform sampler2D SPrev;
uniform sampler2D FieldPrev;// last memory (output 0)
uniform sampler2D PushPrev; // last output 2
uniform int BlockSize;  // px, a multiple of 4
uniform ivec2 QSize;
uniform ivec2 ESize;
uniform ivec2 SSize;
uniform float FrameSeconds;   // this host frame
uniform float Amount;         // 1 = push by the measured motion
uniform int   Whole;          // 1 (Blocks): the mosh pass rounds the push to whole pixels
uniform int   Reset;          // 1: no history at all (first frame, gap, resize)
uniform float Keep;           // how much of the remembered field survives this frame (Bloom)

layout( location = 0 ) out vec4 fieldOut;
layout( location = 1 ) out vec4 infoOut;
layout( location = 2 ) out vec4 pushOut;

// A block unchanged for longer than this is a still picture, not a repeated
// frame: 0.1 s is a 10 fps clip.
const float kRepeatSeconds = 0.1;
const float kIntervalDecay = 0.9;

// A match must beat the zero vector by this much mean luma error (0..1) to
// be taken: ~1/255, more than a compressed clip's shimmer amounts to.
const float kZeroMargin = 0.004;
// A tiny cost per texel of distance, so a flat block (every offset as good)
// settles on the shortest vector instead of whichever the loop met first.
const float kDistanceCost = 0.0005;
// Reliable: error under this share of the block's contrast, plus a floor so
// a flat block's noise does not count as failure.
const float kReliableShare = 0.5;
const float kReliableFloor = 0.01;

float Fetch( sampler2D t, ivec2 c, ivec2 size )
{
	return texelFetch( t, clamp( c, ivec2( 0 ), size - 1 ), 0 ).r;
}

// The block is always matched as 4 x 4 samples per level. Fixed loop counts
// unroll, so these arrays live in registers; with a per-block count they
// spilled to memory and the pass took 2-3x as long.
const int kN = 4;
float cq[ kN * kN ];// this block at 1/4 resolution
int   stride;       // 1/4-resolution texels between samples
ivec2 q0;           // first sample, texels

float FineSad( ivec2 v )
{
	float sad = 0.0;
	for( int i = 0; i < kN * kN; ++i )
		sad += abs( cq[ i ] - Fetch( QPrev, q0 + ivec2( i % kN, i / kN ) * stride - v, QSize ) );
	return sad / float( kN * kN );
}

float SubSad( vec2 v )
{
	float sad = 0.0;
	for( int i = 0; i < kN * kN; ++i )
	{
		vec2 c = clamp( vec2( q0 + ivec2( i % kN, i / kN ) * stride ) - v + 0.5, vec2( 0.5 ), vec2( QSize ) - vec2( 0.5 ) );
		sad += abs( cq[ i ] - texture( QPrev, c / vec2( QSize ) ).r );
	}
	return sad / float( kN * kN );
}

void main()
{
	ivec2 block  = ivec2( gl_FragCoord.xy );
	vec2  centre = ( vec2( block ) + 0.5 ) * float( BlockSize );// px

	// ---- The block at 1/4, and how well "did not move" explains it ----
	int span = max( BlockSize / 4, kN );
	stride   = span / kN;
	// Centre the samples on the block: the first sits stride/2 in from its edge.
	q0         = ivec2( floor( centre / 4.0 ) ) - ivec2( span / 2 ) + ivec2( stride / 2 );
	float mean = 0.0;
	for( int i = 0; i < kN * kN; ++i )
	{
		cq[ i ] = Fetch( QCur, q0 + ivec2( i % kN, i / kN ) * stride, QSize );
		mean += cq[ i ];
	}
	mean /= float( kN * kN );
	float contrast = 0.0;
	for( int i = 0; i < kN * kN; ++i )
		contrast += abs( cq[ i ] - mean );
	contrast /= float( kN * kN );

	float zeroSad = FineSad( ivec2( 0 ) );
	vec2  vector  = vec2( 0.0 );// px per frame
	float matched = zeroSad;

	// A vector is only taken when it beats zero by kZeroMargin, and an error is
	// never negative: a block that already matches this well keeps the zero
	// vector whatever the search finds. Skipping it changes no result, and on
	// still or black content it is nearly the whole pass.
	if( zeroSad > kZeroMargin )
	{
		// ---- 1. 1/16: 5 x 5 window, +-2 texels ----
		ivec2 sc = ivec2( floor( centre / 16.0 ) );
		float cw[ 25 ];
		for( int i = 0; i < 25; ++i )
			cw[ i ] = Fetch( SCur, sc + ivec2( i % 5 - 2, i / 5 - 2 ), SSize );
		ivec2 coarse = ivec2( 0 );
		float best   = 1e9;
		for( int j = 0; j < 25; ++j )
		{
			ivec2 v   = ivec2( j % 5 - 2, j / 5 - 2 );
			float sad = 0.0;
			for( int i = 0; i < 25; ++i )
				sad += abs( cw[ i ] - Fetch( SPrev, sc + ivec2( i % 5 - 2, i / 5 - 2 ) - v, SSize ) );
			sad = sad / 25.0 + kDistanceCost * float( dot( v, v ) );
			if( sad < best )
			{
				best   = sad;
				coarse = v;
			}
		}

		// ---- 2. 1/8: 4 x 4 window, +-2 texels around twice the coarse ----
		ivec2 e0 = ivec2( floor( centre / 8.0 ) ) - ivec2( 2 );
		float ce[ 16 ];
		for( int i = 0; i < 16; ++i )
			ce[ i ] = Fetch( ECur, e0 + ivec2( i % 4, i / 4 ), ESize );
		ivec2 around = coarse * 2;
		ivec2 middle = around;
		best         = 1e9;
		for( int j = 0; j < 25; ++j )
		{
			ivec2 v   = around + ivec2( j % 5 - 2, j / 5 - 2 );
			float sad = 0.0;
			for( int i = 0; i < 16; ++i )
				sad += abs( ce[ i ] - Fetch( EPrev, e0 + ivec2( i % 4, i / 4 ) - v, ESize ) );
			sad = sad / 16.0 + kDistanceCost * float( dot( v, v ) );
			if( sad < best )
			{
				best   = sad;
				middle = v;
			}
		}

		// ---- 3. 1/4: +-1 texel around twice that, over the block ----
		ivec2 fine     = ivec2( 0 );
		float bestSad  = zeroSad;
		float bestCost = zeroSad;
		for( int j = 0; j < 9; ++j )
		{
			ivec2 v = middle * 2 + ivec2( j % 3 - 1, j / 3 - 1 );
			if( v == ivec2( 0 ) )
				continue;
			float sad  = FineSad( v );
			float cost = sad + kDistanceCost * float( dot( v, v ) );
			if( cost < bestCost )
			{
				bestCost = cost;
				bestSad  = sad;
				fine     = v;
			}
		}

		// ---- 4. Sub-texel: half, then quarter steps ----
		// Run from the best whole-texel offset even when that is zero: a slow pan
		// of 1-3 px per frame lives entirely inside one 1/4 texel.
		vec2  v    = vec2( fine );
		float vSad = bestSad;
		float step = 0.5;
		for( int level = 0; level < 2; ++level )
		{
			vec2 from = v;
			for( int j = 0; j < 9; ++j )
			{
				if( j == 4 )
					continue;
				vec2  c   = from + vec2( float( j % 3 - 1 ), float( j / 3 - 1 ) ) * step;
				float sad = SubSad( c );
				if( sad < vSad )
				{
					vSad = sad;
					v    = c;
				}
			}
			step *= 0.5;
		}

		if( vSad + kZeroMargin < zeroSad )
		{
			vector  = v * 4.0;
			matched = vSad;
		}
	}

	bool reliable   = matched <= kReliableShare * contrast + kReliableFloor;
	vec4 memory     = texelFetch( FieldPrev, block, 0 );
	vec2 remembered = memory.xy * Keep;

	// An exact repeat (or a still block). Compression and grain never repeat
	// exactly, a frame shown again does.
	bool  still    = zeroSad < 1e-6;
	float sinceNow = memory.z + FrameSeconds;
	bool  repeats  = sinceNow < kRepeatSeconds;// recent enough to be the clip's own frame time
	float interval = texelFetch( PushPrev, block, 0 ).z;// 0 = none seen yet
	if( interval <= 0.0 || !repeats )
	{
		// Nothing of its own to go by (a shape entering a black block): the clip's
		// frame time is the same everywhere, so take the neighbours'.
		ivec2 last = textureSize( PushPrev, 0 ) - 1;
		for( int i = 0; i < 9; ++i )
			interval = max( interval, texelFetch( PushPrev, clamp( block + ivec2( i % 3 - 1, i / 3 - 1 ), ivec2( 0 ), last ), 0 ).z );
	}
	float held     = max( sinceNow, kIntervalDecay * interval );
	float clipSeconds;
	if( interval <= 0.0 )
		clipSeconds = kRepeatSeconds;// the very first: too slow for one frame rather than too fast for good
	else
		clipSeconds = repeats ? held : interval;
	clipSeconds = max( clipSeconds, 1.0 / 240.0 );
	vec2  velocity = reliable ? vector / clipSeconds : vec2( 0.0 );

	// Bloom: the remembered motion, fading by Keep, unless this frame's own
	// motion is stronger -- new motion takes over at once, and when it stops
	// the old keeps pushing (a mix() would make a long Bloom slow to start).
	// The margin only keeps an unchanged speed "own" through float rounding.
	bool own   = dot( velocity, velocity ) >= 0.9998 * dot( remembered, remembered );
	vec2 speed = own ? velocity : remembered;
	vec2 push  = remembered * FrameSeconds * Amount;
	if( own )
	{
		// The whole vector, less what Bloom already pushed while the clip's last
		// frame repeated (never backwards).
		push          = vector * Amount * ( reliable ? 1.0 : 0.0 );
		float carried = repeats ? memory.w : 0.0;
		float size    = length( remembered );
		if( carried > 0.0 && size > 0.0 )
		{
			vec2 rest = push - remembered / size * carried;
			push      = dot( rest, push ) > 0.0 ? rest : vec2( 0.0 );
		}
	}
	if( Whole == 1 )
		push = floor( push + 0.5 );// what the mosh pass will really do, so the count below is exact

	float since = still ? min( sinceNow, kRepeatSeconds ) : 0.0;
	float moved = still && repeats ? memory.w + length( push ) : 0.0;
	if( Reset == 1 )
		since = moved = interval = held = 0.0;
	fieldOut    = vec4( speed, since, moved );
	infoOut     = vec4( vector, matched, contrast );
	pushOut     = vec4( push, still || !repeats ? interval : held, 1.0 );
}
