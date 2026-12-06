=======================================
This fork: NXP i.MX6 SoloX (i.MX6SX)
=======================================

This is a fork of QEMU that adds the **NXP i.MX6 SoloX** (i.MX6SX) SoC and
the ``mcimx6sx-sdb`` machine (i.MX 6SoloX SABRE-SD board). Upstream QEMU has
no i.MX6SX support.

The work is on the ``imx6sx`` branch: six commits on top of upstream
``master`` (QEMU 11.2 development). ``git log master..imx6sx`` shows all of
it. The ``imx6sx-11.1`` branch carries the same work on the ``v11.1.4``
stable release.

What it adds
============

* **i.MX6SX SoC** (``fsl-imx6sx``): one Cortex-A9 with A9MPCore (GIC, SCU,
  TWD) and PL310 L2 cache, CCM/ANATOP, SRC, GPT, EPIT1-2, UART1-6, GPIO1-7,
  I2C1-4, eCSPI1-5, WDOG1-3, SNVS, uSDHC1-4, ENET1-2, USB OTG1-2 with PHYs,
  and OCOTP fuse shadow registers. Blocks that are not modelled (Cortex-M4,
  IOMUXC, GPC, SDMA, PCIe, QSPI, CAAM, audio, ...) are mapped as
  unimplemented devices: reads return 0, ``-d unimp`` logs the accesses.
* **GPMI NAND controller** with the BCH ECC engine and the APBH-DMA
  descriptor engine, enough for Linux ``gpmi-nand`` and UBI (new device).
* **12-bit ADC**, compatible with ``fsl,vf610-adc`` (new device).
* **mcimx6sx-sdb board**: SD card slots, NAND, and a register-file stand-in
  for the PFUZE100 PMIC.
* **Fixes to shared i.MX devices**:

  - ``imx_fec``: the legacy descriptor path now serves all three TX rings
    (it always used ring 0, so frames that Linux queues on ring 1 or 2 were
    never sent); RX starts on any RDAR write; RACC.SHIFT16 is honoured on
    the legacy RX path.
  - uSDHC: real ``SYS_CTRL`` reset value, and no SDMA buffer-boundary stop.
  - CCM ``digprog`` and SRC ``scr-reset``/``sbmr1``/``sbmr2`` properties.

Building
========

::

  git clone -b imx6sx https://github.com/maximevince/qemu.git
  cd qemu
  mkdir build && cd build
  ../configure --target-list=arm-softmmu
  make -j$(nproc)

Running
=======

Boot U-Boot from an SD card image::

  qemu-system-arm -M mcimx6sx-sdb -m 1G -nographic \
      -kernel u-boot.elf \
      -drive if=sd,index=0,format=raw,file=sdcard.img

* **SD cards**: ``-drive if=sd,index=N``. Index 0 is the board's boot slot
  (uSDHC4, ``mmc 3`` in U-Boot); 1, 2 and 3 map to uSDHC3, uSDHC2 and uSDHC1.
* **NAND**: ``-drive if=mtd,format=raw,file=nand.img``. The image holds raw
  pages *including* the out-of-band area, and must be exactly
  ``(page-size + oob-size) * pages-per-block * num-blocks`` bytes. The
  defaults (2048 + 64 bytes, 64 pages per block, 2048 blocks) give
  276824064 bytes, a 256 MiB chip.
* **ADC inputs**: ``-global driver=imx6sx.adc,property=chN,value=V`` sets
  channel N (0-15) to the 12-bit value V.
* **Fuses**: ``-global driver=fsl-imx6sx,property=ocotp-cfg0,value=0x...``
  (``ocotp-cfg0`` to ``ocotp-cfg6``, ``ocotp-ana0`` to ``ocotp-ana2``).
  CFG0/CFG1 hold the chip's unique ID.
* **Boot mode**: ``sbmr1`` on ``fsl-imx6sx`` (default ``0x1840``, SD boot
  from uSDHC4).

Tested with U-Boot 2026.10 (``mx6sxsabresd_defconfig`` plus small config
changes), mainline Linux 6.18 with ``imx6sx-sdb.dtb``, and a vendor Linux 4.9
kernel that mounts its data partitions from UBI on the NAND.

Limitations
===========

* GPMI/BCH: ECC is neither computed nor checked. Parity bytes are written as
  zeros and reads report no bit errors. Only chip select 0 has a chip.
* ADC: conversions finish at once and each channel holds a fixed value.
* PMIC: the PFUZE100 stand-in only answers its device and revision IDs.
* Not submitted upstream.

The original QEMU README follows.

===========
QEMU README
===========

QEMU is a generic and open source machine & userspace emulator and
virtualizer.

QEMU is capable of emulating a complete machine in software without any
need for hardware virtualization support. By using dynamic translation,
it achieves very good performance. QEMU can also integrate with the Xen
and KVM hypervisors to provide emulated hardware while allowing the
hypervisor to manage the CPU. With hypervisor support, QEMU can achieve
near native performance for CPUs. When QEMU emulates CPUs directly it is
capable of running operating systems made for one machine (e.g. an ARMv7
board) on a different machine (e.g. an x86_64 PC board).

QEMU is also capable of providing userspace API virtualization for Linux
and BSD kernel interfaces. This allows binaries compiled against one
architecture ABI (e.g. the Linux PPC64 ABI) to be run on a host using a
different architecture ABI (e.g. the Linux x86_64 ABI). This does not
involve any hardware emulation, simply CPU and syscall emulation.

QEMU aims to fit into a variety of use cases. It can be invoked directly
by users wishing to have full control over its behaviour and settings.
It also aims to facilitate integration into higher level management
layers, by providing a stable command line interface and monitor API.
It is commonly invoked indirectly via the libvirt library when using
open source applications such as oVirt, OpenStack and virt-manager.

QEMU as a whole is released under the GNU General Public License,
version 2. For full licensing details, consult the LICENSE file.


Documentation
=============

Documentation can be found hosted online at
`<https://www.qemu.org/documentation/>`_. The documentation for the
current development version that is available at
`<https://www.qemu.org/docs/master/>`_ is generated from the ``docs/``
folder in the source tree, and is built by `Sphinx
<https://www.sphinx-doc.org/en/master/>`_.


Building
========

QEMU is multi-platform software intended to be buildable on all modern
Linux platforms, OS-X, Win32 (via the Mingw64 toolchain) and a variety
of other UNIX targets. The simple steps to build QEMU are:


.. code-block:: shell

  mkdir build
  cd build
  ../configure
  make

Additional information can also be found online via the QEMU website:

* `<https://wiki.qemu.org/Hosts/Linux>`_
* `<https://wiki.qemu.org/Hosts/Mac>`_
* `<https://wiki.qemu.org/Hosts/W32>`_


Submitting patches
==================

The QEMU source code is maintained under the GIT version control system.

.. code-block:: shell

   git clone https://gitlab.com/qemu-project/qemu.git

When submitting patches, one common approach is to use 'git
format-patch' and/or 'git send-email' to format & send the mail to the
qemu-devel@nongnu.org mailing list. All patches submitted must contain
a 'Signed-off-by' line from the author. Patches should follow the
guidelines set out in the `style section
<https://www.qemu.org/docs/master/devel/style.html>`_ of
the Developers Guide.

Additional information on submitting patches can be found online via
the QEMU website:

* `<https://wiki.qemu.org/Contribute/SubmitAPatch>`_
* `<https://wiki.qemu.org/Contribute/TrivialPatches>`_

The QEMU website is also maintained under source control.

.. code-block:: shell

  git clone https://gitlab.com/qemu-project/qemu-web.git

* `<https://www.qemu.org/2017/02/04/the-new-qemu-website-is-up/>`_

A 'git-publish' utility was created to make above process less
cumbersome, and is highly recommended for making regular contributions,
or even just for sending consecutive patch series revisions. It also
requires a working 'git send-email' setup, and by default doesn't
automate everything, so you may want to go through the above steps
manually for once.

For installation instructions, please go to:

*  `<https://github.com/stefanha/git-publish>`_

The workflow with 'git-publish' is:

.. code-block:: shell

  $ git checkout master -b my-feature
  $ # work on new commits, add your 'Signed-off-by' lines to each
  $ git publish

Your patch series will be sent and tagged as my-feature-v1 if you need to refer
back to it in the future.

Sending v2:

.. code-block:: shell

  $ git checkout my-feature # same topic branch
  $ # making changes to the commits (using 'git rebase', for example)
  $ git publish

Your patch series will be sent with 'v2' tag in the subject and the git tip
will be tagged as my-feature-v2.

Bug reporting
=============

The QEMU project uses GitLab issues to track bugs. Bugs
found when running code built from QEMU git or upstream released sources
should be reported via:

* `<https://gitlab.com/qemu-project/qemu/-/issues>`_

If using QEMU via an operating system vendor pre-built binary package, it
is preferable to report bugs to the vendor's own bug tracker first. If
the bug is also known to affect latest upstream code, it can also be
reported via GitLab.

For additional information on bug reporting consult:

* `<https://wiki.qemu.org/Contribute/ReportABug>`_


ChangeLog
=========

For version history and release notes, please visit
`<https://wiki.qemu.org/ChangeLog/>`_ or look at the git history for
more detailed information.


Contact
=======

The QEMU community can be contacted in a number of ways, with the two
main methods being email and IRC:

* `<mailto:qemu-devel@nongnu.org>`_
* `<https://lists.nongnu.org/mailman/listinfo/qemu-devel>`_
* #qemu on irc.oftc.net

Information on additional methods of contacting the community can be
found online via the QEMU website:

* `<https://wiki.qemu.org/Contribute/StartHere>`_
