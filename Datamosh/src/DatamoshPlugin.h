#pragma once
#include <FFGLSDK.h>

#include <atomic>
#include <functional>
#include <mutex>

#include "MoshMath.h"

// P6 Overlay Mosh: the picture melts into its own motion, like a video whose
// I-frames were deleted.
//
// Every frame the clip's block motion is estimated on the GPU (block matching
// at 1/16 and 1/4 resolution, the way an encoder builds a P-frame), and the
// PREVIOUS OUTPUT -- not the clip -- is pushed by those vectors, with the
// clip's own frame-to-frame change added on top as a residual. Nothing anchors
// that picture to the clip until an "I-frame": the I-Frame button, the Refresh
// interval (frames / seconds / beats, on Arena's beat grid in beats), or a
// gap / resize. A scene cut deliberately does NOT count: it is the deleted
// I-frame a datamosh is made of. Bloom keeps applying remembered vectors
// (P-frame duplication); Threshold and Heal let single blocks snap back to the
// clip (intra blocks).
//
// Reads nothing off disk except its own shaders and knows nothing about
// slices, so it works on a clip, a layer, a group or the composition.
class DatamoshPlugin : public CFFGLPlugin
{
public:
	DatamoshPlugin();
	~DatamoshPlugin();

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

	// Test hooks: tools/test_datamosh.cpp drives time by hand (an interval or
	// bloom test must not depend on how fast the machine renders) and reads the
	// per-block motion estimate back itself. Neither is used in Arena, and
	// neither reads anything back inside the plugin.
	void   SetClockForTests( std::function< double() > clock );
	GLuint InfoTextureForTests() const { return infoTexture; }
	int    BlocksXForTests() const { return blocksX; }
	int    BlocksYForTests() const { return blocksY; }
	int    IFramesForTests() const { return iFrameCount; }

#ifdef DATAMOSH_PROFILE
	// GPU timers per pass, compiled ONLY into the test build (run_tests.sh
	// defines DATAMOSH_PROFILE); the Release bundle has none of this. Reading
	// a result waits for the GPU, fine in a test, never on Arena's render thread.
	enum ProfiledPass
	{
		kPassLuma = 0,
		kPassMotion,
		kPassCut,
		kPassMosh,
		kPassOutput,
		kPassCount
	};
	void   EnableProfiling( bool on ) { profiling = on; }
	double PassMilliseconds( int pass ) const { return profileMs[ pass ]; }
#endif

private:
#ifdef DATAMOSH_PROFILE
	void   ProfileBegin( int pass );
	void   ProfileEnd( int pass );
	void   ProfileCollect();
	bool   profiling                     = false;
	GLuint profileQueries[ kPassCount ]  = {};
	bool   profileRan[ kPassCount ]      = {};
	double profileMs[ kPassCount ]       = {};
#endif

	void   AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void   UpdateTimeDisplayNames();
	double NowSeconds() const;
	bool   EnsureBuffers( int width, int height );
	bool   EnsureBlocks( int blockSize );
	void   ReleaseBuffers();
	void   ReleaseBlocks();
	void   LookUpUniforms();

	ffglex::FFGLShader     lumaShader;  // input -> 1/4 luma, 1/4 -> 1/16 luma
	ffglex::FFGLShader     motionShader;// block matching -> field + info
	ffglex::FFGLShader     cutShader;   // share of unmatched blocks, 1 x 1
	ffglex::FFGLShader     moshShader;  // the P-frame decode -> history + clean copy
	ffglex::FFGLShader     outputShader;// -> what the host sees
	ffglex::FFGLScreenQuad quad;

	// Uniform locations, looked up once at InitGL: the SDK's Set( name, ... )
	// asks the driver (glGetUniformLocation) on every call. Indexed by the U_*
	// enums in the .cpp.
	GLint lumaUniforms[ 4 ]   = {};
	GLint motionUniforms[ 9 ] = {};
	GLint cutUniforms[ 2 ]    = {};
	GLint moshUniforms[ 12 ]  = {};
	GLint outputUniforms[ 2 ] = {};

	// Full-resolution and luma buffers (resize only). Every target has its own
	// FBO with its attachments fixed at creation: nothing is re-attached per pass.
	GLuint history[ 2 ]    = { 0, 0 };// ping-pong RGBA16F: the mosh is fed back, 8 bits would band it
	GLuint clip[ 2 ]       = { 0, 0 };// last frame's clean input, RGBA8 (for the residual)
	GLuint moshFbo[ 2 ]    = { 0, 0 };// history[ i ] + clip[ i ], MRT
	GLuint lumaQ[ 2 ]      = { 0, 0 };// R16F, 1/4 resolution, this / last frame
	GLuint lumaE[ 2 ]      = { 0, 0 };// R16F, 1/8 resolution
	GLuint lumaS[ 2 ]      = { 0, 0 };// R16F, 1/16 resolution
	GLuint lumaQFbo[ 2 ]   = { 0, 0 };
	GLuint lumaEFbo[ 2 ]   = { 0, 0 };
	GLuint lumaSFbo[ 2 ]   = { 0, 0 };
	GLuint cutTexture      = 0;       // R16F 1 x 1
	GLuint cutFbo          = 0;
	int    current         = 0;       // which history[] / clip[] / luma[] hold the latest frame
	int    bufferWidth     = 0, bufferHeight = 0;
	int    qWidth = 0, qHeight = 0, eWidth = 0, eHeight = 0, sWidth = 0, sHeight = 0;

	// Per-block buffers (resize and Block Size change only).
	GLuint field[ 2 ]      = { 0, 0 };// RGBA32F: the remembered motion (Bloom), px per second, + frame-repeat count
	GLuint push[ 2 ]       = { 0, 0 };// RGBA32F: px to push each block by this frame, and the clip's frame time
	GLuint infoTexture     = 0;       // RGBA16F: raw vector px/frame, match error, zero error
	GLuint motionFbo[ 2 ]  = { 0, 0 };// field[ i ] + info + push[ i ], MRT
	int    currentField    = 0;
	int    blocksX = 0, blocksY = 0, blockSizeInUse = 0;

	bool   needReset       = true;   // next frame is an I-frame with no motion history
	double lastSeconds     = -1.0;
	int    frameCounter    = 0;      // seeds Heal's per-block random draw
	int    iFrameCount     = 0;

	moshmath::RefreshClock    refreshClock;
	moshmath::BarPhaseTracker phaseTracker;

	std::function< double() > testClock;

	// Setters run on the host's input threads (MIDI, OSC, the panel) while
	// ProcessOpenGL runs on the render thread. Nothing here reallocates in a
	// setter, but the I-Frame flag and Block Size are read-modify-written
	// across the two, so both sides take this lock (recursive, the slice
	// plugins' pattern).
	std::recursive_mutex stateMutex;

	// -- Parameters, in real units --
	bool  iFrameRequested = false; // I-Frame button, consumed by the next ProcessOpenGL
	float refresh   = 2.0f;  // `unitIndex` units between automatic I-frames; 0 = only the button
	float heal      = 0.0f;  // mean `unitIndex` units before a block heals on its own; 0 = never
	int   unitIndex = 1;     // Frames / Seconds / Beats, Delayer's order
	float amount    = 100.0f;// % of the measured motion the mosh is pushed by
	float bloom     = 0.0f;  // % : how long remembered vectors keep pushing; 100 = held
	float bleed     = 30.0f; // % of the clip's own change added (the residual)
	float threshold = 0.12f; // mean luma error above which a block is intra (refreshed); 0.2 = never
	float blockSize = 16.0f; // px, used rounded to a multiple of 4 in 8..64
	int   motion    = 0;     // Blocks / Smooth
	float mix       = 100.0f;// %

	int  instanceId         = 0;
	bool loggedProcessEntry = false;
	bool loggedFirstRender  = false;
	bool loggedPhaseLive    = false;

	// BPM: enkrat, ko pride prvi SetBeatInfo, in enkrat, če Beats teče brez njega.
	void                LogBpmOnce( bool beatsInUse );
	std::atomic< bool > beatInfoSeen{ false };
	bool                loggedBpmArrived      = false;
	bool                loggedBpmMissing      = false;
	int                 beatsFramesWithoutBpm = 0;
};
