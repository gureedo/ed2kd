#pragma once

enum log_severity {
#ifdef USE_DEBUG
        LOG_DBG,
#endif
    LOG_NFO,
    LOG_WRN,
    LOG_ERR
};

void _ed2kd_log(enum log_severity svrt, const char *fmt, ...);

#define ED2KD_LOGNFO(msg, ...) _ed2kd_log(LOG_NFO, msg, ##__VA_ARGS__)
#define ED2KD_LOGWRN(msg, ...) _ed2kd_log(LOG_WRN, msg, ##__VA_ARGS__)
#ifdef USE_DEBUG
#define ED2KD_LOGDBG(msg, ...) _ed2kd_log(LOG_DBG, msg, ##__VA_ARGS__)
#else
#define ED2KD_LOGDBG(msg, ...)
#endif
#define ED2KD_LOGERR(msg, ...) _ed2kd_log(LOG_ERR, "(%s:%d): " msg, __FILE__, __LINE__, ##__VA_ARGS__)
