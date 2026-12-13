#pragma once
#include <FFGLSDK.h>

#include <atomic>
#include <functional>

// P6 Overlay Diff: only what moves in the clip shows; still parts fade to black.
//
// Each frame is compared with the one before it. The per-pixel difference,
// above a noise Threshold and scaled by Gain, is kept in a float trail buffer
// that fades over Decay (frames, seconds or beats) -- a max-blend feedback loop,
// the same construction as TouchDesigner's frame-difference + Feedback TOP
// recipes. The output is the clip shown only where it moved (Clip), the raw
// colour difference (Difference), or a white motion mask (Mask).
//
// Reads nothing off disk except its own shaders and knows nothing about
// slices, so it works on a clip, a layer, a group or the composition.
class DifferencePlugin : public CFFGLPlugin
{
public:
	DifferencePlugin();
	~DifferencePlugin();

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

	// Test hook: tools/test_difference.cpp drives time by hand so a decay test
	// does not depend on how fast the machine renders. Never set in Arena.
	void SetClockForTests( std::function< double() > clock );

private:
	void   AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void   UpdateDecayDisplayName();
	double NowSeconds() const;
	bool   EnsureBuffers( int width, int height );
	void   ReleaseBuffers();
	void   ClearTrails();

	ffglex::FFGLShader     accumShader;// difference + trail, into the float buffer
	ffglex::FFGLShader     copyShader; // vhod -> buffer prejšnje sličice po ponastavitvi; vhod -> gostitelj pri Mix 0
	ffglex::FFGLShader     outputShader;// trail -> what the host sees
	ffglex::FFGLScreenQuad quad;

	// Uniform locations, looked up once at InitGL. The SDK's Set( name, ... )
	// calls glGetUniformLocation on every call -- a dozen driver lookups a
	// frame for names that never change.
	struct
	{
		GLint maxUV = -1, texelSize = -1, threshold = -1, gain = -1, softness = -1, keep = -1;
	} accumLoc;
	struct
	{
		GLint maxUV = -1, outputMode = -1, mix = -1;
	} outputLoc;
	struct
	{
		GLint maxUV = -1;
	} copyLoc;

	GLuint fbo         = 0;            // le po ponastavitvi (brisanje, kopija v previous[])
	GLuint trailFbo[ 2 ] = { 0, 0 };   // trail[ i ] + previous[ i ], pripeta enkrat ob alokaciji
	GLuint previous[ 2 ] = { 0, 0 };  // last frame's input, RGBA8, ping-pong like trail[]
	GLuint trail[ 2 ]  = { 0, 0 };    // ping-pong, RGBA16F: an 8-bit trail stalls when x * 0.97 rounds back to x
	int    current     = 0;           // which trail[] / previous[] hold the latest result
	int    bufferWidth = 0, bufferHeight = 0;
	bool   needReset   = true;
	double lastSeconds = -1.0;

	std::function< double() > testClock;

	// -- Parameters, in real units --
	float threshold = 0.04f;// 0..0.5 of full scale
	float gain      = 3.0f; // 1..10
	float softness  = 1.0f; // px, 0..8
	float decay     = 0.5f; // 0..8, in `unitIndex` units
	int   unitIndex = 1;    // Frames / Seconds / Beats, Delayer's order
	int   output    = 0;    // Clip / Difference / Mask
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
