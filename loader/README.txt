DP6 Linux first boot test
=========================
Files
  KBOOT/        the loader add-in (install with: sudo exword ; dict install KBOOT)
  dp6kern.bin   the kernel image (DP6KIMG1) -- copy it to the ROOT of the SD card
  rootfs.ext2   the SD root filesystem image -- copy it to the same FAT ROOT,
                or write it to a second ext4 partition (p2)

What happens
  1. Start the "DP6 Linux Loader" add-in. It reads \\crd0\dp6kern.bin from the SD card and
     checks the header and the checksum.
  2. Press ENTER. The loader takes over the machine and starts the kernel. There is no way back:
     power it off by the power key or by pulling the battery.
  3. The kernel runs a small initramfs. It waits for the SD card, mounts rootfs.ext2
     (loop) or the ext4 p2 partition, and switches root to it.
  4. The kernel prints its boot messages on the screen (text console). Buildroot's
     BusyBox init mounts /proc and /sys, prints "DP6 Linux (BusyBox init)" and starts
     the shell with the "dp6# " prompt. It is BusyBox ash: ls, cat, hexdump, mount,
     dmesg, vi, poweroff and the other applets are available ("busybox --list").

  If the SD rootfs cannot be mounted, the initramfs drops to a rescue shell and prints
  /proc/partitions and the SDHI-related dmesg lines.

If it does not work
  Take a photo of the last screen. What is on the screen when it stops tells where it failed.
