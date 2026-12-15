/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2020-2021 Damien P. George
 * Copyright (c) 2021 Robert Hammelrath
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

#include "py/runtime.h"
#include "py/mphal.h"
#include "py/mperrno.h"
#include "extmod/modmachine.h"
#include CLOCK_CONFIG_H

#include "fsl_cache.h"
#include "fsl_dmamux.h"
#include "fsl_iomuxc.h"
#include "fsl_lpspi.h"
#include "fsl_lpspi_edma.h"
#if MICROPY_PY_MACHINE_SPI_NONBLOCKING && defined(DMA_REQ_SRC_RX) && defined(DMA_REQ_SRC_TX)
#include "dma_manager.h"
#define MIMXRT_SPI_NONBLOCKING (1)
#if MICROPY_PY_SELECT_EVENT_SOURCE
#include "shared/runtime/softtimer.h"
#endif
#endif

#define DEFAULT_SPI_ID          (0)
#define DEFAULT_SPI_BAUDRATE    (1000000)
#define DEFAULT_SPI_POLARITY    (0)
#define DEFAULT_SPI_PHASE       (0)
#define DEFAULT_SPI_BITS        (8)
#define DEFAULT_SPI_FIRSTBIT    (kLPSPI_MsbFirst)
#define DEFAULT_SPI_DRIVE       (6)

#define CLOCK_DIVIDER           (1)

#if defined(MIMXRT117x_SERIES)
#define LPSPI_DMAMUX            DMAMUX0
#else
#define LPSPI_DMAMUX            DMAMUX
#endif

#define MICROPY_HW_SPI_NUM MP_ARRAY_SIZE(spi_index_table)

#define SCK (iomux_table[index])
#define CS0 (iomux_table[index + 1])
#define SDO (iomux_table[index + 2])
#define SDI (iomux_table[index + 3])
#define CS1 (iomux_table[index + 4])

typedef struct _machine_spi_obj_t {
    mp_obj_base_t base;
    uint8_t spi_id;
    uint8_t mode;
    uint8_t spi_hw_id;
    bool transfer_busy;
    LPSPI_Type *spi_inst;
    lpspi_master_config_t *master_config;
} machine_spi_obj_t;

typedef struct _iomux_table_t {
    uint32_t muxRegister;
    uint32_t muxMode;
    uint32_t inputRegister;
    uint32_t inputDaisy;
    uint32_t configRegister;
} iomux_table_t;

static const uint8_t spi_index_table[] = MICROPY_HW_SPI_INDEX;
static LPSPI_Type *spi_base_ptr_table[] = LPSPI_BASE_PTRS;
static const iomux_table_t iomux_table[] = {
    IOMUX_TABLE_SPI
};

#if MIMXRT_SPI_NONBLOCKING
#define SPI_DMA_CACHE_LINE (32)
#define SPI_DMA_EDGE_SIZE (64)

typedef struct {
    mp_machine_spi_nb_t nb;
    mp_machine_spi_nb_xfer_t xfer;
    edma_handle_t tx_dma, rx_dma;
    lpspi_master_edma_handle_t lpspi_dma;
    LPSPI_Type *base;
    size_t offset, tx_offset, chunk, head, tail;
    uint32_t baudrate, gap_ns, saved_tcr;
    unsigned bits;
    int tx_channel, rx_channel;
    bool claimed, legacy_active, bounce_all, rx_done, tx_done, peripheral_done;
    bool segment_rx_done, segment_tx_done;
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    soft_timer_entry_t deadline_timer;
    #endif
} spi_dma_state_t;

typedef struct {
    edma_tcd_t last_tcd;
    uint32_t command;
    uint8_t padding[SPI_DMA_CACHE_LINE - sizeof(uint32_t)];
    uint8_t head[SPI_DMA_EDGE_SIZE];
    uint8_t tail[SPI_DMA_EDGE_SIZE];
    uint32_t discard[SPI_DMA_CACHE_LINE / sizeof(uint32_t)];
} spi_dma_memory_t;

static spi_dma_state_t spi_dma_state[MICROPY_HW_MAX_SPI];
AT_NONCACHEABLE_SECTION_ALIGN(static spi_dma_memory_t spi_dma_memory[MICROPY_HW_MAX_SPI], SPI_DMA_CACHE_LINE);
static const dma_request_source_t spi_dma_rx_sources[] = DMA_REQ_SRC_RX;
static const dma_request_source_t spi_dma_tx_sources[] = DMA_REQ_SRC_TX;
static const IRQn_Type spi_dma_irqs[] = LPSPI_IRQS;

#if MICROPY_PY_SELECT_EVENT_SOURCE
// Readiness changes made here rather than in mp_machine_spi_nb_hardware_done(): DMA
// channels and the legacy flag gate POLL for every bus, and POLL reports a transfer past
// its deadline as ready.
static void machine_spi_nb_signal_all(void) {
    for (size_t i = 0; i < MP_ARRAY_SIZE(spi_dma_state); ++i) {
        MP_MACHINE_NB_EVENT_SIGNAL(&spi_dma_state[i].nb);
    }
}

static void machine_spi_nb_deadline(soft_timer_entry_t *entry) {
    spi_dma_state_t *state = (spi_dma_state_t *)((uint8_t *)entry - offsetof(spi_dma_state_t, deadline_timer));
    MP_MACHINE_NB_EVENT_SIGNAL(&state->nb);
}
#endif
#endif

bool lpspi_set_iomux(int8_t spi, uint8_t drive, int8_t cs) {
    int index = (spi - 1) * 5;

    if (SCK.muxRegister != 0) {
        IOMUXC_SetPinMux(SCK.muxRegister, SCK.muxMode, SCK.inputRegister, SCK.inputDaisy, SCK.configRegister, 0U);
        IOMUXC_SetPinConfig(SCK.muxRegister, SCK.muxMode, SCK.inputRegister, SCK.inputDaisy, SCK.configRegister,
            pin_generate_config(PIN_PULL_UP_100K, PIN_MODE_OUT, drive, SCK.configRegister));

        if (cs == 0 && CS0.muxRegister != 0) {
            IOMUXC_SetPinMux(CS0.muxRegister, CS0.muxMode, CS0.inputRegister, CS0.inputDaisy, CS0.configRegister, 0U);
            IOMUXC_SetPinConfig(CS0.muxRegister, CS0.muxMode, CS0.inputRegister, CS0.inputDaisy, CS0.configRegister,
                pin_generate_config(PIN_PULL_UP_100K, PIN_MODE_OUT, drive, CS0.configRegister));
        } else if (cs == 1 && CS1.muxRegister != 0) {
            IOMUXC_SetPinMux(CS1.muxRegister, CS1.muxMode, CS1.inputRegister, CS1.inputDaisy, CS1.configRegister, 0U);
            IOMUXC_SetPinConfig(CS1.muxRegister, CS1.muxMode, CS1.inputRegister, CS1.inputDaisy, CS1.configRegister,
                pin_generate_config(PIN_PULL_UP_100K, PIN_MODE_OUT, drive, CS1.configRegister));
        } else if (cs != -1) {
            mp_raise_ValueError(MP_ERROR_TEXT("The chosen CS is not available"));
        }

        IOMUXC_SetPinMux(SDO.muxRegister, SDO.muxMode, SDO.inputRegister, SDO.inputDaisy, SDO.configRegister, 0U);
        IOMUXC_SetPinConfig(SDO.muxRegister, SDO.muxMode, SDO.inputRegister, SDO.inputDaisy, SDO.configRegister,
            pin_generate_config(PIN_PULL_UP_100K, PIN_MODE_OUT, drive, SDO.configRegister));

        IOMUXC_SetPinMux(SDI.muxRegister, SDI.muxMode, SDI.inputRegister, SDI.inputDaisy, SDI.configRegister, 0U);
        IOMUXC_SetPinConfig(SDI.muxRegister, SDI.muxMode, SDI.inputRegister, SDI.inputDaisy, SDI.configRegister,
            pin_generate_config(PIN_PULL_UP_100K, PIN_MODE_IN, drive, SDI.configRegister));

        return true;
    } else {
        return false;
    }
}

#if MIMXRT_SPI_NONBLOCKING
static spi_dma_state_t *machine_spi_dma_state(mp_obj_base_t *obj) {
    return &spi_dma_state[((machine_spi_obj_t *)obj)->spi_hw_id];
}

static mp_machine_spi_nb_t *machine_spi_nb_get(mp_obj_base_t *obj) {
    return &machine_spi_dma_state(obj)->nb;
}

static size_t machine_spi_nb_index(mp_obj_base_t *obj) {
    return ((machine_spi_obj_t *)obj)->spi_hw_id;
}

static bool machine_spi_nb_in_irq(mp_obj_base_t *obj) {
    (void)obj;
    return __get_IPSR() != 0;
}

static bool machine_spi_nb_irqs_disabled(mp_obj_base_t *obj) {
    (void)obj;
    return __get_PRIMASK() || __get_BASEPRI() || __get_FAULTMASK();
}

static int machine_spi_nb_validate(mp_obj_base_t *obj, const mp_machine_spi_nb_xfer_t *xfer) {
    machine_spi_obj_t *self = (machine_spi_obj_t *)obj;
    unsigned bits = machine_spi_dma_state(obj)->bits;
    if (bits != 8 && bits != 16 && bits != 32) {
        return MP_EOPNOTSUPP;
    }
    if (xfer->len % (bits / 8) || xfer->len > INT32_MAX) {
        return MP_EINVAL;
    }
    if (self->spi_hw_id >= MP_ARRAY_SIZE(spi_dma_rx_sources)
        || self->spi_hw_id >= MP_ARRAY_SIZE(spi_dma_tx_sources)) {
        return MP_EOPNOTSUPP;
    }
    return machine_spi_dma_state(obj)->legacy_active ? MP_EAGAIN : 0;
}

static void machine_spi_nb_prepare(mp_obj_base_t *obj, const mp_machine_spi_nb_xfer_t *xfer) {
    machine_spi_obj_t *self = (machine_spi_obj_t *)obj;
    spi_dma_state_t *state = machine_spi_dma_state(obj);
    state->xfer = *xfer;
    state->base = self->spi_inst;
    state->saved_tcr = state->base->TCR;
    state->offset = state->tx_offset = state->head = state->tail = 0;
    state->bounce_all = false;
    if (xfer->src != NULL) {
        MP_HAL_CLEAN_DCACHE(xfer->src, xfer->len);
    }
    if (xfer->dst != NULL) {
        size_t frame = state->bits / 8;
        state->head = (-(uintptr_t)xfer->dst) & (SPI_DMA_CACHE_LINE - 1);
        if (state->head % frame) {
            state->bounce_all = true;
            state->head = 0;
        } else if (state->head >= xfer->len) {
            state->head = xfer->len;
        } else {
            state->tail = (xfer->len - state->head) & (SPI_DMA_CACHE_LINE - 1);
            size_t middle = xfer->len - state->head - state->tail;
            if (middle) {
                MP_HAL_CLEANINVALIDATE_DCACHE((xfer->dst + state->head), middle);
            }
        }
    }
}

static int machine_spi_nb_claim(mp_obj_base_t *obj, const mp_machine_spi_nb_xfer_t *xfer) {
    (void)xfer;
    spi_dma_state_t *state = machine_spi_dma_state(obj);
    if (state->legacy_active) {
        return MP_EAGAIN;
    }
    dma_init();
    int tx = allocate_dma_channel();
    if (tx < 0) {
        return MP_EAGAIN;
    }
    int rx = allocate_dma_channel();
    if (rx < 0) {
        free_dma_channel(tx);
        return MP_EAGAIN;
    }
    state->tx_channel = tx;
    state->rx_channel = rx;
    DMAMUX_Init(LPSPI_DMAMUX);
    DMAMUX_DisableChannel(LPSPI_DMAMUX, tx);
    DMAMUX_DisableChannel(LPSPI_DMAMUX, rx);
    EDMA_DisableChannelRequest(DMA0, tx);
    EDMA_DisableChannelRequest(DMA0, rx);
    DMA0->CINT = tx;
    DMA0->CINT = rx;
    DMA0->CERR = tx;
    DMA0->CERR = rx;
    DMAMUX_SetSource(LPSPI_DMAMUX, tx, spi_dma_tx_sources[machine_spi_nb_index(obj)]);
    DMAMUX_SetSource(LPSPI_DMAMUX, rx, spi_dma_rx_sources[machine_spi_nb_index(obj)]);
    DMAMUX_EnableChannel(LPSPI_DMAMUX, tx);
    DMAMUX_EnableChannel(LPSPI_DMAMUX, rx);
    EDMA_CreateHandle(&state->tx_dma, DMA0, tx);
    EDMA_CreateHandle(&state->rx_dma, DMA0, rx);
    LPSPI_MasterTransferCreateHandleEDMA(state->base, &state->lpspi_dma, NULL, NULL, &state->rx_dma, &state->tx_dma);
    state->claimed = true;
    return 0;
}

static void machine_spi_dma_segment(spi_dma_state_t *state) {
    size_t index = state - spi_dma_state;
    spi_dma_memory_t *memory = &spi_dma_memory[index];
    const mp_machine_spi_nb_xfer_t *xfer = &state->xfer;
    size_t offset = state->offset;
    size_t end = xfer->len;
    uint8_t *dst = xfer->dst == NULL ? (uint8_t *)memory->discard : xfer->dst + offset;
    if (state->bounce_all) {
        end = MIN(end, offset + SPI_DMA_EDGE_SIZE);
        dst = memory->head;
    } else if (offset < state->head) {
        end = state->head;
        dst = memory->head;
    } else if (offset < xfer->len - state->tail) {
        end = xfer->len - state->tail;
    } else if (state->tail) {
        dst = memory->tail;
    }
    state->chunk = MIN(end - offset, (size_t)32736);
    uint32_t bytes = state->lpspi_dma.bytesEachWrite;
    uint32_t addr_offset = bytes == 1 ? 3 : bytes == 2 ? 2 : 0;
    edma_transfer_config_t rx = {0};
    rx.srcAddr = LPSPI_GetRxRegisterAddress(state->base) + addr_offset;
    rx.destAddr = (uint32_t)dst;
    rx.srcTransferSize = bytes == 1 ? kEDMA_TransferSize1Bytes : bytes == 2 ? kEDMA_TransferSize2Bytes : kEDMA_TransferSize4Bytes;
    rx.destTransferSize = kEDMA_TransferSize1Bytes;
    rx.destOffset = xfer->dst == NULL ? 0 : 1;
    rx.minorLoopBytes = bytes;
    rx.majorLoopCounts = state->chunk / bytes;
    state->segment_rx_done = false;
    state->segment_tx_done = false;
    EDMA_ClearChannelStatusFlags(DMA0, state->rx_channel, kEDMA_DoneFlag);
    EDMA_ResetChannel(DMA0, state->rx_channel);
    EDMA_SetTransferConfig(DMA0, state->rx_channel, &rx, NULL);
    EDMA_EnableChannelInterrupts(DMA0, state->rx_channel, kEDMA_MajorInterruptEnable);
    EDMA_StartTransfer(&state->rx_dma);

    // Keep one frame queued so continuous PCS can complete the last RX frame.
    size_t tx_len = MIN(xfer->len - state->tx_offset,
        state->chunk + (state->tx_offset == 0 ? bytes : 0));
    if (tx_len) {
        edma_transfer_config_t tx = {0};
        tx.srcAddr = (uint32_t)(xfer->src + state->tx_offset);
        tx.destAddr = LPSPI_GetTxRegisterAddress(state->base) + addr_offset;
        tx.srcTransferSize = kEDMA_TransferSize1Bytes;
        tx.destTransferSize = rx.srcTransferSize;
        tx.srcOffset = 1;
        tx.minorLoopBytes = bytes;
        tx.majorLoopCounts = tx_len / bytes;
        state->tx_offset += tx_len;
        EDMA_ClearChannelStatusFlags(DMA0, state->tx_channel, kEDMA_DoneFlag);
        EDMA_ResetChannel(DMA0, state->tx_channel);
        bool last = state->tx_offset == xfer->len;
        EDMA_SetTransferConfig(DMA0, state->tx_channel, &tx, last ? &memory->last_tcd : NULL);
        if (!last) {
            EDMA_EnableChannelInterrupts(DMA0, state->tx_channel, kEDMA_MajorInterruptEnable);
        }
        EDMA_StartTransfer(&state->tx_dma);
        LPSPI_EnableDMA(state->base, kLPSPI_TxDmaEnable);
    } else {
        state->segment_tx_done = true;
    }
    LPSPI_EnableDMA(state->base, kLPSPI_RxDmaEnable);
}

static void machine_spi_dma_callback(edma_handle_t *handle, void *user_data, bool done, uint32_t tcds) {
    (void)handle;
    (void)tcds;
    spi_dma_state_t *state = user_data;
    mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
    LPSPI_DisableDMA(state->base, kLPSPI_RxDmaEnable);
    if (!done) {
        MICROPY_END_ATOMIC_SECTION(irq_state);
        mp_machine_spi_nb_hardware_done(&state->nb, MP_EIO);
        return;
    }
    size_t offset = state->offset;
    spi_dma_memory_t *memory = &spi_dma_memory[state - spi_dma_state];
    if (state->xfer.dst != NULL && state->bounce_all) {
        memcpy(state->xfer.dst + offset, memory->head, state->chunk);
    }
    state->offset += state->chunk;
    if (state->offset == state->xfer.len) {
        state->segment_rx_done = true;
        state->rx_done = true;
        if (state->tx_done && state->peripheral_done) {
            mp_machine_spi_nb_hardware_done(&state->nb, 0);
        }
    } else {
        state->segment_rx_done = true;
        if (state->segment_tx_done) {
            machine_spi_dma_segment(state);
        }
    }
    MICROPY_END_ATOMIC_SECTION(irq_state);
}

static void machine_spi_dma_tx_callback(edma_handle_t *handle, void *user_data, bool done, uint32_t tcds) {
    (void)handle;
    (void)tcds;
    spi_dma_state_t *state = user_data;
    mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (!done) {
        mp_machine_spi_nb_hardware_done(&state->nb, MP_EIO);
    } else {
        LPSPI_DisableDMA(state->base, kLPSPI_TxDmaEnable);
        state->segment_tx_done = true;
        if (state->tx_offset == state->xfer.len) {
            state->tx_done = true;
            LPSPI_EnableInterrupts(state->base, kLPSPI_TransferCompleteInterruptEnable);
        }
        if (state->segment_rx_done && state->offset < state->xfer.len) {
            machine_spi_dma_segment(state);
        }
    }
    MICROPY_END_ATOMIC_SECTION(irq_state);
}

static void machine_spi_lpspi_irq(unsigned index) {
    spi_dma_state_t *state = &spi_dma_state[index];
    if (LPSPI_GetStatusFlags(state->base) & kLPSPI_TransferCompleteFlag) {
        mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
        LPSPI_DisableInterrupts(state->base, kLPSPI_TransferCompleteInterruptEnable);
        LPSPI_ClearStatusFlags(state->base, kLPSPI_TransferCompleteFlag);
        state->peripheral_done = true;
        if (state->rx_done && state->tx_done) {
            mp_machine_spi_nb_hardware_done(&state->nb, 0);
        }
        MICROPY_END_ATOMIC_SECTION(irq_state);
    }
}

#define SPI_DMA_IRQ_HANDLER(n) \
    void LPSPI##n##_DriverIRQHandler(void); \
    void LPSPI##n##_IRQHandler(void) { \
        if (spi_dma_state[n].claimed) { \
            machine_spi_lpspi_irq(n); \
        } else { \
            LPSPI##n##_DriverIRQHandler(); \
        } \
    }

#if defined(LPSPI1)
SPI_DMA_IRQ_HANDLER(1)
#endif
#if defined(LPSPI2)
SPI_DMA_IRQ_HANDLER(2)
#endif
#if defined(LPSPI3)
SPI_DMA_IRQ_HANDLER(3)
#endif
#if defined(LPSPI4)
SPI_DMA_IRQ_HANDLER(4)
#endif
#if defined(LPSPI5)
SPI_DMA_IRQ_HANDLER(5)
#endif
#if defined(LPSPI6)
SPI_DMA_IRQ_HANDLER(6)
#endif

static int machine_spi_nb_cleanup(mp_obj_base_t *obj, bool aborting) {
    spi_dma_state_t *state = machine_spi_dma_state(obj);
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    soft_timer_remove(&state->deadline_timer);
    #endif
    if (!state->claimed) {
        return 0;
    }
    mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
    size_t index = state - spi_dma_state;
    LPSPI_DisableInterrupts(state->base, kLPSPI_TransferCompleteInterruptEnable);
    NVIC_DisableIRQ(spi_dma_irqs[index]);
    NVIC_ClearPendingIRQ(spi_dma_irqs[index]);
    LPSPI_DisableDMA(state->base, kLPSPI_RxDmaEnable | kLPSPI_TxDmaEnable);
    EDMA_StopTransfer(&state->rx_dma);
    EDMA_StopTransfer(&state->tx_dma);
    unsigned spins = 1000000;
    while (((DMA0->TCD[state->rx_channel].CSR | DMA0->TCD[state->tx_channel].CSR) & DMA_CSR_ACTIVE_MASK) && --spins) {
    }
    if (!spins) {
        MICROPY_END_ATOMIC_SECTION(irq_state);
        return MP_EIO;
    }
    EDMA_AbortTransfer(&state->rx_dma);
    EDMA_AbortTransfer(&state->tx_dma);
    DMA0->CINT = state->rx_channel;
    DMA0->CINT = state->tx_channel;
    DMA0->CERR = state->rx_channel;
    DMA0->CERR = state->tx_channel;
    DMAMUX_DisableChannel(LPSPI_DMAMUX, state->rx_channel);
    DMAMUX_DisableChannel(LPSPI_DMAMUX, state->tx_channel);
    LPSPI_Enable(state->base, false);
    if (aborting) {
        LPSPI_FlushFifo(state->base, true, true);
    }
    state->base->TCR = state->saved_tcr & ~(LPSPI_TCR_BYSW_MASK | LPSPI_TCR_CONT_MASK | LPSPI_TCR_CONTC_MASK);
    LPSPI_Enable(state->base, true);
    free_dma_channel(state->rx_channel);
    free_dma_channel(state->tx_channel);
    state->claimed = false;
    MICROPY_END_ATOMIC_SECTION(irq_state);
    if (state->xfer.dst != NULL && !state->bounce_all) {
        size_t middle = state->xfer.len - state->head - state->tail;
        if (middle) {
            SCB_InvalidateDCache_by_Addr((uint32_t *)(state->xfer.dst + state->head), middle);
        }
        if (!aborting) {
            spi_dma_memory_t *memory = &spi_dma_memory[state - spi_dma_state];
            memcpy(state->xfer.dst, memory->head, state->head);
            memcpy(state->xfer.dst + state->xfer.len - state->tail, memory->tail, state->tail);
        }
    }
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    machine_spi_nb_signal_all();
    #endif
    return 0;
}

static int machine_spi_nb_abort(mp_obj_base_t *obj) {
    return machine_spi_nb_cleanup(obj, true);
}

static int machine_spi_nb_finish(mp_obj_base_t *obj) {
    return machine_spi_nb_cleanup(obj, machine_spi_dma_state(obj)->nb.hw_error != 0);
}

static int machine_spi_nb_start(mp_obj_base_t *obj, const mp_machine_spi_nb_xfer_t *xfer) {
    machine_spi_obj_t *self = (machine_spi_obj_t *)obj;
    spi_dma_state_t *state = machine_spi_dma_state(obj);
    spi_dma_memory_t *memory = &spi_dma_memory[self->spi_hw_id];
    uint32_t baud = state->baudrate;
    uint64_t wire_ms = baud ? ((uint64_t)xfer->len * 8000 + baud - 1) / baud : UINT32_MAX;
    wire_ms += ((uint64_t)(xfer->len / (state->bits / 8)) * state->gap_ns + 999999) / 1000000;
    // Keep the deadline timer delay (wire_ms * 2 + 102) within soft_timer_ticks_diff's range.
    if (!baud || wire_ms > (INT32_MAX - 102) / 2) {
        if (machine_spi_nb_cleanup(obj, true)) {
            state->nb.state = NB_FAULT;
            return MP_EIO;
        }
        return MP_EINVAL;
    }
    state->nb.deadline_ms = mp_hal_ticks_ms() + wire_ms * 2 + 100;
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    // The soft timer counts SysTick ms, which is not in phase with ticks_ms.
    soft_timer_static_init(&state->deadline_timer, SOFT_TIMER_MODE_ONE_SHOT, 0, machine_spi_nb_deadline);
    soft_timer_insert(&state->deadline_timer, wire_ms * 2 + 100 + 2);
    #endif
    mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (state->nb.abort_requested) {
        MICROPY_END_ATOMIC_SECTION(irq_state);
        if (machine_spi_nb_cleanup(obj, true)) {
            state->nb.state = NB_FAULT;
            return MP_EIO;
        }
        return MP_ECANCELED;
    }
    uint32_t flags = (self->master_config->whichPcs << LPSPI_MASTER_PCS_SHIFT)
        | kLPSPI_MasterPcsContinuous | kLPSPI_MasterByteSwap;
    status_t status = LPSPI_MasterTransferPrepareEDMALite(state->base, &state->lpspi_dma, flags);
    if (status != kStatus_Success) {
        MICROPY_END_ATOMIC_SECTION(irq_state);
        if (machine_spi_nb_cleanup(obj, true)) {
            state->nb.state = NB_FAULT;
        }
        return MP_EIO;
    }
    uint32_t transfer_tcr = (state->saved_tcr & ~(LPSPI_TCR_RXMSK_MASK | LPSPI_TCR_TXMSK_MASK
        | LPSPI_TCR_PCS_MASK | LPSPI_TCR_BYSW_MASK | LPSPI_TCR_CONT_MASK | LPSPI_TCR_CONTC_MASK))
        | LPSPI_TCR_PCS(self->master_config->whichPcs) | LPSPI_TCR_BYSW_MASK | LPSPI_TCR_CONT_MASK;
    state->base->TCR = transfer_tcr;
    memory->command = transfer_tcr & ~(LPSPI_TCR_CONT_MASK | LPSPI_TCR_CONTC_MASK);
    edma_transfer_config_t command = {0};
    command.srcAddr = (uint32_t)&memory->command;
    command.destAddr = (uint32_t)&state->base->TCR;
    command.srcTransferSize = kEDMA_TransferSize4Bytes;
    command.destTransferSize = kEDMA_TransferSize4Bytes;
    command.minorLoopBytes = 4;
    command.majorLoopCounts = 1;
    EDMA_TcdReset(&memory->last_tcd);
    EDMA_TcdSetTransferConfig(&memory->last_tcd, &command, NULL);
    EDMA_TcdEnableInterrupts(&memory->last_tcd, kEDMA_MajorInterruptEnable);
    EDMA_SetCallback(&state->rx_dma, machine_spi_dma_callback, state);
    EDMA_SetCallback(&state->tx_dma, machine_spi_dma_tx_callback, state);
    state->rx_done = state->tx_done = state->peripheral_done = false;
    NVIC_ClearPendingIRQ(spi_dma_irqs[self->spi_hw_id]);
    NVIC_EnableIRQ(spi_dma_irqs[self->spi_hw_id]);
    state->nb.state = NB_ACTIVE;
    machine_spi_dma_segment(state);
    MICROPY_END_ATOMIC_SECTION(irq_state);
    return 0;
}

static int machine_spi_nb_poll(mp_obj_base_t *obj) {
    return machine_spi_dma_state(obj)->legacy_active || dma_available_channels() < 2 ? MP_EAGAIN : 0;
}

static int machine_spi_nb_quiesce(mp_obj_base_t *obj, uint32_t timeout_ms) {
    spi_dma_state_t *state = machine_spi_dma_state(obj);
    uint32_t start = mp_hal_ticks_ms();
    for (;;) {
        mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
        uint8_t status = state->nb.state;
        bool starting = state->nb.starter != NULL;
        uint32_t deadline = state->nb.deadline_ms;
        MICROPY_END_ATOMIC_SECTION(irq_state);
        if (status == NB_IDLE && !starting) {
            return 0;
        }
        if (status == NB_FAULT) {
            return MP_EIO;
        }
        if (machine_spi_nb_in_irq(obj) || machine_spi_nb_irqs_disabled(obj)) {
            return MP_EBUSY;
        }
        int error = mp_machine_spi_nb_service(obj);
        if (error && error != MP_EAGAIN) {
            return error;
        }
        uint32_t now = mp_hal_ticks_ms();
        if ((starting || status == NB_STARTING || status == NB_REAPING) && now - start >= 1000) {
            return MP_ETIMEDOUT;
        }
        if (status == NB_ACTIVE && (int32_t)(now - (deadline + MIN(timeout_ms, (uint32_t)INT32_MAX / 2))) >= 0) {
            return MP_ETIMEDOUT;
        }
        mp_event_wait_ms(1);
    }
}

static int machine_spi_legacy_enter(mp_obj_base_t *obj) {
    spi_dma_state_t *state = machine_spi_dma_state(obj);
    uint32_t start = mp_hal_ticks_ms();
    for (;;) {
        int error = machine_spi_nb_quiesce(obj, 1000);
        if (error) {
            return error;
        }
        mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
        if (!state->legacy_active && state->nb.state == NB_IDLE && state->nb.starter == NULL) {
            state->legacy_active = true;
            state->nb.external_busy = true;
            MICROPY_END_ATOMIC_SECTION(irq_state);
            return 0;
        }
        MICROPY_END_ATOMIC_SECTION(irq_state);
        if (machine_spi_nb_in_irq(obj) || machine_spi_nb_irqs_disabled(obj)) {
            return MP_EBUSY;
        }
        if (mp_hal_ticks_ms() - start >= 1000) {
            return MP_ETIMEDOUT;
        }
        mp_event_wait_ms(1);
    }
}

static void machine_spi_legacy_leave(mp_obj_base_t *obj) {
    spi_dma_state_t *state = machine_spi_dma_state(obj);
    mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
    state->legacy_active = false;
    state->nb.external_busy = false;
    MICROPY_END_ATOMIC_SECTION(irq_state);
    MP_MACHINE_NB_EVENT_SIGNAL(&state->nb);
}

void machine_spi_deinit_all(void) {
    mp_machine_spi_nb_set_shutdown(true);
    for (size_t i = 0; i < MP_ARRAY_SIZE(spi_index_table); ++i) {
        unsigned id = spi_index_table[i];
        if (id == 0) {
            continue;
        }
        machine_spi_obj_t self = {
            .base = {&machine_spi_type},
            .spi_hw_id = id,
            .spi_inst = spi_base_ptr_table[id],
        };
        if (mp_machine_spi_nb_reset(&self.base)) {
            NVIC_SystemReset();
        }
        spi_dma_state[id].legacy_active = false;
    }
}
#endif

static void machine_spi_print(const mp_print_t *print, mp_obj_t self_in, mp_print_kind_t kind) {
    static const char *firstbit_str[] = {"MSB", "LSB"};
    machine_spi_obj_t *self = MP_OBJ_TO_PTR(self_in);
    mp_printf(print, "SPI(%u, baudrate=%u, polarity=%u, phase=%u, bits=%u, firstbit=%s, gap_ns=%d)",
        self->spi_id, self->master_config->baudRate, self->master_config->cpol,
        self->master_config->cpha, self->master_config->bitsPerFrame,
        firstbit_str[self->master_config->direction], self->master_config->betweenTransferDelayInNanoSec);
}

mp_obj_t machine_spi_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *all_args) {
    enum { ARG_id, ARG_baudrate, ARG_polarity, ARG_phase, ARG_bits, ARG_firstbit, ARG_gap_ns, ARG_drive, ARG_cs };
    static const mp_arg_t allowed_args[] = {
        { MP_QSTR_id,       MP_ARG_INT, {.u_int = DEFAULT_SPI_ID} },
        { MP_QSTR_baudrate, MP_ARG_INT, {.u_int = DEFAULT_SPI_BAUDRATE} },
        { MP_QSTR_polarity, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = DEFAULT_SPI_POLARITY} },
        { MP_QSTR_phase,    MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = DEFAULT_SPI_PHASE} },
        { MP_QSTR_bits,     MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = DEFAULT_SPI_BITS} },
        { MP_QSTR_firstbit, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = DEFAULT_SPI_FIRSTBIT} },
        { MP_QSTR_gap_ns,   MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_drive,    MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = DEFAULT_SPI_DRIVE} },
        { MP_QSTR_cs,       MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
    };

    // Parse the arguments.
    mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
    mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

    // Get the SPI bus id.
    int spi_id = args[ARG_id].u_int;
    if (spi_id < 0 || spi_id >= MP_ARRAY_SIZE(spi_index_table) || spi_index_table[spi_id] == 0) {
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("SPI(%d) doesn't exist"), spi_id);
    }

    // Get peripheral object.
    uint8_t spi_hw_id = spi_index_table[spi_id];  // the hw spi number 1..n
    machine_spi_obj_t *self = mp_obj_malloc(machine_spi_obj_t, &machine_spi_type);
    self->spi_id = spi_id;
    self->spi_inst = spi_base_ptr_table[spi_hw_id];
    self->spi_hw_id = spi_hw_id;

    uint8_t drive = args[ARG_drive].u_int;
    if (drive < 1 || drive > 7) {
        drive = DEFAULT_SPI_DRIVE;
    }


    self->master_config = m_new_obj(lpspi_master_config_t);
    LPSPI_MasterGetDefaultConfig(self->master_config);
    // Initialise the SPI peripheral.
    self->master_config->baudRate = args[ARG_baudrate].u_int;
    self->master_config->betweenTransferDelayInNanoSec = 1000000000 / self->master_config->baudRate * 2;
    self->master_config->cpol = args[ARG_polarity].u_int;
    self->master_config->cpha = args[ARG_phase].u_int;
    self->master_config->bitsPerFrame = args[ARG_bits].u_int;
    self->master_config->direction = args[ARG_firstbit].u_int;
    if (args[ARG_gap_ns].u_int != -1) {
        self->master_config->betweenTransferDelayInNanoSec = args[ARG_gap_ns].u_int;
    }
    self->master_config->lastSckToPcsDelayInNanoSec = self->master_config->betweenTransferDelayInNanoSec;
    self->master_config->pcsToSckDelayInNanoSec = self->master_config->betweenTransferDelayInNanoSec;
    int8_t cs = args[ARG_cs].u_int;
    // In the SPI master_config for automatic CS the value cs=0 is set already,
    // so only cs=1 has to be addressed here. The case cs == -1 for manual CS is handled
    // in the function spi_set_iomux() and the value in the master_config can stay at 0.
    if (cs == 1) {
        self->master_config->whichPcs = cs;
    }
    #if MIMXRT_SPI_NONBLOCKING
    int index = (spi_hw_id - 1) * 5;
    if (SCK.muxRegister != 0 && cs != -1
        && !((cs == 0 && CS0.muxRegister != 0) || (cs == 1 && CS1.muxRegister != 0))) {
        mp_raise_ValueError(MP_ERROR_TEXT("The chosen CS is not available"));
    }
    int error = mp_machine_spi_nb_reconfigure(&self->base);
    if (!error) {
        error = machine_spi_legacy_enter(&self->base);
    }
    if (error) {
        mp_raise_OSError(error);
    }
    #endif
    LPSPI_Reset(self->spi_inst);
    LPSPI_Enable(self->spi_inst, false);  // Disable first before new settings are applies
    LPSPI_MasterInit(self->spi_inst, self->master_config, BOARD_BOOTCLOCKRUN_LPSPI_CLK_ROOT);
    lpspi_set_iomux(spi_index_table[spi_id], drive, cs);
    #if MIMXRT_SPI_NONBLOCKING
    spi_dma_state[spi_hw_id].bits = self->master_config->bitsPerFrame;
    spi_dma_state[spi_hw_id].baudrate = self->master_config->baudRate;
    spi_dma_state[spi_hw_id].gap_ns = self->master_config->betweenTransferDelayInNanoSec;
    machine_spi_legacy_leave(&self->base);
    #endif

    return MP_OBJ_FROM_PTR(self);
}

static void machine_spi_init(mp_obj_base_t *self_in, size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args) {
    enum { ARG_baudrate, ARG_polarity, ARG_phase, ARG_bits, ARG_firstbit, ARG_gap_ns };
    static const mp_arg_t allowed_args[] = {
        { MP_QSTR_baudrate, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_polarity, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_phase,    MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_bits,     MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_firstbit, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_gap_ns,   MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
    };

    // Parse the arguments.
    machine_spi_obj_t *self = (machine_spi_obj_t *)self_in;
    mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
    mp_arg_parse_all(n_args, pos_args, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);
    #if MIMXRT_SPI_NONBLOCKING
    int error = machine_spi_legacy_enter(self_in);
    if (error) {
        mp_raise_OSError(error);
    }
    #endif

    // Reconfigure the baudrate if requested.
    if (args[ARG_baudrate].u_int != -1) {
        self->master_config->baudRate = args[ARG_baudrate].u_int;
        self->master_config->betweenTransferDelayInNanoSec = 1000000000 / self->master_config->baudRate * 2;
    }
    // Reconfigure the format if requested.
    if (args[ARG_polarity].u_int != -1) {
        self->master_config->cpol = args[ARG_polarity].u_int;
    }
    if (args[ARG_phase].u_int != -1) {
        self->master_config->cpha = args[ARG_phase].u_int;
    }
    if (args[ARG_bits].u_int != -1) {
        self->master_config->bitsPerFrame = args[ARG_bits].u_int;
    }
    if (args[ARG_firstbit].u_int != -1) {
        self->master_config->direction = args[ARG_firstbit].u_int;
    }
    if (args[ARG_gap_ns].u_int != -1) {
        self->master_config->betweenTransferDelayInNanoSec = args[ARG_gap_ns].u_int;
    }
    self->master_config->lastSckToPcsDelayInNanoSec = self->master_config->betweenTransferDelayInNanoSec;
    self->master_config->pcsToSckDelayInNanoSec = self->master_config->betweenTransferDelayInNanoSec;
    LPSPI_Enable(self->spi_inst, false);  // Disable first before new settings are applies
    LPSPI_MasterInit(self->spi_inst, self->master_config, BOARD_BOOTCLOCKRUN_LPSPI_CLK_ROOT);
    #if MIMXRT_SPI_NONBLOCKING
    machine_spi_dma_state(self_in)->bits = self->master_config->bitsPerFrame;
    machine_spi_dma_state(self_in)->baudrate = self->master_config->baudRate;
    machine_spi_dma_state(self_in)->gap_ns = self->master_config->betweenTransferDelayInNanoSec;
    machine_spi_legacy_leave(self_in);
    #endif
}

static void machine_spi_transfer(mp_obj_base_t *self_in, size_t len, const uint8_t *src, uint8_t *dest) {
    machine_spi_obj_t *self = (machine_spi_obj_t *)self_in;
    #if MIMXRT_SPI_NONBLOCKING
    int error = machine_spi_legacy_enter(self_in);
    if (error) {
        mp_raise_OSError(error);
    }
    #endif

    if (len > 0) {
        // Wait a short while for the previous transfer to finish, but not forever
        for (volatile int j = 0; (j < 5000) && ((self->spi_inst->SR & kLPSPI_ModuleBusyFlag) != 0); j++) {}

        lpspi_transfer_t masterXfer;
        masterXfer.txData = (uint8_t *)src;
        masterXfer.rxData = (uint8_t *)dest;
        masterXfer.dataSize = len;
        masterXfer.configFlags = (self->master_config->whichPcs << LPSPI_MASTER_PCS_SHIFT) | kLPSPI_MasterPcsContinuous | kLPSPI_MasterByteSwap;

        status_t status = LPSPI_MasterTransferBlocking(self->spi_inst, &masterXfer);
        #if MIMXRT_SPI_NONBLOCKING
        machine_spi_legacy_leave(self_in);
        #endif
        if (status != kStatus_Success) {
            mp_raise_OSError(EIO);
        }
        return;
    }
    #if MIMXRT_SPI_NONBLOCKING
    machine_spi_legacy_leave(self_in);
    #endif
}

static const mp_machine_spi_p_t machine_spi_p = {
    .init = machine_spi_init,
    .transfer = machine_spi_transfer,
    #if MIMXRT_SPI_NONBLOCKING
    .stream = {
        .read = mp_machine_spi_stream_read,
        .write = mp_machine_spi_stream_write,
        .ioctl = mp_machine_spi_stream_ioctl,
    },
    .nb_get = machine_spi_nb_get,
    .nb_index = machine_spi_nb_index,
    .nb_validate = machine_spi_nb_validate,
    .nb_prepare = machine_spi_nb_prepare,
    .nb_claim = machine_spi_nb_claim,
    .nb_start = machine_spi_nb_start,
    .nb_abort = machine_spi_nb_abort,
    .nb_finish = machine_spi_nb_finish,
    .nb_quiesce = machine_spi_nb_quiesce,
    .nb_poll = machine_spi_nb_poll,
    .nb_in_irq = machine_spi_nb_in_irq,
    .nb_irqs_disabled = machine_spi_nb_irqs_disabled,
    #if MICROPY_PY_SELECT_EVENT_SOURCE
    .nb_event_source = true,
    #endif
    #endif
};

MP_DEFINE_CONST_OBJ_TYPE(
    machine_spi_type,
    MP_QSTR_SPI,
    MP_TYPE_FLAG_NONE,
    make_new, machine_spi_make_new,
    print, machine_spi_print,
    protocol, &machine_spi_p,
    locals_dict, &mp_machine_spi_locals_dict
    );
