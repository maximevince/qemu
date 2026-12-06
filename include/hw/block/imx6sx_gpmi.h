/*
 * i.MX6 GPMI NAND controller + BCH ECC engine + APBH DMA + one SLC NAND chip
 *
 * This code is licensed under the GPL, version 2 or later.
 * See the file `COPYING' in the top level directory.
 */

#ifndef HW_BLOCK_IMX6SX_GPMI_H
#define HW_BLOCK_IMX6SX_GPMI_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_IMX6SX_GPMI "imx6sx.gpmi"
OBJECT_DECLARE_SIMPLE_TYPE(IMX6SXGPMIState, IMX6SX_GPMI)

#define IMX_APBH_CHANNELS   4
#define IMX_APBH_MMIO_SIZE  0x2000
#define IMX_GPMI_MMIO_SIZE  0x2000
#define IMX_BCH_MMIO_SIZE   0x4000

struct IMX6SXGPMIState {
    SysBusDevice parent_obj;

    MemoryRegion apbh_mmio;
    MemoryRegion gpmi_mmio;
    MemoryRegion bch_mmio;
    qemu_irq dma_irq;
    qemu_irq bch_irq;

    /* APBH DMA */
    uint32_t apbh_ctrl[4];              /* CTRL0, CTRL1, CTRL2, CHANNEL_CTRL */
    struct {
        uint32_t curcmdar, nxtcmdar, cmd, bar, sema;
    } ch[IMX_APBH_CHANNELS];

    /* GPMI and BCH register files, one word per 16-byte slot */
    uint32_t gpmi[0x100 / 16];
    uint32_t bch[0x200 / 16];
    uint32_t gpmi_xfer_left;
    uint32_t gpmi_xfer_pos;

    /* NAND chip (raw pages: data + OOB) */
    BlockBackend *blk;
    uint8_t *storage;
    uint8_t id[8];
    uint32_t page_size, oob_size, pages_per_block, num_blocks;
    uint8_t *page_buf;
    uint8_t cur_cmd;
    uint8_t addr[8];
    int naddr;
    uint32_t column, row;
    int out_mode, out_idx;
};

#endif
