# SPDX-FileCopyrightText: 2026 Pal Marci
# SPDX-License-Identifier: Apache-2.0

# core/ is plain C with no PebbleOS or NimBLE dependency: the protocol parsers, the SAKE crypto
# and the models. It is what a standalone library or a watchapp would reuse as is, and what the
# host tests in tools/minimed_sake_hosttest build. Everything else here is the firmware service.
pbl_include_directories(. core)

file(GLOB sources CONFIGURE_DEPENDS *.c core/*.c)
if(NOT CONFIG_MINIMED_PREDICTOR)
  list(REMOVE_ITEM sources ${CMAKE_CURRENT_SOURCE_DIR}/minimed_forecast.c
       ${CMAKE_CURRENT_SOURCE_DIR}/minimed_meal_check.c
       ${CMAKE_CURRENT_SOURCE_DIR}/core/minimed_meal.c
       ${CMAKE_CURRENT_SOURCE_DIR}/core/minimed_predict.c)
endif()
if(NOT CONFIG_MINIMED_EXPORT)
  list(REMOVE_ITEM sources ${CMAKE_CURRENT_SOURCE_DIR}/core/minimed_export.c)
endif()
if(NOT CONFIG_MINIMED_SMILEY)
  list(REMOVE_ITEM sources ${CMAKE_CURRENT_SOURCE_DIR}/minimed_days_store.c
       ${CMAKE_CURRENT_SOURCE_DIR}/core/minimed_days.c
       ${CMAKE_CURRENT_SOURCE_DIR}/core/minimed_gauge.c)
endif()
if(NOT CONFIG_MINIMED_DEBUG)
  list(REMOVE_ITEM sources ${CMAKE_CURRENT_SOURCE_DIR}/core/minimed_debug.c)
endif()
if(NOT CONFIG_MINIMED_INVENTORY)
  list(REMOVE_ITEM sources ${CMAKE_CURRENT_SOURCE_DIR}/minimed_inventory_service.c
       ${CMAKE_CURRENT_SOURCE_DIR}/core/minimed_inventory.c)
endif()
if(NOT CONFIG_MINIMED_HYPO)
  list(REMOVE_ITEM sources ${CMAKE_CURRENT_SOURCE_DIR}/minimed_hypo_check.c
       ${CMAKE_CURRENT_SOURCE_DIR}/core/minimed_hypo.c)
endif()
if(NOT CONFIG_MINIMED_MEAL)
  list(REMOVE_ITEM sources ${CMAKE_CURRENT_SOURCE_DIR}/minimed_meal_check.c
       ${CMAKE_CURRENT_SOURCE_DIR}/core/minimed_meal.c)
endif()
pbl_library()
pbl_library_sources(${sources})

pbl_add_subdirectory_ifdef(CONFIG_MINIMED_STUB_VOICE stubs)
