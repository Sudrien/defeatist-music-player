/* SPDX-License-Identifier: MIT */
/* idf_compat.h's that are not inline. */
#include "idf_compat.h"

#include <stdarg.h>
#include <stdio.h>
#include <sys/random.h>

esp_log_level_t compat_log_level = ESP_LOG_WARN;

void compat_log(esp_log_level_t level, const char *tag, const char *fmt, ...)
{
    if (level > compat_log_level) return;
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%c %s: %s\n", "-EWID"[level], tag, line);  /* one write: threads log */
}

const char *esp_err_to_name(esp_err_t e)
{
    switch (e) {
    case ESP_OK:                    return "ESP_OK";
    case ESP_FAIL:                  return "ESP_FAIL";
    case ESP_ERR_NO_MEM:            return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:       return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:     return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE:      return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND:         return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NOT_SUPPORTED:     return "ESP_ERR_NOT_SUPPORTED";
    case ESP_ERR_TIMEOUT:           return "ESP_ERR_TIMEOUT";
    case ESP_ERR_INVALID_RESPONSE:  return "ESP_ERR_INVALID_RESPONSE";
    default:                        return "unknown error";
    }
}

uint32_t esp_random(void)
{
    uint32_t v = 0;
    if (getrandom(&v, sizeof v, 0) != (ssize_t)sizeof v) v = (uint32_t)esp_timer_get_time();
    return v;
}
