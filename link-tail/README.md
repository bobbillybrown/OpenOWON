# An install through the Link that loses the end of the image

For [#105](https://github.com/halucinatedhex/OpenOWON/issues/105). **Steps 1 to 3 run on a computer, no meter is needed.** The scripts emulate the meter's processor, or model the bootloader. Step 4 is what I saw on my meter. I have no Link, so I have not seen an install through one.

You need Python with `pip install unicorn`, a C compiler (`cc`), and released images from the [releases](https://github.com/halucinatedhex/OpenOWON/releases).

## 1. What a release leaves in r6

    python3 r6_at_reset.py OpenOWON-0.2.5-xdm1241.bin OpenOWON-0.2.6-rc2-xdm1241.bin

It runs the image, sends `DIAG:RESET` and prints r6 at the reset, and the instruction that set it. 1 is the bad value. About a minute an image.

| Release | r6 at the reset, 20 tries each |
|---|---|
| 0.2.0, 0.2.2, 0.2.3 | 10 |
| 0.2.4 | the uptime in ms, about 1236 here |
| 0.2.5 | 536919904, an address |
| 0.2.6-rc1, rc2 | **1** |

0.2.4 can leave a 1 too, if the last byte of the command arrives while the one before it is being handled. I got that only by placing the byte there.

## 2. The install

`link_install.c` runs the Link's updater against a small model of the bootloader. I wrote the model from what [#25](https://github.com/halucinatedhex/OpenOWON/pull/25) describes, it has no OWON code.

    mkdir main && cd main
    for f in mupd.c mupd.h sha256.c; do curl -LO https://raw.githubusercontent.com/halucinatedhex/OpenOWON/v0.2.6-rc2/esp32/lib/mupd/$f; done
    cd ..
    cc -I main -o link_install link_install.c main/mupd.c main/sha256.c
    ./link_install OpenOWON-0.2.6-rc2-xdm1241.bin 1
    ./link_install OpenOWON-0.2.6-rc2-xdm1241.bin 536919904

**Expected:** 0 bytes wrong, whatever r6 is.
**Actual:** with r6 at 1, 1,438 of 124,336 bytes are wrong, and the Link says "Done".

With `esp32/lib/mupd` from the branch `submit/link-tail` of this fork it is 0 both times.

## 3. The same with the real bootloader

    python3 bootloader_run.py BOOTLOADER.bin OpenOWON-0.2.6-rc2-xdm1241.bin main 1

This takes about 30 seconds and gives the same numbers as step 2. It needs a read-out of the bootloader, which is OWON's, so I can't share mine. Upstream's `scripts/read-boot.py` reads it from a meter, but only after installing the `xdm1241-serial` build, and I wouldn't do that just for this.

## 4. On my meter

An installer that sends the extra pack of #25 loses nothing, and the extra pack leaves a trace. It is `FF FF`, right behind the image. If the bootloader takes both bytes, `FFFF` is there afterwards. If r6 is 1, it ends the pack after the first byte, and the second one is left over from the image's last pack, `31` here.

I installed a build with a query for these two bytes, with `serial-update.py`, twice over each:

| Installed over | Behind the image |
|---|---|
| 0.2.6-rc2 as released | `31FF`, `31FF` |
| rc2 with r6 set to 0 before the reset | `FFFF`, `FFFF` |

So r6 is 1 at the reset of rc2, and the bootloader does end a pack early. The four images were whole, by their CRC.

## My results

`data/r6.txt` and `data/installs.txt` are the output of these commands, `data/installs-real-bootloader.txt` that of step 3.
