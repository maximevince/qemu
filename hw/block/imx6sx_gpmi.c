/*
 * i.MX6 GPMI NAND controller + BCH ECC engine + APBH DMA + one SLC NAND chip
 *
 * This code is licensed under the GPL, version 2 or later.
 * See the file `COPYING' in the top level directory.
 *
 * Enough of the three blocks for the Linux gpmi-nand / mxs-dma drivers
 * (and U-Boot's equivalents):
 *
 *  - APBH: descriptor chains (struct mxs_dma_ccw) run synchronously when
 *    the channel semaphore is incremented.  PIO words go to the GPMI
 *    registers, DMA_READ feeds bytes to the NAND, DMA_WRITE reads them back.
 *  - GPMI: CTRL0 address phases (CLE / ALE / data, ADDRESS_INCREMENT),
 *    WAIT_FOR_READY, and ECC transfers handed to the BCH.
 *  - BCH: layout taken from FLASH0LAYOUT0/1 (i.MX6 field encoding).  No real
 *    code is computed: encode writes zero parity bytes, decode reports every
 *    block either good (0x00) or erased (0xff, all bytes 0xff).  The stored
 *    image therefore has to be written by this model or built with the same
 *    convention (see scripts/mknand.py).
 *  - NAND: ONFI-less large-page SLC chip, 5 address cycles, backed by a raw
 *    image of (page + OOB) records, -drive if=mtd.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/block/block.h"
#include "hw/block/imx6sx_gpmi.h"
#include "system/address-spaces.h"
#include "system/block-backend.h"

/* SCT (set / clear / toggle) register aliases */
#define SCT_SET 0x4
#define SCT_CLR 0x8
#define SCT_TOG 0xc

#define BM_SFTRST   (1u << 31)
#define BM_CLKGATE  (1u << 30)

/* APBH */
#define APBH_CTRL0          0x000
#define APBH_CTRL1          0x010
#define APBH_CTRL2          0x020
#define APBH_CHANNEL_CTRL   0x030
#define APBH_VERSION        0x800
#define APBH_CH_BASE        0x100
#define APBH_CH_STRIDE      0x70
#define APBH_CH_CURCMDAR    0x00
#define APBH_CH_NXTCMDAR    0x10
#define APBH_CH_CMD         0x20
#define APBH_CH_BAR         0x30
#define APBH_CH_SEMA        0x40

#define CCW_CMD(b)          ((b) & 3)
#define CCW_CHAIN           (1 << 2)
#define CCW_IRQ             (1 << 3)
#define CCW_DEC_SEM         (1 << 6)
#define CCW_PIO_NUM(b)      (((b) >> 12) & 0xf)
#define CCW_NO_XFER         0
#define CCW_WRITE           1   /* device -> memory */
#define CCW_READ            2   /* memory -> device */

/* GPMI */
#define GPMI_CTRL0          0x00
#define GPMI_ECCCTRL        0x20
#define GPMI_ECCCOUNT       0x30
#define GPMI_PAYLOAD        0x40
#define GPMI_AUXILIARY      0x50
#define GPMI_STAT           0xb0
#define GPMI_VERSION        0xd0

#define CTRL0_RUN           (1u << 29)
#define CTRL0_MODE(v)       (((v) >> 24) & 3)
#define CTRL0_ADDR(v)       (((v) >> 17) & 3)
#define CTRL0_ADDR_INC      (1u << 16)
#define CTRL0_COUNT(v)      ((v) & 0xffff)
#define MODE_WRITE          0
#define MODE_READ           1
#define MODE_WAIT_READY     3
#define ADDR_DATA           0
#define ADDR_CLE            1
#define ADDR_ALE            2

#define ECCCTRL_ENABLE      (1u << 12)
#define ECCCTRL_CMD(v)      (((v) >> 13) & 3)
#define ECCCTRL_ENCODE      1
#define ECCCTRL_MASK(v)     ((v) & 0x1ff)

/* BCH */
#define BCH_CTRL            0x000
#define BCH_STATUS0         0x010
#define BCH_FLASH0LAYOUT0   0x080
#define BCH_FLASH0LAYOUT1   0x090
#define BCH_VERSION         0x160
#define BCH_COMPLETE_IRQ    (1u << 0)
#define BCH_COMPLETE_IRQ_EN (1u << 8)
#define BCH_STATUS0_ALLONES (1u << 4)

/* NAND chip output modes */
enum { OUT_NONE, OUT_ID, OUT_STATUS, OUT_PAGE, OUT_FF };

#define NAND_STATUS_READY   0xe0    /* not write protected, ready */

/* GPMI_DEBUG=1 in the environment logs DMA descriptors and NAND traffic */
static int gpmi_debug = -1;
#define DPRINTF(fmt, ...) do { \
        if (gpmi_debug < 0) { gpmi_debug = getenv("GPMI_DEBUG") != NULL; } \
        if (gpmi_debug) { fprintf(stderr, "gpmi: " fmt, ## __VA_ARGS__); } \
    } while (0)

static uint32_t sct_apply(uint32_t old, uint32_t val, hwaddr offset)
{
    switch (offset & 0xc) {
    case SCT_SET:
        return old | val;
    case SCT_CLR:
        return old & ~val;
    case SCT_TOG:
        return old ^ val;
    default:
        return val;
    }
}

/* ------------------------------------------------------------ NAND chip */

/* Only chip select 0 has a chip: other CS lines see an empty socket */
static bool nand_selected(IMX6SXGPMIState *s)
{
    return s->storage && ((s->gpmi[0] >> 20) & 7) == 0;
}

static uint32_t nand_raw_page(IMX6SXGPMIState *s)
{
    return s->page_size + s->oob_size;
}

static uint32_t nand_num_pages(IMX6SXGPMIState *s)
{
    return s->num_blocks * s->pages_per_block;
}

static void nand_flush(IMX6SXGPMIState *s, uint32_t first, uint32_t count)
{
    uint32_t rp = nand_raw_page(s);

    if (s->blk && blk_supports_write_perm(s->blk)) {
        if (blk_pwrite(s->blk, (int64_t)first * rp, (int64_t)count * rp,
                       s->storage + (size_t)first * rp, 0) < 0) {
            qemu_log_mask(LOG_GUEST_ERROR, "imx6sx-gpmi: write-back failed\n");
        }
    }
}

static void nand_latch_addr(IMX6SXGPMIState *s)
{
    if (s->naddr >= 2) {
        s->column = s->addr[0] | (s->addr[1] << 8);
    }
    if (s->naddr >= 5) {
        s->row = s->addr[2] | (s->addr[3] << 8) | (s->addr[4] << 16);
    }
}

static void nand_cmd(IMX6SXGPMIState *s, uint8_t c)
{
    uint32_t rp = nand_raw_page(s);

    if (!nand_selected(s)) {
        return;
    }
    DPRINTF("NAND cmd 0x%02x (row %u col %u)\n", c, s->row, s->column);

    switch (c) {
    case 0xff:                                  /* RESET */
        s->out_mode = OUT_STATUS;
        break;
    case 0x70:                                  /* READ STATUS */
        s->out_mode = OUT_STATUS;
        break;
    case 0x00: case 0x05: case 0x60: case 0x85:
    case 0x90: case 0xec: case 0xee: case 0xef:
        s->naddr = 0;
        break;
    case 0x80:                                  /* SEQIN */
        s->naddr = 0;
        memset(s->page_buf, 0xff, rp);
        break;
    case 0x30:                                  /* READSTART */
        nand_latch_addr(s);
        if (s->row < nand_num_pages(s)) {
            memcpy(s->page_buf, s->storage + (size_t)s->row * rp, rp);
        } else {
            memset(s->page_buf, 0xff, rp);
        }
        s->out_mode = OUT_PAGE;
        break;
    case 0xe0:                                  /* RNDOUTSTART */
        if (s->naddr >= 2) {
            s->column = s->addr[0] | (s->addr[1] << 8);
        }
        s->out_mode = OUT_PAGE;
        break;
    case 0x10:                                  /* PAGEPROG */
        if (s->row < nand_num_pages(s)) {
            uint8_t *p = s->storage + (size_t)s->row * rp;
            for (uint32_t i = 0; i < rp; i++) {
                p[i] &= s->page_buf[i];
            }
            nand_flush(s, s->row, 1);
        }
        s->out_mode = OUT_STATUS;
        break;
    case 0xd0:                                  /* ERASE2 */
        if (s->naddr >= 3) {
            uint32_t row = s->addr[0] | (s->addr[1] << 8) | (s->addr[2] << 16);
            uint32_t first = row & ~(s->pages_per_block - 1);
            if (first < nand_num_pages(s)) {
                memset(s->storage + (size_t)first * rp, 0xff,
                       (size_t)s->pages_per_block * rp);
                nand_flush(s, first, s->pages_per_block);
            }
        }
        s->out_mode = OUT_STATUS;
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "imx6sx-gpmi: NAND command 0x%02x\n", c);
        break;
    }
    if (c == 0xec || c == 0xee) {
        s->out_mode = OUT_FF;
    }
    s->cur_cmd = c;
}

static void nand_addr(IMX6SXGPMIState *s, uint8_t a)
{
    if (!nand_selected(s)) {
        return;
    }
    DPRINTF("NAND addr 0x%02x\n", a);
    if (s->naddr < (int)sizeof(s->addr)) {
        s->addr[s->naddr++] = a;
    }
    switch (s->cur_cmd) {
    case 0x90:
        s->out_mode = OUT_ID;
        s->out_idx = 0;
        break;
    case 0x80:
        nand_latch_addr(s);
        break;
    case 0x85:
        if (s->naddr == 2) {
            s->column = s->addr[0] | (s->addr[1] << 8);
        }
        break;
    }
}

static void nand_write(IMX6SXGPMIState *s, uint8_t b)
{
    if (nand_selected(s) && (s->cur_cmd == 0x80 || s->cur_cmd == 0x85) &&
        s->column < nand_raw_page(s)) {
        s->page_buf[s->column++] = b;
    }
}

static uint8_t nand_read(IMX6SXGPMIState *s)
{
    if (!nand_selected(s)) {
        return 0x00;                            /* no chip */
    }
    switch (s->out_mode) {
    case OUT_ID:
        return s->out_idx < (int)sizeof(s->id) ? s->id[s->out_idx++] : 0;
    case OUT_STATUS:
        return NAND_STATUS_READY;
    case OUT_PAGE:
        return s->column < nand_raw_page(s) ? s->page_buf[s->column++] : 0xff;
    default:
        return 0xff;
    }
}

/* ------------------------------------------------------------ BCH */

typedef struct BchLayout {
    uint32_t nblocks;           /* total data blocks */
    uint32_t meta;
    uint32_t data0, datan;
    uint32_t ecc0, eccn;        /* parity bytes */
} BchLayout;

static void bch_layout(IMX6SXGPMIState *s, BchLayout *l)
{
    uint32_t l0 = s->bch[BCH_FLASH0LAYOUT0 >> 4];
    uint32_t l1 = s->bch[BCH_FLASH0LAYOUT1 >> 4];
    uint32_t t0 = ((l0 >> 11) & 0x1f) * 2, gf0 = (l0 & (1 << 10)) ? 14 : 13;
    uint32_t tn = ((l1 >> 11) & 0x1f) * 2, gfn = (l1 & (1 << 10)) ? 14 : 13;

    l->nblocks = (l0 >> 24) + 1;
    l->meta = (l0 >> 16) & 0xff;
    l->data0 = (l0 & 0x3ff) * 4;
    l->datan = (l1 & 0x3ff) * 4;
    if ((t0 * gf0) % 8 || (tn * gfn) % 8) {
        qemu_log_mask(LOG_UNIMP, "imx6sx-gpmi: BCH parity not byte aligned\n");
    }
    l->ecc0 = DIV_ROUND_UP(t0 * gf0, 8);
    l->eccn = DIV_ROUND_UP(tn * gfn, 8);
}

static void bch_update_irq(IMX6SXGPMIState *s)
{
    uint32_t c = s->bch[BCH_CTRL >> 4];

    qemu_set_irq(s->bch_irq, (c & BCH_COMPLETE_IRQ) && (c & BCH_COMPLETE_IRQ_EN));
}

static void bch_complete(IMX6SXGPMIState *s)
{
    s->bch[BCH_CTRL >> 4] |= BCH_COMPLETE_IRQ;
    bch_update_irq(s);
}

static void bch_decode(IMX6SXGPMIState *s)
{
    BchLayout l;
    uint32_t payload = s->gpmi[GPMI_PAYLOAD >> 4];
    uint32_t aux = s->gpmi[GPMI_AUXILIARY >> 4];
    uint32_t mask = ECCCTRL_MASK(s->gpmi[GPMI_ECCCTRL >> 4]);
    uint32_t status_off, data_len = 0, aux_len;
    g_autofree uint8_t *data = NULL;
    g_autofree uint8_t *auxbuf = NULL;
    bool all_erased = true;

    bch_layout(s, &l);
    status_off = ROUND_UP(l.meta, 4);
    aux_len = status_off + l.nblocks;
    data = g_malloc(l.data0 + l.datan * (l.nblocks - 1) + 1);
    auxbuf = g_malloc0(aux_len);

    for (uint32_t i = 0; i < l.meta; i++) {
        auxbuf[i] = nand_read(s);
    }
    for (uint32_t b = 0; b < l.nblocks; b++) {
        uint32_t dsz = b ? l.datan : l.data0;
        uint32_t esz = b ? l.eccn : l.ecc0;
        bool erased = true;

        if (b == 0) {
            for (uint32_t i = 0; i < l.meta; i++) {
                erased &= auxbuf[i] == 0xff;
            }
        }
        for (uint32_t i = 0; i < dsz; i++) {
            data[data_len + i] = nand_read(s);
            erased &= data[data_len + i] == 0xff;
        }
        for (uint32_t i = 0; i < esz; i++) {
            erased &= nand_read(s) == 0xff;
        }
        data_len += dsz;
        auxbuf[status_off + b] = erased ? 0xff : 0x00;
        all_erased &= erased;
    }

    if (mask & 0xff) {
        address_space_write(&address_space_memory, payload,
                            MEMTXATTRS_UNSPECIFIED, data, data_len);
    }
    address_space_write(&address_space_memory, aux, MEMTXATTRS_UNSPECIFIED,
                        auxbuf, aux_len);
    s->bch[BCH_STATUS0 >> 4] = all_erased ? BCH_STATUS0_ALLONES : 0;
    bch_complete(s);
}

static void bch_encode(IMX6SXGPMIState *s)
{
    BchLayout l;
    uint32_t payload = s->gpmi[GPMI_PAYLOAD >> 4];
    uint32_t aux = s->gpmi[GPMI_AUXILIARY >> 4];
    uint32_t data_len, pos = 0;
    g_autofree uint8_t *data = NULL;
    g_autofree uint8_t *meta = NULL;

    bch_layout(s, &l);
    data_len = l.data0 + l.datan * (l.nblocks - 1);
    data = g_malloc(data_len);
    meta = g_malloc(l.meta + 1);
    address_space_read(&address_space_memory, payload, MEMTXATTRS_UNSPECIFIED,
                       data, data_len);
    address_space_read(&address_space_memory, aux, MEMTXATTRS_UNSPECIFIED,
                       meta, l.meta);

    for (uint32_t i = 0; i < l.meta; i++) {
        nand_write(s, meta[i]);
    }
    for (uint32_t b = 0; b < l.nblocks; b++) {
        uint32_t dsz = b ? l.datan : l.data0;
        uint32_t esz = b ? l.eccn : l.ecc0;

        for (uint32_t i = 0; i < dsz; i++) {
            nand_write(s, data[pos++]);
        }
        for (uint32_t i = 0; i < esz; i++) {
            nand_write(s, 0x00);                /* stand-in parity */
        }
    }
    bch_complete(s);
}

/* ------------------------------------------------------------ GPMI */

static void gpmi_reset(IMX6SXGPMIState *s)
{
    memset(s->gpmi, 0, sizeof(s->gpmi));
    s->gpmi[GPMI_CTRL0 >> 4] = BM_SFTRST | BM_CLKGATE;
    s->gpmi[GPMI_VERSION >> 4] = 0x05010000;
    s->gpmi_xfer_left = 0;
}

static void bch_reset(IMX6SXGPMIState *s)
{
    memset(s->bch, 0, sizeof(s->bch));
    s->bch[BCH_CTRL >> 4] = BM_SFTRST | BM_CLKGATE;
    s->bch[BCH_VERSION >> 4] = 0x02000000;
    bch_update_irq(s);
}

/*
 * Start the operation CTRL0 describes.  A CPU write needs RUN; a CTRL0
 * written by a DMA PIO word starts the operation by itself.
 */
static void gpmi_start(IMX6SXGPMIState *s, bool from_dma)
{
    uint32_t c0 = s->gpmi[GPMI_CTRL0 >> 4];
    uint32_t ecc = s->gpmi[GPMI_ECCCTRL >> 4];

    if (!from_dma && !(c0 & CTRL0_RUN)) {
        return;
    }
    c0 |= CTRL0_RUN;
    s->gpmi[GPMI_CTRL0 >> 4] = c0;
    DPRINTF("GPMI run ctrl0 0x%08x eccctrl 0x%08x\n", c0, ecc);
    s->gpmi_xfer_pos = 0;
    s->gpmi_xfer_left = 0;
    if (CTRL0_MODE(c0) == MODE_WAIT_READY) {
        s->gpmi[GPMI_CTRL0 >> 4] &= ~CTRL0_RUN;
    } else if (ecc & ECCCTRL_ENABLE) {
        if (ECCCTRL_CMD(ecc) == ECCCTRL_ENCODE) {
            bch_encode(s);
        } else {
            bch_decode(s);
        }
        s->gpmi[GPMI_CTRL0 >> 4] &= ~CTRL0_RUN;
    } else {
        s->gpmi_xfer_left = CTRL0_COUNT(c0);
        if (!s->gpmi_xfer_left) {
            s->gpmi[GPMI_CTRL0 >> 4] &= ~CTRL0_RUN;
        }
    }
}

static void gpmi_xfer_done(IMX6SXGPMIState *s)
{
    s->gpmi_xfer_pos++;
    if (--s->gpmi_xfer_left == 0) {
        s->gpmi[GPMI_CTRL0 >> 4] &= ~CTRL0_RUN;
    }
}

/* memory -> NAND (DMA_READ descriptors) */
static void gpmi_data_in(IMX6SXGPMIState *s, const uint8_t *buf, uint32_t len)
{
    uint32_t c0 = s->gpmi[GPMI_CTRL0 >> 4];

    for (uint32_t i = 0; i < len && s->gpmi_xfer_left; i++) {
        int unit = CTRL0_ADDR(c0);

        if (unit == ADDR_CLE && (c0 & CTRL0_ADDR_INC) && s->gpmi_xfer_pos) {
            unit = ADDR_ALE;
        }
        switch (unit) {
        case ADDR_CLE:
            nand_cmd(s, buf[i]);
            break;
        case ADDR_ALE:
            nand_addr(s, buf[i]);
            break;
        default:
            nand_write(s, buf[i]);
            break;
        }
        gpmi_xfer_done(s);
    }
}

/* NAND -> memory (DMA_WRITE descriptors) */
static void gpmi_data_out(IMX6SXGPMIState *s, uint8_t *buf, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++) {
        buf[i] = s->gpmi_xfer_left ? nand_read(s) : 0xff;
        if (s->gpmi_xfer_left) {
            gpmi_xfer_done(s);
        }
    }
}

static uint64_t gpmi_read(void *opaque, hwaddr offset, unsigned size)
{
    IMX6SXGPMIState *s = opaque;

    if (offset == GPMI_STAT) {
        return 0xff000000;                      /* all chips ready */
    }
    if ((offset & ~0xf) < sizeof(s->gpmi) * 4) {
        return s->gpmi[offset >> 4];
    }
    return 0;
}

static void gpmi_write(void *opaque, hwaddr offset, uint64_t val, unsigned size)
{
    IMX6SXGPMIState *s = opaque;
    unsigned idx = offset >> 4;

    if (idx >= ARRAY_SIZE(s->gpmi)) {
        return;
    }
    s->gpmi[idx] = sct_apply(s->gpmi[idx], val, offset);
    if (idx == GPMI_CTRL0 >> 4) {
        if (s->gpmi[idx] & BM_SFTRST) {
            uint32_t c0 = s->gpmi[idx];
            gpmi_reset(s);
            s->gpmi[idx] = c0 | BM_CLKGATE;
        } else {
            gpmi_start(s, false);
        }
    }
}

static uint64_t bch_read(void *opaque, hwaddr offset, unsigned size)
{
    IMX6SXGPMIState *s = opaque;

    if ((offset & ~0xf) < sizeof(s->bch) * 4) {
        return s->bch[offset >> 4];
    }
    return 0;
}

static void bch_write(void *opaque, hwaddr offset, uint64_t val, unsigned size)
{
    IMX6SXGPMIState *s = opaque;
    unsigned idx = offset >> 4;

    if (idx >= ARRAY_SIZE(s->bch)) {
        return;
    }
    s->bch[idx] = sct_apply(s->bch[idx], val, offset);
    if (idx == BCH_CTRL >> 4 && (s->bch[idx] & BM_SFTRST)) {
        uint32_t c = s->bch[idx];
        bch_reset(s);
        s->bch[idx] = c | BM_CLKGATE;
    }
    bch_update_irq(s);
}

/* ------------------------------------------------------------ APBH DMA */

static void apbh_update_irq(IMX6SXGPMIState *s)
{
    uint32_t c1 = s->apbh_ctrl[1], c2 = s->apbh_ctrl[2];

    qemu_set_irq(s->dma_irq, (c1 & (c1 >> 16) & 0xffff) || (c2 & 0xffff));
}

static void apbh_run(IMX6SXGPMIState *s, int ch)
{
    int budget = 4096;

    while (s->ch[ch].sema && budget--) {
        uint32_t addr = s->ch[ch].nxtcmdar;
        uint32_t w[3], pio[16];
        uint32_t bits, xfer;

        if (address_space_read(&address_space_memory, addr,
                               MEMTXATTRS_UNSPECIFIED, w, sizeof(w))) {
            s->apbh_ctrl[2] |= 1 << ch;
            break;
        }
        bits = le32_to_cpu(w[1]) & 0xffff;
        xfer = le32_to_cpu(w[1]) >> 16;
        s->ch[ch].curcmdar = addr;
        s->ch[ch].nxtcmdar = le32_to_cpu(w[0]);
        s->ch[ch].cmd = le32_to_cpu(w[1]);
        s->ch[ch].bar = le32_to_cpu(w[2]);
        DPRINTF("ch%d desc 0x%08x bits 0x%04x xfer %u buf 0x%08x\n",
                ch, addr, bits, xfer, s->ch[ch].bar);

        if (CCW_PIO_NUM(bits)) {
            unsigned n = CCW_PIO_NUM(bits);
            address_space_read(&address_space_memory, addr + 12,
                               MEMTXATTRS_UNSPECIFIED, pio, n * 4);
            for (unsigned i = 0; i < n; i++) {
                s->gpmi[i] = le32_to_cpu(pio[i]);
            }
            gpmi_start(s, true);
        }

        if (xfer && CCW_CMD(bits) != CCW_NO_XFER) {
            g_autofree uint8_t *buf = g_malloc(xfer);

            if (CCW_CMD(bits) == CCW_READ) {
                address_space_read(&address_space_memory, s->ch[ch].bar,
                                   MEMTXATTRS_UNSPECIFIED, buf, xfer);
                gpmi_data_in(s, buf, xfer);
            } else if (CCW_CMD(bits) == CCW_WRITE) {
                gpmi_data_out(s, buf, xfer);
                address_space_write(&address_space_memory, s->ch[ch].bar,
                                    MEMTXATTRS_UNSPECIFIED, buf, xfer);
            }
        }

        if (bits & CCW_IRQ) {
            s->apbh_ctrl[1] |= 1 << ch;
        }
        if (bits & CCW_DEC_SEM) {
            s->ch[ch].sema--;
        }
        if (!(bits & CCW_CHAIN)) {
            break;
        }
    }
    s->ch[ch].sema = 0;
    apbh_update_irq(s);
}

static void apbh_reset(IMX6SXGPMIState *s)
{
    memset(s->apbh_ctrl, 0, sizeof(s->apbh_ctrl));
    memset(s->ch, 0, sizeof(s->ch));
    s->apbh_ctrl[0] = BM_SFTRST | BM_CLKGATE;
    apbh_update_irq(s);
}

static uint64_t apbh_read(void *opaque, hwaddr offset, unsigned size)
{
    IMX6SXGPMIState *s = opaque;
    hwaddr reg = offset & ~0xf;

    if (reg < APBH_CH_BASE) {
        return reg <= APBH_CHANNEL_CTRL ? s->apbh_ctrl[reg >> 4] : 0;
    }
    if (reg == APBH_VERSION) {
        return 0x01010000;
    }
    if (reg < APBH_CH_BASE + IMX_APBH_CHANNELS * APBH_CH_STRIDE) {
        int ch = (reg - APBH_CH_BASE) / APBH_CH_STRIDE;
        switch ((reg - APBH_CH_BASE) % APBH_CH_STRIDE) {
        case APBH_CH_CURCMDAR: return s->ch[ch].curcmdar;
        case APBH_CH_NXTCMDAR: return s->ch[ch].nxtcmdar;
        case APBH_CH_CMD:      return s->ch[ch].cmd;
        case APBH_CH_BAR:      return s->ch[ch].bar;
        case APBH_CH_SEMA:     return s->ch[ch].sema << 16;
        }
    }
    return 0;
}

static void apbh_write(void *opaque, hwaddr offset, uint64_t val, unsigned size)
{
    IMX6SXGPMIState *s = opaque;
    hwaddr reg = offset & ~0xf;

    if (reg < APBH_CH_BASE) {
        unsigned idx = reg >> 4;
        if (idx > 3) {
            return;
        }
        s->apbh_ctrl[idx] = sct_apply(s->apbh_ctrl[idx], val, offset);
        if (idx == 0 && (s->apbh_ctrl[0] & BM_SFTRST)) {
            uint32_t c0 = s->apbh_ctrl[0];
            apbh_reset(s);
            s->apbh_ctrl[0] = c0 | BM_CLKGATE;
        } else if (idx == 3) {
            /* channel resets complete at once */
            for (int ch = 0; ch < IMX_APBH_CHANNELS; ch++) {
                if (s->apbh_ctrl[3] & (1u << (16 + ch))) {
                    s->ch[ch].sema = 0;
                }
            }
            s->apbh_ctrl[3] &= 0xffff;
        }
        apbh_update_irq(s);
        return;
    }
    if (reg < APBH_CH_BASE + IMX_APBH_CHANNELS * APBH_CH_STRIDE) {
        int ch = (reg - APBH_CH_BASE) / APBH_CH_STRIDE;
        switch ((reg - APBH_CH_BASE) % APBH_CH_STRIDE) {
        case APBH_CH_NXTCMDAR:
            s->ch[ch].nxtcmdar = val;
            break;
        case APBH_CH_SEMA:
            s->ch[ch].sema += val & 0xff;
            apbh_run(s, ch);
            break;
        }
    }
}

static const MemoryRegionOps apbh_ops = {
    .read = apbh_read,
    .write = apbh_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static const MemoryRegionOps gpmi_ops = {
    .read = gpmi_read,
    .write = gpmi_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static const MemoryRegionOps bch_ops = {
    .read = bch_read,
    .write = bch_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

/* ------------------------------------------------------------ QOM */

static void imx6sx_gpmi_reset(DeviceState *dev)
{
    IMX6SXGPMIState *s = IMX6SX_GPMI(dev);

    apbh_reset(s);
    gpmi_reset(s);
    bch_reset(s);
    s->cur_cmd = 0;
    s->naddr = 0;
    s->out_mode = OUT_NONE;
}

static void imx6sx_gpmi_realize(DeviceState *dev, Error **errp)
{
    IMX6SXGPMIState *s = IMX6SX_GPMI(dev);
    size_t size;

    /* Micron MT29F2G08ABAEA: 2 KiB + 64 B pages, 64 pages per block */
    static const uint8_t micron_id[] = { 0x2c, 0xda, 0x90, 0x95, 0x06 };
    memcpy(s->id, micron_id, sizeof(micron_id));
    s->page_buf = g_malloc(nand_raw_page(s));

    if (!s->blk) {
        return;                                 /* no NAND chip fitted */
    }
    size = (size_t)nand_num_pages(s) * nand_raw_page(s);
    if (blk_set_perm(s->blk, BLK_PERM_CONSISTENT_READ |
                     (blk_supports_write_perm(s->blk) ? BLK_PERM_WRITE : 0),
                     BLK_PERM_ALL, errp) < 0) {
        return;
    }
    s->storage = blk_blockalign(s->blk, size);
    if (!blk_check_size_and_read_all(s->blk, dev, s->storage, size, errp)) {
        error_append_hint(errp, "The NAND image holds %u raw pages of %u "
                          "bytes (%zu bytes in all)\n", nand_num_pages(s),
                          nand_raw_page(s), size);
        return;
    }
}

static void imx6sx_gpmi_init(Object *obj)
{
    IMX6SXGPMIState *s = IMX6SX_GPMI(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->apbh_mmio, obj, &apbh_ops, s, "imx6sx.apbh",
                          IMX_APBH_MMIO_SIZE);
    memory_region_init_io(&s->gpmi_mmio, obj, &gpmi_ops, s, "imx6sx.gpmi",
                          IMX_GPMI_MMIO_SIZE);
    memory_region_init_io(&s->bch_mmio, obj, &bch_ops, s, "imx6sx.bch",
                          IMX_BCH_MMIO_SIZE);
    sysbus_init_mmio(sbd, &s->apbh_mmio);
    sysbus_init_mmio(sbd, &s->gpmi_mmio);
    sysbus_init_mmio(sbd, &s->bch_mmio);
    sysbus_init_irq(sbd, &s->dma_irq);
    sysbus_init_irq(sbd, &s->bch_irq);
}

static const Property imx6sx_gpmi_properties[] = {
    DEFINE_PROP_DRIVE("drive", IMX6SXGPMIState, blk),
    DEFINE_PROP_UINT32("page-size", IMX6SXGPMIState, page_size, 2048),
    DEFINE_PROP_UINT32("oob-size", IMX6SXGPMIState, oob_size, 64),
    DEFINE_PROP_UINT32("pages-per-block", IMX6SXGPMIState, pages_per_block, 64),
    DEFINE_PROP_UINT32("num-blocks", IMX6SXGPMIState, num_blocks, 2048),
};

static void imx6sx_gpmi_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = imx6sx_gpmi_realize;
    device_class_set_legacy_reset(dc, imx6sx_gpmi_reset);
    device_class_set_props(dc, imx6sx_gpmi_properties);
    dc->desc = "i.MX6 GPMI NAND + BCH + APBH DMA";
}

static const TypeInfo imx6sx_gpmi_info = {
    .name = TYPE_IMX6SX_GPMI,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(IMX6SXGPMIState),
    .instance_init = imx6sx_gpmi_init,
    .class_init = imx6sx_gpmi_class_init,
};

static void imx6sx_gpmi_register_types(void)
{
    type_register_static(&imx6sx_gpmi_info);
}

type_init(imx6sx_gpmi_register_types)
