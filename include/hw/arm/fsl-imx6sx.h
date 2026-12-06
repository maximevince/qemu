/*
 * Freescale i.MX6 SoloX SoC emulation
 *
 * Derived from QEMU's i.MX6 (fsl-imx6) model by Jean-Christophe Dubois.
 *
 * This code is licensed under the GPL, version 2 or later.
 * See the file `COPYING' in the top level directory.
 *
 * Only the Cortex-A9 side is modelled; the Cortex-M4 companion core is not.
 */

#ifndef FSL_IMX6SX_H
#define FSL_IMX6SX_H

#include "hw/cpu/a9mpcore.h"
#include "hw/misc/imx6_ccm.h"
#include "hw/misc/imx6_src.h"
#include "hw/block/imx6sx_gpmi.h"
#include "hw/misc/imx6sx_adc.h"
#include "hw/misc/imx7_snvs.h"
#include "hw/watchdog/wdt_imx2.h"
#include "hw/char/imx_serial.h"
#include "hw/timer/imx_gpt.h"
#include "hw/timer/imx_epit.h"
#include "hw/i2c/imx_i2c.h"
#include "hw/gpio/imx_gpio.h"
#include "hw/sd/sdhci.h"
#include "hw/ssi/imx_spi.h"
#include "hw/net/imx_fec.h"
#include "hw/usb/chipidea.h"
#include "hw/usb/imx-usb-phy.h"
#include "system/memory.h"
#include "target/arm/cpu.h"
#include "qom/object.h"

#define TYPE_FSL_IMX6SX "fsl-imx6sx"
OBJECT_DECLARE_SIMPLE_TYPE(FslIMX6SXState, FSL_IMX6SX)

#define FSL_IMX6SX_NUM_UARTS     6
#define FSL_IMX6SX_NUM_EPITS     2
#define FSL_IMX6SX_NUM_I2CS      4
#define FSL_IMX6SX_NUM_GPIOS     7
#define FSL_IMX6SX_NUM_USDHCS    4
#define FSL_IMX6SX_NUM_ECSPIS    5
#define FSL_IMX6SX_NUM_WDTS      3
#define FSL_IMX6SX_NUM_ETHS      2
#define FSL_IMX6SX_NUM_USB_PHYS  2
#define FSL_IMX6SX_NUM_USBS      2

typedef struct IMX6SXRegFile {
    MemoryRegion mr;
    bool read_only;
    uint32_t regs[0x4000 / 4];
} IMX6SXRegFile;

struct FslIMX6SXState {
    DeviceState parent_obj;

    ARMCPU             cpu;
    A9MPPrivState      a9mpcore;
    IMX6CCMState       ccm;
    IMX6SRCState       src;
    IMX7SNVSState      snvs;
    IMXSerialState     uart[FSL_IMX6SX_NUM_UARTS];
    IMXGPTState        gpt;
    IMXEPITState       epit[FSL_IMX6SX_NUM_EPITS];
    IMXI2CState        i2c[FSL_IMX6SX_NUM_I2CS];
    IMXGPIOState       gpio[FSL_IMX6SX_NUM_GPIOS];
    SDHCIState         usdhc[FSL_IMX6SX_NUM_USDHCS];
    IMXSPIState        spi[FSL_IMX6SX_NUM_ECSPIS];
    IMX2WdtState       wdt[FSL_IMX6SX_NUM_WDTS];
    IMXFECState        eth[FSL_IMX6SX_NUM_ETHS];
    IMXUSBPHYState     usbphy[FSL_IMX6SX_NUM_USB_PHYS];
    ChipideaState      usb[FSL_IMX6SX_NUM_USBS];
    MemoryRegion       rom;
    MemoryRegion       caam;
    MemoryRegion       ocram;
    MemoryRegion       ocram_s;
    IMX6SXGPMIState    gpmi;
    IMX6SXADCState     adc[2];
    IMX6SXRegFile      mmdc;
    IMX6SXRegFile      ocotp;
    uint32_t           sbmr1;
    uint32_t           ocotp_cfg[7];
    uint32_t           ocotp_ana[3];
    uint32_t           phy_num[FSL_IMX6SX_NUM_ETHS];
};

/* Memory map (i.MX6SX Reference Manual, chapter 2) */
#define FSL_IMX6SX_ROM_ADDR         0x00000000
#define FSL_IMX6SX_ROM_SIZE         0x00018000   /* 96 KiB */
#define FSL_IMX6SX_CAAM_MEM_ADDR    0x00100000
#define FSL_IMX6SX_CAAM_MEM_SIZE    0x00008000   /* 32 KiB secure RAM */
#define FSL_IMX6SX_A9MPCORE_ADDR    0x00A00000
#define FSL_IMX6SX_PL310_ADDR       0x00A02000
#define FSL_IMX6SX_OCRAM_S_ADDR     0x008F8000
#define FSL_IMX6SX_OCRAM_S_SIZE     0x00008000   /* 32 KiB */
#define FSL_IMX6SX_OCRAM_ADDR       0x00900000
#define FSL_IMX6SX_OCRAM_SIZE       0x00020000   /* 128 KiB */
#define FSL_IMX6SX_APBH_ADDR        0x01804000
#define FSL_IMX6SX_GPMI_ADDR        0x01806000
#define FSL_IMX6SX_BCH_ADDR         0x01808000
#define FSL_IMX6SX_ADC1_ADDR        0x02280000
#define FSL_IMX6SX_ADC2_ADDR        0x02284000
#define FSL_IMX6SX_PCIE_ADDR        0x08000000   /* not modelled */
#define FSL_IMX6SX_QSPI1_MEM_ADDR   0x60000000
#define FSL_IMX6SX_QSPI2_MEM_ADDR   0x70000000
#define FSL_IMX6SX_MMDC_ADDR        0x80000000
#define FSL_IMX6SX_MMDC_SIZE        0x80000000   /* up to 2 GiB */

/* AIPS-1 */
#define FSL_IMX6SX_AIPS1_ADDR       0x02000000
#define FSL_IMX6SX_ECSPI1_ADDR      0x02008000
#define FSL_IMX6SX_ECSPI2_ADDR      0x0200C000
#define FSL_IMX6SX_ECSPI3_ADDR      0x02010000
#define FSL_IMX6SX_ECSPI4_ADDR      0x02014000
#define FSL_IMX6SX_UART1_ADDR       0x02020000
#define FSL_IMX6SX_GPT_ADDR         0x02098000
#define FSL_IMX6SX_GPIO1_ADDR       0x0209C000
#define FSL_IMX6SX_WDOG1_ADDR       0x020BC000
#define FSL_IMX6SX_WDOG2_ADDR       0x020C0000
#define FSL_IMX6SX_CCM_ADDR         0x020C4000   /* + ANALOG at 0x020C8000 */
#define FSL_IMX6SX_USBPHY1_ADDR     0x020C9000
#define FSL_IMX6SX_USBPHY2_ADDR     0x020CA000
#define FSL_IMX6SX_SNVS_ADDR        0x020CC000
#define FSL_IMX6SX_EPIT1_ADDR       0x020D0000
#define FSL_IMX6SX_EPIT2_ADDR       0x020D4000
#define FSL_IMX6SX_SRC_ADDR         0x020D8000
/* AIPS-2 */
#define FSL_IMX6SX_AIPS2_ADDR       0x02100000
#define FSL_IMX6SX_USB_ADDR         0x02184000
#define FSL_IMX6SX_ENET1_ADDR       0x02188000
#define FSL_IMX6SX_USDHC1_ADDR      0x02190000
#define FSL_IMX6SX_USDHC2_ADDR      0x02194000
#define FSL_IMX6SX_USDHC3_ADDR      0x02198000
#define FSL_IMX6SX_USDHC4_ADDR      0x0219C000
#define FSL_IMX6SX_I2C1_ADDR        0x021A0000
#define FSL_IMX6SX_I2C2_ADDR        0x021A4000
#define FSL_IMX6SX_I2C3_ADDR        0x021A8000
#define FSL_IMX6SX_MMDC_CFG_ADDR    0x021B0000
#define FSL_IMX6SX_ENET2_ADDR       0x021B4000
#define FSL_IMX6SX_OCOTP_ADDR       0x021BC000
#define FSL_IMX6SX_UART2_ADDR       0x021E8000
#define FSL_IMX6SX_UART3_ADDR       0x021EC000
#define FSL_IMX6SX_UART4_ADDR       0x021F0000
#define FSL_IMX6SX_UART5_ADDR       0x021F4000
#define FSL_IMX6SX_I2C4_ADDR        0x021F8000
/* AIPS-3 */
#define FSL_IMX6SX_AIPS3_ADDR       0x02200000
#define FSL_IMX6SX_WDOG3_ADDR       0x02288000
#define FSL_IMX6SX_ECSPI5_ADDR      0x0228C000
#define FSL_IMX6SX_UART6_ADDR       0x022A0000
#define FSL_IMX6SX_AIPS_SIZE        0x00100000

/* Shared peripheral interrupts (GIC SPI numbers) */
#define FSL_IMX6SX_WDOG3_IRQ        11
#define FSL_IMX6SX_APBH_IRQ         13
#define FSL_IMX6SX_BCH_IRQ          15
#define FSL_IMX6SX_UART6_IRQ        17
#define FSL_IMX6SX_ECSPI5_IRQ       18
#define FSL_IMX6SX_SNVS_IRQ         19
#define FSL_IMX6SX_USDHC1_IRQ       22
#define FSL_IMX6SX_USDHC2_IRQ       23
#define FSL_IMX6SX_USDHC3_IRQ       24
#define FSL_IMX6SX_USDHC4_IRQ       25
#define FSL_IMX6SX_UART1_IRQ        26
#define FSL_IMX6SX_UART2_IRQ        27
#define FSL_IMX6SX_UART3_IRQ        28
#define FSL_IMX6SX_UART4_IRQ        29
#define FSL_IMX6SX_UART5_IRQ        30
#define FSL_IMX6SX_ECSPI1_IRQ       31
#define FSL_IMX6SX_ECSPI2_IRQ       32
#define FSL_IMX6SX_ECSPI3_IRQ       33
#define FSL_IMX6SX_ECSPI4_IRQ       34
#define FSL_IMX6SX_I2C4_IRQ         35
#define FSL_IMX6SX_I2C1_IRQ         36
#define FSL_IMX6SX_I2C2_IRQ         37
#define FSL_IMX6SX_I2C3_IRQ         38
#define FSL_IMX6SX_USB_OTG2_IRQ     42
#define FSL_IMX6SX_USB_OTG1_IRQ     43
#define FSL_IMX6SX_GPT_IRQ          55
#define FSL_IMX6SX_EPIT1_IRQ        56
#define FSL_IMX6SX_EPIT2_IRQ        57
#define FSL_IMX6SX_GPIO1_LOW_IRQ    66   /* GPIOn: 66 + 2*(n-1), +1 for high */
#define FSL_IMX6SX_WDOG1_IRQ        80
#define FSL_IMX6SX_WDOG2_IRQ        81
#define FSL_IMX6SX_ADC1_IRQ         100
#define FSL_IMX6SX_ADC2_IRQ         101
#define FSL_IMX6SX_ENET2_IRQ        102
#define FSL_IMX6SX_ENET2_TIMER_IRQ  103
#define FSL_IMX6SX_ENET1_IRQ        118
#define FSL_IMX6SX_ENET1_TIMER_IRQ  119
#define FSL_IMX6SX_MAX_IRQ          128

#endif /* FSL_IMX6SX_H */
