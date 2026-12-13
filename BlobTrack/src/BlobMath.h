#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Everything P6 Overlay Blobs decides on the CPU, with no GL and no plugin state,
// so tools/test_blobtrack.cpp drives the exact code the plugin runs (the
// DiffMath / LineMath pattern of the other effects in this repo):
//
//   time      -- Frames / Seconds / Beats, BPM sanitising, gap reset
//   Labeler   -- connected components of the small coverage mask (two-pass,
//                union-find, 8-connected), with sub-cell bounding boxes
//   FilterBlobs -- Min Size / Max Size / Max Blobs
//   Tracker   -- IDs across updates: greedy nearest-neighbour matching inside
//                a distance gate, lingering lost blobs, exponential smoothing
//   BuildOverlay -- boxes, connections and labels as GPU instances
//
// Nothing here allocates once its vectors have grown to the largest size they
// need: the plugin calls all of it on the render thread every frame.
namespace blobmath
{
// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------
enum class Unit
{
	Frames  = 0,
	Seconds = 1,
	Beats   = 2,
};

Unit        UnitFromIndex( int index );// anything unknown -> Seconds (the default)
const char* UnitLabel( Unit unit );    // "frames" / "seconds" / "beats", for the slider labels

// Resolume sends its BPM through FF_SET_BEATINFO; a host that never calls it
// leaves the SDK's own value, and a NaN / 0 / negative BPM must not turn into
// an infinite or negative time.
constexpr float kDefaultBpm = 120.0f;
constexpr float kMinBpm     = 1.0f;
constexpr float kMaxBpm     = 999.0f;
float           SanitizeBpm( float bpm );

// The longest frame step honoured: a stalled frame must not expire every
// lingering blob or jump every smoothed box in one go.
constexpr double kMaxFrameSeconds = 0.25;
// A longer gap between two rendered frames means the layer was off (clip
// stopped, column switched): tracks, IDs and the motion background are stale.
constexpr double kResetGapSeconds = 0.5;

double ClampFrameSeconds( double lastSeconds, double nowSeconds );
bool   ShouldReset( double lastSeconds, double nowSeconds );

// How many `unit`s one rendered frame lasted: 1 for Frames, the frame's
// seconds for Seconds, seconds * BPM / 60 for Beats. Every time parameter is
// then consumed in its own unit, so all three behave the same at 30, 60 or
// 144 fps (Frames by definition does not).
double ElapsedUnits( Unit unit, double frameSeconds, float bpm );

// Exponential smoothing: the fraction of the remaining distance to the target
// covered in `elapsed`, for time constant `tau` (same unit). tau <= 0 = snap.
// 1 - exp( -elapsed / tau ) composes exactly: two half-frames = one frame.
double SmoothingStep( double elapsed, double tau );

// Per-frame multiplier that falls to 1 % after `fadeTime` (same unit as
// `elapsed`). fadeTime <= 0 = 0 (nothing kept). Used for the motion
// background: "Adapt 1 s" = a change is 99 % absorbed after one second.
double KeepFactor( double elapsed, double fadeTime );

// ---------------------------------------------------------------------------
// Blobs
// ---------------------------------------------------------------------------
// Normalised picture coordinates, OpenGL orientation: x 0..1 left to right,
// y 0..1 BOTTOM to top (the mask is read back bottom row first).
struct Blob
{
	float cx = 0, cy = 0;          // coverage-weighted centroid
	float x0 = 0, y0 = 0, x1 = 0, y1 = 0;// bounding box, sub-cell
	float area = 0;                // fraction of the frame covered (0..1)
};

// A mask cell belongs to a blob from this coverage up (byte, of 255). A
// quarter: a soft edge that only grazes a cell does not glue two blobs.
constexpr std::uint8_t kOnLevel = 64;

class Labeler
{
public:
	// mask: width * height coverage bytes, row 0 = bottom. Appends nothing:
	// `out` is cleared and refilled, in label order (bottom-left first).
	void Label( const std::uint8_t* mask, int width, int height, std::uint8_t onLevel, std::vector< Blob >& out );

	// Per cell after Label(): 0 = background, else 1-based blob index into `out`.
	const std::vector< int >& Labels() const { return labels; }

private:
	int Find( int a );
	int Union( int a, int b );

	struct Accumulator
	{
		double sumW, sumX, sumY;
		float  x0, y0, x1, y1;
	};

	std::vector< int >         labels;// provisional, then final
	std::vector< int >         parent;// union-find forest over provisional labels
	std::vector< int >         remap; // root -> final 1-based index
	std::vector< Accumulator > acc;
	std::vector< float >       peakScratch;// highest coverage per blob, for one-cell-wide blobs
};

// Blob size as the side of the square with the same area, in % of the frame
// HEIGHT: a 108 px blob on a 1080 px frame is 10 %, whatever the aspect.
float BlobSizePercent( const Blob& blob, float aspect );

// Drops blobs outside [minSize, maxSize] (BlobSizePercent), then keeps the
// `maxCount` largest. The survivors are sorted largest first. No allocation.
void FilterBlobs( std::vector< Blob >& blobs, float minSize, float maxSize, int maxCount, float aspect );

// ---------------------------------------------------------------------------
// Tracking
// ---------------------------------------------------------------------------
struct Track
{
	int   id = 0;
	float tx = 0, ty = 0, tw = 0, th = 0;// target: the last matched detection (centre, size)
	float x = 0, y = 0, w = 0, h = 0;    // shown: smoothed toward the target every frame
	bool  missing = false;               // not matched in the latest update
	double lost   = 0.0;                 // units missing so far
};

// Room for Max Blobs (64) plus as many lingering ones.
constexpr int kMaxTracks = 128;
// IDs count up like TouchDesigner's Blob Track TOP (every new blob gets the
// next number) and wrap here so a label never grows past four digits.
constexpr int kMaxId = 9999;

class Tracker
{
public:
	Tracker();
	void Reset();// forget every track; IDs start at 1 again

	// A new set of detections arrived. Greedy nearest-neighbour: every
	// (track, blob) pair closer than maxMove (fraction of frame height,
	// x scaled by aspect) is sorted by distance and taken shortest first.
	// Unmatched tracks start missing (they keep their ID while they linger,
	// and are revived if a blob reappears in reach); unmatched blobs become
	// new tracks.
	void Update( const std::vector< Blob >& blobs, float maxMove, float aspect );

	// Once per rendered frame: glide each shown box toward its target, age
	// the missing ones and drop those missing for `linger` or more. elapsed,
	// smoothing and linger in the same unit; aspect = picture width / height.
	//
	// The smoothing is ADAPTIVE (the idea of Casiez et al.'s 1-euro filter,
	// in its simplest form): the time constant is `smoothing` while the box is
	// within a fraction of a cell of its target -- where the only movement is
	// measurement jitter -- and shrinks as the box falls behind, so a blob
	// that really moves is followed closely instead of trailed by
	// speed x smoothing.
	void Advance( double elapsed, double smoothing, double linger, float aspect = 1.0f );

	const std::vector< Track >& Tracks() const { return tracks; }
	int                          NextId() const { return nextId; }

private:
	struct Pair
	{
		float d;
		int   track, blob;
	};
	std::vector< Track > tracks;// in creation order, so IDs ascend
	std::vector< Pair >  pairs;
	std::vector< char >  trackUsed, blobUsed;
	int                  nextId = 1;
};

// How far behind its target a box may be (in frame heights) before the
// smoothing starts to let go: about one mask cell at 160 x 90. Below it the
// full Smoothing applies; at k times this distance, 1 / (1 + k) of it.
// A box following a blob at speed v trails it by about sqrt( v k Smoothing ):
// 0.9 frame heights a second at 0.05 s is 0.006 frame heights, 7 px at 1080p.
constexpr float kCatchUpDistance = 0.01f;

// The fraction of the distance to the target still left after `elapsed`,
// for a box that starts `distance` behind it. The box obeys
//
//   d' = -d ( 1 + d / kCatchUpDistance ) / smoothing
//
// (plain exponential smoothing whose time constant shrinks with the lag),
// integrated EXACTLY: with u = d / k, u / ( 1 + u ) decays as
// exp( -t / smoothing ). Stepping it per frame instead gave a 30 fps box
// four times less lag than a 120 fps one; the closed form is the same at any
// frame rate. smoothing <= 0 = 0 (snap).
double AdaptiveRemaining( double distance, double elapsed, double smoothing );

// 1 for a track seen in the latest update, fading to 0 across Linger.
float TrackFade( const Track& track, double linger );

// ---------------------------------------------------------------------------
// Overlay
// ---------------------------------------------------------------------------
enum Style
{
	kStyleBox = 0,
	kStyleCorners,
	kStyleCircle,
	kStyleCrosshair,
	kStyleCount
};
enum Fill
{
	kFillNone = 0,
	kFillTint,
	kFillInvert,
	kFillCount
};
enum Lines
{
	kLinesNone = 0,
	kLinesNearest,
	kLinesAll,
	kLinesChain,
	kLinesCount
};
enum Labels
{
	kLabelsNone = 0,
	kLabelsId,
	kLabelsCoordinates,
	kLabelsSize,
	kLabelsAll,
	kLabelsCount
};

// One GPU instance (blobtrack_overlay.vert): 8 floats, all in output pixels,
// OpenGL orientation (y up).
enum Kind
{
	kKindSegment = 0,// a = p0.xy, p1.xy; b.x = half width
	kKindRing    = 1,// a = centre.xy, radius; b.x = half width
	kKindGlyph   = 2,// a = glyph rect grown by one font pixel each side; b.w = character code
	kKindFill    = 3,// a = rect x0, y0, x1, y1
};
struct Instance
{
	float a[ 4 ];
	float b[ 4 ];// b.x half width, b.y strength (fade), b.z kind, b.w glyph code
};

struct OverlayParams
{
	int    style     = kStyleBox;
	int    fill      = kFillNone;
	int    lines     = kLinesNearest;
	int    labels    = kLabelsId;
	float  lineWidth = 1.5f;// px
	int    fontScale = 2;   // one font pixel = this many output pixels
	float  width = 1920.0f, height = 1080.0f;// output pixels
	double linger    = 0.3;
};

// Glyph cell of BlobFont: 5 x 7 pixels drawn, advance 6, line pitch 9.
constexpr int kGlyphW = 5, kGlyphH = 7, kGlyphAdvance = 6, kLinePitch = 9;
constexpr int kMaxLabelLines = 3, kMaxLabelChars = 16;

// The label text of a track, one string per line ("ID 12", "512,300",
// "120x80"); coordinates are output pixels from the TOP-left, which is how a
// person reads a picture. Returns the line count. No allocation.
int FormatLabel( const Track& track, int labels, float width, float height, char ( &lines )[ kMaxLabelLines ][ kMaxLabelChars ] );

// Bottom-left pixel (OpenGL) of the first glyph of label line `line`: above
// the box's top-left corner, or below the box when there is no room above,
// kept inside the frame horizontally. Whole pixels, so glyphs stay crisp.
void LabelOrigin( const Track& track, const OverlayParams& params, int lineCount, int longestLine, int line, float& x, float& y );

// Appends everything drawn for this frame. Stops at maxInstances.
void BuildOverlay( const std::vector< Track >& tracks, const OverlayParams& params, std::vector< Instance >& out, size_t maxInstances );

// Pravokotnik v izhodnih pikslih (x0, y0, x1, y1; x1 in y1 izključno), ki
// zajame vsak piksel, ki ga lahko nariše katerakoli instanca (četverokotniki
// iz blobtrack_overlay.vert, z rezervo), obrezan na sliko. Brez instanc je
// prazen (vse 0); ob nekončni koordinati ali polovični širini cela slika.
void OverlayBounds( const std::vector< Instance >& instances, int width, int height, int ( &box )[ 4 ] );
}// namespace blobmath
