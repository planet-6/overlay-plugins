#pragma once
#include <FFGLSDK.h>

#include <atomic>
#include <functional>
#include <vector>

class OffscreenPasses;// FilmPlugin.cpp: one scope for a frame's offscreen passes

// P6 Overlay Film: an analogue film look -- grain, glow, halation and short light
// trails, each optional and mixable.
//
//   Trails    -- highlights leave a short afterimage (a max-blend feedback
//                buffer, the TouchDesigner Feedback TOP recipe), lasting
//                Trails frames / seconds / beats.
//   Glow      -- a bloom of everything above Threshold, from a half-resolution
//                downsample / upsample pyramid (Bjorge's dual filter).
//   Halation  -- the red-orange fringe film gets around hot highlights: the
//                same pyramid's second channel, minus the source itself so it
//                sits around the highlight, tinted warm and screened under.
//   Grain     -- zero-mean value noise, mid-tone weighted, 24 new patterns a
//                second whatever the frame rate.
//
// Reads nothing off disk except its own shaders and knows nothing about
// slices, so it works on a clip, a layer, a group or the composition.
class FilmPlugin : public CFFGLPlugin
{
public:
	FilmPlugin();
	~FilmPlugin();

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

	// Test hook: tools/test_film.cpp drives time by hand so a decay test does
	// not depend on how fast the machine renders. Never set in Arena.
	void SetClockForTests( std::function< double() > clock );

#ifdef FILM_PASS_TIMING
	// Test-only per-pass GPU timing: one GL_TIME_ELAPSED query per stage of
	// one ProcessOpenGL. Compiled only into tools/test_film.cpp's build
	// (-DFILM_PASS_TIMING); the Release bundle has no queries at all.
	// Stages: 0 any clear + the highlights pass (trail + pyramid level 0),
	// 1 down chain, 2 up chain, 3 output. Blocks until the GPU has finished.
	static constexpr int kTimedStages = 4;
	bool                 ReadStageTimesForTests( double milliseconds[ kTimedStages ] );
	bool                 stageTimingEnabled = false;// off while the harness times the whole frame
#endif

private:
#ifdef FILM_PASS_TIMING
	GLuint stageQueries[ kTimedStages ] = {};
	void   MarkStage( int mark );
#endif
	void   AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void   UpdateTrailsDisplayName();
	double NowSeconds() const;
	bool   EnsureBuffers( int width, int height );
	void   ReleaseBuffers();
	void   ClearTrails( OffscreenPasses& passes );
	void   CacheUniformLocations();
	// The downsample chain and every upsample step but the last (the output
	// pass does that one). Level 0 comes from the highlights pass.
	void RenderPyramid( OffscreenPasses& passes, float glowSpread, float haloSpread );

	ffglex::FFGLShader     highlightShader;// input -> trail, current highlights, pyramid level 0 (one half-res pass)
	ffglex::FFGLShader     downShader;     // level k -> level k+1
	ffglex::FFGLShader     upShader;       // level k+1 summed into level k (k >= 1)
	ffglex::FFGLShader     outputShader;   // everything -> what the host sees
	ffglex::FFGLScreenQuad quad;

	// Uniform locations, looked up once at InitGL: FFGLShader::Set( name, ... )
	// calls glGetUniformLocation on every call, ~30 string lookups a frame.
	// Sampler units are fixed and set once at InitGL too.
	struct
	{
		GLint maxUV, texelSize, useTrails, keep, threshold, knee;
	} highlightLoc = {};
	struct
	{
		GLint sourceTexel;
	} downLoc = {};
	struct
	{
		GLint coarseTexel, spread;
	} upLoc = {};
	struct
	{
		GLint maxUV, pictureSize, useTrails, useBloom, coarseTexel, spread, hasCoarse;
		GLint glowGain, haloGain, haloNorm, haloTint, threshold, knee;
		GLint grainSigma, grainSize, grainColor, grainSeed, mix;
	} outputLoc = {};

	// En FBO na nabor ciljev, teksture pripete ob alokaciji. Prehod svetlih
	// delov: highlightFbo[ n ] = trail[ n ], afterimage, down[ 0 ] na
	// izhodih 0..2 (Trails in Glow/Halation); trailsOnlyFbo[ n ] le prva dva;
	// bloomOnlyFbo le down[ 0 ] na izhodu 2. trailClearFbo[ n ] = trail[ n ].
	GLuint                highlightFbo[ 2 ]  = { 0, 0 };
	GLuint                trailsOnlyFbo[ 2 ] = { 0, 0 };
	GLuint                trailClearFbo[ 2 ] = { 0, 0 };
	GLuint                bloomOnlyFbo       = 0;
	std::vector< GLuint > downFbo;// downFbo[ k ] za k >= 1
	std::vector< GLuint > upFbo;  // upFbo[ k ], kjer up[ k ] obstaja
	GLuint trail[ 2 ] = { 0, 0 };// ping-pong, half resolution, RGBA16F: an 8-bit trail stalls when x * 0.97 rounds back to x
	// Kar sled pokaže čez to sličico: max( sled - ta sličica, 0 ), pol ločljivosti.
	// Izhodni prehod tako bere eno teksturo namesto dveh (sledi in te sličice).
	GLuint afterimage = 0;
	int    current    = 0;       // which trail[] holds the latest result

	// The blur pyramid, RGBA16F. down[k] is level k (k = 0 is half resolution);
	// up[k] (1 <= k < levels - 1) is level k with every coarser level summed in;
	// up[0] is never allocated (the output pass does that step). Only
	// ProcessOpenGL (the render thread) resizes these, so no setter can race them.
	std::vector< GLuint > down;
	std::vector< GLuint > up;
	std::vector< int >    levelWidth, levelHeight;

	int    bufferWidth = 0, bufferHeight = 0;
	bool   needReset   = true;
	bool   trailsWereOn = false;
	double lastSeconds = -1.0;

	std::function< double() > testClock;

	// -- Parameters, in real units --
	float grain         = 30.0f; // %, 0..100
	float grainSize     = 1.5f;  // px, 1..4
	float grainColor    = 15.0f; // %, 0..100
	float threshold     = 0.65f; // luma, 0..1
	float glow          = 30.0f; // %
	float glowSize      = 50.0f; // %
	float halation      = 40.0f; // %
	float halationSize  = 35.0f; // %
	float halationHue   = 35.0f; // %, 0 red .. 100 orange
	float trails        = 0.15f; // 0..4, in `unitIndex` units
	int   unitIndex     = 1;     // Frames / Seconds / Beats, Delayer's order
	float mix           = 100.0f;// %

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
