#pragma once
#include <FFGLSDK.h>

#include <functional>
#include <vector>

// P6 Overlay Point: the clip as a point cloud in space. A grid of points samples
// the picture; each point comes toward the camera by its brightness, and the
// camera can orbit the cloud -- the Kinect / LIDAR scan look, or
// TouchDesigner's "image to point cloud" instancing build, driven by luma
// instead of a depth sensor.
//
// Real geometry, not a 2D shader trick: one instanced quad per point, no vertex
// data (gl_InstanceID picks the cell, gl_VertexID the corner). A small "point
// map" pass averages the input under every cell first, so the point pass does
// one texelFetch per point. Points are additive light (a glowing cloud) or
// depth-tested solid dots, with an optional half-resolution Gaussian glow.
//
// Reads nothing off disk except its own shaders and knows nothing about
// slices, so it works on a clip, a layer, a group or the composition.
class LumaPointsPlugin : public CFFGLPlugin
{
public:
	LumaPointsPlugin();
	~LumaPointsPlugin();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int dwIndex, float value ) override;
	float    GetFloatParameter( unsigned int index ) override;
	// Overridden purely to be failure-proof: FF_FAIL from any setter makes the
	// SDK delete the instance before InitGL ever runs, with nothing logged.
	FFResult SetTextParameter( unsigned int index, const char* value ) override;

	// Test hooks: tools/test_lumapoints.cpp drives time by hand so an orbit
	// test does not depend on how fast the machine renders, and reads back the
	// orbit's accumulated phase and how many points were submitted. Never
	// used in Arena.
	void   SetClockForTests( std::function< double() > clock );
	double OrbitPhaseForTests() const { return orbitPhase; }
	int    PointCountForTests() const { return lastPointCount; }
	bool   HasDepthBufferForTests() const { return depthBuffer != 0; }// globina le za Solid
	// Vse lokacije uniform, shranjene ob InitGL (senclnik, ime, lokacija).
	struct UniformForTests
	{
		const char* shader;
		const char* name;
		GLint       location;
	};
	std::vector< UniformForTests > UniformLocationsForTests() const;

#ifdef LUMAPOINTS_PROFILE
	// Test-only GPU timing per pass (tools/run_tests.sh defines the macro; the
	// Release bundle never has it). Reading a query back stalls the CPU until
	// the GPU is done, which is fine in a test and unacceptable in Arena.
	enum ProfilePass
	{
		kProfileMap = 0,
		kProfilePoints,
		kProfileGlow,
		kProfileOutput,
		kProfilePassCount
	};
	bool   profilePasses                    = false;
	double passMs[ kProfilePassCount ]      = {};
	GLuint passQueries[ kProfilePassCount ] = {};
	bool   passRan[ kProfilePassCount ]     = {};
#endif

private:
	void   AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void   UpdatePeriodDisplayName();
	double NowSeconds() const;
	bool   EnsureBuffers( int width, int height, int cols, int rows, bool needDepth );
	void   ReleaseBuffers();

	ffglex::FFGLShader     mapShader;   // input -> point map
	ffglex::FFGLShader     pointsShader;// the cloud
	ffglex::FFGLShader     blurShader;  // glow, one direction per pass
	ffglex::FFGLShader     outputShader;// points + background + glow -> host
	ffglex::FFGLScreenQuad quad;

	// One FBO per target, attachments set once in EnsureBuffers, never
	// re-attached per frame (the pack's 2026-12-02 performance review).
	GLuint mapFbo        = 0;
	GLuint pointsFbo     = 0;// pointsTexture + depthBuffer, samo za Blend = Solid
	// Isti pointsTexture brez globine, za Additive: tam se globina ne
	// uporablja, s prilogo pa bi jo gonilnik vsako sliko nalozil in shranil
	// (pri 4K 2 x 33 MB prenosa za nic).
	GLuint pointsFboNoDepth = 0;
	GLuint glowFbo[ 2 ]  = { 0, 0 };
	GLuint emptyVao      = 0;// core profile refuses glDrawArrays with no VAO bound, even with no attributes
	GLuint pointMap      = 0;// cols x rows, RGBA16F
	GLuint pointsTexture = 0;// viewport size, RGBA8 premultiplied
	GLuint depthBuffer   = 0;// velikost viewporta, za Blend = Solid; ustvarjen sele ob prvem Solid (pri 4K 33 MB)
	GLuint glow[ 2 ]     = { 0, 0 };// half size ping-pong
	int    bufferWidth = 0, bufferHeight = 0;
	int    mapCols = 0, mapRows = 0;

	// Uniform locations, looked up once at InitGL. FFGLShader::Set calls
	// glGetUniformLocation on every call. Indices are the U*_ enums in
	// LumaPointsPlugin.cpp.
	static constexpr int kMapUniforms    = 7;
	static constexpr int kPointsUniforms = 23;
	static constexpr int kBlurUniforms   = 2;
	static constexpr int kOutputUniforms = 8;
	GLint mapLoc[ kMapUniforms ]       = {};
	GLint pointsLoc[ kPointsUniforms ] = {};
	GLint blurLoc[ kBlurUniforms ]     = {};
	GLint outputLoc[ kOutputUniforms ] = {};

	// -- The orbit clock (render thread only) --
	std::function< double() > testClock;
	double                    lastSeconds    = -1.0;
	double                    orbitPhase     = 0.0;// [0, 1), accumulated
	int                       lastPointCount = 0;

	// -- Parameters, in real units. Setters (host thread) only store these
	// scalars; ProcessOpenGL reads each once per frame. --
	float density     = 160.0f;// points across; a slider, rounded where used
	float pointSize   = 4.0f;  // px at the picture's plane
	float sizeByLuma  = 50.0f; // %
	int   shape       = 0;     // Round / Square / Soft
	float depthPct    = 30.0f; // % of frame height a white point comes forward
	bool  invert      = false;
	float threshold   = 8.0f;  // % luma
	float jitter      = 0.0f;  // % of the grid spacing
	float tilt        = 10.0f; // degrees
	float rotate      = 0.0f;  // degrees
	int   orbit       = 1;     // Off / Swing / Spin
	float orbitPeriod = 8.0f;  // in `unitIndex` units; 0 = frozen
	float orbitRange  = 30.0f; // degrees, Swing only
	int   unitIndex   = 1;     // Frames / Seconds / Beats, Delayer's order
	float zoom        = 100.0f;// %
	float fov         = 40.0f; // degrees
	int   colorMode   = 0;     // Source / White / Tint / Luma
	float tintH = 0.55f, tintS = 0.7f, tintB = 1.0f, tintA = 1.0f;// ice blue
	int   blend       = 0;     // Additive / Solid
	float glowAmount  = 40.0f; // %
	int   background  = 0;     // Black / Clip / Transparent
	float clipLevel   = 20.0f; // %
	float mix         = 100.0f;// %

	int  instanceId         = 0;
	bool loggedProcessEntry = false;
	bool loggedFirstRender  = false;
};
