// Run in a disposable guest with the normal XAPI runtime. Keep the viewer
// available after the ABI checks for keyboard, refresh and rendering tests.
#define main device_viewer_main
#include "../user/devices.cpp"
#undef main

#ifdef DEVTEST_TCP
// The QEMU test redirects this private address to a local echo peer.
static bool transfer()
{
    XNetInterfaceInfo iface = {};
    iface.size              = sizeof(iface);
    iface.version           = 1;
    for (unsigned i = 0; i < 1500; ++i)
    {
        xapi_NetGetInterfaceInfo(0, &iface);
        if (iface.flags & XNET_ADDRESS_READY) break;
        xapi_Sleep(10);
    }
    XNetOpenDesc desc = {
        sizeof(desc), 1, XNET_IPV4, XNET_TCP, 0, 0, {0, 0}
    };
    XNetIoOptions io     = {sizeof(io), 1, 6000, 0, 0};
    XNetEndpoint  host   = {};
    XNetHandle    handle = 0;
    host.port            = 9911;
    xapi_NetParseAddress("10.0.2.100", &host.address);
    if (xapi_NetOpen(&desc, &handle))
    {
        xapi_OutputSerial("DEVTEST TCP FAIL open\n");
        return false;
    }
    XNetResult           status = xapi_NetConnect(handle, &host, &io);
    static unsigned char data[8192], echo[8192];
    for (unsigned round = 0; round < 64 && !status; ++round)
    {
        for (unsigned i = 0; i < sizeof(data); ++i)
            data[i] = i * 37 + round;
        uint64_t sent = 0;
        status        = xapi_NetSendAll(handle, data, sizeof(data), &io, &sent);
        if (status || sent != sizeof(data))
        {
            status = -1;
            break;
        }
        unsigned received = 0;
        while (received < sizeof(data))
        {
            auto bytes = xapi_NetReceive(handle, echo + received, sizeof(data) - received, &io);
            if (bytes <= 0)
            {
                status = bytes ? bytes : -1;
                break;
            }
            received += bytes;
        }
        if (!status && memcmp(data, echo, sizeof(data))) status = -2;
    }
    xapi_NetClose(handle);
    char message[80];
    snprintf(message, sizeof(message), "DEVTEST TCP %s result=%lld\n", status ? "FAIL" : "PASS", status);
    xapi_OutputSerial(message);
    return !status;
}
#endif

extern "C" int main(int argc, char **argv, char **envp)
{
    auto           n          = xapi_ListPCI(nullptr, 0);
    auto           m          = xapi_ListDevices(nullptr, 0);
    XapiPciDevice  small[2]   = {};
    XapiDeviceInfo limited[2] = {};
    limited[1].kind           = 0x1234;
    small[1].device_id        = 0x1234;
    bool ok                   = n > 1 && m > 0 && xapi_ListPCI(nullptr, 1) == -EINVAL && xapi_ListPCI(small, 1) == 1 &&
              small[1].device_id == 0x1234 && xapi_ListPCI((XapiPciDevice *)-1, 1) == -EFAULT &&
              xapi_ListDevices(nullptr, 1) == -EINVAL && xapi_ListDevices(limited, 1) == 1 &&
              limited[1].kind == 0x1234 && xapi_ListDevices((XapiDeviceInfo *)-1, 1) == -EFAULT;
    refresh();
    ok = ok && !error && n == pciCount && m == deviceCount;
    char record[200];
    for (int i = 0; i < pciCount; ++i)
    {
        const auto &p = pci[i];
        ok            = ok && !p.reserved && !p.name[63];
        snprintf(record, sizeof(record), "DEVTEST PCI %04x:%02x:%02x.%u %04x:%04x class=%06x\n", p.segment, p.bus,
                 p.slot, p.function, p.vendor_id, p.device_id, p.class_code);
        xapi_OutputSerial(record);
    }
    for (int i = 0; i < deviceCount; ++i)
    {
        const auto &d = devices[i];
        ok            = ok && !d.name[63];
        if (d.kind == XDEVICE_NETWORK || d.kind == XDEVICE_USB)
        {
            bool found = false;
            for (int j = 0; j < pciCount; ++j)
            {
                const auto &p = pci[j];
                if (p.segment != d.segment || p.bus != d.bus || p.slot != d.slot || p.function != d.function) continue;
                found = d.kind == XDEVICE_USB ? (p.class_code >> 8) == 0x0c03
                                              : p.vendor_id == d.vendor_id && p.device_id == d.product_id;
            }
            ok = ok && found;
        }
        snprintf(record, sizeof(record), "DEVTEST device kind=%u name=%s controller=%04x:%02x:%02x.%u\n", d.kind,
                 d.name, d.segment, d.bus, d.slot, d.function);
        xapi_OutputSerial(record);
    }
    // Exercise multibyte input, deletion and navigation on a filtered tree.
    input(MSG_CHAR, 0, 'a');
    input(MSG_CHAR, 0, ime_utf8_pack("盘", 3));
    input(MSG_KEYDOWN, 0, '\b');
    input(MSG_SPCHAR, 0, '\b');
    ok = ok && !strcmp(query, "a");
    input(MSG_KEYDOWN, 0, XKEY_ESC);
    ok = ok && !query[0] && rows > n + m;
    input(MSG_KEYDOWN, 0, XKEY_HOME);
    int expanded = rows;
    input(MSG_KEYDOWN, 0, '\n');
    input(MSG_SPCHAR, 0, '\n');
    ok = ok && rows < expanded;
    input(MSG_SPCHAR, 0, '\n');
    ok = ok && rows == expanded;
    snprintf(record, sizeof(record), "DEVTEST %s pci=%d devices=%d error=%d\n", ok ? "PASS" : "FAIL", pciCount,
             deviceCount, error);
    xapi_OutputSerial(record);
#ifdef DEVTEST_TCP
    if (ok) transfer();
#endif
    return device_viewer_main(argc, argv, envp);
}
