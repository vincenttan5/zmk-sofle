/*
 * SPDX-License-Identifier: MIT
 *
 * Roller encoder on the Eyelash Sofle.
 *
 * The roller rests with both outputs low (state 0) or both high (state 3),
 * alternating on each detent. Going one way it passes through state 1 for
 * tens of milliseconds; going the other way it passes through state 2 so
 * briefly (under 0.1 ms) that the outputs appear to switch together:
 *
 *   forward:  0 -> 1 -> 3   then   3 -(2)-> 0
 *   reverse:  3 -> 1 -> 0   then   0 -(2)-> 3
 *
 * The stock EC11 driver discards the 0 <-> 3 jump as an invalid transition
 * and so loses every other detent. Here it is decoded as two steps through
 * the unseen state 2, and one detent is reported whenever the roller settles
 * in the other rest state.
 *
 * Based on the driver by Ryan Gibb. Changed here so that a settle check that runs
 * late does not by itself lose a detent or change its direction: a rest is judged by
 * the times of the edges around it, and detents are queued (up to MAX_PENDING, then
 * dropped whole) and reported in order. The momentum rule only overrides a direction
 * that was inferred from a jump, both outputs are read at once, and the first rest
 * after boot is only a baseline.
 */

#define DT_DRV_COMPAT eyelash_roller

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(eyelash_roller, CONFIG_SENSOR_LOG_LEVEL);

#define FULL_ROTATION 360
#define STEPS_PER_DETENT 2

/*
 * The outputs bounce when they switch, sometimes all the way back to the
 * previous rest state, so a detent only counts once the roller has stayed in
 * the new rest state this long. The same delayed check also picks up an edge
 * missed while the GPIO interrupt was being serviced.
 */
#define SETTLE_MS 2
#define SETTLE_DELAY K_MSEC(SETTLE_MS)
#define SETTLE_TICKS k_ms_to_ticks_ceil64(SETTLE_MS)

/*
 * A delayed interrupt (the radio has priority) can make a slow transition
 * look like a jump. The roller cannot reverse between two detents this close
 * together, so a jump keeps the previous direction. A transition seen in full
 * is trusted, so one misread cannot carry on through a fast spin.
 */
#define MOMENTUM_MS 30
#define MOMENTUM_TICKS k_ms_to_ticks_ceil64(MOMENTUM_MS)

/* Detents waiting to be reported: over 300 ms of fast spinning. */
#define MAX_PENDING 16

/*
 * ZMK turns a volume report into a press and, 5 ms later, a release, through a queue
 * that drops what does not fit. Reports are spaced so that the release goes first, or
 * a backlog could leave the key held down. Keep this longer than any knob tap-ms.
 */
#define REPORT_GAP K_MSEC(6)

#define REST_UNKNOWN 0xff

struct roller_config {
    const struct gpio_dt_spec a;
    const struct gpio_dt_spec b;
    const uint16_t steps;
};

struct roller_data {
    const struct device *dev;
    struct gpio_callback a_gpio_cb;
    struct gpio_callback b_gpio_cb;
    struct k_work_delayable settle_work;
    struct k_work_delayable report_work;

    sensor_trigger_handler_t handler;
    const struct sensor_trigger *trigger;

    uint8_t ab_state;
    uint8_t rest_state;
    int8_t travel;
    int8_t last_dir;
    bool jumped;
    int64_t last_edge_ticks;
    int64_t last_detent_ticks;
    int8_t pending[MAX_PENDING];
    uint8_t pending_head;
    uint8_t pending_count;
    int16_t pulses;
};

static bool is_rest_state(uint8_t state) { return state == 0 || state == 3; }

/* Read both outputs in one go, so that a change between two reads cannot be seen as a state. */
static uint8_t roller_get_ab_state(const struct device *dev) {
    const struct roller_config *cfg = dev->config;
    gpio_port_value_t value = 0;

    gpio_port_get(cfg->a.port, &value);

    return (((value >> cfg->a.pin) & 1) << 1) | ((value >> cfg->b.pin) & 1);
}

static int8_t roller_delta(uint8_t prev, uint8_t new) {
    switch (new | (prev << 2)) {
    case 0b0010:
    case 0b0100:
    case 0b1101:
    case 0b1011:
        return -1;
    case 0b0001:
    case 0b0111:
    case 0b1110:
    case 0b1000:
        return 1;
    case 0b1100: /* 3 -(2)-> 0 */
        return 2;
    case 0b0011: /* 0 -(2)-> 3 */
        return -2;
    default:
        return 0;
    }
}

/* Take in a new sample of the outputs. Call with interrupts locked. */
static void roller_update(struct roller_data *data, uint8_t state) {
    uint8_t prev = data->ab_state;
    int8_t delta = roller_delta(prev, state);
    data->travel += delta;
    data->ab_state = state;

    if (delta == 2 || delta == -2) {
        data->jumped = true;
    }

    if (state == data->rest_state) {
        data->travel = 0;
        data->jumped = false;
    }

    if (state != prev) {
        LOG_DBG("ab %d -> %d, travel %d", prev, state, data->travel);
    }
}

/*
 * If the outputs have held a new rest state for SETTLE_MS, queue a detent. Call with
 * interrupts locked, and before a new edge replaces the state being judged.
 */
static void roller_accept_rest(struct roller_data *data, int64_t now) {
    if (!is_rest_state(data->ab_state) || data->ab_state == data->rest_state ||
        now - data->last_edge_ticks < SETTLE_TICKS) {
        return;
    }

    /* Coming to rest for the first time is not a whole detent. */
    if (data->rest_state != REST_UNKNOWN) {
        int8_t dir = data->travel > 0 ? 1 : (data->travel < 0 ? -1 : data->last_dir);
        if (data->jumped && data->last_dir != 0 &&
            data->last_edge_ticks - data->last_detent_ticks < MOMENTUM_TICKS) {
            dir = data->last_dir;
        }

        if (dir != 0 && data->pending_count < MAX_PENDING) {
            data->pending[(data->pending_head + data->pending_count) % MAX_PENDING] = dir;
            data->pending_count++;
        }

        data->last_dir = dir;
        data->last_detent_ticks = data->last_edge_ticks;
    }

    data->rest_state = data->ab_state;
    data->travel = 0;
    data->jumped = false;
}

static void roller_gpio_callback(const struct device *port, struct gpio_callback *cb,
                                 uint32_t pins, struct roller_data *data) {
    unsigned int key = irq_lock();
    int64_t now = k_uptime_ticks();
    roller_accept_rest(data, now);
    roller_update(data, roller_get_ab_state(data->dev));
    data->last_edge_ticks = now;
    irq_unlock(key);

    k_work_reschedule(&data->settle_work, SETTLE_DELAY);
}

static void roller_a_gpio_callback(const struct device *port, struct gpio_callback *cb,
                                   uint32_t pins) {
    roller_gpio_callback(port, cb, pins, CONTAINER_OF(cb, struct roller_data, a_gpio_cb));
}

static void roller_b_gpio_callback(const struct device *port, struct gpio_callback *cb,
                                   uint32_t pins) {
    roller_gpio_callback(port, cb, pins, CONTAINER_OF(cb, struct roller_data, b_gpio_cb));
}

/* Report one queued detent, then keep REPORT_GAP clear before the next. */
static void roller_report_next(struct roller_data *data) {
    unsigned int key = irq_lock();
    if (data->pending_count == 0) {
        irq_unlock(key);
        return;
    }
    int8_t dir = data->pending[data->pending_head];
    data->pending_head = (data->pending_head + 1) % MAX_PENDING;
    data->pending_count--;
    data->pulses += dir * STEPS_PER_DETENT;
    irq_unlock(key);

    LOG_DBG("detent, direction %d", dir);
    if (data->handler != NULL) {
        data->handler(data->dev, data->trigger);
    }

    k_work_schedule(&data->report_work, REPORT_GAP);
}

static void roller_report_work_cb(struct k_work *work) {
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);

    roller_report_next(CONTAINER_OF(dwork, struct roller_data, report_work));
}

static void roller_settle_work_cb(struct k_work *work) {
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct roller_data *data = CONTAINER_OF(dwork, struct roller_data, settle_work);

    unsigned int key = irq_lock();
    int64_t now = k_uptime_ticks();
    uint8_t state = roller_get_ab_state(data->dev);

    if (state != data->ab_state) {
        /* An edge was missed, so there is no telling how long the old state lasted. */
        roller_update(data, state);
        data->last_edge_ticks = now;
    } else {
        roller_accept_rest(data, now);
    }

    int64_t remaining = SETTLE_TICKS - (now - data->last_edge_ticks);
    irq_unlock(key);

    /*
     * This work may already have been queued when a newer edge rescheduled it,
     * or may itself have found a missed edge. Wait out the rest of the delay.
     */
    if (remaining > 0) {
        k_work_reschedule(&data->settle_work, K_TICKS(remaining));
    }

    /*
     * Report from here unless the gap is still running. Queueing the first report
     * would let a layer change that is already waiting go ahead of it.
     */
    if (!k_work_delayable_is_pending(&data->report_work)) {
        roller_report_next(data);
    }
}

static int roller_setup_int(const struct device *dev, bool enable) {
    const struct roller_config *cfg = dev->config;
    gpio_flags_t flags = enable ? GPIO_INT_EDGE_BOTH : GPIO_INT_DISABLE;

    int err = gpio_pin_interrupt_configure_dt(&cfg->a, flags);
    if (err) {
        return err;
    }

    return gpio_pin_interrupt_configure_dt(&cfg->b, flags);
}

static int roller_trigger_set(const struct device *dev, const struct sensor_trigger *trig,
                              sensor_trigger_handler_t handler) {
    struct roller_data *data = dev->data;

    int err = roller_setup_int(dev, false);
    if (err) {
        return err;
    }

    data->trigger = trig;
    data->handler = handler;

    err = roller_setup_int(dev, true);
    if (err) {
        return err;
    }

    /* Start from where the roller is now. It may be between two detents. */
    unsigned int key = irq_lock();
    data->ab_state = roller_get_ab_state(dev);
    data->rest_state = is_rest_state(data->ab_state) ? data->ab_state : REST_UNKNOWN;
    data->travel = 0;
    data->jumped = false;
    data->last_edge_ticks = k_uptime_ticks();
    irq_unlock(key);

    return 0;
}

static int roller_sample_fetch(const struct device *dev, enum sensor_channel chan) {
    /* Decoding happens as the edges arrive. */
    return 0;
}

static int roller_channel_get(const struct device *dev, enum sensor_channel chan,
                              struct sensor_value *val) {
    struct roller_data *data = dev->data;
    const struct roller_config *cfg = dev->config;

    if (chan != SENSOR_CHAN_ROTATION) {
        return -ENOTSUP;
    }

    unsigned int key = irq_lock();
    int32_t pulses = data->pulses;
    data->pulses = 0;
    irq_unlock(key);

    val->val1 = (pulses * FULL_ROTATION) / cfg->steps;
    val->val2 = (pulses * FULL_ROTATION) % cfg->steps;
    if (val->val2 != 0) {
        val->val2 *= 1000000;
        val->val2 /= cfg->steps;
    }

    return 0;
}

static const struct sensor_driver_api roller_driver_api = {
    .trigger_set = roller_trigger_set,
    .sample_fetch = roller_sample_fetch,
    .channel_get = roller_channel_get,
};

static int roller_init(const struct device *dev) {
    struct roller_data *data = dev->data;
    const struct roller_config *cfg = dev->config;

    if (!gpio_is_ready_dt(&cfg->a) || !gpio_is_ready_dt(&cfg->b)) {
        LOG_ERR("GPIO device is not ready");
        return -ENODEV;
    }

    if (gpio_pin_configure_dt(&cfg->a, GPIO_INPUT) || gpio_pin_configure_dt(&cfg->b, GPIO_INPUT)) {
        LOG_ERR("Failed to configure pins");
        return -EIO;
    }

    data->dev = dev;
    k_work_init_delayable(&data->settle_work, roller_settle_work_cb);
    k_work_init_delayable(&data->report_work, roller_report_work_cb);

    gpio_init_callback(&data->a_gpio_cb, roller_a_gpio_callback, BIT(cfg->a.pin));
    gpio_init_callback(&data->b_gpio_cb, roller_b_gpio_callback, BIT(cfg->b.pin));

    if (gpio_add_callback(cfg->a.port, &data->a_gpio_cb) ||
        gpio_add_callback(cfg->b.port, &data->b_gpio_cb)) {
        LOG_ERR("Failed to add callbacks");
        return -EIO;
    }

    return 0;
}

#define ROLLER_INST(n)                                                                             \
    BUILD_ASSERT(DT_SAME_NODE(DT_INST_PHANDLE_BY_IDX(n, a_gpios, 0),                               \
                              DT_INST_PHANDLE_BY_IDX(n, b_gpios, 0)),                              \
                 "both outputs must be on the same GPIO port");                                    \
    static struct roller_data roller_data_##n;                                                     \
    static const struct roller_config roller_cfg_##n = {                                           \
        .a = GPIO_DT_SPEC_INST_GET(n, a_gpios),                                                    \
        .b = GPIO_DT_SPEC_INST_GET(n, b_gpios),                                                    \
        .steps = DT_INST_PROP(n, steps),                                                           \
    };                                                                                             \
    DEVICE_DT_INST_DEFINE(n, roller_init, NULL, &roller_data_##n, &roller_cfg_##n, POST_KERNEL,    \
                          CONFIG_SENSOR_INIT_PRIORITY, &roller_driver_api);

DT_INST_FOREACH_STATUS_OKAY(ROLLER_INST)
