GRAPHICS TEST FOR THE THINKPAD T480s

Our driver for the T480s's graphics chip has only run on a simulated chip so far. This test runs its
lowest part on the real one, from Linux: it writes a few numbers through the chip, checks that programs
stay apart, and stops a job that never ends. Nothing is drawn. "It doesn't work" is a useful answer too.

About ten minutes. Linux runs from a USB drive. The test installs nothing and doesn't open the laptop's
own drive.


YOU NEED

- A USB drive with Debian 13 Live on it (the one with the GNOME desktop):
  https://www.debian.org/CD/live/
- A second USB drive with this folder on it.


BEFORE YOU START

- If Windows on the laptop uses BitLocker, save its recovery key first. Windows can ask for it after a
  change in the BIOS.
- In the BIOS (F1 at start): Security, Virtualization, Intel VT-d on.
- Charger in, no second monitor.


THE TEST

1. Start the laptop from the Debian drive (F12 at start). When its menu appears, choose the live system
   but don't start it yet: press "e". Go to the end of the line that begins with "linux" and add, with a
   space before it:

       intel_iommu=on modprobe.blacklist=i915

   Then press F10.

2. On the desktop, plug in the second USB drive and open it in Files. Please don't open the laptop's own
   drive there: only then does Linux touch it.

3. Right-click an empty place in this folder, "Open in Terminal", and type:

       sudo sh gen9-test.sh

4. It says whether it is ready and waits for Return. After that the screen can go dark. That is normal.
   The laptop restarts by itself, after three minutes at the latest. If it hasn't after FIVE minutes,
   hold the power button until it is off.

5. Take out the Debian drive. The laptop starts as it always did.


PLEASE SEND US

- The file gen9-result-....txt from this folder. It has the chip, the version of Linux and what the test
  said, but no names and nothing from your drives. You can read it first.
- If the test didn't start: what it said, a photo is fine.
- Did the screen go dark, and did the laptop restart by itself?
