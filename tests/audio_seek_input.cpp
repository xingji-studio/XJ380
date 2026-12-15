// Exercise the real audio-player message queue, slider, keys and playback API.
// The host has no XJ380 display, file dialog or translation service.
#include <xi18n.h>
#include <xtext_layout.h>

static unsigned seeks;
static XAudioResult counted_seek(XAudioPlayer p, XAudioU64 target)
{
    ++seeks;
    return xapi_AudioPlayerSeek(p, target);
}
#define main unused_player_main
#define xapi_AudioPlayerSeek counted_seek
#define xapi_BeginPaint(...) (-1LL)
#define xapi_FileDialog(...) (-1LL)
#define xapi_Translate(lang, key, fallback) (fallback)
#define xapi_Sleep(ms) usleep((ms) * 1000)
#include "../user/audio_player.cpp"
#undef main
#undef xapi_AudioPlayerSeek
#undef xapi_BeginPaint
#undef xapi_FileDialog
#undef xapi_Translate
#undef xapi_Sleep

static void dispatch_input(UINT64 type, int x, int y)
{
    if (type == MSG_LBUTTON_PRESS || type == MSG_LBUTTONUP || type == MSG_MOVE)
        receive(xpointer_message_type(type, 1), 123, xpointer_message_position(x, y));
    else receive(type, x, y);
    while (message_read != message_write)
    {
        Message event = messages[message_read];
        message_read = (message_read + 1) % (sizeof(messages) / sizeof(messages[0]));
        process(event);
    }
}

// The exit code identifies the failing assertion without hosted C++ headers.
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
extern "C" int check_seek_input(const char *file, XAudioU64 expected_ns)
{
    CHECK(xapi_AudioPlayerOpen(file, &player) == 0);
    // The info strip must not seek or consume the existing transport keys.
    strcpy(tags.value[song::Title], "Title");
    strcpy(tags.value[song::Artist], "Artist");
    strcpy(tags.value[song::Album], "Album");
    strcpy(tags.value[song::Composer], "Composer");
    index_details();
    CHECK(info_page == 0 && info_pages() == 2);
    dispatch_input(MSG_KEYDOWN, 0, XKEY_PAGE_DOWN);
    CHECK(info_page == 1 && !seeks);
    dispatch_input(MSG_LBUTTON_PRESS, next_info.x + 2, next_info.y + 2);
    dispatch_input(MSG_LBUTTONUP, next_info.x + 2, next_info.y + 2);
    CHECK(info_page == 2 && !seeks);
    dispatch_input(MSG_KEYDOWN, 0, XKEY_PAGE_DOWN);
    CHECK(info_page == 0);
    dispatch_input(MSG_KEYDOWN, 0, XKEY_PAGE_UP);
    CHECK(info_page == 2);
    memset(&tags, 0, sizeof(tags));
    index_details();
    CHECK(!info_page && !info_lines && !seeks);
    playback.duration_ns = XAUDIO_DURATION_UNKNOWN;
    const int left = progress_bar.x, mid = left + progress_bar.w / 2, right = left + progress_bar.w;
    const int y = progress_bar.y + 8;
    dispatch_input(MSG_LBUTTON_PRESS, mid, y);
    dispatch_input(MSG_LBUTTONUP, mid, y);
    CHECK(!seeks && !can_seek());
    for (unsigned i = 0; i < 10000; ++i)
    {
        update_playback();
        if (can_seek()) break;
        usleep(1000);
    }
    CHECK(can_seek() && playback.duration_ns == expected_ns && playback.position_ns == 0);
    CHECK(playback.state == XAUDIO_PLAYER_READY);
    dispatch_input(MSG_LBUTTON_PRESS, left, y);
    dispatch_input(MSG_MOVE, right, y);
    dispatch_input(MSG_MOVE, mid, y);
    CHECK(!seeks && display_position() == expected_ns / 2 && playback.position_ns == 0);
    dispatch_input(MSG_LBUTTONUP, mid, y);
    CHECK(seeks == 1 && playback.state == XAUDIO_PLAYER_PAUSED);
    CHECK(playback.position_ns <= expected_ns / 2 && expected_ns / 2 - playback.position_ns < 90000);
    dispatch_input(MSG_LBUTTON_PRESS, right, y);
    dispatch_input(MSG_KEYDOWN, 0, XKEY_ESC);
    dispatch_input(MSG_LBUTTONUP, right, y);
    CHECK(seeks == 1);
    dispatch_input(MSG_LBUTTON_PRESS, mid, y);
    dispatch_input(MSG_POINTER_CANCEL, 0, 0);
    dispatch_input(MSG_LBUTTONUP, left, y);
    CHECK(seeks == 1);
    dispatch_input(MSG_LBUTTON_PRESS, right, y);
    dispatch_input(MSG_KEYDOWN, 0, XKEY_HOME);
    dispatch_input(MSG_LBUTTONUP, right, y);
    CHECK(seeks == 2 && playback.position_ns == 0);
    dispatch_input(MSG_KEYDOWN, 0, XKEY_LEFT);
    CHECK(playback.position_ns == 0);
    dispatch_input(MSG_KEYDOWN, 0, XKEY_RIGHT);
    CHECK(playback.position_ns == (expected_ns < 5 * second ? expected_ns : 5 * second));
    dispatch_input(MSG_KEYDOWN, 0, XKEY_END);
    CHECK(playback.position_ns == expected_ns && playback.state == XAUDIO_PLAYER_PAUSED);
    dispatch_input(MSG_KEYDOWN, 0, XKEY_LEFT);
    XAudioU64 back = expected_ns > 5 * second ? expected_ns - 5 * second : 0;
    CHECK(playback.position_ns <= back && back - playback.position_ns < 90000);
    dispatch_input(MSG_LBUTTON_PRESS, mid, y);
    dispatch_input(MSG_LBUTTONUP, -80, y + 100);
    CHECK(!playback.position_ns);
    CHECK(xapi_AudioPlayerPlay(player) == 0);
    dispatch_input(MSG_LBUTTON_PRESS, mid, y);
    dispatch_input(MSG_LBUTTONUP, right + 50, y);
    CHECK(playback.position_ns == expected_ns && playback.state != XAUDIO_PLAYER_ERROR);
    for (int i = 0; i < 3000 && playback.state != XAUDIO_PLAYER_COMPLETED; ++i)
    {
        usleep(1000);
        update_playback();
    }
    CHECK(playback.state == XAUDIO_PLAYER_COMPLETED && playback.position_ns == expected_ns);
    CHECK(!xapi_AudioPlayerClose(player));
    return 0;
}
