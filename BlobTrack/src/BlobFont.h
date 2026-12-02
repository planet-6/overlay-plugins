#pragma once

#include <cstdint>
#include <vector>

// A 5 x 7 pixel font for the blob labels, authored by hand for this plugin
// (src/BlobFont.cpp, GPL-3.0 like the rest of the repo): digits, A-Z, a
// lower-case x for "120x80", and the punctuation a label can need. No font
// file is read; the glyphs go into a small texture at InitGL.
namespace blobfont
{
constexpr int kCellW   = 6;  // 5 drawn columns + 1 blank: the atlas cell
constexpr int kCellH   = 8;  // 7 drawn rows + 1 blank
constexpr int kGlyphW  = 5;
constexpr int kGlyphH  = 7;
constexpr int kCodes   = 128;// ASCII; codes with no glyph are blank
constexpr int kAtlasW  = kCodes * kCellW;
constexpr int kAtlasH  = kCellH;

// True when pixel (col, row) of `code` is lit; row 0 is the TOP row.
bool Pixel( unsigned char code, int col, int row );

// True when `code` has a glyph (a lower-case letter other than x has none;
// FormatLabel only ever writes upper case, digits and punctuation).
bool HasGlyph( unsigned char code );

// kAtlasW x kAtlasH bytes, 255 = lit; atlas row 0 is the glyphs' top row.
// Glyph `code` occupies columns code * kCellW .. + kGlyphW - 1.
void BuildAtlas( std::vector< std::uint8_t >& out );
}// namespace blobfont
