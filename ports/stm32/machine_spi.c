/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2013-2018 Damien P. George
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

#include <string.h>
#include "py/runtime.h"
#include "py/mperrno.h"
#include "py/mphal.h"
#include "extmod/modmachine.h"
#include "irq.h"
#include "spi.h"

#if MICROPY_PY_MACHINE_SPI

/******************************************************************************/
// Implementation of hard SPI for machine module

static const machine_hard_spi_obj_t machine_hard_spi_obj[] = {
    {{&machine_spi_type}, &spi_obj[0]},
    {{&machine_spi_type}, &spi_obj[1]},
    {{&machine_spi_type}, &spi_obj[2]},
    {{&machine_spi_type}, &spi_obj[3]},
    {{&machine_spi_type}, &spi_obj[4]},
    {{&machine_spi_type}, &spi_obj[5]},
};

#define SPI_NB_CACHE_LINE (32)
#define SPI_NB_BOUNCE_SIZE (6 * SPI_NB_CACHE_LINE)

#if MICROPY_PY_MACHINE_SPI_NONBLOCKING
typedef struct {
    mp_machine_spi_nb_t nb;
    mp_machine_spi_nb_xfer_t xfer;
    DMA_HandleTypeDef tx_dma, rx_dma;
    size_t offset, chunk, head, tail;
    bool claimed, tx_initialized, rx_initialized, polled, legacy_active, halfword, bounce16, tx_bounce16, rx_bounce16;
    __ALIGNED(SPI_NB_CACHE_LINE) uint8_t bounce[SPI_NB_BOUNCE_SIZE];
    size_t reservations;
    bool permanent;
} spi_system_state_t;

static spi_system_state_t spi_system_state[MP_ARRAY_SIZE(spi_obj)];

static size_t spi_system_user_index(mp_obj_t id) {
    if (!mp_obj_is_int(id)) {
        return spi_find_index(id) - 1;
    }
    mp_int_t n = mp_obj_get_int(id);
    if (n < 1 || n > MP_ARRAY_SIZE(spi_obj) || spi_obj[n - 1].spi == NULL) {
        mp_raise_ValueError(MP_ERROR_TEXT("invalid SPI id"));
    }
    return n - 1;
}

void spi_system_user_reserve(mp_obj_t id) {
    size_t index = spi_system_user_index(id);
    spi_system_state_t *state = &spi_system_state[index];
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (state->nb.mode_nb || state->nb.state != NB_IDLE || state->nb.capture_ready
        || state->legacy_active || state->reservations == SIZE_MAX) {
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        mp_raise_OSError(MP_EBUSY);
    }
    ++state->reservations;
    state->nb.system_user = true;
    MICROPY_END_ATOMIC_SECTION(atomic_state);
}

void spi_system_user_commit(mp_obj_t id) {
    size_t index = spi_system_user_index(id);
    spi_system_state_t *state = &spi_system_state[index];
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    state->permanent = true;
    --state->reservations;
    MICROPY_END_ATOMIC_SECTION(atomic_state);
}

void spi_system_user_cancel(mp_obj_t id) {
    size_t index = spi_system_user_index(id);
    spi_system_state_t *state = &spi_system_state[index];
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    --state->reservations;
    state->nb.system_user = state->permanent || state->reservations != 0;
    MICROPY_END_ATOMIC_SECTION(atomic_state);
}

static int spi_bind_system_user_state(spi_system_state_t *state) {
    mp_uint_t atomic_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (state->nb.mode_nb || state->nb.state != NB_IDLE || state->nb.capture_ready || state->legacy_active) {
        MICROPY_END_ATOMIC_SECTION(atomic_state);
        return MP_EBUSY;
    }
    state->permanent = true;
    state->nb.system_user = true;
    MICROPY_END_ATOMIC_SECTION(atomic_state);
    return 0;
}

void spi_bind_system_user(const spi_t *spi) {
    int error = spi_bind_system_user_state(&spi_system_state[spi - spi_obj]);
    if (error) {
        mp_raise_OSError(error);
    }
}

static mp_machine_spi_nb_t *machine_hard_spi_nb_get(mp_obj_base_t *self_in) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    return &spi_system_state[self->spi - spi_obj].nb;
}

static size_t machine_hard_spi_nb_index(mp_obj_base_t *self_in) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    return self->spi - spi_obj;
}

static int machine_hard_spi_nb_validate(mp_obj_base_t *self_in, const mp_machine_spi_nb_xfer_t *xfer) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    SPI_HandleTypeDef *spi = self->spi->spi;
    mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
    mp_machine_spi_nb_t *nb = &spi_system_state[self->spi - spi_obj].nb;
    bool busy = nb->external_busy && !(xfer->kind == NB_KIND_RX_KICK && nb->capture_ready);
    uint32_t mode = spi->Init.Mode;
    uint32_t direction = spi->Init.Direction;
    uint32_t bits = spi->Init.DataSize;
    MICROPY_END_ATOMIC_SECTION(irq_state);
    if (busy) {
        return MP_EAGAIN;
    }
    if (mode != SPI_MODE_MASTER || direction != SPI_DIRECTION_2LINES
        || (bits != SPI_DATASIZE_8BIT && bits != SPI_DATASIZE_16BIT)) {
        return MP_EOPNOTSUPP;
    }
    if (xfer->len > INT32_MAX || (bits == SPI_DATASIZE_16BIT && (xfer->len & 1))) {
        return MP_EINVAL;
    }
    return 0;
}

static void machine_hard_spi_nb_prepare(mp_obj_base_t *self_in, const mp_machine_spi_nb_xfer_t *xfer) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    spi_system_state_t *state = &spi_system_state[self->spi - spi_obj];
    state->xfer = *xfer;
    state->offset = state->chunk = state->head = state->tail = 0;
    state->halfword = self->spi->spi->Init.DataSize == SPI_DATASIZE_16BIT;
    const uint8_t *src = xfer->src == NULL ? xfer->dst : xfer->src;
    state->tx_bounce16 = state->halfword && ((uintptr_t)src & 1);
    state->rx_bounce16 = state->halfword && xfer->dst != NULL && ((uintptr_t)xfer->dst & 1);
    #if __DCACHE_PRESENT
    if (state->halfword && state->tx_bounce16 && xfer->dst != NULL
        && (((uintptr_t)xfer->dst | xfer->len) & (SPI_NB_CACHE_LINE - 1))) {
        state->rx_bounce16 = true;
    }
    #endif
    state->bounce16 = state->tx_bounce16 || state->rx_bounce16;
    state->tx_initialized = state->rx_initialized = state->polled = false;
    if (xfer->len > (state->halfword ? 2 : 1)) {
        dma_nb_reap_idle(self->spi->tx_dma_descr);
        if (xfer->dst != NULL) {
            dma_nb_reap_idle(self->spi->rx_dma_descr);
        }
    }
    if (xfer->len == (state->halfword ? 2 : 1)) {
        return;
    }
    if (state->bounce16) {
        #if __DCACHE_PRESENT
        if (!state->tx_bounce16) {
            MP_HAL_CLEAN_DCACHE(src, xfer->len);
        }
        if (xfer->dst != NULL && !state->rx_bounce16) {
            MP_HAL_CLEANINVALIDATE_DCACHE(xfer->dst, xfer->len);
        }
        #endif
        return;
    }
    #if __DCACHE_PRESENT
    if (xfer->src != NULL) {
        MP_HAL_CLEAN_DCACHE(xfer->src, xfer->len);
    }
    if (xfer->dst != NULL) {
        if (xfer->len < SPI_NB_BOUNCE_SIZE) {
            state->head = xfer->len;
        } else {
            state->head = SPI_NB_CACHE_LINE + ((-(uintptr_t)xfer->dst) & (SPI_NB_CACHE_LINE - 1));
            state->tail = SPI_NB_CACHE_LINE + (((uintptr_t)xfer->dst + xfer->len) & (SPI_NB_CACHE_LINE - 1));
            MP_HAL_CLEANINVALIDATE_DCACHE(xfer->dst + state->head, xfer->len - state->head - state->tail);
        }
        if (xfer->src == NULL) {
            memcpy(state->bounce, xfer->dst, state->head);
            if (state->tail != 0) {
                memcpy(state->bounce + 3 * SPI_NB_CACHE_LINE, xfer->dst + xfer->len - state->tail, state->tail);
            }
        }
        MP_HAL_CLEANINVALIDATE_DCACHE(state->bounce, SPI_NB_BOUNCE_SIZE);
    }
    #endif
}

static int machine_hard_spi_nb_claim(mp_obj_base_t *self_in, const mp_machine_spi_nb_xfer_t *xfer) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    int error = machine_hard_spi_nb_validate(self_in, xfer);
    if (error) {
        return error;
    }
    if (spi_system_state[self->spi - spi_obj].legacy_active) {
        return MP_EAGAIN;
    }
    if (xfer->len == (spi_system_state[self->spi - spi_obj].halfword ? 2 : 1)) {
        spi_system_state[self->spi - spi_obj].claimed = true;
        return 0;
    }
    error = dma_nb_claim(self->spi->tx_dma_descr, xfer->dst == NULL ? NULL : self->spi->rx_dma_descr, self_in);
    if (!error) {
        spi_system_state[self->spi - spi_obj].claimed = true;
    }
    return error;
}

static int machine_hard_spi_nb_irqn(const spi_t *spi) {
    #if defined(STM32H5) || defined(STM32H7) || defined(STM32N6) || defined(STM32U5)
    #if defined(MICROPY_HW_SPI1_SCK)
    if (spi->spi->Instance == SPI1) {
        return SPI1_IRQn;
    }
    #endif
    #if defined(MICROPY_HW_SPI2_SCK)
    if (spi->spi->Instance == SPI2) {
        return SPI2_IRQn;
    }
    #endif
    #if defined(MICROPY_HW_SPI3_SCK)
    if (spi->spi->Instance == SPI3) {
        return SPI3_IRQn;
    }
    #endif
    #if defined(MICROPY_HW_SPI4_SCK)
    if (spi->spi->Instance == SPI4) {
        return SPI4_IRQn;
    }
    #endif
    #if defined(MICROPY_HW_SPI5_SCK)
    if (spi->spi->Instance == SPI5) {
        return SPI5_IRQn;
    }
    #endif
    #if defined(MICROPY_HW_SPI6_SCK)
    if (spi->spi->Instance == SPI6) {
        return SPI6_IRQn;
    }
    #endif
    #else
    (void)spi;
    #endif
    return -1;
}

static int machine_hard_spi_nb_cleanup(mp_obj_base_t *self_in, bool abort, bool copy_edges) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    spi_system_state_t *state = &spi_system_state[self->spi - spi_obj];
    if (!state->claimed) {
        return 0;
    }
    const dma_descr_t *tx = self->spi->tx_dma_descr;
    const dma_descr_t *rx = state->xfer.dst == NULL ? NULL : self->spi->rx_dma_descr;
    int irqn = machine_hard_spi_nb_irqn(self->spi);
    if (irqn >= 0) {
        HAL_NVIC_DisableIRQ(irqn);
    }
    if (state->tx_initialized) {
        dma_nb_mask_irq(tx);
    }
    if (state->rx_initialized) {
        dma_nb_mask_irq(rx);
    }
    int error = 0;
    if (abort) {
        SPI_HandleTypeDef *spi = self->spi->spi;
        __HAL_SPI_DISABLE(spi);
        #if defined(STM32H5) || defined(STM32H7) || defined(STM32N6) || defined(STM32U5)
        spi->Instance->IER = 0;
        CLEAR_BIT(spi->Instance->CFG1, SPI_CFG1_TXDMAEN | SPI_CFG1_RXDMAEN);
        #else
        CLEAR_BIT(spi->Instance->CR2, SPI_CR2_TXDMAEN | SPI_CR2_RXDMAEN
            | SPI_CR2_ERRIE | SPI_CR2_TXEIE | SPI_CR2_RXNEIE);
        #endif
    }
    if (state->tx_initialized && dma_nb_stop(tx) != 0) {
        error = MP_EIO;
    }
    if (state->rx_initialized && dma_nb_stop(rx) != 0) {
        error = MP_EIO;
    }
    if (error) {
        dma_nb_release(tx, rx, self_in, true);
        return error;
    }
    if (state->tx_initialized) {
        dma_nb_deinit(tx);
        dma_invalidate_channel(tx);
        state->tx_initialized = false;
    }
    if (state->rx_initialized) {
        dma_nb_deinit(rx);
        dma_invalidate_channel(rx);
        state->rx_initialized = false;
    }
    self->spi->spi->hdmatx = NULL;
    self->spi->spi->hdmarx = NULL;
    if (abort && (HAL_SPI_DeInit(self->spi->spi) != HAL_OK || HAL_SPI_Init(self->spi->spi) != HAL_OK)) {
        dma_nb_release(tx, rx, self_in, true);
        return MP_EIO;
    }
    #if __DCACHE_PRESENT
    if (state->xfer.dst != NULL && !state->polled) {
        if (state->bounce16) {
            if (!state->rx_bounce16) {
                SCB_InvalidateDCache_by_Addr(state->xfer.dst, state->xfer.len);
            }
        } else {
            if (state->xfer.len > state->head + state->tail) {
                SCB_InvalidateDCache_by_Addr(state->xfer.dst + state->head,
                    state->xfer.len - state->head - state->tail);
            }
            SCB_InvalidateDCache_by_Addr(state->bounce, SPI_NB_BOUNCE_SIZE);
            if (copy_edges) {
                memcpy(state->xfer.dst, state->bounce, state->head);
                if (state->tail != 0) {
                    memcpy(state->xfer.dst + state->xfer.len - state->tail,
                        state->bounce + 3 * SPI_NB_CACHE_LINE, state->tail);
                }
            }
        }
    }
    #else
    (void)copy_edges;
    #endif
    dma_nb_release(tx, rx, self_in, false);
    state->claimed = false;
    if (irqn >= 0) {
        HAL_NVIC_ClearPendingIRQ(irqn);
        HAL_NVIC_EnableIRQ(irqn);
    }
    return 0;
}

static HAL_StatusTypeDef machine_hard_spi_nb_segment(const spi_t *spi, spi_system_state_t *state) {
    const mp_machine_spi_nb_xfer_t *xfer = &state->xfer;
    size_t offset = state->offset;
    uint8_t *dst;
    const uint8_t *src;
    if (state->bounce16) {
        state->chunk = MIN(xfer->len - offset, 3 * SPI_NB_CACHE_LINE);
        src = xfer->src == NULL ? xfer->dst + offset : xfer->src + offset;
        if (state->tx_bounce16) {
            memcpy(state->bounce, src, state->chunk);
            MP_HAL_CLEAN_DCACHE(state->bounce, state->chunk);
            src = state->bounce;
        }
        dst = xfer->dst == NULL ? NULL : xfer->dst + offset;
        if (state->rx_bounce16) {
            dst = state->bounce + 3 * SPI_NB_CACHE_LINE;
            MP_HAL_CLEANINVALIDATE_DCACHE(dst, 3 * SPI_NB_CACHE_LINE);
        }
    } else {
        size_t end = xfer->len;
        dst = xfer->dst == NULL ? NULL : xfer->dst + offset;
        if (offset < state->head) {
            end = state->head;
            dst = state->bounce + offset;
        } else if (offset < xfer->len - state->tail) {
            end = xfer->len - state->tail;
        } else if (state->tail != 0) {
            dst = state->bounce + 3 * SPI_NB_CACHE_LINE + offset - (xfer->len - state->tail);
        }
        state->chunk = MIN(end - offset, state->halfword ? 65534 : 65535);
        src = xfer->src == NULL ? dst : xfer->src + offset;
    }
    size_t frames = state->halfword ? state->chunk / 2 : state->chunk;
    if (dst == NULL) {
        return HAL_SPI_Transmit_DMA(spi->spi, (uint8_t *)src, frames);
    }
    return HAL_SPI_TransmitReceive_DMA(spi->spi, (uint8_t *)src, dst, frames);
}

static int machine_hard_spi_nb_start(mp_obj_base_t *self_in, const mp_machine_spi_nb_xfer_t *xfer) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    spi_system_state_t *state = &spi_system_state[self->spi - spi_obj];
    const dma_descr_t *tx = self->spi->tx_dma_descr;
    const dma_descr_t *rx = xfer->dst == NULL ? NULL : self->spi->rx_dma_descr;
    uint32_t baudrate = spi_get_baudrate(self->spi);
    if (baudrate == 0) {
        dma_nb_release(tx, rx, self_in, false);
        state->claimed = false;
        return MP_EIO;
    }
    uint64_t wire_ms = ((uint64_t)xfer->len * 8000 + baudrate - 1) / baudrate;
    if (wire_ms > (INT32_MAX - 100) / 2) {
        dma_nb_release(tx, rx, self_in, false);
        state->claimed = false;
        return MP_EINVAL;
    }
    uint32_t timeout = wire_ms * 2 + 100;
    state->nb.deadline_ms = mp_hal_ticks_ms() + timeout;

    if (xfer->len == (state->halfword ? 2 : 1)) {
        state->polled = true;
        mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
        bool cancelled = state->nb.abort_requested;
        MICROPY_END_ATOMIC_SECTION(irq_state);
        if (cancelled) {
            dma_nb_release(tx, rx, self_in, false);
            state->claimed = false;
            return MP_ECANCELED;
        }
        uint16_t tx_word;
        uint16_t rx_word;
        uint8_t *src = xfer->src == NULL ? xfer->dst : (uint8_t *)xfer->src;
        uint8_t *dst = xfer->dst;
        if (state->halfword) {
            memcpy(&tx_word, src, sizeof(tx_word));
            src = (uint8_t *)&tx_word;
            if (dst != NULL) {
                dst = (uint8_t *)&rx_word;
            }
        }
        HAL_StatusTypeDef status;
        if (dst == NULL) {
            status = HAL_SPI_Transmit(self->spi->spi, src, 1, timeout);
        } else {
            status = HAL_SPI_TransmitReceive(self->spi->spi, src, dst, 1, timeout);
            if (status == HAL_OK && state->halfword) {
                memcpy(xfer->dst, &rx_word, sizeof(rx_word));
            }
        }
        irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
        cancelled = state->nb.abort_requested;
        if (status == HAL_OK && !cancelled) {
            state->nb.state = NB_ACTIVE;
            mp_machine_spi_nb_hardware_done(&state->nb, 0);
        }
        MICROPY_END_ATOMIC_SECTION(irq_state);
        if (status == HAL_OK && !cancelled) {
            return 0;
        }
        if (machine_hard_spi_nb_cleanup(self_in, status != HAL_OK, false) != 0) {
            state->nb.state = NB_FAULT;
            return MP_EIO;
        }
        return cancelled ? MP_ECANCELED : (status == HAL_TIMEOUT ? MP_ETIMEDOUT : MP_EIO);
    }

    state->tx_initialized = true;
    int error = dma_nb_init(&state->tx_dma, tx, DMA_MEMORY_TO_PERIPH, self->spi->spi, state->halfword);
    if (!error) {
        self->spi->spi->hdmatx = &state->tx_dma;
        self->spi->spi->hdmarx = NULL;
        if (rx != NULL) {
            state->rx_initialized = true;
            error = dma_nb_init(&state->rx_dma, rx, DMA_PERIPH_TO_MEMORY, self->spi->spi, state->halfword);
            if (!error) {
                self->spi->spi->hdmarx = &state->rx_dma;
            }
        }
    }
    if (error) {
        if (machine_hard_spi_nb_cleanup(self_in, false, false) != 0) {
            state->nb.state = NB_FAULT;
        }
        return MP_EIO;
    }
    mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
    if (state->nb.abort_requested) {
        MICROPY_END_ATOMIC_SECTION(irq_state);
        if (machine_hard_spi_nb_cleanup(self_in, false, false) != 0) {
            state->nb.state = NB_FAULT;
            return MP_EIO;
        }
        return MP_ECANCELED;
    }
    state->nb.state = NB_ACTIVE;
    HAL_StatusTypeDef status = machine_hard_spi_nb_segment(self->spi, state);
    if (status != HAL_OK) {
        mp_machine_spi_nb_hardware_done(&state->nb, MP_EIO);
    }
    MICROPY_END_ATOMIC_SECTION(irq_state);
    return 0;
}

static void machine_hard_spi_nb_complete(SPI_HandleTypeDef *spi, bool error) {
    for (size_t i = 0; i < MP_ARRAY_SIZE(spi_obj); ++i) {
        spi_system_state_t *state = &spi_system_state[i];
        if (spi_obj[i].spi == spi && state->nb.state == NB_ACTIVE) {
            if (error) {
                mp_machine_spi_nb_hardware_done(&state->nb, MP_EIO);
            } else {
                if (state->rx_bounce16) {
                    #if __DCACHE_PRESENT
                    SCB_InvalidateDCache_by_Addr(state->bounce + 3 * SPI_NB_CACHE_LINE, 3 * SPI_NB_CACHE_LINE);
                    #endif
                    memcpy(state->xfer.dst + state->offset, state->bounce + 3 * SPI_NB_CACHE_LINE, state->chunk);
                }
                state->offset += state->chunk;
                if (state->offset == state->xfer.len) {
                    mp_machine_spi_nb_hardware_done(&state->nb, 0);
                } else if (machine_hard_spi_nb_segment(&spi_obj[i], state) != HAL_OK) {
                    mp_machine_spi_nb_hardware_done(&state->nb, MP_EIO);
                }
            }
            return;
        }
    }
}

void HAL_SPI_TxCpltCallback(SPI_HandleTypeDef *spi) {
    machine_hard_spi_nb_complete(spi, false);
}

void HAL_SPI_TxRxCpltCallback(SPI_HandleTypeDef *spi) {
    machine_hard_spi_nb_complete(spi, false);
}

void HAL_SPI_ErrorCallback(SPI_HandleTypeDef *spi) {
    machine_hard_spi_nb_complete(spi, true);
}

static bool machine_hard_spi_nb_in_irq(mp_obj_base_t *self_in) {
    (void)self_in;
    return __get_IPSR() != 0;
}

static bool machine_hard_spi_nb_irqs_disabled(mp_obj_base_t *self_in) {
    (void)self_in;
    #if __CORTEX_M >= 0x03
    return query_irq() == IRQ_STATE_DISABLED || __get_BASEPRI() != 0 || __get_FAULTMASK() != 0;
    #else
    return query_irq() == IRQ_STATE_DISABLED;
    #endif
}

static int machine_hard_spi_nb_abort(mp_obj_base_t *self_in) {
    return machine_hard_spi_nb_cleanup(self_in, true, false);
}

static int machine_hard_spi_nb_finish(mp_obj_base_t *self_in) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    spi_system_state_t *state = &spi_system_state[self->spi - spi_obj];
    return machine_hard_spi_nb_cleanup(self_in, state->nb.hw_error != 0, state->nb.hw_error == 0);
}

static int machine_hard_spi_nb_poll(mp_obj_base_t *self_in) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    if (spi_system_state[self->spi - spi_obj].legacy_active) {
        return MP_EAGAIN;
    }
    return dma_nb_poll(self->spi->tx_dma_descr, self->spi->rx_dma_descr, self_in);
}

static int machine_hard_spi_nb_quiesce(mp_obj_base_t *self_in, uint32_t timeout_ms) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    mp_machine_spi_nb_t *nb = &spi_system_state[self->spi - spi_obj].nb;
    uint32_t start = mp_hal_ticks_ms();
    for (;;) {
        mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
        uint8_t state = nb->state;
        bool starting = nb->starter != NULL;
        uint32_t deadline = nb->deadline_ms;
        MICROPY_END_ATOMIC_SECTION(irq_state);
        if (state == NB_IDLE && !starting) {
            return 0;
        }
        if (state == NB_FAULT) {
            return MP_EIO;
        }
        if (machine_hard_spi_nb_in_irq(self_in) || machine_hard_spi_nb_irqs_disabled(self_in)) {
            return MP_EBUSY;
        }
        int error = mp_machine_spi_nb_service(self_in);
        if (error != 0 && error != MP_EAGAIN) {
            return error;
        }
        uint32_t now = mp_hal_ticks_ms();
        if (starting || state == NB_STARTING || state == NB_REAPING) {
            if (now - start >= 1000) {
                return MP_ETIMEDOUT;
            }
        } else if (state == NB_ACTIVE) {
            uint32_t extra = MIN(timeout_ms, (uint32_t)INT32_MAX / 2);
            if ((int32_t)(now - (deadline + extra)) >= 0) {
                error = mp_machine_spi_nb_service(self_in);
                if (error != 0 && error != MP_EAGAIN) {
                    return error;
                }
                return MP_ETIMEDOUT;
            }
        }
        mp_event_wait_ms(1);
    }
}

int spi_nb_quiesce(const spi_t *spi, uint32_t timeout_ms) {
    return machine_hard_spi_nb_quiesce((mp_obj_base_t *)&machine_hard_spi_obj[spi - spi_obj], timeout_ms);
}

int spi_nb_legacy_enter(const spi_t *spi, uint32_t timeout_ms) {
    mp_obj_base_t *obj = (mp_obj_base_t *)&machine_hard_spi_obj[spi - spi_obj];
    spi_system_state_t *state = &spi_system_state[spi - spi_obj];
    uint32_t start = mp_hal_ticks_ms();
    for (;;) {
        int error = machine_hard_spi_nb_quiesce(obj, timeout_ms);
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
        if (machine_hard_spi_nb_in_irq(obj) || machine_hard_spi_nb_irqs_disabled(obj)) {
            return MP_EBUSY;
        }
        if (mp_hal_ticks_ms() - start >= timeout_ms) {
            return MP_ETIMEDOUT;
        }
        mp_event_wait_ms(1);
    }
}

void spi_nb_legacy_leave(const spi_t *spi) {
    mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
    spi_system_state[spi - spi_obj].legacy_active = false;
    spi_system_state[spi - spi_obj].nb.external_busy = false;
    MICROPY_END_ATOMIC_SECTION(irq_state);
}

int spi_nb_reconfigure(const spi_t *spi) {
    return mp_machine_spi_nb_reconfigure((mp_obj_base_t *)&machine_hard_spi_obj[spi - spi_obj]);
}

int spi_nb_shutdown(const spi_t *spi) {
    size_t index = spi - spi_obj;
    int error = mp_machine_spi_nb_shutdown((mp_obj_base_t *)&machine_hard_spi_obj[index]);
    if (!error) {
        mp_uint_t irq_state = MICROPY_BEGIN_ATOMIC_SECTION();
        spi_system_state[index].nb.closed = true;
        spi_system_state[index].nb.irq_pending = false;
        MP_STATE_VM(machine_spi_irq)[index] = NULL;
        MICROPY_END_ATOMIC_SECTION(irq_state);
    }
    return error;
}

void spi_nb_abort_all(void) {
    for (size_t i = 0; i < MP_ARRAY_SIZE(spi_obj); ++i) {
        if (spi_obj[i].spi == NULL) {
            continue;
        }
        int error = mp_machine_spi_nb_reset((mp_obj_base_t *)&machine_hard_spi_obj[i]);
        if (error) {
            mp_raise_OSError(error);
        }
        spi_system_state[i].reservations = 0;
        spi_system_state[i].legacy_active = false;
        spi_system_state[i].nb.system_user = spi_system_state[i].permanent;
    }
}

static int machine_hard_spi_nb_bind_system_user(mp_obj_base_t *self_in) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    return spi_bind_system_user_state(&spi_system_state[self->spi - spi_obj]);
}
#endif

static void machine_hard_spi_print(const mp_print_t *print, mp_obj_t self_in, mp_print_kind_t kind) {
    machine_hard_spi_obj_t *self = MP_OBJ_TO_PTR(self_in);
    spi_print(print, self->spi, false);
}

mp_obj_t machine_hard_spi_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *all_args) {
    MP_MACHINE_SPI_CHECK_FOR_LEGACY_SOFTSPI_CONSTRUCTION(n_args, n_kw, all_args);

    enum { ARG_id, ARG_baudrate, ARG_polarity, ARG_phase, ARG_bits, ARG_firstbit, ARG_sck, ARG_mosi, ARG_miso };
    static const mp_arg_t allowed_args[] = {
        { MP_QSTR_id,       MP_ARG_REQUIRED | MP_ARG_OBJ },
        { MP_QSTR_baudrate, MP_ARG_INT, {.u_int = 500000} },
        { MP_QSTR_polarity, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 0} },
        { MP_QSTR_phase,    MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 0} },
        { MP_QSTR_bits,     MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 8} },
        { MP_QSTR_firstbit, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = SPI_FIRSTBIT_MSB} },
        { MP_QSTR_sck,      MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
        { MP_QSTR_mosi,     MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
        { MP_QSTR_miso,     MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
    };
    mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
    mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

    // get static peripheral object
    int spi_id = spi_find_index(args[ARG_id].u_obj);
    const machine_hard_spi_obj_t *self = &machine_hard_spi_obj[spi_id - 1];

    // here we would check the sck/mosi/miso pins and configure them, but it's not implemented
    if (args[ARG_sck].u_obj != MP_OBJ_NULL
        || args[ARG_mosi].u_obj != MP_OBJ_NULL
        || args[ARG_miso].u_obj != MP_OBJ_NULL) {
        mp_raise_ValueError(MP_ERROR_TEXT("explicit choice of sck/mosi/miso is not implemented"));
    }

    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    int nb_error = spi_nb_legacy_enter(self->spi, 1000);
    if (nb_error) {
        mp_raise_OSError(nb_error);
    }
    nb_error = spi_nb_reconfigure(self->spi);
    if (nb_error) {
        spi_nb_legacy_leave(self->spi);
        mp_raise_OSError(nb_error);
    }
    #endif

    // set the SPI configuration values
    SPI_InitTypeDef *init = &self->spi->spi->Init;
    init->Mode = SPI_MODE_MASTER;

    // these parameters are not currently configurable
    init->Direction = SPI_DIRECTION_2LINES;
    init->NSS = SPI_NSS_SOFT;
    init->TIMode = SPI_TIMODE_DISABLE;
    init->CRCCalculation = SPI_CRCCALCULATION_DISABLE;
    init->CRCPolynomial = 0;

    // set configurable parameters
    spi_set_params(self->spi, 0xffffffff, args[ARG_baudrate].u_int,
        args[ARG_polarity].u_int, args[ARG_phase].u_int, args[ARG_bits].u_int,
        args[ARG_firstbit].u_int);

    // init the SPI bus
    int ret = spi_init(self->spi, false);
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    spi_nb_legacy_leave(self->spi);
    #endif
    if (ret != 0) {
        mp_raise_OSError(-ret);
    }

    return MP_OBJ_FROM_PTR(self);
}

static void machine_hard_spi_init(mp_obj_base_t *self_in, size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;

    enum { ARG_baudrate, ARG_polarity, ARG_phase, ARG_bits, ARG_firstbit };
    static const mp_arg_t allowed_args[] = {
        { MP_QSTR_baudrate, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_polarity, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_phase,    MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_bits,     MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_firstbit, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
    };
    mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
    mp_arg_parse_all(n_args, pos_args, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    int nb_error = spi_nb_legacy_enter(self->spi, 1000);
    if (nb_error) {
        mp_raise_OSError(nb_error);
    }
    nb_error = spi_nb_reconfigure(self->spi);
    if (nb_error) {
        spi_nb_legacy_leave(self->spi);
        mp_raise_OSError(nb_error);
    }
    #endif

    // set the SPI configuration values
    spi_set_params(self->spi, 0xffffffff, args[ARG_baudrate].u_int,
        args[ARG_polarity].u_int, args[ARG_phase].u_int, args[ARG_bits].u_int,
        args[ARG_firstbit].u_int);

    // re-init the SPI bus
    int ret = spi_init(self->spi, false);
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    spi_nb_legacy_leave(self->spi);
    #endif
    if (ret != 0) {
        mp_raise_OSError(-ret);
    }
}

static void machine_hard_spi_deinit(mp_obj_base_t *self_in) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    spi_deinit(self->spi);
}

static void machine_hard_spi_transfer(mp_obj_base_t *self_in, size_t len, const uint8_t *src, uint8_t *dest) {
    machine_hard_spi_obj_t *self = (machine_hard_spi_obj_t *)self_in;
    spi_transfer(self->spi, len, src, dest, SPI_TRANSFER_TIMEOUT(len));
}

static const mp_machine_spi_p_t machine_hard_spi_p = {
    .init = machine_hard_spi_init,
    .deinit = machine_hard_spi_deinit,
    .transfer = machine_hard_spi_transfer,
    #if MICROPY_PY_MACHINE_SPI_NONBLOCKING
    .stream = {
        .read = mp_machine_spi_stream_read,
        .write = mp_machine_spi_stream_write,
        .ioctl = mp_machine_spi_stream_ioctl,
    },
    .nb_get = machine_hard_spi_nb_get,
    .nb_index = machine_hard_spi_nb_index,
    .nb_validate = machine_hard_spi_nb_validate,
    .nb_prepare = machine_hard_spi_nb_prepare,
    .nb_claim = machine_hard_spi_nb_claim,
    .nb_start = machine_hard_spi_nb_start,
    .nb_abort = machine_hard_spi_nb_abort,
    .nb_finish = machine_hard_spi_nb_finish,
    .nb_quiesce = machine_hard_spi_nb_quiesce,
    .nb_poll = machine_hard_spi_nb_poll,
    .nb_in_irq = machine_hard_spi_nb_in_irq,
    .nb_irqs_disabled = machine_hard_spi_nb_irqs_disabled,
    .nb_bind_system_user = machine_hard_spi_nb_bind_system_user,
    #endif
};

MP_DEFINE_CONST_OBJ_TYPE(
    machine_spi_type,
    MP_QSTR_SPI,
    MP_TYPE_FLAG_NONE,
    make_new, machine_hard_spi_make_new,
    print, machine_hard_spi_print,
    protocol, &machine_hard_spi_p,
    locals_dict, &mp_machine_spi_locals_dict
    );

#endif // MICROPY_PY_MACHINE_SPI
