/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_glucose_format.h"

#include <stdio.h>

int32_t minimed_glucose_mmol_tenths(int32_t mgdl) {
  // Scaled integer math, as the watch has no float printf. 90091 is 180182 / 2.
  return (mgdl * 100000 + 90091) / 180182;
}

void minimed_glucose_format(char *out, size_t size, int32_t mgdl, bool mgdl_unit) {
  if (mgdl_unit) {
    snprintf(out, size, "%ld", (long)mgdl);
    return;
  }
  const int32_t tenths = minimed_glucose_mmol_tenths(mgdl);
  snprintf(out, size, "%ld.%ld", (long)(tenths / 10), (long)(tenths % 10));
}
