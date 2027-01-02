/* SPDX-License-Identifier: AGPL-3.0-or-later */
#pragma once
#include <string.h>

/* Menu, media and receiver bindings are specific to these N3 builds. */
enum n3_build { N3_UNKNOWN, N3_0900 = 29024, N3_1500 = 41539 };

static inline enum n3_build n3_match_build(const char *device, const char *version, const char *build)
{
    if (strcmp(device, "e3t_zv300")) return N3_UNKNOWN;
    if (!strcmp(build, "29024") &&
        (!strcmp(version, "01.00.09.00") || !strcmp(version, "01.00.0900"))) return N3_0900;
    if (!strcmp(build, "41539") &&
        (!strcmp(version, "01.00.15.00") || !strcmp(version, "01.00.1500"))) return N3_1500;
    return N3_UNKNOWN;
}

#ifdef __ANDROID__
#include <sys/system_properties.h>
static inline enum n3_build n3_device_build(void)
{
    char device[PROP_VALUE_MAX], version[PROP_VALUE_MAX], build[PROP_VALUE_MAX];
    if (__system_property_get("ro.product.device", device) <= 0 ||
        __system_property_get("dji.prop.external_version", version) <= 0 ||
        __system_property_get("ro.build.version.incremental", build) <= 0) return N3_UNKNOWN;
    return n3_match_build(device, version, build);
}
#endif
