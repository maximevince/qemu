/*
 * i.MX6SX / Vybrid 12-bit ADC
 *
 * This code is licensed under the GPL, version 2 or later.
 * See the file `COPYING' in the top level directory.
 */

#ifndef HW_MISC_IMX6SX_ADC_H
#define HW_MISC_IMX6SX_ADC_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_IMX6SX_ADC "imx6sx.adc"
OBJECT_DECLARE_SIMPLE_TYPE(IMX6SXADCState, IMX6SX_ADC)

#define IMX6SX_ADC_CHANNELS 16

struct IMX6SXADCState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    qemu_irq irq;

    uint32_t hc[2], r[2];
    uint32_t hs, cfg, gc, cv, ofs, pctl;
    uint16_t ch[IMX6SX_ADC_CHANNELS];   /* 12-bit input values */
};

#endif
