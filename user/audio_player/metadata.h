#pragma once
#include <stdint.h>

namespace song {
enum Field { Title, Artist, Album, AlbumArtist, Composer, Lyricist, Conductor, Remixer, Date, TrackNo,
             Disc, Genre, Bpm, Publisher, Copyright, Encoder, Language, Subtitle, Group, Isrc, Comment,
             Lyrics, OriginalArtist, OriginalAlbum, Key, Mood, FieldCount };
constexpr unsigned cover_side = 62;
struct Tags {
    char value[FieldCount][384];
    struct Extra { char label[64], text[384]; } extra[12];
    unsigned extras, version;
    bool has_cover;
    unsigned char rgba[cover_side * cover_side * 4];
};
// Called once per successful track change, never on progress polling or paint.
void load(const char *path, Tags &out);
bool thumbnail(const unsigned char *bytes, unsigned length, unsigned char *rgba);
}
