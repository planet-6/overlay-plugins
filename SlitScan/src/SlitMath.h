#pragma once
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

// Everything Slit Scan decides on the CPU, as free functions and one small
// class with no GL and no plugin state, so tools/test_slitscan.cpp drives the
// exact code the plugin runs. The history half (units, BPM, fps, History,
// chunks, budget, Quality) is copied from the Advanced Output plugins'
// Delayer/src/DelayMath.{h,cpp} -- an independent copy on purpose; what
// changed is marked where it changed.
//
// Vocabulary used throughout:
//   fraction -- where a pixel sits on the delay map, 0..1: 0 = live,
//               1 = the full Delay. The shader computes it per pixel
//               (Rows / Columns / Radius / Angle / Luma), then Reverse,
//               Curve and Steps reshape it. RawFraction / ShapeFraction
//               are the same formulas on the CPU, for the tests.
//   age      -- how many captured frames back: 0 = this frame (drawn from
//               the live input), 1 = the previous frame, ... Fractional
//               ages cross-fade the two neighbouring frames, which is what
//               keeps a slit-scan from breaking into hard bands.
//   slot     -- one physical layer of the GPU history, numbered
//               0..capacity-1 across all chunks (see LocateSlot).
namespace slit
{
enum class Unit
{
	Frames  = 0,
	Seconds = 1,
	Beats   = 2,
};

Unit        UnitFromIndex( int index );// anything unknown -> Seconds (the default)
const char* UnitLabel( Unit unit );    // "frames" / "seconds" / "beats", for the Delay label

// Resolume sends its BPM through FF_SET_BEATINFO; a host that never calls it
// leaves the SDK's own 120, and a NaN / 0 / negative BPM must not turn into an
// infinite delay.
constexpr float kDefaultBpm = 120.0f;
constexpr float kMinBpm     = 1.0f;
constexpr float kMaxBpm     = 999.0f;
float           SanitizeBpm( float bpm );

// Frame rate estimate bounds. 60 until measured.
constexpr float kDefaultFps = 60.0f;
constexpr float kMinFps     = 1.0f;
constexpr float kMaxFps     = 240.0f;
float           SanitizeFps( float fps );

// The Delay slider in seconds. Frames have no fixed duration, so Frames
// converts with the measured frame rate; Beats with the host BPM.
double DelaySeconds( float delay, Unit unit, float bpm, float fps );

// Frames of history (including the current frame) needed to show `delay`.
// Frames is exact: ceil(delay) + 1 (ages 0..ceil(delay), so the cross-fade at
// the far end has both of its frames). Seconds/Beats are converted with the
// current fps estimate and given 10 % + 2 frames of headroom, so a frame rate
// that wobbles upwards doesn't immediately run the oldest frame off the end.
int FramesNeeded( float delay, Unit unit, float bpm, float fps );

// -- The delay map ------------------------------------------------------------

enum class Map
{
	Rows    = 0,// top live -> bottom Delay old: the classic
	Columns = 1,// left live -> right Delay old
	Radius  = 2,// centre live -> farthest corner Delay old
	Angle   = 3,// clockwise from straight up around the centre
	Luma    = 4,// the clip's own brightness: black live, white Delay old
};
Map MapFromIndex( int index );// anything unknown -> Rows

// The raw map for one pixel, before Reverse / Curve / Steps. Same formula as
// MapFraction() in shaders/slitscan.frag; the plugin never calls this, the
// tests do, so the GLSL and this stay checked against each other.
//   px, py   -- pixel index, py counted from the TOP (composition convention)
//   width, height -- picture size in pixels
//   cx, cy   -- Centre, 0..1 of the picture, cy from the top
//   luma     -- the live pixel's luma (Luma map only)
// Rows / Columns put the first pixel row exactly at 0 and the last exactly at
// 1, so "top row live, bottom row Delay old" holds to the pixel.
float RawFraction( Map map, float px, float py, int width, int height, float cx, float cy, float luma );

// Curve -1..1 -> the exponent applied to the fraction: 4^-curve. 0 is linear;
// +1 = f^0.25 (most of the picture near the full delay), -1 = f^4 (most of
// it near live). Neutral at the centre of the slider's travel.
float CurveExponent( float curve );

// Reverse (1 - f), then Curve, then Steps. Steps rounds to an integer where
// it is consumed (the slider is FF_TYPE_STANDARD); below 2 it is off, so the
// map stays continuous. N steps = N flat bands, the first live and the last
// the full Delay.
float ShapeFraction( float fraction, bool reverse, float curve, float steps );

// -- VRAM ---------------------------------------------------------------------

// RGBA8 history: 4 bytes a pixel. Changed from Delayer's 2 GiB: these are
// overlay effects meant to sit on several layers at once, and at 1080p /
// Quality 75 one GiB still holds ~4 s at 60 fps -- past the useful range of
// the default. Quality is the knob, not the budget (no VRAM param).
constexpr std::uint64_t kBytesPerPixel   = 4;
constexpr std::uint64_t kVramBudgetBytes = 1ull * 1024ull * 1024ull * 1024ull;// 1 GiB

// The age -> slot table is a 1-row texture, one texel per frame held; this is
// its width, and so a hard cap on the history (68 s at 60 fps -- far past any
// budget at a sane Quality).
constexpr int kMaxHistoryFrames = 4096;

std::uint64_t FrameBytes( int width, int height );

// How many history frames fit in `budgetBytes` at width x height, also capped
// at `maxFramesTotal` (what the chunk layout can address). >= 0.
int BudgetFrames( int width, int height, std::uint64_t budgetBytes, int maxFramesTotal );

// The history lives in up to kMaxChunks GL_TEXTURE_2D_ARRAYs that are ADDED
// as the needed depth grows, never reallocated -- so raising Delay costs one
// chunk allocation, not a copy of the whole history.
//
// Changed from Delayer: the FIRST chunk is exactly what is needed (Delayer
// started at 4 layers and doubled, which at the default 1 s landed on
// 4+8+16+32+64 = 124 layers for 68 needed -- 82 % waste). After that a chunk
// is at least as big as everything allocated so far AND at least
// kMinChunkLayers << chunkCount (Delayer's doubling floor, from 8), so
// raising Delay one frame at a time still reaches 4096 layers within the ten
// chunks on a 2048-layer GPU (the M3 Pro's GL_MAX_ARRAY_TEXTURE_LAYERS;
// unit-tested).
constexpr int kMaxChunks      = 10;
constexpr int kMinChunkLayers = 8;

// Layers for the next chunk, or 0 when nothing more is needed or allowed.
//   chunkCount / allocated  -- chunks and total layers already allocated
//   needed                  -- FramesNeeded(); <= 1 needs no history at all
int NextChunkLayers( int chunkCount, int allocated, int needed, int budgetFrames, int maxLayersPerChunk );

// Slot -> (chunk, layer) given the chunk sizes in allocation order. False
// when the slot is past the end.
bool LocateSlot( int slot, const std::vector< int >& chunkSizes, int& chunk, int& layer );

// -- Resolution ---------------------------------------------------------------

// Quality (10..100 %) scales the picture size; each side is at least 1 pixel.
constexpr float kMinQualityPercent = 10.0f;
void            HistorySize( int pictureWidth, int pictureHeight, float qualityPercent, int& outWidth, int& outHeight );

// -- Time ---------------------------------------------------------------------

// A gap longer than this between two rendered frames means the layer was off
// (clip stopped, column switched). The history is then flushed: the time
// lookup would otherwise cross-fade frames from before the gap into rows that
// should be a fraction of a second old. Difference's 0.5 s rule, not Delayer's
// minutes-long Auto Reset -- see CLAUDE.md.
constexpr double kResetGapSeconds = 0.5;

// True when the history must be thrown away before this frame: a clock that
// went backwards, or a gap longer than kResetGapSeconds. lastSeconds < 0 means
// "never called" (nothing to flush).
bool ShouldReset( double lastSeconds, double nowSeconds );

// Frame-rate estimate from the intervals between ProcessOpenGL calls: an
// exponential average, ignoring a non-positive interval and anything longer
// than a second (a pause is not a frame rate). Only sizes the history.
class FpsEstimator
{
public:
	void  Tick( double nowSeconds );
	float Fps() const;
	void  Reset();

private:
	double last        = -1.0;
	double avgInterval = 1.0 / kDefaultFps;
};

// -- History ------------------------------------------------------------------

// Which physical slot holds which past frame, newest first, with each frame's
// capture time. Push() hands out a never-used slot while there is one and
// recycles the OLDEST frame's slot once full -- with all slots added up front
// that is exactly a ring (frame n lands in slot n mod capacity); with slots
// added later (a grown Delay) the order stays continuous because new slots are
// simply used before anything is recycled. Verbatim from Delayer, plus
// FractionalAgeForTime.
class History
{
public:
	struct Entry
	{
		int    slot = 0;
		double time = 0.0;
	};

	void AddSlots( int first, int count );
	int  Push( double time );// slot to draw the new frame into, or -1
	void Clear();            // forget every frame, keep the slots
	void Reset();            // forget everything including the slots

	int Capacity() const { return capacity; }
	int Size() const { return static_cast< int >( entries.size() ); }

	// age 0 = newest. Clamped to the oldest frame held. Precondition: Size() > 0.
	const Entry& AtAge( int age ) const;

	// The age, fractional, at which `targetTime` falls between two capture
	// times: 2.25 = a quarter of the way from frame 2 back to frame 3. Newer
	// than the newest -> 0; older than the oldest held -> Size()-1 (hold the
	// oldest frame, never black); Size() == 0 -> 0. No frame rate enters it,
	// so a wobbling fps does not make the delay jitter.
	double FractionalAgeForTime( double targetTime ) const;

	// Storage is being replaced by `newCapacity` fresh slots (a Quality
	// change). Keeps the newest min(Size, newCapacity) frames, renumbers them
	// 0..k-1 (newest = 0) and returns the (oldSlot, newSlot) pairs the caller
	// must copy on the GPU before freeing the old storage.
	std::vector< std::pair< int, int > > Migrate( int newCapacity );

	// The order the slots are written in: the frames held oldest -> newest,
	// then the free slots in the order Push() will take them. Push() never
	// changes it -- it always writes the position after the newest frame,
	// wrapping to the oldest once full -- so it only changes on AddSlots /
	// Clear / Migrate / Reset, which bump Generation(). With it the age ->
	// slot mapping is pure arithmetic, cycle[ (head - age) mod Capacity() ]
	// where head is the newest frame's position, and the GPU table holding it
	// is uploaded once per structural change instead of once a frame
	// (unit-tested against AtAge over growth, clears and migrations).
	std::vector< int > CycleOrder() const;
	unsigned           Generation() const { return generation; }

private:
	std::deque< Entry > entries;  // newest first
	std::deque< int >   freeSlots;// used front to back
	int                 capacity   = 0;
	unsigned            generation = 0;
};

// -- The age table ------------------------------------------------------------

// The shader maps fraction -> age through this table: kAgeTableSize samples of
// the fractional age for fraction i / (kAgeTableSize - 1), interpolated
// linearly between samples in the shader. Computing it on the CPU once per
// frame keeps the per-pixel work to two texel fetches, and lets Seconds and
// Beats look up by real capture time (as Delayer does) instead of assuming a
// steady frame rate.
constexpr int kAgeTableSize = 1024;

// Fills `out` (resized to kAgeTableSize) for this frame. `history` must
// already hold this frame as age 0 (captured at `now`). Every value is in
// 0..max(Size()-1, 0). Frames: age = Delay x fraction. Seconds / Beats: the
// capture time at now - DelaySeconds x fraction, as a fractional age.
//
// Two different shortfalls, treated differently on purpose:
//   - WARM-UP (history not full yet: Size() < capacity): ages past the oldest
//     frame held clamp to it. The deep end of the map holds the first frame
//     and starts moving once enough time has passed -- a freeze, never black.
//   - CAPPED (history full, Size() == capacity, and still shorter than the
//     Delay -- the VRAM budget, or a failed allocation): the ramp is
//     compressed onto what is held, so the map stays a smooth ramp with a
//     shorter delay instead of growing a flat band of one frame at its deep
//     end. The plugin logs the cap. With the normal 10 % headroom a full
//     history always covers the Delay and this changes nothing.
void FillAgeTable( std::vector< float >& out, float delay, Unit unit, float bpm, float fps, const History& history, int capacity, double now );
}// namespace slit
