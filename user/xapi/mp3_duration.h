#pragma once
#include "include/xmp3.h"

// Private to libxmedia. The scan borrows a file decoder's descriptor until
// joined; it never seeks that descriptor or publishes an extra decoder handle.
struct XMp3DurationScan;
XMp3DurationScan *xmp3_duration_begin(XMp3Handle decoder);
// One bounded slice. 0 = pending, 1 = complete, negative = skip indexing.
int xmp3_duration_step(XMp3DurationScan *scan, XAudioU64 *frames);
void xmp3_duration_end(XMp3DurationScan *scan);
