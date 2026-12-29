#pragma once

#include "core/Types.h"

namespace TagReader {

// File extensions (lower case, no dot) treated as audio tracks.
const QStringList &audioExtensions();

// Fills the tag and stream fields of `out` from the file at out.path.
// Returns false when the file is not readable audio.
// Optionally keep lyric punctuation and line breaks before multi-value normalization.
bool read(TrackInfo &out, QString *lyrics = nullptr);

} // namespace TagReader
