This card only exists inside VMware virtual machines, so there is no real PC to test it on.

| PC | Hardware id | What worked | What didn't |
|---|---|---|---|
| VMware Workstation 26.5 VM on Windows 11 (Ryzen 9 3900X host), macOS 27.3 26C62, VMware Tools 12.3 | pci:15ad:0405 | 20 resolutions listed up to the VM's svga.maxWidth/maxHeight; switching between 1920x1080, 1280x800 and 2560x1440; one display, Apple's IONDRV driver no longer attaches beside it; View > Autosize > Autofit Guest followed the window through 3536x1919, 2568x1355 and 1424x848 | No 3D; no hardware cursor; once Autofit has sent a size, the other resolutions are gone from Displays until the next restart; sleep and VMware suspend not tried |
