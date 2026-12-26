ANATHEMA GRAPHICS TEST (Intel Gen9, for example UHD Graphics 630)
=================================================================

What this is
------------
We wrote a small driver for the 3D part of Intel graphics. So far it has only run on a simulated chip. This test runs it
on your real chip for the first time and writes down what happens.

What it does
  - starts from a USB drive, without touching the system installed on your PC
  - lets our program use the graphics chip for about a minute
  - writes one text file (the report) to the second USB drive, then restarts the PC

What it does not do
  - it does not open, mount, read or change your PC's drives
  - it installs nothing and changes no firmware
  - the report holds no name, no serial number, no computer name and no drive name

What can go wrong
  - the screen goes dark or freezes during the test. This is expected.
  - in the worst case the whole PC freezes. Holding the power button and starting again fixes that.
  - this is new code on real hardware. We have taken care, but we can't promise that nothing else happens. Run it only
    on a PC you are willing to restart the hard way, and save your work first.

You need
  - a USB drive with Debian 13 Live (64 bit) on it
  - a second USB drive with our folder on it (gen9-test.sh, gen9-vfio, README.txt)
  - a PC with an Intel processor that has built-in graphics


Step 1: before you start
------------------------
Close everything and shut Windows down fully.

Step 2: the BIOS
----------------
If your PC has Windows with BitLocker (Windows' drive encryption), have your BitLocker recovery key ready before you go
on (it is usually in your Microsoft account), because Windows may ask for it after a BIOS change.
Turn the PC on and press the BIOS key (often Del or F2). Find the setting called VT-d (or "Intel Virtualization
Technology for Directed I/O") and set it to Enabled. If the PC also has a separate graphics card, turn the built-in
graphics on as well (often called "iGPU Multi-Monitor"). Save and exit.

If your PC forgets its clock or its settings after it was unplugged (a dead BIOS battery), VT-d is lost at every power
cut: check it again right before the test.

Step 3: start Debian Live with two extra words
----------------------------------------------
1. Plug in the Debian drive. Turn the PC on, press the boot menu key (often F12, F11 or F8), choose the USB drive.
2. At the Debian menu, do NOT press Enter yet. With the first "Live system" line selected, press the key  e
3. Find the line that starts with  linux  . Go to the very end of that line (End key), type a space, then exactly:

       intel_iommu=on modprobe.blacklist=i915

4. Press F10 (or Ctrl+X) to start.

(If your menu says "Press Tab to edit" instead: press Tab, type the words at the end of the line, press Enter.)

The words last for this one start only.

Step 4: run the test
--------------------
1. Wait for the desktop. Plug in the second USB drive and open it in Files, so that you can see gen9-test.sh.
2. Right-click in that folder and choose "Open in Terminal" (or open a Terminal and type  cd  and a space, drag the
   folder onto the window, press Enter).
3. Type this and press Enter:

       sudo sh gen9-test.sh

4. The script checks everything first. If it says NOT RUN, take a photo of the screen and send it to us. Nothing was
   changed.
5. If all checks pass, it tells you so. Press Enter.

Then leave the PC alone. The screen may go dark. It restarts by itself after about 3 minutes. If it has not restarted
after 5 minutes, hold the power button until it turns off.

(If the screen stays on, you can press Ctrl+C during the last 60 seconds to keep the PC from restarting.)

Step 5: send us the report
--------------------------
On the second USB drive there is a new file named like

       gen9-report-3e92-20261225-193000.txt

Send us that file, even if the test failed or the PC froze (then the file ends early, and where it ends tells us a lot).
(The date in the name may be wrong on a PC with a dead BIOS battery. That doesn't matter.)

Take the USB drives out and start your PC as usual.
