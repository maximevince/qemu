/*
 * Freescale i.MX6 SoloX SoC emulation
 *
 * Derived from QEMU's i.MX6 (fsl-imx6) model by Jean-Christophe Dubois.
 *
 * This code is licensed under the GPL, version 2 or later.
 * See the file `COPYING' in the top level directory.
 *
 * What is modelled: one Cortex-A9 + A9MPCore private region (GIC, SCU,
 * TWD), PL310, CCM/ANATOP (DIGPROG reports i.MX6SX), SRC, SNVS, GPT, EPIT,
 * UART1-6, I2C1-4, GPIO1-7, uSDHC1-4, eCSPI1-5, WDOG1-3, ENET1-2,
 * USB OTG1/2 + PHYs, ROM/OCRAM.
 *
 * Everything else inside the AIPS windows (IOMUXC, GPC, OCOTP, SDMA, ...)
 * is backed by "unimplemented" regions: writes are ignored, reads return 0.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/arm/fsl-imx6sx.h"
#include "hw/misc/unimp.h"
#include "hw/core/boards.h"
#include "hw/core/qdev-properties.h"
#include "system/system.h"
#include "chardev/char.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "target/arm/cpu-qom.h"

#define IMX6SX_ESDHC_CAPABILITIES   0x057834b4
/* DIGPROG: major 0x62 = i.MX6SoloX, minor 0x01 = silicon rev 1.1 */
#define IMX6SX_DIGPROG              0x00620001

#define NAME_SIZE 20

/*
 * Simple register files for blocks firmware only reads back:
 *
 * MMDC: U-Boot's imx_ddr_size() and the Linux mmdc driver read the
 * controller geometry from MDCTL/MDMISC; the reset value describes a
 * 32-bit DDR3 part matching the machine's RAM size.
 *
 * OCOTP: the fuse shadow registers hold the MAC addresses (bank 4) and
 * the board revision (GP1).  Writes are ignored, like burnt fuses.
 */
#define MMDC_MDCTL      (0x000 / 4)
#define MMDC_MDMISC     (0x018 / 4)
#define MMDC_MAPSR      (0x404 / 4)
#define OCOTP_MAC0      (0x620 / 4)
#define OCOTP_MAC1      (0x630 / 4)
#define OCOTP_MAC2      (0x640 / 4)
#define OCOTP_GP1       (0x660 / 4)
#define OCOTP_CFG0      (0x410 / 4)     /* CFG0..6: 0x410..0x470, 16 apart */
#define OCOTP_ANA0      (0x4d0 / 4)     /* ANA0..2: 0x4d0..0x4f0 */

static uint64_t imx6sx_regfile_read(void *opaque, hwaddr offset, unsigned size)
{
    IMX6SXRegFile *r = opaque;

    return r->regs[offset >> 2];
}

static void imx6sx_regfile_write(void *opaque, hwaddr offset, uint64_t value,
                                 unsigned size)
{
    IMX6SXRegFile *r = opaque;

    if (!r->read_only) {
        r->regs[offset >> 2] = value;
    }
}

static const MemoryRegionOps imx6sx_regfile_ops = {
    .read = imx6sx_regfile_read,
    .write = imx6sx_regfile_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void imx6sx_regfile_map(FslIMX6SXState *s, IMX6SXRegFile *r,
                               const char *name, hwaddr addr, bool read_only)
{
    r->read_only = read_only;
    memory_region_init_io(&r->mr, OBJECT(s), &imx6sx_regfile_ops, r, name,
                          sizeof(r->regs));
    memory_region_add_subregion(get_system_memory(), addr, &r->mr);
}

static void imx6sx_mmdc_init(FslIMX6SXState *s, uint64_t ram_size)
{
    /* size = 2^(12 + row + 9 col + 3 bank + 1 width32) */
    int bits = 63 - clz64(ram_size);
    int row = MIN(MAX(bits - 25, 0), 6);
    uint32_t *regs = s->mmdc.regs;

    /* SDE_0 | ROW | COL=9 bits | DSIZ=32-bit */
    regs[MMDC_MDCTL] = (1u << 31) | (row << 24) | (0 << 20) | (1 << 16);
    /* DDR_TYPE=DDR3, 8 banks */
    regs[MMDC_MDMISC] = 0x00011740;
    regs[MMDC_MAPSR] = 0x00001007;
}

static void imx6sx_ocotp_init(FslIMX6SXState *s)
{
    const uint8_t *m0 = s->eth[0].conf.macaddr.a;
    const uint8_t *m1 = s->eth[1].conf.macaddr.a;
    uint32_t *regs = s->ocotp.regs;

    regs[OCOTP_MAC0] = m0[2] << 24 | m0[3] << 16 | m0[4] << 8 | m0[5];
    regs[OCOTP_MAC1] = m1[4] << 24 | m1[5] << 16 | m0[0] << 8 | m0[1];
    regs[OCOTP_MAC2] = m1[0] << 24 | m1[1] << 16 | m1[2] << 8 | m1[3];
    /* GP1[15:8]: SABRE board revision, 2 = RevB */
    regs[OCOTP_GP1] = 0x2 << 8;
    /* unique ID / tester info (CFG0-6) and thermal calibration (ANA0-2) */
    for (int i = 0; i < 7; i++) {
        regs[OCOTP_CFG0 + i * 4] = s->ocotp_cfg[i];
    }
    for (int i = 0; i < 3; i++) {
        regs[OCOTP_ANA0 + i * 4] = s->ocotp_ana[i];
    }
}

static void fsl_imx6sx_init(Object *obj)
{
    FslIMX6SXState *s = FSL_IMX6SX(obj);
    char name[NAME_SIZE];
    int i;

    object_initialize_child(obj, "cpu0", &s->cpu,
                            ARM_CPU_TYPE_NAME("cortex-a9"));
    object_initialize_child(obj, "a9mpcore", &s->a9mpcore, TYPE_A9MPCORE_PRIV);
    object_initialize_child(obj, "ccm", &s->ccm, TYPE_IMX6_CCM);
    object_initialize_child(obj, "src", &s->src, TYPE_IMX6_SRC);
    object_initialize_child(obj, "snvs", &s->snvs, TYPE_IMX7_SNVS);
    object_initialize_child(obj, "gpmi", &s->gpmi, TYPE_IMX6SX_GPMI);
    object_initialize_child(obj, "adc1", &s->adc[0], TYPE_IMX6SX_ADC);
    object_initialize_child(obj, "adc2", &s->adc[1], TYPE_IMX6SX_ADC);

    for (i = 0; i < FSL_IMX6SX_NUM_UARTS; i++) {
        snprintf(name, NAME_SIZE, "uart%d", i + 1);
        object_initialize_child(obj, name, &s->uart[i], TYPE_IMX_SERIAL);
    }

    object_initialize_child(obj, "gpt", &s->gpt, TYPE_IMX6_GPT);

    for (i = 0; i < FSL_IMX6SX_NUM_EPITS; i++) {
        snprintf(name, NAME_SIZE, "epit%d", i + 1);
        object_initialize_child(obj, name, &s->epit[i], TYPE_IMX_EPIT);
    }
    for (i = 0; i < FSL_IMX6SX_NUM_I2CS; i++) {
        snprintf(name, NAME_SIZE, "i2c%d", i + 1);
        object_initialize_child(obj, name, &s->i2c[i], TYPE_IMX_I2C);
    }
    for (i = 0; i < FSL_IMX6SX_NUM_GPIOS; i++) {
        snprintf(name, NAME_SIZE, "gpio%d", i + 1);
        object_initialize_child(obj, name, &s->gpio[i], TYPE_IMX_GPIO);
    }
    for (i = 0; i < FSL_IMX6SX_NUM_USDHCS; i++) {
        snprintf(name, NAME_SIZE, "sdhc%d", i + 1);
        object_initialize_child(obj, name, &s->usdhc[i], TYPE_IMX_USDHC);
    }
    for (i = 0; i < FSL_IMX6SX_NUM_ECSPIS; i++) {
        snprintf(name, NAME_SIZE, "spi%d", i + 1);
        object_initialize_child(obj, name, &s->spi[i], TYPE_IMX_SPI);
    }
    for (i = 0; i < FSL_IMX6SX_NUM_WDTS; i++) {
        snprintf(name, NAME_SIZE, "wdt%d", i + 1);
        object_initialize_child(obj, name, &s->wdt[i], TYPE_IMX2_WDT);
    }
    for (i = 0; i < FSL_IMX6SX_NUM_ETHS; i++) {
        snprintf(name, NAME_SIZE, "eth%d", i);
        object_initialize_child(obj, name, &s->eth[i], TYPE_IMX_ENET);
    }
    for (i = 0; i < FSL_IMX6SX_NUM_USB_PHYS; i++) {
        snprintf(name, NAME_SIZE, "usbphy%d", i);
        object_initialize_child(obj, name, &s->usbphy[i], TYPE_IMX_USBPHY);
    }
    for (i = 0; i < FSL_IMX6SX_NUM_USBS; i++) {
        snprintf(name, NAME_SIZE, "usb%d", i);
        object_initialize_child(obj, name, &s->usb[i], TYPE_CHIPIDEA);
    }
}

static void fsl_imx6sx_realize(DeviceState *dev, Error **errp)
{
    MachineState *ms = MACHINE(qdev_get_machine());
    FslIMX6SXState *s = FSL_IMX6SX(dev);
    DeviceState *gic = DEVICE(&s->a9mpcore);
    int i;

    if (ms->smp.cpus > 1) {
        error_setg(errp, "%s: the i.MX6SX has a single Cortex-A9 (%u requested)",
                   TYPE_FSL_IMX6SX, ms->smp.cpus);
        return;
    }

    /* Unmodelled peripherals: catch-all, lowest priority */
    create_unimplemented_device("aips1", FSL_IMX6SX_AIPS1_ADDR,
                                FSL_IMX6SX_AIPS_SIZE);
    create_unimplemented_device("aips2", FSL_IMX6SX_AIPS2_ADDR,
                                FSL_IMX6SX_AIPS_SIZE);
    create_unimplemented_device("aips3", FSL_IMX6SX_AIPS3_ADDR,
                                FSL_IMX6SX_AIPS_SIZE);
    create_unimplemented_device("pcie", FSL_IMX6SX_PCIE_ADDR, 0x01000000);
    create_unimplemented_device("qspi1-mem", FSL_IMX6SX_QSPI1_MEM_ADDR,
                                0x10000000);
    create_unimplemented_device("qspi2-mem", FSL_IMX6SX_QSPI2_MEM_ADDR,
                                0x10000000);

    /* CPU: uniprocessor A9 still has a SCU on i.MX6SX, so set CBAR */
    object_property_set_int(OBJECT(&s->cpu), "reset-cbar",
                            FSL_IMX6SX_A9MPCORE_ADDR, &error_abort);
    if (!qdev_realize(DEVICE(&s->cpu), NULL, errp)) {
        return;
    }

    object_property_set_int(OBJECT(gic), "num-cpu", 1, &error_abort);
    object_property_set_int(OBJECT(gic), "num-irq",
                            FSL_IMX6SX_MAX_IRQ + GIC_INTERNAL, &error_abort);
    if (!sysbus_realize(SYS_BUS_DEVICE(gic), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(gic), 0, FSL_IMX6SX_A9MPCORE_ADDR);
    sysbus_connect_irq(SYS_BUS_DEVICE(gic), 0,
                       qdev_get_gpio_in(DEVICE(&s->cpu), ARM_CPU_IRQ));
    sysbus_connect_irq(SYS_BUS_DEVICE(gic), 1,
                       qdev_get_gpio_in(DEVICE(&s->cpu), ARM_CPU_FIQ));

    sysbus_create_simple("l2x0", FSL_IMX6SX_PL310_ADDR, NULL);

    imx6sx_mmdc_init(s, ms->ram_size);
    imx6sx_regfile_map(s, &s->mmdc, "imx6sx.mmdc", FSL_IMX6SX_MMDC_CFG_ADDR,
                       false);

    /* CCM + ANATOP; identify as i.MX6SX */
    object_property_set_uint(OBJECT(&s->ccm), "digprog", IMX6SX_DIGPROG,
                             &error_abort);
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->ccm), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->ccm), 0, FSL_IMX6SX_CCM_ADDR);

    /* Boot mode: internal boot (BMOD=10) from SD on uSDHC4 */
    qdev_prop_set_uint32(DEVICE(&s->src), "sbmr1", s->sbmr1);
    qdev_prop_set_uint32(DEVICE(&s->src), "sbmr2", 0x02000000);
    /* SCR bit 4 (m4c_non_sclr_rst) is set out of reset: the M4 is held. */
    qdev_prop_set_uint32(DEVICE(&s->src), "scr-reset", 0x531);
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->src), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->src), 0, FSL_IMX6SX_SRC_ADDR);

    sysbus_realize(SYS_BUS_DEVICE(&s->snvs), &error_abort);
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->snvs), 0, FSL_IMX6SX_SNVS_ADDR);

    /* UARTs */
    for (i = 0; i < FSL_IMX6SX_NUM_UARTS; i++) {
        static const struct { hwaddr addr; unsigned irq; } t[] = {
            { FSL_IMX6SX_UART1_ADDR, FSL_IMX6SX_UART1_IRQ },
            { FSL_IMX6SX_UART2_ADDR, FSL_IMX6SX_UART2_IRQ },
            { FSL_IMX6SX_UART3_ADDR, FSL_IMX6SX_UART3_IRQ },
            { FSL_IMX6SX_UART4_ADDR, FSL_IMX6SX_UART4_IRQ },
            { FSL_IMX6SX_UART5_ADDR, FSL_IMX6SX_UART5_IRQ },
            { FSL_IMX6SX_UART6_ADDR, FSL_IMX6SX_UART6_IRQ },
        };
        qdev_prop_set_chr(DEVICE(&s->uart[i]), "chardev", serial_hd(i));
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->uart[i]), errp)) {
            return;
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->uart[i]), 0, t[i].addr);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->uart[i]), 0,
                           qdev_get_gpio_in(gic, t[i].irq));
    }

    /* GPT */
    s->gpt.ccm = IMX_CCM(&s->ccm);
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->gpt), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->gpt), 0, FSL_IMX6SX_GPT_ADDR);
    sysbus_connect_irq(SYS_BUS_DEVICE(&s->gpt), 0,
                       qdev_get_gpio_in(gic, FSL_IMX6SX_GPT_IRQ));

    /* EPITs */
    for (i = 0; i < FSL_IMX6SX_NUM_EPITS; i++) {
        static const struct { hwaddr addr; unsigned irq; } t[] = {
            { FSL_IMX6SX_EPIT1_ADDR, FSL_IMX6SX_EPIT1_IRQ },
            { FSL_IMX6SX_EPIT2_ADDR, FSL_IMX6SX_EPIT2_IRQ },
        };
        s->epit[i].ccm = IMX_CCM(&s->ccm);
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->epit[i]), errp)) {
            return;
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->epit[i]), 0, t[i].addr);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->epit[i]), 0,
                           qdev_get_gpio_in(gic, t[i].irq));
    }

    /* I2C */
    for (i = 0; i < FSL_IMX6SX_NUM_I2CS; i++) {
        static const struct { hwaddr addr; unsigned irq; } t[] = {
            { FSL_IMX6SX_I2C1_ADDR, FSL_IMX6SX_I2C1_IRQ },
            { FSL_IMX6SX_I2C2_ADDR, FSL_IMX6SX_I2C2_IRQ },
            { FSL_IMX6SX_I2C3_ADDR, FSL_IMX6SX_I2C3_IRQ },
            { FSL_IMX6SX_I2C4_ADDR, FSL_IMX6SX_I2C4_IRQ },
        };
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->i2c[i]), errp)) {
            return;
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->i2c[i]), 0, t[i].addr);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->i2c[i]), 0,
                           qdev_get_gpio_in(gic, t[i].irq));
    }

    /* GPIO1..7 are contiguous, 16 KiB apart, two IRQs each */
    for (i = 0; i < FSL_IMX6SX_NUM_GPIOS; i++) {
        object_property_set_bool(OBJECT(&s->gpio[i]), "has-edge-sel", true,
                                 &error_abort);
        object_property_set_bool(OBJECT(&s->gpio[i]), "has-upper-pin-irq",
                                 true, &error_abort);
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->gpio[i]), errp)) {
            return;
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->gpio[i]), 0,
                        FSL_IMX6SX_GPIO1_ADDR + i * 0x4000);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->gpio[i]), 0,
                   qdev_get_gpio_in(gic, FSL_IMX6SX_GPIO1_LOW_IRQ + 2 * i));
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->gpio[i]), 1,
                   qdev_get_gpio_in(gic, FSL_IMX6SX_GPIO1_LOW_IRQ + 2 * i + 1));
    }

    /* GPMI NAND: APBH DMA, GPMI and BCH in one model (NAND from -drive if=mtd) */
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->gpmi), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->gpmi), 0, FSL_IMX6SX_APBH_ADDR);
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->gpmi), 1, FSL_IMX6SX_GPMI_ADDR);
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->gpmi), 2, FSL_IMX6SX_BCH_ADDR);
    sysbus_connect_irq(SYS_BUS_DEVICE(&s->gpmi), 0,
                       qdev_get_gpio_in(gic, FSL_IMX6SX_APBH_IRQ));
    sysbus_connect_irq(SYS_BUS_DEVICE(&s->gpmi), 1,
                       qdev_get_gpio_in(gic, FSL_IMX6SX_BCH_IRQ));

    /* ADC1/2 (inputs from the "chN" properties) */
    for (i = 0; i < 2; i++) {
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->adc[i]), errp)) {
            return;
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->adc[i]), 0,
                        i ? FSL_IMX6SX_ADC2_ADDR : FSL_IMX6SX_ADC1_ADDR);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->adc[i]), 0,
                           qdev_get_gpio_in(gic, i ? FSL_IMX6SX_ADC2_IRQ
                                                   : FSL_IMX6SX_ADC1_IRQ));
    }

    /* uSDHC */
    for (i = 0; i < FSL_IMX6SX_NUM_USDHCS; i++) {
        static const struct { hwaddr addr; unsigned irq; } t[] = {
            { FSL_IMX6SX_USDHC1_ADDR, FSL_IMX6SX_USDHC1_IRQ },
            { FSL_IMX6SX_USDHC2_ADDR, FSL_IMX6SX_USDHC2_IRQ },
            { FSL_IMX6SX_USDHC3_ADDR, FSL_IMX6SX_USDHC3_IRQ },
            { FSL_IMX6SX_USDHC4_ADDR, FSL_IMX6SX_USDHC4_IRQ },
        };
        object_property_set_uint(OBJECT(&s->usdhc[i]), "capareg",
                                 IMX6SX_ESDHC_CAPABILITIES, &error_abort);
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->usdhc[i]), errp)) {
            return;
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->usdhc[i]), 0, t[i].addr);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->usdhc[i]), 0,
                           qdev_get_gpio_in(gic, t[i].irq));
    }

    /* eCSPI */
    for (i = 0; i < FSL_IMX6SX_NUM_ECSPIS; i++) {
        static const struct { hwaddr addr; unsigned irq; } t[] = {
            { FSL_IMX6SX_ECSPI1_ADDR, FSL_IMX6SX_ECSPI1_IRQ },
            { FSL_IMX6SX_ECSPI2_ADDR, FSL_IMX6SX_ECSPI2_IRQ },
            { FSL_IMX6SX_ECSPI3_ADDR, FSL_IMX6SX_ECSPI3_IRQ },
            { FSL_IMX6SX_ECSPI4_ADDR, FSL_IMX6SX_ECSPI4_IRQ },
            { FSL_IMX6SX_ECSPI5_ADDR, FSL_IMX6SX_ECSPI5_IRQ },
        };
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->spi[i]), errp)) {
            return;
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->spi[i]), 0, t[i].addr);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->spi[i]), 0,
                           qdev_get_gpio_in(gic, t[i].irq));
    }

    /* Watchdogs */
    for (i = 0; i < FSL_IMX6SX_NUM_WDTS; i++) {
        static const struct { hwaddr addr; unsigned irq; } t[] = {
            { FSL_IMX6SX_WDOG1_ADDR, FSL_IMX6SX_WDOG1_IRQ },
            { FSL_IMX6SX_WDOG2_ADDR, FSL_IMX6SX_WDOG2_IRQ },
            { FSL_IMX6SX_WDOG3_ADDR, FSL_IMX6SX_WDOG3_IRQ },
        };
        object_property_set_bool(OBJECT(&s->wdt[i]), "pretimeout-support",
                                 true, &error_abort);
        sysbus_realize(SYS_BUS_DEVICE(&s->wdt[i]), &error_abort);
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->wdt[i]), 0, t[i].addr);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->wdt[i]), 0,
                           qdev_get_gpio_in(gic, t[i].irq));
    }

    /*
     * ENET1/2: AVB-capable ENET with 3 TX rings.  Like on the SABRE-SD
     * board, both PHYs sit on ENET1's MDIO bus.
     */
    for (i = 0; i < FSL_IMX6SX_NUM_ETHS; i++) {
        static const struct { hwaddr addr; unsigned irq, tirq; } t[] = {
            { FSL_IMX6SX_ENET1_ADDR, FSL_IMX6SX_ENET1_IRQ,
              FSL_IMX6SX_ENET1_TIMER_IRQ },
            { FSL_IMX6SX_ENET2_ADDR, FSL_IMX6SX_ENET2_IRQ,
              FSL_IMX6SX_ENET2_TIMER_IRQ },
        };
        object_property_set_uint(OBJECT(&s->eth[i]), "phy-num",
                                 s->phy_num[i], &error_abort);
        object_property_set_uint(OBJECT(&s->eth[i]), "tx-ring-num", 3,
                                 &error_abort);
        if (i == 1) {
            object_property_set_bool(OBJECT(&s->eth[1]), "phy-connected",
                                     false, &error_abort);
        } else {
            object_property_set_link(OBJECT(&s->eth[0]), "phy-consumer",
                                     OBJECT(&s->eth[1]), &error_abort);
        }
        qemu_configure_nic_device(DEVICE(&s->eth[i]), true, NULL);
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->eth[i]), errp)) {
            return;
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->eth[i]), 0, t[i].addr);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->eth[i]), 0,
                           qdev_get_gpio_in(gic, t[i].irq));
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->eth[i]), 1,
                           qdev_get_gpio_in(gic, t[i].tirq));
    }

    /* Fuses (needs the NIC MAC addresses, so after the ENETs) */
    imx6sx_ocotp_init(s);
    imx6sx_regfile_map(s, &s->ocotp, "imx6sx.ocotp", FSL_IMX6SX_OCOTP_ADDR,
                       true);

    /* USB OTG1/OTG2 */
    for (i = 0; i < FSL_IMX6SX_NUM_USB_PHYS; i++) {
        sysbus_realize(SYS_BUS_DEVICE(&s->usbphy[i]), &error_abort);
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->usbphy[i]), 0,
                        FSL_IMX6SX_USBPHY1_ADDR + i * 0x1000);
    }
    for (i = 0; i < FSL_IMX6SX_NUM_USBS; i++) {
        static const unsigned irq[] = {
            FSL_IMX6SX_USB_OTG1_IRQ, FSL_IMX6SX_USB_OTG2_IRQ,
        };
        sysbus_realize(SYS_BUS_DEVICE(&s->usb[i]), &error_abort);
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->usb[i]), 0,
                        FSL_IMX6SX_USB_ADDR + i * 0x200);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->usb[i]), 0,
                           qdev_get_gpio_in(gic, irq[i]));
    }

    /* Boot ROM, CAAM secure RAM, OCRAM */
    if (!memory_region_init_rom(&s->rom, OBJECT(dev), "imx6sx.rom",
                                FSL_IMX6SX_ROM_SIZE, errp)) {
        return;
    }
    memory_region_add_subregion(get_system_memory(), FSL_IMX6SX_ROM_ADDR,
                                &s->rom);

    if (!memory_region_init_ram(&s->caam, OBJECT(dev), "imx6sx.caam",
                                FSL_IMX6SX_CAAM_MEM_SIZE, errp)) {
        return;
    }
    memory_region_add_subregion(get_system_memory(), FSL_IMX6SX_CAAM_MEM_ADDR,
                                &s->caam);

    if (!memory_region_init_ram(&s->ocram_s, OBJECT(dev), "imx6sx.ocram_s",
                                FSL_IMX6SX_OCRAM_S_SIZE, errp)) {
        return;
    }
    memory_region_add_subregion(get_system_memory(), FSL_IMX6SX_OCRAM_S_ADDR,
                                &s->ocram_s);

    if (!memory_region_init_ram(&s->ocram, OBJECT(dev), "imx6sx.ocram",
                                FSL_IMX6SX_OCRAM_SIZE, errp)) {
        return;
    }
    memory_region_add_subregion(get_system_memory(), FSL_IMX6SX_OCRAM_ADDR,
                                &s->ocram);
}

static const Property fsl_imx6sx_properties[] = {
    DEFINE_PROP_UINT32("fec1-phy-num", FslIMX6SXState, phy_num[0], 1),
    DEFINE_PROP_UINT32("fec2-phy-num", FslIMX6SXState, phy_num[1], 2),
    /*
     * SRC_SBMR1 boot configuration.  Default 0x1840: BOOT_CFG1 = SD/eSD,
     * BOOT_CFG2[4:3] = 3 -> uSDHC4 (the SABRE-SD boot slot).
     */
    DEFINE_PROP_UINT32("sbmr1", FslIMX6SXState, sbmr1, 0x00001840),
    /* fuse words, e.g. to give the SoC a real chip's unique ID (CFG0/1) */
    DEFINE_PROP_UINT32("ocotp-cfg0", FslIMX6SXState, ocotp_cfg[0], 0),
    DEFINE_PROP_UINT32("ocotp-cfg1", FslIMX6SXState, ocotp_cfg[1], 0),
    DEFINE_PROP_UINT32("ocotp-cfg2", FslIMX6SXState, ocotp_cfg[2], 0),
    DEFINE_PROP_UINT32("ocotp-cfg3", FslIMX6SXState, ocotp_cfg[3], 0),
    DEFINE_PROP_UINT32("ocotp-cfg4", FslIMX6SXState, ocotp_cfg[4], 0),
    DEFINE_PROP_UINT32("ocotp-cfg5", FslIMX6SXState, ocotp_cfg[5], 0),
    DEFINE_PROP_UINT32("ocotp-cfg6", FslIMX6SXState, ocotp_cfg[6], 0),
    DEFINE_PROP_UINT32("ocotp-ana0", FslIMX6SXState, ocotp_ana[0], 0),
    DEFINE_PROP_UINT32("ocotp-ana1", FslIMX6SXState, ocotp_ana[1], 0),
    DEFINE_PROP_UINT32("ocotp-ana2", FslIMX6SXState, ocotp_ana[2], 0),
};

static void fsl_imx6sx_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_props(dc, fsl_imx6sx_properties);
    dc->realize = fsl_imx6sx_realize;
    dc->desc = "i.MX6 SoloX SOC";
    /* Reason: Uses serial_hd() in the realize() function */
    dc->user_creatable = false;
}

static const TypeInfo fsl_imx6sx_type_info = {
    .name = TYPE_FSL_IMX6SX,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(FslIMX6SXState),
    .instance_init = fsl_imx6sx_init,
    .class_init = fsl_imx6sx_class_init,
};

static void fsl_imx6sx_register_types(void)
{
    type_register_static(&fsl_imx6sx_type_info);
}

type_init(fsl_imx6sx_register_types)
