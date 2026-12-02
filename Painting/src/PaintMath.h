#pragma once

// Everything Painting decides on the CPU, as free functions with no GL and no
// plugin state, so tools/test_painting.cpp drives the exact code the plugin
// runs (Difference's DiffMath pattern).
//
// Two sizes are in play: the OUTPUT picture (what the host gave us, what the
// Radius slider is measured in) and the WORK size (the picture divided by the
// Quality divisor, where the tensor and the Kuwahara pass run). Every
// user-facing length is in output pixels and converted here, so a stroke is
// the same size on screen at Full, Half and Quarter.
namespace paintmath
{
enum class Quality
{
	Full    = 0,
	Half    = 1,
	Quarter = 2,
};

Quality QualityFromIndex( int index );// anything unknown -> Half
int     QualityDivisor( Quality quality );// 1 / 2 / 4

// ceil( full / divisor ), at least 1: an odd 1080 / 4 keeps its last row.
int WorkSize( int fullSize, int divisor );

// The Kuwahara pass walks a grid laid along the ellipse, so its cost is about
// pi * ( r / step )^2 taps whatever the ellipse's shape. Up to
// kMaxStepsPerRadius steps per radius it samples every work pixel; beyond that
// the step grows instead of the tap count, so any Radius costs the same
// bounded number of taps, and each tap reads a box-downsampled copy of the
// source (SourceLevel) that averages about `step` pixels -- point taps several
// pixels apart alias into comb lines.
constexpr float kMaxStepsPerRadius = 2.5f;
float           TapStep( float radiusWork );

// Which box-downsampled copy of the work picture the Kuwahara taps read:
// 0 = the work picture itself, n = downsampled 2^n times. The largest level
// whose texel is no wider than the step, so a tap averages at most the cell
// it stands for; capped at kMaxSourceLevel.
constexpr int kMaxSourceLevel = 3;
int           SourceLevel( float step );

// The structure tensor and its blur run at half the work resolution (Full ->
// 1/2, Half -> 1/4), never coarser than a quarter of the picture. The tensor
// is blurred by several pixels anyway, and the flow field it yields is smooth
// and stored as a doubled angle precisely so it can be linearly
// interpolated; at Half this made those three passes 4x cheaper for no
// visible change.
int FlowDivisor( int divisor );

// Smoothing of the structure tensor, in work pixels. Kyprianidis uses a fixed
// sigma of 2 px; following the stroke size as well keeps big strokes from
// following every little wobble of a noisy edge. Measured in output pixels
// first so the flow looks the same at every Quality.
float FlowSigma( float radiusOutput, int divisor );

// Half-width of the separable Gaussian, in taps: 2.5 sigma covers 98.8 % of
// its weight. Capped so a huge sigma cannot make a frame unbounded.
constexpr int kMaxBlurTaps = 24;
int           BlurTaps( float sigma );
}// namespace paintmath
