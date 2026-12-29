#pragma once

#include <QString>

namespace SubtitleGenerator {
struct Options {
    QString video;
    int stream = 0;
    QString target = "en";
    QString lyrics;        // UTF-8 SRT, LRC or plain text
    QString track;         // when given, source timings are on this recording
    QString translation;   // one line per source cue, without involving Codex
    QString title;
    QString artist;
    bool bilingual = false;
    bool romanize = false;
    bool research = false;
    bool frames = false;
};

// A single local video. Returns the path of the new subtitle file or an
// empty string with an error. Never opens the import database.
QString generate(const Options &options, QString *error);
}
