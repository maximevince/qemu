/*
 * NXP i.MX6 SoloX SABRE-SD board (MCIMX6SX-SDB) emulation
 *
 * This code is licensed under the GPL, version 2 or later.
 * See the file `COPYING' in the top level directory.
 *
 * -kernel accepts either a Linux zImage or a bootloader ELF (U-Boot),
 * exactly like the sabrelite / mcimx6ul-evk machines.
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/arm/fsl-imx6sx.h"
#include "hw/arm/boot.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/boards.h"
#include "hw/core/qdev-properties.h"
#include "qemu/error-report.h"
#include "system/qtest.h"
#include "system/blockdev.h"
#include "system/block-backend.h"
#include "hw/sd/sd.h"
#include "hw/nvram/eeprom_at24c.h"

static void mcimx6sx_sdb_init(MachineState *machine)
{
    static struct arm_boot_info boot_info;
    FslIMX6SXState *s;

    if (machine->ram_size > FSL_IMX6SX_MMDC_SIZE) {
        error_report("RAM size " RAM_ADDR_FMT " above max supported (%08x)",
                     machine->ram_size, FSL_IMX6SX_MMDC_SIZE);
        exit(1);
    }

    boot_info = (struct arm_boot_info) {
        .loader_start = FSL_IMX6SX_MMDC_ADDR,
        .board_id = -1,
        .ram_size = machine->ram_size,
        .psci_conduit = QEMU_PSCI_CONDUIT_DISABLED,
        .secure_boot = true,
    };

    s = FSL_IMX6SX(object_new(TYPE_FSL_IMX6SX));
    object_property_add_child(OBJECT(machine), "soc", OBJECT(s));

    /* Raw NAND (page + OOB records) on the GPMI: -drive if=mtd,format=raw */
    {
        DriveInfo *nand = drive_get(IF_MTD, 0, 0);

        if (nand) {
            qdev_prop_set_drive_err(DEVICE(&s->gpmi), "drive",
                                    blk_by_legacy_dinfo(nand), &error_fatal);
        }
    }
    qdev_realize(DEVICE(s), NULL, &error_fatal);

    memory_region_add_subregion(get_system_memory(), FSL_IMX6SX_MMDC_ADDR,
                                machine->ram);

    /*
     * PFUZE100 PMIC on I2C1 @ 0x08.  Firmware only reads/writes its
     * 8-bit register file, so a 256-byte register-addressed EEPROM with
     * DEVICEID (0x00) = 0x10 and REVID (0x03) = 0x21 stands in for it.
     */
    {
        static const uint8_t pfuze100_regs[] = { 0x10, 0x00, 0x00, 0x21 };

        at24c_eeprom_init_rom(s->i2c[0].bus, 0x08, 256,
                              pfuze100_regs, sizeof(pfuze100_regs));
    }

    /*
     * SD cards.  -drive if=sd,index=N: index 0 is the SABRE-SD boot slot
     * (uSDHC4, U-Boot "mmc 3"), index 1 -> uSDHC3, 2 -> uSDHC2, 3 -> uSDHC1.
     */
    for (int i = 0; i < FSL_IMX6SX_NUM_USDHCS; i++) {
        DriveInfo *di = drive_get(IF_SD, 0, i);
        BlockBackend *blk = di ? blk_by_legacy_dinfo(di) : NULL;
        int ctrl = FSL_IMX6SX_NUM_USDHCS - 1 - i;
        BusState *bus = qdev_get_child_bus(DEVICE(&s->usdhc[ctrl]), "sd-bus");
        DeviceState *card = qdev_new(TYPE_SD_CARD);

        qdev_prop_set_drive_err(card, "drive", blk, &error_fatal);
        qdev_realize_and_unref(card, bus, &error_fatal);
    }

    if (!qtest_enabled()) {
        arm_load_kernel(&s->cpu, machine, &boot_info);
    }
}

static void mcimx6sx_sdb_machine_init(MachineClass *mc)
{
    mc->desc = "NXP i.MX6 SoloX SABRE-SD Board (Cortex-A9)";
    mc->init = mcimx6sx_sdb_init;
    mc->max_cpus = 1;
    mc->default_ram_size = 1 * GiB;
    mc->default_ram_id = "mcimx6sx-sdb.ram";
    mc->ignore_memory_transaction_failures = true;
    mc->auto_create_sdcard = true;
}

DEFINE_MACHINE_ARM("mcimx6sx-sdb", mcimx6sx_sdb_machine_init)
