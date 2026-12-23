# SPDX-License-Identifier: MIT

if(CONFIG_EYELASH_ROLLER)
  zephyr_library()
  zephyr_library_sources(drivers/sensor/eyelash_roller.c)
endif()

if(CONFIG_EYELASH_SCROLL_STEP)
  target_sources(app PRIVATE src/behaviors/behavior_scroll_step.c)
endif()
