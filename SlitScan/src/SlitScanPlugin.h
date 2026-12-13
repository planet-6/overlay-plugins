#pragma once
#include <FFGLSDK.h>

#include <functional>
#include <mutex>
#include <vector>

#include "SlitMath.h"

// P6 Overlay Slit: every row (or column, ring, angle or brightness level) of the
// picture comes from a different moment -- the classic slit-scan / time
// displacement effect (TouchDesigner's Texture 3D TOP + Time Machine TOP,
// After Effects' Time Displacement).
//
// Every frame the input is copied into a GPU history (GL_TEXTURE_2D_ARRAY
// chunks at Quality-scaled resolution, the Advanced Output plugins' Delayer
// design); one full-screen pass then gives every pixel its own age from the
// delay map and cross-fades the two neighbouring frames, so the time ramp is
// smooth instead of banded. See ../SlitScan/CLAUDE.md.
//
// Reads nothing off disk except its own shaders and knows nothing about
// slices, so it works on a clip, a layer, a group or the composition.
class SlitScanPlugin : public CFFGLPlugin
{
public:
	SlitScanPlugin();
	~SlitScanPlugin();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int dwIndex, float value ) override;
	float    GetFloatParameter( unsigned int index ) override;
	// Overridden purely to be failure-proof: FF_FAIL from any setter makes the
	// SDK delete the instance before InitGL ever runs, with nothing logged.
	FFResult SetTextParameter( unsigned int index, const char* value ) override;

	// Test hook: tools/test_slitscan.cpp drives time by hand so Seconds and
	// Beats are checked to the frame. Never set in Arena.
	void SetClockForTests( std::function< double() > clock );

	// What the history currently is, for logs and the offscreen harness.
	int           HistoryWidth() const { return storageWidth; }
	int           HistoryHeight() const { return storageHeight; }
	int           HistoryCapacity() const { return history.Capacity(); }
	int           HistoryFrames() const { return history.Size(); }
	int           HistoryChunks() const { return static_cast< int >( chunkTextures.size() ); }
	std::uint64_t HistoryBytes() const;
	// Table uploads since creation, so the harness can prove they are skipped.
	int cycleUploads = 0;
	int ageUploads   = 0;

	// Testni kavelji za tools/test_slitscan.cpp, v Areni se ne uporabljajo:
	// CreateChunk se obnasa, kot da GL zavrne alokacijo (GL_OUT_OF_MEMORY);
	// zapah po neuspeli alokaciji; vse lokacije uniform, shranjene ob InitGL.
	bool failChunkAllocationsForTests = false;
	bool AllocationFailedForTests() const { return allocationFailed; }
	struct UniformForTests
	{
		const char* name;
		GLint       location;
	};
	std::vector< UniformForTests > UniformLocationsForTests() const;

#ifdef SLITSCAN_PASS_TIMING
	// Test-only (tools/run_tests.sh defines it; the CMake bundle never does):
	// GL_TIME_ELAPSED per pass -- 0 capture, 1 table upload, 2 output -- read
	// back at once, which stalls. Never compiled into what Arena loads.
	bool   timePasses     = false;
	double passMs[ 3 ]    = { 0.0, 0.0, 0.0 };
	bool   skipCapture    = false;// A/B: what the capture pass costs in total GPU time
#endif

private:
	void   AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void   UpdateDelayDisplayName();
	double NowSeconds() const;

	// -- GPU history (Delayer's design) --
	// Brings the storage to the wanted resolution (debounced) and depth (one
	// chunk per frame at most). Never fails: on any GL error the history just
	// stays shallower, and the deepest pixels hold the oldest frame held.
	// Pri globini 0 je efekt neaktiven (izhod = vhod); LogAllocationFailure
	// to enkrat jasno zapise.
	void   UpdateStorage( double now, int pictureWidth, int pictureHeight, int neededFrames );
	GLuint CreateChunk( int layers, int width, int height );// 0 on a GL error
	void   ReplaceStorage( double now, int width, int height, int neededFrames );
	void   FreeStorage();
	void   CaptureInput( const FFGLTextureStruct& input, int slot );
	void   UploadTables( const std::vector< float >& ages );
	void   DrawPassthrough( const FFGLTextureStruct& input );
	void   LogBudgetClampIfChanged( int neededFrames, int budgetFrames, float fps );
	void   LogAllocationFailure( int neededFrames );// enkrat na neuspelo alokacijo, z dejansko globino
	void   NoteAllocationResult( double now, bool failed );// odlog ponovnih poskusov: raste ob neuspehu, 0 ob uspehu

	ffglex::FFGLShader     shader;       // the slit-scan pass, into the host's FBO
	ffglex::FFGLShader     captureShader;// input -> one history layer
	ffglex::FFGLScreenQuad quad;
	GLuint                 ageTableTexture  = 0;// kAgeTableSize x 1, R32F
	GLuint                 slotTableTexture = 0;// kMaxHistoryFrames x 1, RG32F
	GLuint                 dummyArray       = 0;// bound to unused Ring units
	GLuint                 captureFbo       = 0;
	GLuint                 copyReadFbo      = 0;

	std::vector< GLuint > chunkTextures;
	std::vector< int >    chunkSizes;
	int                   storageWidth   = 0;
	int                   storageHeight  = 0;
	int                   pictureWidth   = 0;// input size the storage was made for
	int                   pictureHeight  = 0;
	int                   maxArrayLayers = 256;// GL_MAX_ARRAY_TEXTURE_LAYERS, read in InitGL
	slit::History         history;
	slit::FpsEstimator    fps;
	double                lastSeconds        = -1.0;
	double                resizePendingSince = -1.0;
	int                   pendingWidth       = 0;
	int                   pendingHeight      = 0;
	int                   lastClampLogged    = -1;
	bool                  allocationFailed   = false;
	// Odlog po neuspeli alokaciji: brez zgodovine (0 slicic) sme nova Quality
	// poskusiti znova sele retryGapSeconds po zadnjem neuspehu; razmik se ob
	// vsakem neuspehu podvoji (1 s do 60 s), ob uspehu ali novi velikosti
	// vhoda (FreeStorage) pa pade na 0. Sicer bi stopnicast LFO na Quality ob
	// polnem VRAM vsako umirjeno vrednost poskusil in zapisal dve vrstici.
	double                failedAllocationSeconds = -1.0;
	double                retryGapSeconds         = 0.0;
	std::vector< float >  ageTable;
	std::vector< float >  uploadedAges;      // what the age texture holds
	std::vector< float >  cycleTable;        // position -> (chunk, layer), as uploaded
	std::vector< int >    slotPosition;      // slot -> position in the cycle
	unsigned              uploadedGeneration = ~0u;
	bool                  tablesValid        = false;// false after InitGL: upload both

	// Uniform locations, looked up once in InitGL.
	struct
	{
		GLint maxUV = -1, pictureSize = -1, historyFrames = -1, ringHead = -1, ringLength = -1;
		GLint mapMode = -1, reverse = -1, curveExponent = -1, steps = -1, center = -1, mix = -1;
	} loc;
	GLint captureMaxUVLoc = -1;

	std::function< double() > testClock;

	// -- Parameters, in real units, panel order --
	float delay     = 1.0f;  // 0..16, in `unitIndex` units
	int   unitIndex = 1;     // Frames / Seconds / Beats, Delayer's order
	int   mapIndex  = 0;     // Rows / Columns / Radius / Angle / Luma
	bool  reverse   = false;
	float curve     = 0.0f;  // -1..1, 0 = linear
	float steps     = 0.0f;  // 0..32, < 2 = smooth
	float centerX   = 50.0f; // % of the picture, from the left
	float centerY   = 50.0f; // % of the picture, from the TOP
	float quality   = 75.0f; // % of the picture size the history is stored at
	float mix       = 100.0f;// %

	int  instanceId         = 0;
	bool loggedProcessEntry = false;
	bool loggedFirstRender  = false;

	// Resolume calls the setters on its own threads (Input Controller, MIDI,
	// OSC) while ProcessOpenGL runs on the render thread. Today's setters only
	// write scalars, but ProcessOpenGL reallocates the history and walks
	// containers; the Advanced Output Delayer crashed Arena (2026-12-02) the
	// moment a setter touched shared state without a lock. Every setter,
	// ProcessOpenGL and DeInitGL hold this. Recursive so a future setter
	// called from inside ProcessOpenGL cannot deadlock.
	std::recursive_mutex stateMutex;
};
