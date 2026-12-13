#pragma once
#include <FFGLSDK.h>

#include "BlobMath.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

// P6 Overlay Blobs: the "blob tracking" overlay of TouchDesigner visuals. Boxes,
// corner brackets or circles follow the bright (or moving, or coloured) parts
// of the clip, thin lines connect them, and small pixel-font labels give each
// one an ID, its coordinates or its size -- over the clip, a dimmed clip, black
// or nothing.
//
// Pipeline per frame:
//   1. GPU: the input averaged into a small value grid (320 x 180) and
//      thresholded into a 160 x 90 coverage mask (two tiny passes).
//   2. The mask goes to the CPU ASYNCHRONOUSLY: glReadPixels into a ring of
//      three pixel-pack buffers with a fence each; a frame only ever maps a
//      buffer whose fence has already signalled (polled with a zero timeout).
//      The boxes therefore describe the picture one frame ago (two at worst).
//   3. CPU: connected components (two-pass union-find), size filter, greedy
//      nearest-neighbour tracking with lingering lost blobs and exponential
//      smoothing (BlobMath).
//   4. GPU: every box edge, ring, line, glyph and fill as one instanced draw
//      into a coverage buffer, then one output pass over the background.
//
// Reads nothing off disk except its own shaders and knows nothing about
// slices, so it works on a clip, a layer, a group or the composition.
class BlobTrackPlugin : public CFFGLPlugin
{
public:
	BlobTrackPlugin();
	~BlobTrackPlugin();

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

	// ---- Test hooks (tools/test_blobtrack.cpp); never used by Arena ----
	// Drives time by hand so linger / smoothing tests do not depend on how
	// fast the machine renders.
	void SetClockForTests( std::function< double() > clock );
	const blobmath::Tracker& TrackerForTests() const { return tracker; }
	struct ReadbackStats
	{
		int issued      = 0;// readbacks started
		int consumed    = 0;// masks labelled
		int skipped     = 0;// frames with every ring slot still in flight
		int discarded   = 0;// prehiten z novejšim rezultatom (pravo zaostajanje)
		int resetDiscards = 0;// zavrženi ob resetu (Mix spet nad 0, vrzel, nova velikost, DeInitGL): ni zaostajanje GPU
		int lastLatency = -1;// frames between a readback and its use
		int notReady    = 0;// sličice, ko nobena čakajoča ograja še ni bila signalizirana (ostane star rezultat)
		int notReadyAfterReset = 0;// isto, a v prvih kRingSize sličicah po resetu: obroč se šele polni, ni zaostajanje
		int mapFailures = 0;// glMapBufferRange vrnil nullptr: rezultat zavržen
		int fenceFailures = 0;// glFenceSync vrnil nullptr: readback ni bil izdan
	};
	const ReadbackStats& ReadbackStatsForTests() const { return stats; }
	int AnalysisWidth() const { return maskWidth; }
	int AnalysisHeight() const { return maskHeight; }
	static constexpr int ReadbackRingSizeForTests() { return kRingSize; }

private:
	void   AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void   UpdateTimeDisplayNames();
	void   UpdateSourceVisibility( bool raiseEvent );
	double NowSeconds() const;
	bool   EnsureBuffers( int maskW, int maskH, int outW, int outH, bool halo );
	void   ReleaseBuffers();
	void   DiscardReadbacks();
	void   ConsumeReadbacks();
	void   IssueReadback();
	void   LogReadbackStats( const char* when );
	void   CheckReadbackStats( double now );// enkrat na okno ~10 s, ne na sličico
	void   ResetStatsLog();
	void   LogBpmOnce( bool beatsInUse );

	ffglex::FFGLShader     valueShader;  // input -> value grid (+ motion background)
	ffglex::FFGLShader     maskShader;   // value grid -> coverage mask
	ffglex::FFGLShader     overlayShader;// instances -> coverage of lines, glyphs, fills
	ffglex::FFGLShader     outputShader; // background + fills + lines -> host
	ffglex::FFGLScreenQuad quad;

	// Uniform locations, looked up once at InitGL (FFGLShader::Set calls
	// glGetUniformLocation on every call). Indices: the U* enums in the .cpp.
	static constexpr int kValueUniforms   = 9;
	static constexpr int kMaskUniforms    = 4;
	static constexpr int kOverlayUniforms = 2;
	static constexpr int kOutputUniforms  = 11;
	GLint valueLoc[ kValueUniforms ]     = {};
	GLint maskLoc[ kMaskUniforms ]       = {};
	GLint overlayLoc[ kOverlayUniforms ] = {};
	GLint outputLoc[ kOutputUniforms ]   = {};

	// One FBO per target, attachments set once in EnsureBuffers.
	GLuint valueFbo[ 2 ]  = { 0, 0 };// value texture + background[ i ], MRT
	GLuint maskFbo        = 0;
	GLuint overlayFbo     = 0;
	GLuint valueTex       = 0;      // 2x mask size, R16F
	GLuint background[ 2 ] = { 0, 0 };// motion background ping-pong, R16F
	GLuint maskTex        = 0;      // R8 coverage, what the CPU reads
	GLuint overlayTex     = 0;      // output size, RGBA8: line/text, fill, halo coverage; RG8, dokler je Labels None (brez obrobe)
	bool   overlayHalo    = false;  // overlayTex ima kanal obrobe napisov (RGBA8)
	int    overlayBox[ 4 ] = { 0, 0, 0, 0 };// oznake te sličice: x0, y0, x1, y1 v izhodnih pikslih (OverlayBounds)
	GLuint fontTex        = 0;      // blobfont atlas, R8
	GLuint overlayVao     = 0;
	GLuint overlayVbo     = 0;
	int    currentBackground = 0;
	int    maskWidth = 0, maskHeight = 0;
	int    outWidth = 0, outHeight = 0;
	bool   resetBackground = true;
	float  inputAspect     = 16.0f / 9.0f;// picture width / height: distances and sizes are in frame heights

	// Asynchronous readback ring. A slot is "pending" from glReadPixels until
	// its fence is seen signalled (then mapped) or a newer one supersedes it.
	static constexpr int kRingSize = 3;
	struct Slot
	{
		GLuint        pbo     = 0;
		GLsync        fence   = nullptr;
		bool          pending = false;
		std::uint64_t frame   = 0;
	};
	Slot          ring[ kRingSize ];
	std::uint64_t frameCounter = 0;
	std::uint64_t resetFrame   = 0;// frameCounter ob zadnjem DiscardReadbacks (reset)
	ReadbackStats stats;
	// Log števcev: enkrat ~10 s po začetku ("health"), potem se vsakih ~10 s
	// (okno) preveri, ali je bilo v oknu kaj narobe: prava napaka (skipped ali
	// map/fence failures se je spremenil) ali GPU, ki res zaostaja (not-ready
	// ali discarded, torej prehiteni, nad ~10 % izdanih v oknu; zavrženi ob
	// resetu, resetDiscards, in not-ready v prvih sličicah po resetu,
	// notReadyAfterReset, ne štejejo). Posamezna zamuda za eno sličico
	// je normalna (CLAUDE.md dovoli 2 sličici) in ne šteje. Ponovljene vrstice
	// se redčijo (10 s, 60 s, 10 min); nazaj na 10 s šele, ko je bilo toliko
	// časa mirno, kot je trenutni razmik. Zdrav efekt tako ne piše v log vso
	// predstavo. DeInitGL vse ponastavi (ResetStatsLog).
	double        statsLoggedSeconds   = -1.0;  // začetek trenutnega okna, -1 = še ni sličice
	ReadbackStats statsWindowStart;             // števci ob začetku okna (razlika = to okno)
	double        statsReportedSeconds = -1.0e9;// zadnja vrstica "periodic"
	double        statsProblemSeconds  = -1.0e9;// konec zadnjega okna s težavo
	int           statsBackoff         = 0;     // indeks v kStatsReportGaps
	bool          loggedStatsHealth    = false;

	// Render-thread state. Setters never touch any of it: they only store the
	// scalars below, so no mutex is needed (see CLAUDE.md, "Threads").
	blobmath::Labeler                  labeler;
	blobmath::Tracker                  tracker;
	std::vector< blobmath::Blob >      blobs;
	std::vector< blobmath::Instance >  instances;
	bool                               needReset   = true;
	double                             lastSeconds = -1.0;
	std::function< double() >          testClock;

	// -- Parameters, in real units --
	int   source       = 0;     // Brightness / Motion / Color / Darkness
	float threshold    = 0.5f;  // 0..1 of the source's value
	float softness     = 1.0f;  // cells of blur before the threshold
	float keyHue       = 0.0f;  // degrees, Color only
	float adapt        = 1.0f;  // motion background, time units
	float minSize      = 2.0f;  // % of frame height (side of the equal-area square)
	float maxSize      = 60.0f;
	float maxBlobs     = 16.0f; // a slider, rounded where used
	float maxMove      = 20.0f; // % of frame height per update
	float smoothing    = 0.05f; // time units: the time constant for jitter (BlobMath::AdaptiveRemaining)
	float linger       = 0.3f;  // time units
	int   unitIndex    = 1;     // Frames / Seconds / Beats
	int   style        = 0;     // Box / Corners / Circle / Crosshair
	int   fillMode     = 0;     // None / Tint / Invert
	int   linesMode    = 1;     // None / Nearest / All / Chain
	int   labelsMode   = 1;     // None / ID / Coordinates / Size / All
	float colorH = 0.0f, colorS = 0.0f, colorB = 1.0f, colorA = 1.0f;// white
	float lineWidth    = 2.0f;  // px: whole pixels look crisp (BlobMath Snap); 2 reads on an LED wall
	float fontSize     = 2.0f;  // font pixel = this many output pixels; rounded
	int   backgroundMode = 0;   // Clip / Dimmed / Black / Transparent
	float mix          = 100.0f;// %

	int  instanceId         = 0;
	bool loggedProcessEntry = false;
	bool loggedFirstRender  = false;

	// BPM: enkrat, ko pride prvi SetBeatInfo, in enkrat, če Beats teče brez njega.
	std::atomic< bool > beatInfoSeen{ false };
	bool                loggedBpmArrived      = false;
	bool                loggedBpmMissing      = false;
	int                 beatsFramesWithoutBpm = 0;
};
