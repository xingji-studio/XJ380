// Host regression: compile with user/audio_player/{metadata,cover}.cpp.
// Run with a private scratch path; no test data is installed in the image.
#include "../user/audio_player/metadata.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using Bytes = std::vector<unsigned char>;
static void size_bytes(Bytes &dst, unsigned value, unsigned count, unsigned bits)
{
    while (count--) dst.push_back((value >> (bits * count)) & ((1u << bits) - 1));
}
static void frame(Bytes &body, int version, const char *name, const Bytes &value)
{
    body.insert(body.end(), name, name + std::strlen(name));
    size_bytes(body, value.size(), version == 2 ? 3 : 4, version == 4 ? 7 : 8);
    if (version != 2) body.insert(body.end(), 2, 0);
    body.insert(body.end(), value.begin(), value.end());
}
static void load(const char *file, song::Tags &out, int version, const Bytes &body, const Bytes &tail = {})
{
    Bytes bytes = {'I','D','3',(unsigned char)version,0,0};
    size_bytes(bytes, body.size(), 4, 7);
    bytes.insert(bytes.end(), body.begin(), body.end());
    bytes.insert(bytes.end(), tail.begin(), tail.end());
    auto *f = std::fopen(file, "wb"); assert(f);
    assert(std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size());
    assert(!std::fclose(f));
    song::load(file, out);
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *file = argv[1];
    song::Tags out{};
    Bytes data;
    frame(data, 2, "TT2", {0,'C','a','f',0xe9});
    frame(data, 2, "TP1", {0,'A',0,'B'});
    load(file, out, 2, data);
    assert(!std::strcmp(out.value[song::Title], "Café"));
    assert(!std::strcmp(out.value[song::Artist], "A / B"));
    data.clear();
    frame(data, 3, "TCOM", {1,0xff,0xfe,0x2d,0x4e,0x87,0x65});
    frame(data, 3, "TEXT", {2,0x4e,0x2d,0x65,0x87});
    frame(data, 3, "TIT2", {1,0xfe,0xff,0xd8,0x3c,0xdf,0xb5});
    frame(data, 3, "USLT", {0,'e','n','g',0,'L','1','\n','L','2'});
    frame(data, 3, "COMM", {0,'e','n','g','x',0,'o','k'});
    frame(data, 3, "TXXX", {0,'D','J',0,'A'});
    Bytes trailer(128, 0); std::memcpy(trailer.data(), "TAGold", 6);
    std::memcpy(trailer.data()+63, "Album", 5);trailer[126]=7;trailer[127]=17;
    load(file,out,3,data,trailer);
    assert(!std::strcmp(out.value[song::Title], "🎵") && !out.value[song::Artist][0]);
    assert(!std::strcmp(out.value[song::Composer], "中文") && !std::strcmp(out.value[song::Lyricist], "中文"));
    assert(!std::strcmp(out.value[song::Album], "Album") && !std::strcmp(out.value[song::TrackNo], "7"));
    assert(!std::strcmp(out.value[song::Genre], "Rock") && !std::strcmp(out.value[song::Comment], "ok"));
    assert(!std::strcmp(out.value[song::Lyrics], "L1 L2"));
    assert(out.extras==1 && !std::strcmp(out.extra[0].label,"DJ") && !std::strcmp(out.extra[0].text,"A"));
    data.clear();
    frame(data,4,"TIT2",{3,0xe6,0x98,0x9f});
    frame(data,4,"APIC",{0,'i','m','g',0,3,0,255,216,255,1,2,3,4,5});
    frame(data,4,"TPE1",{3,'A'});
    frame(data,4,"TALB",{3,'B'});
    Bytes long_text(500,'x');long_text[0]=3;frame(data,4,"TIT3",long_text);
    load(file,out,4,data);
    assert(out.version==4 && !out.has_cover && !std::strcmp(out.value[song::Title],"星"));
    assert(!std::strcmp(out.value[song::Artist],"A") && !std::strcmp(out.value[song::Album],"B"));
    assert(std::strlen(out.value[song::Subtitle])==sizeof(out.value[0])-1 && !out.extras);
    load(file,out,4,{'T','I','T','2',0x80,0,0,3,0,0,3,'x','x'});
    assert(!out.has_cover && !out.value[song::Title][0]);
    load(file,out,4,{'T','I','T','2',0,0,0,64,0,0,3,'x'});
    assert(!out.value[song::Title][0]);
    // Two generated one-pixel PNGs, deliberately in back-before-front order.
    const Bytes back_cover_png = {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
        0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xde, 0x00, 0x00, 0x00,
        0x0c, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x60, 0x60, 0xf8, 0x0f,
        0x00, 0x01, 0x03, 0x01, 0x00, 0x08, 0x89, 0xc2, 0xec, 0x00, 0x00, 0x00,
        0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
    };
    const Bytes front_cover_png = {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
        0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xde, 0x00, 0x00, 0x00,
        0x0c, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0x00,
        0x00, 0x03, 0x01, 0x01, 0x00, 0xc9, 0xfe, 0x92, 0xef, 0x00, 0x00, 0x00,
        0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
    };
    auto apic = [](unsigned char type, const Bytes &png) {
        Bytes value = {0,'i','m','a','g','e','/','p','n','g',0,type,0};
        value.insert(value.end(), png.begin(), png.end());
        return value;
    };
    data.clear();
    frame(data, 4, "APIC", apic(4, back_cover_png));
    frame(data, 4, "APIC", apic(3, front_cover_png));
    frame(data, 4, "TIT2", {3,'S','o','n','g'});
    load(file, out, 4, data);
    assert(out.has_cover && out.rgba[0] == 255 && out.rgba[2] == 0 && out.rgba[3] == 255);
    assert(!std::strcmp(out.value[song::Title], "Song"));
    data.clear();
    frame(data, 3, "APIC", apic(3, Bytes{255,216,255,0,0,0,0,0}));
    frame(data, 3, "APIC", apic(4, back_cover_png));
    load(file, out, 3, data);
    assert(out.has_cover && out.rgba[0] == 0 && out.rgba[2] == 255);
    assert(!out.value[song::Title][0]);
    // A track with no tags must not inherit anything from its predecessor.
    auto *plain = std::fopen(file, "wb"); assert(plain);
    assert(std::fwrite("no tags here", 1, 12, plain) == 12 && !std::fclose(plain));
    song::load(file, out);
    assert(!out.has_cover && !out.version && !out.extras && !out.rgba[2]);
    for (const auto &field : out.value) assert(!field[0]);
    std::puts("PNG front priority, fallback, track reset: PASS");
    std::remove(file);
    std::puts("ID3v1/v2.2/v2.3/v2.4, UTF, custom fields, invalid cover, truncated frames: PASS");
}
