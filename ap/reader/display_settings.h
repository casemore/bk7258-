#pragma once

#include "pal/pal_err.h"


namespace reader::display {

bool image_gray16();
reader_err_t toggle_image_gray16();

// Image error diffusion: false=Atkinson, true=Floyd-Steinberg.
bool image_floyd_dither();
reader_err_t toggle_image_floyd_dither();

// Image display gamma exponent. 1.0 is a linear quantizer; larger values
// darken midtones. Confirm in the settings menu cycles it by 0.2.
float image_gamma();
reader_err_t cycle_image_gamma();

// Load the persistent black/white inversion preference. Defaults to normal
// black text on a white background when no preference has been saved.
reader_err_t init();

// Use a packed four-gray antialiased font and custom gray refresh in reading.
bool reader_gray_antialias();
reader_err_t set_reader_gray_antialias(bool enabled);
reader_err_t toggle_reader_gray_antialias();

// Reading-page text antialiasing waveform. false = the existing 4-level
// combined LUT (one activation, 80 frames, every pixel driven to its target
// gray); true = TextAA (3 visible levels, 4-frame waveform, charge tracking
// so unchanged pixels are not re-driven). Default off: the 4-level path is
// unchanged and stays the fallback.
bool reader_text_aa();
reader_err_t set_reader_text_aa(bool enabled);
reader_err_t toggle_reader_text_aa();

bool inverted();
reader_err_t set_inverted(bool enabled);
reader_err_t toggle_inverted();

// Reader status bar visibility (page number + progress dots).
bool show_progress_bar();
reader_err_t set_show_progress_bar(bool enabled);
reader_err_t toggle_show_progress_bar();

// Returns the pixel height available for text layout. When the progress
// bar is hidden the bottom margin is reclaimed so text fills the screen.
int text_layout_height();

// Separator line above the page number in the reader.
bool show_separator();
reader_err_t set_show_separator(bool enabled);
reader_err_t toggle_show_separator();

}  // namespace reader::display
