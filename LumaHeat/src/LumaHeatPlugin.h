#pragma once
#include <FFGLSDK.h>

#include <cstdint>
#include <atomic>
#include <functional>
#include <mutex>

// P6 Overlay Heat: the clip coloured like a thermal (FLIR) camera.
//
// A gradient map by luminance -- TouchDesigner's Lookup TOP + Ramp TOP recipe
// -- with what makes it read as a thermal camera rather than a colour effect:
// measured FLIR palettes, Low/High/Gamma levels (which brightness is cold and
// which is hot), the softness of a low-resolution sensor (Blur), its grain
// (Noise), and an optional Motion boost: parts that move run hotter and cool
// down over Heat Decay (frames, seconds or beats), Difference's frame-difference
// trail built in so one effect does it.
//
// Reads nothing off disk except its shaders and knows nothing about slices,
// so it works on a clip, a layer, a group or the composition.
class LumaHeatPlugin : public CFFGLPlugin
{
public:
	LumaHeatPlugin();
	~LumaHeatPlugin();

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

	// Test hook: tools/test_lumaheat.cpp drives time by hand so a decay test
	// does not depend on how fast the machine renders. Never set in Arena.
	void SetClockForTests( std::function< double() > clock );

#ifdef LUMAHEAT_PROFILE
	// Test build only (tools/run_tests.sh defines LUMAHEAT_PROFILE): called
	// before (true) and after (false) each pass -- 0 luma/horizontal blur,
	// 1 vertical blur, 2 motion, 3 output -- so the test can wrap each in a
	// GL_TIME_ELAPSED query. Absent from the Release bundle.
	std::function< void( int pass, bool begin ) > profileHook;
#endif

private:
	void   AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void   UpdateDecayDisplayName();
	double NowSeconds() const;
	bool   EnsureBuffers( int width, int height );
	void   EnsureTrail();
	void   ReleaseBuffers();
	void   ClearMotion();
	void   BindTarget( GLuint framebuffer ) const;

	ffglex::FFGLShader     blurShader;  // luminance + one blur direction
	ffglex::FFGLShader     motionShader;// frame difference folded into the heat trail
	ffglex::FFGLShader     outputShader;// levels, motion, noise, palette -> host
	ffglex::FFGLShader     copyShader;  // Mix 0: vhod -> gostitelj, isti bajti brez dela izhodnega shaderja
	ffglex::FFGLScreenQuad quad;

	// One framebuffer per target texture, built with the textures: switching
	// a single FBO's attachment every pass makes the driver revalidate it
	// each time, for nothing.
	GLuint fboBlurH         = 0;
	GLuint fboLuma[ 2 ]     = { 0, 0 };
	GLuint fboTrail[ 2 ]    = { 0, 0 };
	GLuint paletteTexture = 0;           // kPaletteWidth x PaletteCount(), RGBA8, one row per palette
	GLuint blurH          = 0;           // RG16F: premultiplied luminance, alpha -- horizontal pass (working resolution)
	GLuint lumaFrames[ 2 ] = { 0, 0 };   // RG16F, the same after the vertical pass; this frame and the last
	GLuint trail[ 2 ]      = { 0, 0 };   // R16F motion heat, ping-pong: an 8-bit trail stalls when x * 0.97 rounds back to x; narejen ob prvem vklopu Motion
	int    currentLuma    = 0;           // which lumaFrames[] holds this frame
	int    currentTrail   = 0;           // which trail[] holds the latest heat
	int    bufferWidth = 0, bufferHeight = 0;// the working resolution: the picture, or half of it from Blur 1.5 px
	bool   needReset      = true;        // after a gap / resize: no "previous" frame yet
	bool   previousLumaStale = true;     // the luma pass was skipped (Blur 0, Motion 0): lumaFrames[] are old
	bool   motionWasOn    = false;
	double lastSeconds    = -1.0;
	std::uint32_t frameCounter = 0;      // noise seed

	std::function< double() > testClock;

	// Uniform locations, looked up once at InitGL instead of by name on every
	// Set() of every frame. Sampler units never change, so they are set there
	// too and not per frame.
	struct
	{
		GLint fromInput = -1, maxUV = -1, pixelSize = -1, clampTexel = -1, direction = -1, radius = -1, tapsPerSide = -1;
	} blurUniforms;
	struct
	{
		GLint threshold = -1, gain = -1, keep = -1;
	} motionUniforms;
	struct
	{
		GLint maxUV = -1, pictureSize = -1, paletteRow = -1, paletteWidth = -1, low = -1, high = -1, gamma = -1,
		      minLevelSpan = -1, motionAmount = -1, noiseAmount = -1, noiseCell = -1, seed = -1, mix = -1, lumaFromInput = -1;
	} outputUniforms;
	GLint copyMaxUV = -1;

	// Resolume calls the setters on its own threads (Input Controller, MIDI,
	// OSC) while ProcessOpenGL runs on the render thread. Nothing a setter does
	// here reallocates today, but the Advanced Output plugins learned the hard
	// way what a setter that one day does costs without this; recursive so a
	// render-thread call into a setter can never deadlock.
	std::recursive_mutex stateMutex;

	// -- Parameters, in real units --
	int   palette   = 0;     // heatmath::Palette
	float low       = 0.05f; // luminance that is coldest
	float high      = 0.95f; // luminance that is hottest
	float gamma     = 1.0f;  // 0.25..1.75, neutral in the middle of the slider
	float blur      = 4.0f;  // px radius
	float noise     = 10.0f; // %
	float motion    = 0.0f;  // %
	float decay     = 1.0f;  // Heat Decay, in `unitIndex` units
	int   unitIndex = 1;     // Frames / Seconds / Beats, Delayer's order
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
