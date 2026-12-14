#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "config.h"
#include "api.h"
#include "storage.h"

/* =========================================================================
 * ZINF Fixed-Workspace Asynchronous Durable Logger
 *
 * Design guarantees:
 *  - Zero dynamic allocation: the caller supplies a fixed RAM workspace buffer
 *    whose size determines the RAM queue budget.
 *  - Separate acknowledgements:
 *      1. RAM acceptance: zinf_submit() copies the serialized record into the
 *         workspace and returns STORAGE_OK together with a non-zero batch ID.
 *         Buffer ownership returns to the caller immediately upon return.
 *         If the workspace is full, zinf_submit() returns STORAGE_ERR_QUEUE_FULL
 *         without blocking, leaves caller data untouched, and preserves all
 *         previously accepted records.
 *      2. Durable completion: each accepted batch reaches an observable
 *         terminal state (ZINF_BATCH_COMMITTED or ZINF_BATCH_FAILED) reported
 *         via the optional completion callback and via zinf_batch_status().
 *         ZINF_BATCH_COMMITTED is reported only after:
 *           (a) all mirrored data sectors of the batch are written,
 *           (b) driver->sync() succeeds (Barrier 1),
 *           (c) the alternating Format v5 checkpoint sector is written, and
 *           (d) driver->sync() succeeds (Barrier 2).
 *  - Flush isolation: zinf_request_flush() / zinf_flush() closes the current
 *    open batch and covers every submission accepted before the flush call.
 *    Submissions arriving after the flush call enter a newer batch and cannot
 *    delay completion of the flushed batch.
 *  - Bare-metal progress (Option A): zinf_submit() and zinf_request_flush()
 *    are bounded, nonblocking, and ISR-safe. The main loop drives storage I/O
 *    incrementally by calling zinf_process(), which performs at most one
 *    sector write or one sync barrier per call.
 *  - Multi-threaded RTOS (e.g. Zephyr): supply irq_lock/irq_unlock (ISR-safe),
 *    io_lock/io_unlock (mutex), notify_work (semaphore give), and optionally
 *    wait_batch so multiple producer threads and ISRs can share one logger
 *    safely while a worker thread drains I/O.
 * ========================================================================= */

#define ZINF_WORKSPACE_MIN_SIZE    128u
#define ZINF_MAX_PENDING_BATCHES   32u
#define ZINF_BATCH_HISTORY_SIZE    32u

/* Monotonic non-zero identifier for an accepted submission batch */
typedef uint32_t zinf_batch_id_t;

/* Observable batch lifecycle state */
typedef enum {
    ZINF_BATCH_UNKNOWN   = 0, /* Batch ID was never issued or evicted */
    ZINF_BATCH_PENDING   = 1, /* Accepted in RAM; commit not yet durable */
    ZINF_BATCH_COMMITTED = 2, /* Durably committed through Barrier 2 */
    ZINF_BATCH_FAILED    = 3  /* Terminal failure (e.g. FULL or DRIVER) */
} zinf_batch_state_t;

/* Terminal or live batch status descriptor */
typedef struct {
    zinf_batch_id_t id;
    uint8_t         state;             /* zinf_batch_state_t */
    uint8_t         status;            /* STORAGE_OK, WARN_DEGRADED, ERR_FULL, ERR_DRIVER */
    uint32_t        records_committed; /* Number of records made durable (0 on failure) */
} zinf_batch_result_t;

/* Optional terminal completion callback.
 * Context: invoked from the thread/main-loop executing zinf_process() (never
 * inside irq_lock and never inside an ISR unless the caller drives zinf_process
 * there, which is prohibited). */
typedef void (*zinf_complete_cb_t)(const zinf_batch_result_t *result, void *user_ctx);

/* Optional concurrency & RTOS integration hooks (all fields may be NULL for
 * single-context bare-metal use). */
typedef struct {
    /* Short ISR-safe critical section protecting the RAM submission ring. */
    uint32_t (*irq_lock)(void *lock_ctx);
    void     (*irq_unlock)(void *lock_ctx, uint32_t key);

    /* Optional mutex serializing zinf_process() / driver I/O across threads. */
    void     (*io_lock)(void *lock_ctx);
    void     (*io_unlock)(void *lock_ctx);

    /* Optional ISR-safe wakeup hook invoked when a batch is sealed or work
       becomes ready (e.g. k_sem_give in Zephyr). */
    void     (*notify_work)(void *lock_ctx);

    /* Optional blocking wait hook used by zinf_flush() when a dedicated RTOS
       worker thread drives zinf_process(). Must block until `target` leaves
       ZINF_BATCH_PENDING. When NULL, zinf_flush() drives zinf_process() itself. */
    void     (*wait_batch)(void *lock_ctx, zinf_batch_id_t target);

    void     *lock_ctx;
} zinf_lock_ops_t;

/* Logger configuration passed to zinf_logger_init() */
typedef struct {
    zinf_ctx_t         *ctx;            /* Opened or formatted Format v5 storage context */
    void               *workspace;      /* Caller-owned RAM buffer (must outlive logger) */
    size_t              workspace_size; /* Bytes available in workspace (>= ZINF_WORKSPACE_MIN_SIZE) */
    zinf_complete_cb_t  on_complete;    /* Optional durable completion callback */
    void               *complete_ctx;   /* User pointer forwarded to on_complete */
    zinf_lock_ops_t     lock_ops;       /* Optional IRQ/thread synchronization hooks */
} zinf_logger_cfg_t;

/* Internal batch descriptor (do not access directly) */
typedef struct {
    zinf_batch_id_t id;
    uint32_t        record_count;
    size_t          byte_len;
    size_t          payload_est;
    uint8_t         sealed;
} zinf_pending_batch_t;

/* Internal I/O state machine states */
typedef enum {
    ZINF_FSM_IDLE         = 0,
    ZINF_FSM_RETIRE_CKPT  = 1,
    ZINF_FSM_SYNC_RETIRE  = 2,
    ZINF_FSM_WRITE_MIRROR = 3,
    ZINF_FSM_SYNC_DATA    = 4,
    ZINF_FSM_WRITE_CKPT   = 5,
    ZINF_FSM_SYNC_CKPT    = 6
} zinf_fsm_state_t;

/* Caller-allocated logger instance (zero heap usage) */
typedef struct zinf_logger {
    zinf_ctx_t          *ctx;
    uint8_t             *ring_buf;
    size_t               ring_cap;
    size_t               ring_head;
    size_t               ring_tail;
    size_t               ring_used;

    zinf_pending_batch_t pending[ZINF_MAX_PENDING_BATCHES];
    uint8_t              pending_head;
    uint8_t              pending_count;
    zinf_batch_id_t      next_batch_id;
    zinf_batch_id_t      open_batch_id;

    zinf_batch_result_t  history[ZINF_BATCH_HISTORY_SIZE];
    uint8_t              history_head;
    uint8_t              history_count;
    zinf_batch_id_t      last_completed_id;

    zinf_complete_cb_t   on_complete;
    void                *complete_ctx;
    zinf_lock_ops_t      lock_ops;

    uint8_t              closing;
    uint8_t              closed;

    /* Active commit FSM state (exclusively owned by io_lock / main loop) */
    zinf_fsm_state_t     fsm;
    zinf_write_plan_t    active_plan;
    uint8_t              sector_buf[SECTOR_SIZE];
    zinf_batch_id_t      active_id;
    uint32_t             active_total_recs;
    uint32_t             active_done_recs;
    uint32_t             active_sector_recs;
    size_t               active_batch_bytes;
    size_t               active_ring_cursor;
    uint64_t             active_base_lba;
    uint64_t             active_sector_idx;
    uint64_t             active_next_seq_cursor;
    uint8_t              active_mirror;
    uint8_t              active_sector_written;
    uint8_t              active_degraded;
    uint8_t              pending_ckpt_slot;
    uint64_t             pending_ckpt_gen;
    uint64_t             pending_new_last;
    uint64_t             pending_new_seq;
} zinf_logger_t;

/*
 * zinf_logger_init — initialize a fixed-workspace asynchronous logger.
 *
 * Preconditions:
 *   - cfg->ctx must already be opened via zinf_open() or formatted via zinf_format()
 *     (Format v5).
 *   - cfg->workspace must remain valid until zinf_close() returns.
 * Context: thread / initialization context (not ISR).
 * Blocking: nonblocking, no storage I/O.
 * Returns: STORAGE_OK, STORAGE_ERR_PARAM, STORAGE_ERR_NOT_OPEN, or
 *          STORAGE_ERR_UNSUPPORTED_VERSION.
 */
uint8_t zinf_logger_init(zinf_logger_t *log, const zinf_logger_cfg_t *cfg);

/*
 * zinf_submit — accept one typed measurement into the RAM workspace.
 *
 * Ownership & lifetime: `wire_data` is copied into the workspace before return;
 *   the caller may reuse or discard `wire_data` immediately. On any error
 *   (including STORAGE_ERR_QUEUE_FULL), ownership remains with the caller and
 *   no previously accepted record is modified or dropped.
 * Context: thread, main loop, or ISR (when irq_lock/irq_unlock are provided).
 * Blocking: bounded O(wire_len), never blocks on storage I/O.
 * Ordering: strictly FIFO across accepted submissions.
 * Output: on STORAGE_OK, `*out_batch_id` (if non-NULL) receives the batch ID
 *   whose durable completion can be tracked via on_complete or zinf_batch_status().
 * Returns: STORAGE_OK (accepted in RAM), STORAGE_ERR_QUEUE_FULL (queue saturated),
 *          STORAGE_ERR_CLOSED (logger closing/closed), or STORAGE_ERR_PARAM.
 */
uint8_t zinf_submit(zinf_logger_t *log, uint8_t type_id,
                    const void *wire_data, uint16_t wire_len,
                    const zinf_timestamp_t *ts, zinf_batch_id_t *out_batch_id);

/*
 * zinf_request_flush — seal the currently open batch for durable commit.
 *
 * Semantics: closes the current open batch so every submission accepted before
 *   this call is covered by `*out_batch_id` (or an earlier batch). Later
 *   submissions start a new batch and cannot delay this flush.
 * Context: thread, main loop, or ISR.
 * Blocking: O(1), nonblocking.
 * Returns: STORAGE_OK or STORAGE_ERR_PARAM.
 */
uint8_t zinf_request_flush(zinf_logger_t *log, zinf_batch_id_t *out_batch_id);

/*
 * zinf_process — execute at most one storage I/O step (one sector write or
 *   one sync barrier) toward committing the oldest sealed batch.
 *
 * Context: main loop or dedicated worker thread (NOT ISR).
 * Blocking: may block for up to one driver sector write or sync operation.
 * Returns: STORAGE_OK (step executed or idle), or STORAGE_ERR_PARAM.
 *   Batch-level I/O and medium-full errors are delivered through the batch's
 *   completion result (on_complete callback and zinf_batch_status()).
 */
uint8_t zinf_process(zinf_logger_t *log);

/*
 * zinf_has_work — query whether any sealed batch or in-flight commit needs
 *   zinf_process() calls.
 *
 * Context: thread, main loop, or ISR.
 * Blocking: O(1), nonblocking.
 */
bool zinf_has_work(const zinf_logger_t *log);

/*
 * zinf_batch_status — query the current or terminal state of `batch_id`.
 *
 * Context: thread, main loop, or ISR.
 * Blocking: O(1), nonblocking.
 * Returns: STORAGE_OK (fills *out) or STORAGE_ERR_PARAM.
 */
uint8_t zinf_batch_status(const zinf_logger_t *log, zinf_batch_id_t batch_id,
                          zinf_batch_result_t *out);

/*
 * zinf_flush — seal all prior submissions and block until they reach a
 *   terminal durable outcome. Later submissions do not delay this flush.
 *
 * Context: thread or main loop (NOT ISR).
 * Blocking: blocks until the sealed target batch completes or fails.
 * Returns: terminal status of the flushed batch (STORAGE_OK, STORAGE_WARN_DEGRADED,
 *          STORAGE_ERR_FULL, STORAGE_ERR_DRIVER, or STORAGE_ERR_PARAM).
 */
uint8_t zinf_flush(zinf_logger_t *log);

/*
 * zinf_close — orderly shutdown: stop accepting new submissions, drain all
 *   previously accepted batches to durable storage, and mark logger closed.
 *   Safe to remove/replace storage media or power off after STORAGE_OK.
 *
 * Context: thread or main loop (NOT ISR).
 * Blocking: blocks until all accepted batches finish committing or failing.
 * Returns: STORAGE_OK, STORAGE_WARN_DEGRADED, or first fatal storage error.
 */
uint8_t zinf_close(zinf_logger_t *log);

/*
 * zinf_logger_reopen — re-attach a closed logger to a freshly opened/remounted
 *   Format v5 context while preserving the workspace, callbacks, and lock ops.
 *   Safe to call after zinf_close() + card swap + zinf_remount().
 */
uint8_t zinf_logger_reopen(zinf_logger_t *log, zinf_ctx_t *ctx);

/* -----------------------------------------------------------------------
   Card hot-swap / re-mount monitor helper (zero dynamic allocation)
   ----------------------------------------------------------------------- */

typedef enum {
    ZINF_MEDIA_UNCHANGED  = 0, /* Card presence unchanged */
    ZINF_MEDIA_REMOVED    = 1, /* Card was removed; logger closed & driver deinited */
    ZINF_MEDIA_INSERTED   = 2, /* Card inserted, remounted, and logger reopened */
    ZINF_MEDIA_INSERT_ERR = 3  /* Card inserted but remount/open failed (see last_status) */
} zinf_media_event_t;

typedef struct {
    zinf_ctx_t    *ctx;
    zinf_logger_t *logger;               /* Optional async logger (NULL for sync use) */
    bool         (*card_present)(void *user_ctx);
    void          *user_ctx;
    bool           auto_format_if_blank; /* Format blank non-ZINF media on insert */
    uint16_t       format_flags;         /* ZINF_FMT_LINEAR or ZINF_FMT_RING */
    bool           was_present;
    uint8_t        last_status;          /* Last STORAGE_* return code */
} zinf_media_monitor_t;

/* Initialize *mon. Does not perform storage I/O. */
uint8_t zinf_media_monitor_init(zinf_media_monitor_t *mon, zinf_ctx_t *ctx,
                                zinf_logger_t *logger,
                                bool (*card_present)(void *user_ctx),
                                void *user_ctx,
                                bool auto_format_if_blank,
                                uint16_t format_flags);

/* Poll card presence and execute clean close/deinit on removal or
 * init/open/reopen on re-insertion. Call from thread/main loop (NOT ISR). */
zinf_media_event_t zinf_media_poll(zinf_media_monitor_t *mon);
