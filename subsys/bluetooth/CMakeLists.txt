# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_add_subdirectory_ifdef(CONFIG_BT_ADV adv)
add_subdirectory(clients)

set(excludes)
if(NOT CONFIG_MINIMED_SAKE)
  list(APPEND excludes minimed_fake_pump.c minimed_sake_service.c minimed_transport_nimble.c)
elseif(CONFIG_NIMBLE_HCI_FAKE)
  # No radio (QEMU): a stand-in link drives the MiniMed task instead of the NimBLE transport.
  list(APPEND excludes minimed_transport_nimble.c)
else()
  list(APPEND excludes minimed_fake_pump.c)
endif()
add_subdirectory(services)
pbl_add_subdirectory_ifdef(CONFIG_BT_PRF_STORE prf_store)

if(CONFIG_BT)
  file(GLOB sources CONFIGURE_DEPENDS *.c)
  pbl_filter_sources(sources EXCLUDE ${excludes})
  pbl_library()
  pbl_library_sources(${sources})
  pbl_iterable_section(bt_bond)
  pbl_iterable_section(bt_pairing)
endif()
