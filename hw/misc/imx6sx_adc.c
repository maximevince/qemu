/*
 * i.MX6SX / Vybrid 12-bit ADC (Linux "fsl,vf610-adc")
 *
 * This code is licensed under the GPL, version 2 or later.
 * See the file `COPYING' in the top level directory.
 *
 * Conversions complete at once.  Each input returns the 12-bit value of
 * its "chN" property (0..15), scaled to the resolution set in CFG.MODE.
 * Change them at run time with e.g. "qom-set /machine/soc/adc1 ch1 3387".
 * Calibration always succeeds.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/misc/imx6sx_adc.h"
#include "migration/vmstate.h"

#define ADC_HC0     0x00
#define ADC_HC1     0x04
#define ADC_HS      0x08
#define ADC_R0      0x0c
#define ADC_R1      0x10
#define ADC_CFG     0x14
#define ADC_GC      0x18
#define ADC_GS      0x1c
#define ADC_CV      0x20
#define ADC_OFS     0x24
#define ADC_CAL     0x28
#define ADC_PCTL    0x30

#define HC_AIEN     (1u << 7)
#define HC_ADCH(v)  ((v) & 0x1f)
#define ADCH_OFF    0x1f
#define HS_COCO0    (1u << 0)
#define HS_COCO1    (1u << 1)
#define GC_ADCO     (1u << 6)
#define GC_CAL      (1u << 7)

static void imx6sx_adc_update_irq(IMX6SXADCState *s)
{
    bool level = ((s->hs & HS_COCO0) && (s->hc[0] & HC_AIEN)) ||
                 ((s->hs & HS_COCO1) && (s->hc[1] & HC_AIEN));

    qemu_set_irq(s->irq, level);
}

static uint32_t imx6sx_adc_sample(IMX6SXADCState *s, unsigned ch)
{
    uint32_t v = ch < IMX6SX_ADC_CHANNELS ? s->ch[ch] & 0xfff : 0;

    switch ((s->cfg >> 2) & 3) {
    case 0:
        return v >> 4;          /* 8-bit */
    case 1:
        return v >> 2;          /* 10-bit */
    default:
        return v;               /* 12-bit */
    }
}

static void imx6sx_adc_convert(IMX6SXADCState *s, int n)
{
    unsigned ch = HC_ADCH(s->hc[n]);

    if (ch == ADCH_OFF) {
        return;
    }
    s->r[n] = imx6sx_adc_sample(s, ch);
    s->hs |= n ? HS_COCO1 : HS_COCO0;
}

static uint64_t imx6sx_adc_read(void *opaque, hwaddr offset, unsigned size)
{
    IMX6SXADCState *s = opaque;
    uint32_t val;

    switch (offset) {
    case ADC_HC0:  return s->hc[0];
    case ADC_HC1:  return s->hc[1];
    case ADC_HS:   return s->hs;
    case ADC_R0:
    case ADC_R1: {
        int n = offset == ADC_R1;

        val = s->r[n];
        s->hs &= ~(n ? HS_COCO1 : HS_COCO0);
        /* continuous mode: the next result is ready at once (polled use) */
        if ((s->gc & GC_ADCO) && !(s->hc[n] & HC_AIEN)) {
            imx6sx_adc_convert(s, n);
        }
        imx6sx_adc_update_irq(s);
        return val;
    }
    case ADC_CFG:  return s->cfg;
    case ADC_GC:   return s->gc;
    case ADC_GS:   return 0;            /* no calibration failure */
    case ADC_CV:   return s->cv;
    case ADC_OFS:  return s->ofs;
    case ADC_CAL:  return 0;
    case ADC_PCTL: return s->pctl;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "imx6sx-adc: bad read @0x%" HWADDR_PRIx
                      "\n", offset);
        return 0;
    }
}

static void imx6sx_adc_write(void *opaque, hwaddr offset, uint64_t val,
                             unsigned size)
{
    IMX6SXADCState *s = opaque;

    switch (offset) {
    case ADC_HC0:
    case ADC_HC1: {
        int n = offset == ADC_HC1;

        s->hc[n] = val & 0xff;
        s->hs &= ~(n ? HS_COCO1 : HS_COCO0);
        imx6sx_adc_convert(s, n);
        break;
    }
    case ADC_CFG:
        s->cfg = val;
        break;
    case ADC_GC:
        s->gc = val & ~GC_CAL;
        if (val & GC_CAL) {
            s->hs |= HS_COCO0;          /* calibration done */
        }
        break;
    case ADC_GS:
        break;
    case ADC_CV:
        s->cv = val;
        break;
    case ADC_OFS:
        s->ofs = val;
        break;
    case ADC_PCTL:
        s->pctl = val;
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "imx6sx-adc: bad write @0x%" HWADDR_PRIx
                      "\n", offset);
        break;
    }
    imx6sx_adc_update_irq(s);
}

static const MemoryRegionOps imx6sx_adc_ops = {
    .read = imx6sx_adc_read,
    .write = imx6sx_adc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void imx6sx_adc_reset(DeviceState *dev)
{
    IMX6SXADCState *s = IMX6SX_ADC(dev);

    s->hc[0] = s->hc[1] = ADCH_OFF;
    s->hs = 0;
    s->r[0] = s->r[1] = 0;
    s->cfg = 0;
    s->gc = 0;
    s->cv = 0;
    s->ofs = 0;
    s->pctl = 0;
    imx6sx_adc_update_irq(s);
}

static void imx6sx_adc_init(Object *obj)
{
    IMX6SXADCState *s = IMX6SX_ADC(obj);

    memory_region_init_io(&s->mmio, obj, &imx6sx_adc_ops, s, TYPE_IMX6SX_ADC,
                          0x4000);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
}

static const VMStateDescription vmstate_imx6sx_adc = {
    .name = TYPE_IMX6SX_ADC,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(hc, IMX6SXADCState, 2),
        VMSTATE_UINT32_ARRAY(r, IMX6SXADCState, 2),
        VMSTATE_UINT32(hs, IMX6SXADCState),
        VMSTATE_UINT32(cfg, IMX6SXADCState),
        VMSTATE_UINT32(gc, IMX6SXADCState),
        VMSTATE_UINT32(cv, IMX6SXADCState),
        VMSTATE_UINT32(ofs, IMX6SXADCState),
        VMSTATE_UINT32(pctl, IMX6SXADCState),
        VMSTATE_UINT16_ARRAY(ch, IMX6SXADCState, IMX6SX_ADC_CHANNELS),
        VMSTATE_END_OF_LIST()
    }
};

#define CH_PROP(n) DEFINE_PROP_UINT16("ch" #n, IMX6SXADCState, ch[n], 0)

static const Property imx6sx_adc_properties[] = {
    CH_PROP(0), CH_PROP(1), CH_PROP(2), CH_PROP(3),
    CH_PROP(4), CH_PROP(5), CH_PROP(6), CH_PROP(7),
    CH_PROP(8), CH_PROP(9), CH_PROP(10), CH_PROP(11),
    CH_PROP(12), CH_PROP(13), CH_PROP(14), CH_PROP(15),
};

static void imx6sx_adc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    device_class_set_legacy_reset(dc, imx6sx_adc_reset);
    device_class_set_props(dc, imx6sx_adc_properties);
    dc->vmsd = &vmstate_imx6sx_adc;
    dc->desc = "i.MX6SX 12-bit ADC";
}

static const TypeInfo imx6sx_adc_info = {
    .name = TYPE_IMX6SX_ADC,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(IMX6SXADCState),
    .instance_init = imx6sx_adc_init,
    .class_init = imx6sx_adc_class_init,
};

static void imx6sx_adc_register_types(void)
{
    type_register_static(&imx6sx_adc_info);
}

type_init(imx6sx_adc_register_types)
