#pragma once
#include <FFGLSDK.h>

#include <atomic>
#include <functional>
#include <vector>

// P6 Overlay Fluid: the picture flows like liquid.
//
// A smooth displacement field -- animated curl-style noise, or the gradient of
// the clip's own brightness -- moves every pixel by up to Amount pixels. With
// Smear on, the result is also fed back and carried along the same field each
// frame, so the picture keeps streaming and smearing like ink in water and
// recovers over Smear (frames, seconds or beats). The TouchDesigner recipe
// (Noise TOP or Slope TOP -> Displace TOP, Feedback TOP around it) in three
// small passes.
//
// Reads nothing off disk except its own shaders and knows nothing about
// slices, so it works on a clip, a layer, a group or the composition.
class DisplacePlugin : public CFFGLPlugin
{
public:
	DisplacePlugin();
	~DisplacePlugin();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int dwIndex, float value ) override;
	float    GetFloatParameter( unsigned int index ) override;
	// Overridden purely to be failure-proof: FF_FAIL from any setter makes the
	// SDK delete the instance before InitGL ever runs, with nothing logged.
	FFResult SetTextParameter( unsigned int index, const char* value ) override;
	// Le zato, da vemo, ali je gostitelj BPM sploh poslal: dokler ga ne, SDK
	// drži privzetih 120 in Beats tiho teče po tem (enkratni log v LogBpmOnce).
	void SetBeatInfo( float newBpm, float newBarPhase ) override;

	// Test hook: tools/test_displace.cpp drives time by hand so a speed or
	// smear test does not depend on how fast the machine renders. Never set in
	// Arena.
	void SetClockForTests( std::function< double() > clock );

#ifdef DISPLACE_PROFILE
	// GPU timers per pass, compiled ONLY into the test build (run_tests.sh
	// defines DISPLACE_PROFILE); the Release bundle has none of this. Reading a
	// result waits for the GPU, which is fine in a test and never acceptable
	// on Arena's render thread.
	enum ProfiledPass
	{
		kPassLuma = 0,
		kPassField,
		kPassSmear,
		kPassOutput,
		kPassCount
	};
	void EnableProfiling( bool on ) { profiling = on; }
	// Reads every query still in flight (call after glFinish) and hands over
	// the per-frame milliseconds of `pass` collected so far, clearing them.
	std::vector< double > TakeProfile( int pass );
#endif

private:
#ifdef DISPLACE_PROFILE
	// A ring of query sets, read kProfileRing frames late: reading a query in
	// the frame that issued it stalls the CPU on the GPU, the GPU idles
	// between frames, clocks down, and every number comes out inflated and
	// noisy (+-30 % in the first attempt).
	static constexpr int kProfileRing = 8;
	void                 ProfileBegin( int pass );
	void                 ProfileEnd( int pass );
	void                 ProfileCollect( int slot );
	bool                 profiling                                    = false;
	int                  profileFrame                                 = 0;
	GLuint               profileQueries[ kProfileRing ][ kPassCount ] = {};
	bool                 profileRan[ kProfileRing ][ kPassCount ]     = {};
	std::vector< double > profileResults[ kPassCount ];
#endif

	void   AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void   UpdateTimeDisplayNames();
	double NowSeconds() const;
	bool   EnsureBuffers( int width, int height );
	void   EnsureLumaTexture();   // lazily: the default (Noise) never needs it
	void   EnsureHistoryTextures();// lazily: the default (Smear 0) never needs them
	void   ReleaseBuffers();
	void   LookUpUniforms();

	ffglex::FFGLShader     lumaShader;  // input -> brightness, for the Luma source
	ffglex::FFGLShader     fieldShader; // -> displacement field, px
	ffglex::FFGLShader     flowShader;  // Smear: warp + carry the history
	ffglex::FFGLShader     outputShader;// -> what the host sees
	ffglex::FFGLScreenQuad quad;

	// Uniform locations, looked up once at InitGL: the SDK's Set( name, ... )
	// asks the driver (glGetUniformLocation) on every call, ~25 times a frame.
	// Indexed by the U_* enums in the .cpp.
	GLint lumaUniforms[ 3 ]   = {};
	GLint fieldUniforms[ 11 ] = {};
	GLint flowUniforms[ 9 ]   = {};
	GLint outputUniforms[ 8 ] = {};

	// En FBO na cilj, tekstura pripeta enkrat, ko je narejena.
	GLuint lumaFbo         = 0;
	GLuint fieldFbo        = 0;
	GLuint historyFbo[ 2 ] = { 0, 0 };
	GLuint lumaTexture  = 0;         // R16F at HALF resolution with mips: the mips are the Scale blur
	int    lumaWidth    = 0, lumaHeight = 0;
	GLuint fieldTexture = 0;         // RG32F, quarter resolution, in px: 16F steps 1/8 px at 200 px
	GLuint history[ 2 ] = { 0, 0 };  // ping-pong RGBA16F: 8 bits would stall the fade near black
	int    current      = 0;         // which history[] holds the latest result
	bool   historyValid = false;     // false after a gap, a resize, or a frame with Smear off
	int    bufferWidth  = 0, bufferHeight = 0;
	int    fieldWidth   = 0, fieldHeight = 0;
	int    lumaLevels   = 1;
	double lastSeconds  = -1.0;

	// Our own clock, in noise lattice cells. Accumulated, never time / Period,
	// so dragging Period changes the speed without a jump (DisplaceMath).
	double phase       = 0.0;
	double driftX      = 0.0;
	double driftY      = 0.0;

	std::function< double() > testClock;

	// -- Parameters, in real units --
	int   source    = 0;     // Noise / Luma
	float amount    = 24.0f; // px, the most any pixel moves
	float scale     = 320.0f;// px, the size of one swirl / the luma smoothing
	float detail    = 1.5f;  // octaves, 1..5, fractional; 1.5 = calm surface, a hint of ripple
	float angle     = 90.0f; // degrees; 90 = curl (liquid), 0 = push away from bright
	float period    = 4.0f;  // `unitIndex` units for the pattern to change once; 0 = frozen
	float smear     = 0.0f;  // `unitIndex` units for a smear to fade to 1 %; 0 = off
	int   unitIndex = 1;     // Frames / Seconds / Beats, Delayer's order
	float drift     = 0.0f;  // Scale-widths the pattern travels per Period
	float direction = 270.0f;// degrees, 0 = right, 90 = up, 270 = down (melting)
	int   edge      = 0;     // Mirror / Clamp
	float mix       = 100.0f;// %

	int  instanceId         = 0;
	bool loggedProcessEntry = false;
	bool loggedFirstRender  = false;

	// BPM: enkrat, ko pride prvi SetBeatInfo, in enkrat, če Beats teče brez njega.
	void                LogBpmOnce( bool beatsInUse );
	std::atomic< bool > beatInfoSeen{ false };
	bool                loggedBpmArrived      = false;
	bool                loggedBpmMissing      = false;
	int                 beatsFramesWithoutBpm = 0;
};
