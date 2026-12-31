// On a USB-only boot the firmware can leave secondary AHCI controllers
// entirely unstarted. Have its own driver bring those devices out of reset
// before ExitBootServices. Do not reset a port or issue an ATA command here.
static int boot_pci_has_block_child(const UINT8 *parent, EFI_HANDLE *blocks, UINTN count)
{
    for (UINTN i = 0; i < count; ++i)
    {
        const UINT8 *path = NULL;
        if (EFI_ERROR(BS->OpenProtocol(blocks[i], &boot_installer_device_path_guid, (void **)&path, IM, NULL,
                                       EFI_OPEN_PROTOCOL_GET_PROTOCOL)) ||
            !path)
            continue;
        for (UINTN pos = 0; pos <= XJ_INSTALLER_PATH_MAX - 4;)
        {
            UINTN n = xj_installer_le16(parent + pos + 2);
            if (parent[pos] == 0x7f) return 1;
            if (n < 4 || n > XJ_INSTALLER_PATH_MAX - pos || path[pos] == 0x7f || n != xj_installer_le16(path + pos + 2))
                break;
            UINTN j = 0;
            while (j < n && path[pos + j] == parent[pos + j])
                ++j;
            if (j != n) break;
            pos += n;
        }
    }
    return 0;
}

static void boot_connect_idle_ahci(void)
{
    // The project's compact EFI_BOOT_SERVICES reserves the two standard
    // Driver Support slots in _buf8 (ConnectController, DisconnectController).
    typedef EFI_STATUS(EFIAPI * Connect)(EFI_HANDLE, EFI_HANDLE *, void *, BOOLEAN);
    Connect     connect     = (Connect)BS->_buf8[0];
    EFI_HANDLE *controllers = NULL, *blocks = NULL;
    UINTN       count = 0, disks = 0;
    if (!connect ||
        EFI_ERROR(BS->LocateHandleBuffer(ByProtocol, &boot_installer_pci_io_guid, NULL, &count, &controllers)))
        return;
    if (!controllers || count > 4096 ||
        EFI_ERROR(BS->LocateHandleBuffer(ByProtocol, &boot_installer_block_io_guid, NULL, &disks, &blocks)) ||
        !blocks || disks > 4096)
        goto done;
    for (UINTN i = 0; i < count; ++i)
    {
        BOOT_INSTALLER_PCI_IO *pci            = NULL;
        const UINT8           *path           = NULL;
        UINT32                 class_revision = 0;
        if (EFI_ERROR(BS->OpenProtocol(controllers[i], &boot_installer_pci_io_guid, (void **)&pci, IM, NULL,
                                       EFI_OPEN_PROTOCOL_GET_PROTOCOL)) ||
            !pci || !pci->read_config || EFI_ERROR(pci->read_config(pci, 2, 8, 1, &class_revision)) ||
            class_revision >> 8 != 0x010601 ||
            EFI_ERROR(BS->OpenProtocol(controllers[i], &boot_installer_device_path_guid, (void **)&path, IM, NULL,
                                       EFI_OPEN_PROTOCOL_GET_PROTOCOL)) ||
            !path || boot_pci_has_block_child(path, blocks, disks))
            continue;
        EFI_STATUS status = connect(controllers[i], NULL, NULL, 1);
        write_serial_string(EFI_ERROR(status) ? "USB installer: AHCI firmware binding unavailable.\n"
                                              : "USB installer: connected idle AHCI controller.\n");
    }
done:
    if (blocks) BS->FreePool(blocks);
    if (controllers) BS->FreePool(controllers);
}
