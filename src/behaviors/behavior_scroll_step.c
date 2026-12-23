/*
 * SPDX-License-Identifier: MIT
 *
 * Scroll by a fixed number of wheel steps on press. Nothing happens on release,
 * so unlike &msc a release lost from a full behavior queue cannot leave the
 * wheel scrolling.
 */

#define DT_DRV_COMPAT eyelash_behavior_scroll_step

#include <zephyr/device.h>
#include <zephyr/input/input.h>
#include <drivers/behavior.h>
#include <zmk/behavior.h>

static int on_pressed(struct zmk_behavior_binding *binding,
                      struct zmk_behavior_binding_event event) {
    const struct device *dev = zmk_behavior_get_binding(binding->behavior_dev);

    input_report_rel(dev, INPUT_REL_WHEEL, (int32_t)binding->param1, true, K_NO_WAIT);
    return ZMK_BEHAVIOR_OPAQUE;
}

static int on_released(struct zmk_behavior_binding *binding,
                       struct zmk_behavior_binding_event event) {
    return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api scroll_step_driver_api = {
    .binding_pressed = on_pressed,
    .binding_released = on_released,
};

#define SCROLL_STEP_INST(n)                                                                        \
    BEHAVIOR_DT_INST_DEFINE(n, NULL, NULL, NULL, NULL, POST_KERNEL,                                \
                            CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &scroll_step_driver_api);

DT_INST_FOREACH_STATUS_OKAY(SCROLL_STEP_INST)
