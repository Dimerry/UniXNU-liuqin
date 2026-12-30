/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamCsid.c - SM8550 Titan 780 CSID_LITE (Gen3) CSI-2 decoder.
 *
 * Aligns 1:1 with Linux drivers/media/platform/qcom/camss/camss-csid-gen3.c.
 */
#include "QcomCamCsid.h"

int qcom_cam_csid_reset(const QcomCamOps *ops, uint32_t region, uint8_t rdi,
                        volatile int32_t *external_rst_done, uint32_t *out_version)
{
    if (!ops) return -1;
    if (out_version) *out_version = ops->rd32(ops->ctx, region, CSID780_HW_VERSION);

    const uint32_t bd_bit = CSID780_LITE_BUF_DONE_RDI(rdi);
    /* Titan 680 safe reset (camss-csid-680.c): mask ALL IRQs first, clear all pending
     * statuses, enable ONLY RESET_DONE during reset, and use HW_RST | SW_RST (0x3). */
    ops->wr32(ops->ctx, region, CSID780_TOP_IRQ_MASK, 0U);
    ops->wr32(ops->ctx, region, CSID780_BUF_DONE_IRQ_MASK, 0U);
    ops->wr32(ops->ctx, region, CSID780_RX_IRQ_MASK, 0U);
    for (uint8_t k = 0U; k < 4U; k++) {
        ops->wr32(ops->ctx, region, CSID780_RDI_IRQ_MASK(k), 0U);
        ops->wr32(ops->ctx, region, CSID780_RDI_IRQ_CLEAR(k), 0xFFFFFFFFU);
    }
    ops->wr32(ops->ctx, region, CSID780_TOP_IRQ_CLEAR, 0xFFFFFFFFU);
    ops->wr32(ops->ctx, region, CSID780_BUF_DONE_IRQ_CLEAR, 0xFFFFFFFFU);
    ops->wr32(ops->ctx, region, CSID780_RX_IRQ_CLEAR, 0xFFFFFFFFU);
    ops->wr32(ops->ctx, region, CSID780_IRQ_CMD, CSID780_IRQ_CMD_CLEAR);
    ops->wr32(ops->ctx, region, CSID780_TOP_IRQ_MASK, CSID780_TOP_IRQ_RESET_DONE);

    ops->wr32(ops->ctx, region, CSID780_RST_CFG, CSID780_RST_LOCATION | CSID780_RST_MODE);
    ops->wr32(ops->ctx, region, CSID780_RST_CMD, CSID780_SELECT_HW_RST | (1U << 1));

    int ok = 0;
    for (uint32_t t = 0; t < 200U; t++) {
        if (external_rst_done && __atomic_load_n(external_rst_done, __ATOMIC_ACQUIRE)) {
            ok = 1;
            break;
        }
        if (ops->rd32(ops->ctx, region, CSID780_TOP_IRQ_STATUS) & CSID780_TOP_IRQ_RESET_DONE) {
            ops->wr32(ops->ctx, region, CSID780_TOP_IRQ_CLEAR, CSID780_TOP_IRQ_RESET_DONE);
            ops->wr32(ops->ctx, region, CSID780_IRQ_CMD, CSID780_IRQ_CMD_CLEAR);
            ok = 1;
            break;
        }
        if (ops->udelay) ops->udelay(ops->ctx, 50U);
    }

    /* Re-arm ONLY minimal handled Titan 680 IRQ bits after reset (never 0xFFFFFFFFU!).
     * TOP: BIT(0)=RESET | BIT(8+rdi)=RDI(rdi) | BIT(13)=BUF_DONE; BUF_DONE: bd_bit; RDI: RUP_DONE. */
    ops->wr32(ops->ctx, region, CSID780_TOP_IRQ_MASK, 0U);
    ops->wr32(ops->ctx, region, CSID780_RX_IRQ_MASK, 0U);
    for (uint8_t k = 0U; k < 4U; k++) {
        ops->wr32(ops->ctx, region, CSID780_RDI_IRQ_MASK(k), 0U);
        ops->wr32(ops->ctx, region, CSID780_RDI_IRQ_CLEAR(k), 0xFFFFFFFFU);
    }
    ops->wr32(ops->ctx, region, CSID780_TOP_IRQ_CLEAR, 0xFFFFFFFFU);
    ops->wr32(ops->ctx, region, CSID780_RX_IRQ_CLEAR, 0xFFFFFFFFU);
    ops->wr32(ops->ctx, region, CSID780_BUF_DONE_IRQ_CLEAR, 0xFFFFFFFFU);
    ops->wr32(ops->ctx, region, CSID780_IRQ_CMD, CSID780_IRQ_CMD_CLEAR);
    ops->wr32(ops->ctx, region, CSID780_RDI_IRQ_MASK(rdi), CSID780_RDI_IRQ_RUP_DONE);
    ops->wr32(ops->ctx, region, CSID780_BUF_DONE_IRQ_MASK, bd_bit);
    ops->wr32(ops->ctx, region, CSID780_TOP_IRQ_MASK,
              CSID780_TOP_IRQ_RESET_DONE | (1U << (8U + (uint32_t)rdi)) | (1U << 13));
    return ok ? 0 : -1;
}

void qcom_cam_csid_configure_stream(const QcomCamOps *ops, uint32_t region,
                                    const QcomCamCsidConfig *cfg, int enable)
{
    if (!ops || !cfg) return;
    const uint8_t rdi   = cfg->rdi;
    const uint8_t dt_id = (uint8_t)(rdi & 0x03U);
    const uint8_t lanes = (cfg->lane_cnt > 0U && cfg->lane_cnt <= 4U) ? cfg->lane_cnt : 4U;

    /* 1. Configure Titan 680 RDI stream (camss-csid-680.c::__csid_configure_rdi_stream) */
    ops->wr32(ops->ctx, region, 0x0544U + 0x100U * (uint32_t)rdi, 0U); /* FRM_DROP_PERIOD */
    uint32_t rdi_cfg0 = (CSID780_DECODE_PAYLOAD_ONLY << 12) |
                        ((uint32_t)cfg->data_type << 16) |
                        ((uint32_t)(cfg->vc & 0x1FU) << 22) |
                        ((uint32_t)dt_id << 27);
    ops->wr32(ops->ctx, region, CSID780_RDI_CFG0(rdi), rdi_cfg0);
    ops->wr32(ops->ctx, region, CSID780_RDI_CFG1(rdi),
              (1U << 15) | (1U << 8) | (1U << 7) | (1U << 6) | (1U << 5) | (1U << 4) | (1U << 2) | (1U << 0));
    ops->wr32(ops->ctx, region, CSID780_RDI_IRQ_SUB_PER(rdi), 0U);
    ops->wr32(ops->ctx, region, CSID780_RDI_IRQ_SUB_PAT(rdi), 1U);
    ops->wr32(ops->ctx, region, CSID780_RDI_CTRL(rdi), 0U);
    if (enable) rdi_cfg0 |= CSID780_RDI_CFG0_EN;
    ops->wr32(ops->ctx, region, CSID780_RDI_CFG0(rdi), rdi_cfg0);

    /* 2. Configure CSI2 RX (camss-csid-gen3.c::__csid_configure_rx) */
    const uint32_t rx_cfg0 = (uint32_t)(lanes - 1U) |
                             ((uint32_t)cfg->lane_assign << 4) |
                             ((uint32_t)(cfg->csiphy_id + CSID780_PHY_SEL_BASE_IDX) << 20);
    ops->wr32(ops->ctx, region, CSID780_RX_CFG0, rx_cfg0);
    uint32_t rx_cfg1 = CSID780_RX_CFG1_ECC_EN;
    if (cfg->vc > 3U) rx_cfg1 |= CSID780_RX_CFG1_VC_MODE;
    ops->wr32(ops->ctx, region, CSID780_RX_CFG1, rx_cfg1);

    /* 3. Start RDI */
    ops->wr32(ops->ctx, region, CSID780_RDI_CTRL(rdi), enable ? CSID780_RDI_CTRL_START : 0U);
}

void qcom_cam_csid_stop(const QcomCamOps *ops, uint32_t region, uint8_t rdi)
{
    if (!ops) return;
    /* Titan 680 clean stop: halt RDI, disconnect RX PHY mux, mask/clear ALL IRQs,
     * and issue a clean HW+SW+IRQ reset so the idle CSID_LITE never wedges the
     * shared IFE_LITE/CAMNOC bus when switching to the other camera. */
    ops->wr32(ops->ctx, region, CSID780_RDI_CTRL(rdi), 0U);
    ops->wr32(ops->ctx, region, CSID780_RDI_CFG0(rdi), 0U);
    ops->wr32(ops->ctx, region, CSID780_RX_CFG0, 0U);
    ops->wr32(ops->ctx, region, CSID780_RX_CFG1, 0U);
    for (uint8_t k = 0U; k < 4U; k++) {
        ops->wr32(ops->ctx, region, CSID780_RDI_IRQ_MASK(k), 0U);
        ops->wr32(ops->ctx, region, CSID780_RDI_IRQ_CLEAR(k), 0xFFFFFFFFU);
    }
    ops->wr32(ops->ctx, region, CSID780_RX_IRQ_MASK, 0U);
    ops->wr32(ops->ctx, region, CSID780_BUF_DONE_IRQ_MASK, 0U);
    ops->wr32(ops->ctx, region, CSID780_TOP_IRQ_MASK, 0U);
    ops->wr32(ops->ctx, region, CSID780_RX_IRQ_CLEAR, 0xFFFFFFFFU);
    ops->wr32(ops->ctx, region, CSID780_BUF_DONE_IRQ_CLEAR, 0xFFFFFFFFU);
    ops->wr32(ops->ctx, region, CSID780_TOP_IRQ_CLEAR, 0xFFFFFFFFU);
    ops->wr32(ops->ctx, region, CSID780_IRQ_CMD, CSID780_IRQ_CMD_CLEAR);
    ops->wr32(ops->ctx, region, CSID780_RST_CFG, CSID780_RST_LOCATION | CSID780_RST_MODE);
    ops->wr32(ops->ctx, region, CSID780_RST_CMD, CSID780_SELECT_HW_RST | (1U << 1));
    for (uint32_t t = 0; t < 200U; t++) {
        if (ops->rd32(ops->ctx, region, CSID780_TOP_IRQ_STATUS) & CSID780_TOP_IRQ_RESET_DONE) {
            break;
        }
        if (ops->udelay) ops->udelay(ops->ctx, 50U);
    }
    ops->wr32(ops->ctx, region, CSID780_TOP_IRQ_MASK, 0U);
    ops->wr32(ops->ctx, region, CSID780_BUF_DONE_IRQ_MASK, 0U);
    ops->wr32(ops->ctx, region, CSID780_RX_IRQ_MASK, 0U);
    for (uint8_t k = 0U; k < 4U; k++) {
        ops->wr32(ops->ctx, region, CSID780_RDI_IRQ_MASK(k), 0U);
        ops->wr32(ops->ctx, region, CSID780_RDI_IRQ_CLEAR(k), 0xFFFFFFFFU);
    }
    ops->wr32(ops->ctx, region, CSID780_TOP_IRQ_CLEAR, 0xFFFFFFFFU);
    ops->wr32(ops->ctx, region, CSID780_BUF_DONE_IRQ_CLEAR, 0xFFFFFFFFU);
    ops->wr32(ops->ctx, region, CSID780_RX_IRQ_CLEAR, 0xFFFFFFFFU);
    ops->wr32(ops->ctx, region, CSID780_IRQ_CMD, CSID780_IRQ_CMD_CLEAR);
}

void qcom_cam_csid_rup_aup(const QcomCamOps *ops, uint32_t region, uint8_t rdi)
{
    if (!ops) return;
    ops->wr32(ops->ctx, region, CSID780_RUP_AUP_CMD, CSID780_RUP_AUP_RDI(rdi));
}

int qcom_cam_csid_handle_irq(const QcomCamOps *ops, uint32_t region, uint8_t rdi,
                             QcomCamCsidIrqEvent *ev)
{
    if (!ops || !ev) return 0;
    for (size_t i = 0; i < sizeof(*ev); i++) ((uint8_t *)ev)[i] = 0;

    ev->top_status = ops->rd32(ops->ctx, region, CSID780_TOP_IRQ_STATUS);
    if (ev->top_status) ops->wr32(ops->ctx, region, CSID780_TOP_IRQ_CLEAR, ev->top_status);

    ev->rx_status = ops->rd32(ops->ctx, region, CSID780_RX_IRQ_STATUS);
    if (ev->rx_status) ops->wr32(ops->ctx, region, CSID780_RX_IRQ_CLEAR, ev->rx_status);

    ev->buf_done_status = ops->rd32(ops->ctx, region, CSID780_BUF_DONE_IRQ_STATUS);
    if (ev->buf_done_status) ops->wr32(ops->ctx, region, CSID780_BUF_DONE_IRQ_CLEAR, ev->buf_done_status);

    uint32_t any_rdi = 0U;
    for (uint8_t k = 0U; k < 4U; k++) {
        const uint32_t st = ops->rd32(ops->ctx, region, CSID780_RDI_IRQ_STATUS(k));
        if (st) ops->wr32(ops->ctx, region, CSID780_RDI_IRQ_CLEAR(k), st);
        if (k == rdi) ev->rdi_status = st;
        any_rdi |= st;
    }

    if ((ev->top_status | ev->rx_status | ev->buf_done_status | any_rdi) == 0U) {
        return 0;
    }

    ops->wr32(ops->ctx, region, CSID780_IRQ_CMD, CSID780_IRQ_CMD_CLEAR);
    ev->handled    = 1;
    ev->reset_done = (ev->top_status & CSID780_TOP_IRQ_RESET_DONE) ? 1 : 0;
    ev->rup_done   = (ev->rdi_status & CSID780_RDI_IRQ_RUP_DONE) ? 1 : 0;
    if (ev->rup_done) {
        /* camss-csid-680.c::csid_rup_complete clears CSID_REG_UPDATE_CMD for next frame RUP edge */
        ops->wr32(ops->ctx, region, CSID780_RUP_AUP_CMD, 0U);
    }
    ev->buf_done   = (ev->buf_done_status & CSID780_LITE_BUF_DONE_RDI(rdi)) ? 1 : 0;
    return 1;
}
