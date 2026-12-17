#pragma once
/* host-test stub: logging is evaluated (so the arguments are used, as on the target) and dropped */
static inline __attribute__((format(printf, 2, 3))) void ft_logf(const char *tag, const char *fmt, ...) { (void)tag; (void)fmt; }
#define ESP_LOGE(t, ...) ft_logf(t, __VA_ARGS__)
#define ESP_LOGW(t, ...) ft_logf(t, __VA_ARGS__)
#define ESP_LOGI(t, ...) ft_logf(t, __VA_ARGS__)
#define ESP_LOGD(t, ...) ft_logf(t, __VA_ARGS__)
