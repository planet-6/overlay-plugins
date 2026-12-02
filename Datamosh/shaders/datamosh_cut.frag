// Scene-cut detector, one texel: the share of blocks the motion search could
// not explain (best match error not well under the block's own contrast --
// the same rule datamosh_motion.frag uses for "reliable"), over a lattice of
// at most 12 x 12 blocks. Flat blocks (no contrast) say nothing either way
// and are left out of the count.
//
// Why: a real datamosh is made by deleting the I-frame at a cut, so the new
// scene's motion drags the OLD picture around. An encoder-style "intra when
// the match is bad" rule would instead refresh every block at a cut and the
// cut would play through clean -- the one moment a datamosh exists for. The
// mosh pass treats a frame where most blocks failed as that deleted I-frame:
// it keeps the old picture, adds no residual and refreshes no blocks.
//
// Runs on the GPU and is read only by the mosh pass on the GPU: nothing is
// read back to the CPU, so there is no stall.
uniform sampler2D InfoTexture;// .z = best match mean error, .w = contrast, per block
uniform ivec2 Blocks;

const float kReliableShare = 0.5; // keep in step with datamosh_motion.frag
const float kReliableFloor = 0.01;
const float kFlat          = 0.01;// contrast under this: a flat block, not counted

out vec4 fragColor;

void main()
{
	// 144 samples, not every block: this runs as ONE fragment, so its fetches are
	// serial -- a 32 x 32 lattice took 0.24 ms at 1080p, more than the motion
	// search. 144 is plenty to tell "most blocks failed" from "some did".
	ivec2 steps   = min( Blocks, ivec2( 12 ) );
	float bad     = 0.0;
	float counted = 0.0;
	for( int y = 0; y < steps.y; ++y )
	{
		for( int x = 0; x < steps.x; ++x )
		{
			ivec2 b = ( ivec2( x, y ) * Blocks ) / steps + ( Blocks / steps ) / 2;
			b       = min( b, Blocks - 1 );
			vec4 info = texelFetch( InfoTexture, b, 0 );
			if( info.w < kFlat )
				continue;
			counted += 1.0;
			bad += info.z > kReliableShare * info.w + kReliableFloor ? 1.0 : 0.0;
		}
	}
	fragColor = vec4( counted > 0.0 ? bad / counted : 0.0, 0.0, 0.0, 1.0 );
}
