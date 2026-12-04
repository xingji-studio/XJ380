#pragma once

// UEFI 2.10, Console Support, Graphics Output and EDID protocols.
static EFI_GUID gop_probe_active_edid = {0xbd8c1056, 0x9f36, 0x44ec,
                                        {0x92, 0xa8, 0xa6, 0x33, 0x7f, 0x81, 0x79, 0x86}};
static EFI_GUID gop_probe_discovered_edid = {0x1c0c34f6, 0xd380, 0x41fa,
                                            {0xa0, 0x49, 0x8a, 0xd0, 0x6c, 0x1a, 0x66, 0xaa}};

struct GopProbeEdidProtocol
{
    UINT32 size;
    const UINT8 *edid;
};

static XJ_GOP_PROBE GopProbe;

static XJ_GOP_PROBE_STATE gop_probe_state(void)
{
    XJ_GOP_PROBE_STATE state = {0};
    if (!GOP || !GOP->Mode || !GOP->Mode->Info) return state;
    state.framebuffer = GOP->Mode->FrameBufferBase;
    state.bytes = GOP->Mode->FrameBufferSize;
    state.index = GOP->Mode->Mode;
    state.width = GOP->Mode->Info->HorizontalResolution;
    state.height = GOP->Mode->Info->VerticalResolution;
    state.stride = GOP->Mode->Info->PixelsPerScanLine;
    state.format = GOP->Mode->Info->PixelFormat;
    return state;
}

static void gop_probe_edid(EFI_GUID *guid, XJ_GOP_PROBE_EDID_LIST *list)
{
    EFI_HANDLE *handles = NULL;
    UINTN count = 0;
    list->status = BS->LocateHandleBuffer(ByProtocol, guid, NULL, &count, &handles);
    list->handles = count;
    if (EFI_ERROR(list->status) || !handles) return;
    for (UINTN i = 0; i < count && list->captured < XJ_GOP_PROBE_EDIDS; ++i)
    {
        struct GopProbeEdidProtocol *edid = NULL;
        EFI_STATUS status = BS->OpenProtocol(handles[i], guid, (void **)&edid, IM, NULL,
                                             EFI_OPEN_PROTOCOL_GET_PROTOCOL);
        if (EFI_ERROR(status) || !edid) continue;
        EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
        status = BS->OpenProtocol(handles[i], &gop_guid, (void **)&gop, IM, NULL, EFI_OPEN_PROTOCOL_GET_PROTOCOL);
        XJ_GOP_PROBE_EDID *record = &list->edids[list->captured++];
        record->handle = i;
        record->selected_gop = !EFI_ERROR(status) && gop == GOP;
        record->bytes = edid->size;
        if (!edid->edid) continue;
        record->captured = edid->size > sizeof(record->data) ? sizeof(record->data) : edid->size;
        xmemcpy(record->data, edid->edid, record->captured);
    }
    BS->FreePool(handles);
}

static void gop_probe_select(unsigned int width, unsigned int height)
{
    GopProbe.version = XJ_GOP_PROBE_VERSION;
    GopProbe.before_set = gop_probe_state();
    GopProbe.requested_width = width;
    GopProbe.requested_height = height;
    GopProbe.max_modes = GOP->Mode->MaxMode;
    for (UINT32 i = 0; i < GopProbe.max_modes; ++i)
    {
        // Log a bounded list; keep searching for the bootloader's requested
        // resolution even if the firmware exposes more modes than fit.
        XJ_GOP_PROBE_MODE extra = {0};
        if (i >= XJ_GOP_PROBE_MODES && !width) break;
        XJ_GOP_PROBE_MODE *mode = i < XJ_GOP_PROBE_MODES ? &GopProbe.modes[GopProbe.captured_modes++] : &extra;
        unsigned long long bytes = 0;
        EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info = NULL;
        mode->query_status = GOP->QueryMode(GOP, i, &bytes, &info);
        if (EFI_ERROR(mode->query_status)) continue;
        if (!info || bytes < sizeof(*info))
            mode->query_status = EFI_COMPROMISED_DATA;
        else
        {
            mode->width = info->HorizontalResolution;
            mode->height = info->VerticalResolution;
            mode->stride = info->PixelsPerScanLine;
            mode->format = info->PixelFormat;
            if (width && mode->width == width && mode->height == height)
            {
                ++GopProbe.set_attempts;
                mode->set_attempted = 1;
                mode->set_status = GOP->SetMode(GOP, i);
                GopProbe.last_set_index = i;
                GopProbe.last_set_status = mode->set_status;
            }
        }
        if (info) BS->FreePool(info);
    }
    GopProbe.handoff = gop_probe_state();
    gop_probe_edid(&gop_probe_active_edid, &GopProbe.active);
    gop_probe_edid(&gop_probe_discovered_edid, &GopProbe.discovered);
}
